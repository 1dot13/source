#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "Assignments.h"
#include "finances.h"
#include "Game Clock.h"
#include "GameSettings.h"
#include "Handle Items.h"
#include "Interface.h"
#include "Interface Items.h"
#include "Interface Panels.h"
#include "Isometric Utils.h"
#include "Item Types.h"
#include "Items.h"
#include "LaptopSave.h"
#include "Map Screen Interface.h"
#include "Map Screen Interface Map Inventory.h"
#include "Map Information.h"
#include "message.h"
#include "Overhead.h"
#include "screenids.h"
#include "gameloop.h"
#include "Soldier Control.h"
#include "Soldier macros.h"
#include "Squads.h"
#include "Text.h"
#include "strategicmap.h"
#include "Tactical Save.h"
#include "World Items.h"
#include "worlddef.h"

// The inventory's keys and buttons, tactical and map screen: swap hands, sling /
// knife / sidearm, goggles, gas masks, backpack and its zipper, the ground items (take apart, sort, crates, gather),
// store / take / drop, transform by key; and with the sector inventory: a merc's items into it, the sector's items onto
// the merc, sell all, delete all.
//
// A client's key goes to the host as CMD_INV_KEY; the host runs the engine's own function, as if that merc were selected.
// The results are what exists: SLOT, ITEM_ADD / ITEM_REMOVE, STATE, SECTOR_LIST; the engine's lines are the command's
// answer. Keys that act on several mercs act on the ordering player's own ones only, the host's too (KeySkipsMerc; as
// reload all).
//
// The sector keys run on the shared list (CoopSectorInv.cpp), the host player's own as well: the stash a player sees is
// a view that is not written back, so the engine's code on it lost the merc's items, and sold the sector's items without
// taking them away. "Sell all" closes the sector inventory before its question: the host opens a list for the run if
// nobody has one open.
//
// Ground items the engine changes in place (a gun's magazine out, ammo moved into a crate) had no message: GroundChanges
// compares every world item before and after, and sends the changed ones (ITEM_DATA). It is in the engine functions, so
// the host player's keys are covered too.
//
// The state group "pack": the backpack's zipper (it decides the move costs and the pockets one can reach) and "dropped
// its pack" (the button's picture). The engine's inventory clicks close the zipper themselves; on a client the host does
// it with the move (PackTaken, PackPlaced).

extern INT32		iCurrentMapSectorZ;
extern UINT16		sSelMapX;
extern UINT16		sSelMapY;
extern BOOLEAN		fShowMapInventoryPool;
extern BOOLEAN		fShowInventoryFlag;
extern BOOLEAN		fTeamPanelDirty;
extern BOOLEAN		fMapPanelDirty;
extern BOOLEAN		fCharacterInfoPanelDirty;
extern UINT32		guiMapInventoryFilter;
extern std::vector<WORLDITEM>	pInventoryPoolList;
extern SOLDIERTYPE	*gpSMCurrentMerc;
extern OBJECTTYPE	*gpItemDescObject;
extern OBJECTTYPE	*gpItemDescOrigAttachmentObject;
extern OBJECTTYPE	*gpItemPointer;

void CreateDestroyMapInventoryPoolButtons( BOOLEAN fExitFromMapScreen );
BOOLEAN AutoPlaceObjectInInventoryStash( OBJECTTYPE *pItemPtr, INT32 sGridNo, INT8 ubLevel );
INT32 SellItem( OBJECTTYPE& object, BOOLEAN fAll, BOOLEAN useModifier );
void moveSectorInventoryToVehicle( SOLDIERTYPE *pSoldier );
BOOLEAN HandleNailsVestFetish( SOLDIERTYPE *pSoldier, UINT32 uiHandPos, UINT16 usReplaceItem );
BOOLEAN ChangeZipperStatus( SOLDIERTYPE *pSoldier, BOOLEAN newStatus );
void RenderBackpackButtons( int bpAction );
BOOLEAN WearGasMaskIfAvailable( SOLDIERTYPE *pSoldier );
// Turn Based Input.cpp
void SwapGoggles( SOLDIERTYPE *pTeamSoldier );
void SwapGogglesUniformly( SOLDIERTYPE *pTeamSoldier, BOOLEAN fToNightVision );
void SeperateItems();
void StackAndSort( BOOLEAN fRestrictToAmmo );
void HandleTBSwapHands( void );
void HandleTBSwapGoogles( void );
void HandleTacticalDropItem( UINT8 ubSlot );
void HandleTacticalTakeInvItem( INT32 iType );
void HandleTacticalStoreInvItem( void );
void HandleTacticalMoveItems( void );
void HandleTacticalAmmoCrates( UINT8 magType );
void HandleTacticalTransformItem( void );
void HandleTacticalTransformScope( void );
void HandleTacticalTransformLaser( void );
void HandleTacticalTransformStock( void );
void HandleTacticalTransformFlashlight( void );

namespace coop
{
	static BOOLEAN	gfRunning = FALSE;		// host: a key's function runs for gubRunPlayer (squad gbRunSquad)
	static UINT8	gubRunPlayer = 0;
	static INT8		gbRunSquad = -1;

	static const char *OpName( UINT8 ubOp )
	{
		static const char *aNames[] = { "swap hands", "switch weapon", "goggles", "goggles of the squad", "goggles alike", "gas masks",
			"backpack", "zipper", "take apart", "sort", "crates", "gather", "store", "take", "drop", "transform",
			"items to the sector", "pack to the sector", "everything to the sector", "sector to the merc", "sell all", "delete all" };
		return ubOp < INVKEY_OPS ? aNames[ ubOp ] : "?";
	}

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL ? WideToUtf8( pSoldier->GetName() ) : std::string( "?" );
	}

	// Keys for the squad or the ground: any own merc in the sector stands for the order.
	static BOOLEAN NeedsNoMerc( UINT8 ubOp )
	{
		return ubOp == INVKEY_GOGGLES_SQUAD || ubOp == INVKEY_GOGGLES_ALIKE || ubOp == INVKEY_GAS_MASKS || ubOp == INVKEY_TAKE_APART ||
			ubOp == INVKEY_SORT || ubOp == INVKEY_CRATES;
	}

	static BOOLEAN IsSectorKey( UINT8 ubOp )
	{
		return ubOp >= INVKEY_ITEMS_TO_SECTOR;
	}

	static BOOLEAN On()
	{
		return IsActive() && SessionIsConnected() && ControlHooksOn();
	}

	BOOLEAN KeySkipsMerc( SOLDIERTYPE *pSoldier )
	{
		if ( !IsActive() || !SessionIsConnected() || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM )
			return FALSE;
		return ControlOwnerOf( pSoldier ) != ( gfRunning ? gubRunPlayer : LocalPlayerID() );
	}

	KeysFor::KeysFor( UINT8 ubPlayer )
	{
		fOld = gfRunning;
		ubOld = gubRunPlayer;
		gfRunning = TRUE;
		gubRunPlayer = ubPlayer;
	}

	KeysFor::~KeysFor()
	{
		gfRunning = fOld;
		gubRunPlayer = ubOld;
	}

	BOOLEAN KeyRefused( SOLDIERTYPE *pSoldier )
	{
		if ( ControlIsApplying() || !KeySkipsMerc( pSoldier ) )
			return FALSE;
		ControlShowRefused( pSoldier );
		return TRUE;
	}

	INT32 KeySquad( INT32 iSquad )
	{
		return gfRunning ? gbRunSquad : iSquad;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Ground items changed in place

	static UINT32						guiGroundDepth = 0;
	static std::map<INT32, UINT32>		gGround;			// world item -> the hash of the object the clients have

	GroundChanges::GroundChanges()
	{
		if ( guiGroundDepth++ > 0 || !IsHost() || !IsActive() || !gfWorldLoaded )
			return;
		gGround.clear();
		for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
			if ( gWorldItems[i].fExists )
				gGround[ (INT32)i ] = GroupsObjectHash( gWorldItems[i].object );
	}

	void GroundAdded( INT32 iItemIndex )
	{
		if ( guiGroundDepth > 0 && iItemIndex >= 0 && (UINT32)iItemIndex < gWorldItems.size() )
			gGround[ iItemIndex ] = GroupsObjectHash( gWorldItems[ iItemIndex ].object );
	}

	GroundChanges::~GroundChanges()
	{
		if ( --guiGroundDepth > 0 || !IsHost() || !IsActive() || !gfWorldLoaded )
			return;
		UINT32 uiSent = 0;
		for ( std::map<INT32, UINT32>::iterator it = gGround.begin(); it != gGround.end(); ++it )
		{
			UINT32 i = (UINT32)it->first;
			if ( i >= guiNumWorldItems || i >= gWorldItems.size() || !gWorldItems[i].fExists || GroupsObjectHash( gWorldItems[i].object ) == it->second )
				continue;
			WorldItemChanged( it->first );
			uiSent++;
		}
		gGround.clear();
		if ( uiSent )
			Log( "host: %u ground items changed in place", uiSent );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The backpack

	// Host, before a client's order takes the item out of that slot (HostTake): the inventory click's zipper and flag.
	BOOLEAN PackTaken( SOLDIERTYPE *pSoldier, UINT8 ubSlot, std::string &sWhy )
	{
		if ( !UsingNewInventorySystem() || ubSlot != BPACKPOCKPOS )
			return TRUE;
		if ( pSoldier->flags.ZipperFlag && !ChangeZipperStatus( pSoldier, FALSE ) )
		{
			sWhy = " ";		// the engine's line says why
			return FALSE;
		}
		for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
			if ( gWorldItems[i].fExists && gWorldItems[i].soldierID == pSoldier->ubID && gWorldItems[i].object.exists() )
			{
				pSoldier->flags.DropPackFlag = TRUE;
				break;
			}
		return TRUE;
	}

	// Host, before a client's order places an item into that slot.
	BOOLEAN PackPlaced( SOLDIERTYPE *pSoldier, UINT8 ubSlot, std::string &sWhy )
	{
		if ( !UsingNewInventorySystem() || ubSlot != BPACKPOCKPOS )
			return TRUE;
		if ( pSoldier->flags.ZipperFlag && !ChangeZipperStatus( pSoldier, FALSE ) )
		{
			sWhy = " ";
			return FALSE;
		}
		pSoldier->flags.DropPackFlag = FALSE;
		return TRUE;
	}

	// Host, CMD_MOVE: UIHandleCMoveMerc's zipper rule (Handle UI.cpp): no walk in combat with the pack open, else it closes.
	BOOLEAN PackStopsMove( SOLDIERTYPE *pSoldier, std::string &sWhy )
	{
		if ( !UsingNewInventorySystem() || !pSoldier->flags.ZipperFlag )
			return FALSE;
		if ( gTacticalStatus.uiFlags & INCOMBAT )
		{
			sWhy = WideToUtf8( NewInvMessage[ NIV_ZIPPER_NO_MOVE ] );
			return TRUE;
		}
		pSoldier->flags.ZipperFlag = FALSE;
		return FALSE;
	}

	void PackFields( SOLDIERTYPE *pSoldier, std::vector<GROUP_FIELD> &f )
	{
		BOOLEAN fOurs = pSoldier->bTeam == OUR_TEAM;
		GroupFieldAdd( f, "zipper", fOurs && pSoldier->flags.ZipperFlag ? 1 : 0, 1, 0 );
		GroupFieldAdd( f, "dropped", fOurs && pSoldier->flags.DropPackFlag ? 1 : 0, 1, 0 );
	}

	void PackApply( SOLDIERTYPE *pSoldier, const std::vector<GROUP_FIELD> &f, UINT32 uiSeq )
	{
		if ( pSoldier->bTeam != OUR_TEAM )
			return;
		BOOLEAN fZipper = f[0].iValue != 0, fDropped = f[1].iValue != 0;
		Log( "client: seq %u pack of soldier %u: zipper %u, dropped %u", uiSeq, (UINT16)pSoldier->ubID, fZipper, fDropped );
		pSoldier->flags.ZipperFlag = fZipper;
		pSoldier->flags.DropPackFlag = fDropped;
		if ( pSoldier == gpSMCurrentMerc && guiCurrentScreen == GAME_SCREEN )
		{
			RenderBackpackButtons( ACTIVATE_BUTTON );
			gfUIStanceDifferent = TRUE;
		}
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The order

	static void Send( SOLDIERTYPE *pSoldier, UINT8 ubOp, INT32 iArg )
	{
		CoopWriter msg( COOP_MSG_CMD_INV_KEY, NextSeq() );
		msg.U16( pSoldier != NULL ? (UINT16)pSoldier->ubID : (UINT16)NOBODY );
		msg.U32( pSoldier != NULL ? pSoldier->uiUniqueSoldierIdValue : 0 );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U8( ubOp );
		msg.U32( (UINT32)iArg );
		msg.U8( guiCurrentScreen == MAP_SCREEN ? 1 : 0 );
		msg.U16( sSelMapX );
		msg.U16( sSelMapY );
		msg.U8( (UINT8)iCurrentMapSectorZ );
		msg.U32( guiMapInventoryFilter );
		SendToHost( msg );
		Log( "client: CMD_INV_KEY soldier %d (%s) %s, value %d%s", pSoldier != NULL ? (INT32)(UINT16)pSoldier->ubID : -1, Name( pSoldier ).c_str(),
			OpName( ubOp ), iArg, guiCurrentScreen == MAP_SCREEN ? "; map screen" : "" );
	}

	static BOOLEAN CursorBusy()
	{
		if ( gpItemPointer == NULL )
			return FALSE;
		ShowStatus( "Co-op: put the item on your cursor down first." );
		return TRUE;
	}

	BOOLEAN UIInvKey( UINT8 ubOp, SOLDIERTYPE *pSoldier, INT32 iArg )
	{
		if ( !On() || ControlIsApplying() )
			return FALSE;
		if ( NeedsNoMerc( ubOp ) && ( pSoldier == NULL || ControlOwnerOf( pSoldier ) != LocalPlayerID() ) )
		{
			if ( IsHost() )
				return FALSE;
			pSoldier = NULL;
			for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID && pSoldier == NULL; ++id )
				if ( id->bActive && id->bInSector && id->stats.bLife >= OKLIFE && ControlOwnerOf( id ) == LocalPlayerID() )
					pSoldier = id;
			if ( pSoldier == NULL )
			{
				ShowStatus( "Co-op: you have no merc here." );
				return TRUE;
			}
		}
		if ( pSoldier == NULL )
			return FALSE;		// the engine does nothing either
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			if ( guiCurrentScreen != MAP_SCREEN )
			{
				ControlShowRefused( pSoldier );
				return TRUE;
			}
			std::string sWhy = ControlMapItemsRefusal( pSoldier, LocalPlayerID() );
			if ( !sWhy.empty() )
			{
				ShowStatus( "Co-op: %s", sWhy.c_str() );
				return TRUE;
			}
		}
		if ( IsHost() )
			return FALSE;
		if ( CursorBusy() || SyncHoldsCommand( "CMD_INV_KEY" ) )
			return TRUE;
		Send( pSoldier, ubOp, iArg );
		return TRUE;
	}

	BOOLEAN UIInvKeySelected( UINT8 ubOp, INT32 iArg )
	{
		SOLDIERTYPE *pSoldier = NULL;
		if ( gusSelectedSoldier != NOBODY )
			pSoldier = gusSelectedSoldier;
		return UIInvKey( ubOp, pSoldier, iArg );
	}

	static void RunKey( SOLDIERTYPE *pSoldier, UINT8 ubOp, INT32 iArg )
	{
		SoldierID first = gTacticalStatus.Team[ OUR_TEAM ].bFirstID, last = gTacticalStatus.Team[ OUR_TEAM ].bLastID;
		switch ( ubOp )
		{
			case INVKEY_SWAP_HANDS:
				if ( pSoldier->bInSector )
					HandleTBSwapHands();
				else if ( !AM_A_ROBOT( pSoldier ) )
					SwapHandItems( pSoldier );
				break;
			case INVKEY_SWITCH_WEAPON:	pSoldier->SwitchWeapons( iArg == 1, iArg == 2 ); break;
			case INVKEY_GOGGLES:		SwapGoggles( pSoldier ); break;
			case INVKEY_GOGGLES_SQUAD:	HandleTBSwapGoogles(); break;
			case INVKEY_GOGGLES_ALIKE:	// Turn Based Input.cpp 'N' with Ctrl
			{
				BOOLEAN fToNight = NightTime();
				for ( SoldierID id = first; id <= last; ++id )
					if ( OK_CONTROLLABLE_MERC( id ) && id->bAssignment == gbRunSquad && !AM_A_ROBOT( id ) && !KeySkipsMerc( id ) &&
						( id->inv[ HEAD1POS ].exists() || id->inv[ HEAD2POS ].exists() ) )
					{
						fToNight = Item[ id->inv[ HEAD1POS ].usItem ].brightlightvisionrangebonus > 0 || Item[ id->inv[ HEAD2POS ].usItem ].brightlightvisionrangebonus > 0;
						break;
					}
				for ( SoldierID id = first; id <= last; ++id )
				{
					if ( !OK_CONTROLLABLE_MERC( id ) || AM_A_ROBOT( id ) || KeySkipsMerc( id ) )
						continue;
					if ( gGameExternalOptions.fGoggleSwapAffectsAllMercsInSector ? id->sSectorX == gWorldSectorX && id->sSectorY == gWorldSectorY &&
						id->bSectorZ == gbWorldSectorZ : id->bAssignment == gbRunSquad )
						SwapGogglesUniformly( id, fToNight );
				}
				break;
			}
			case INVKEY_GAS_MASKS:		// Turn Based Input.cpp 'N' with Alt
				for ( SoldierID id = first; id <= last; ++id )
					if ( id->bActive && id->bInSector && !AM_A_ROBOT( id ) && id->stats.bLife >= OKLIFE && !KeySkipsMerc( id ) )
						WearGasMaskIfAvailable( id );
				break;
			case INVKEY_BACKPACK:
			{
				BOOLEAN fWas = pSoldier->flags.DropPackFlag;
				if ( ChangeDropPackStatus( pSoldier, iArg != 0 ) && fWas != pSoldier->flags.DropPackFlag )
					ScreenMsg( FONT_MCOLOR_LTYELLOW, MSG_INTERFACE, NewInvMessage[ iArg ? NIV_SOLDIER_DROP : NIV_SOLDIER_PICKUP ], pSoldier->GetName() );
				break;
			}
			case INVKEY_ZIPPER:			ChangeZipperStatus( pSoldier, iArg != 0 ); break;
			case INVKEY_TAKE_APART:		SeperateItems(); break;
			case INVKEY_SORT:			StackAndSort( iArg != 0 ); break;
			case INVKEY_CRATES:			HandleTacticalAmmoCrates( (UINT8)iArg ); break;
			case INVKEY_GATHER:			HandleTacticalMoveItems(); break;
			case INVKEY_STORE:			HandleTacticalStoreInvItem(); break;
			case INVKEY_TAKE:			HandleTacticalTakeInvItem( iArg ); break;
			case INVKEY_DROP:			HandleTacticalDropItem( (UINT8)iArg ); break;
			case INVKEY_TRANSFORM:
				switch ( iArg )
				{
					case 1:		HandleTacticalTransformScope(); break;
					case 2:		HandleTacticalTransformLaser(); break;
					case 3:		HandleTacticalTransformStock(); break;
					case 4:		HandleTacticalTransformFlashlight(); break;
					default:	HandleTacticalTransformItem(); break;
				}
				break;
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The sector keys (host): mapscreen.cpp 'E', 'W', BeginSellAllCallBack, BeginDeleteAllCallBack on the shared list

	static void SlotToSector( SOLDIERTYPE *pSoldier, INT32 iSlot )
	{
		if ( !pSoldier->inv[ iSlot ].exists() )
			return;
		BOOLEAN	fLoaded = gfWorldLoaded && pSoldier->sSectorX == gWorldSectorX && pSoldier->sSectorY == gWorldSectorY && pSoldier->bSectorZ == gbWorldSectorZ;
		UINT16	usOld = pSoldier->inv[ iSlot ].usItem;
		AutoPlaceObjectInInventoryStash( &pSoldier->inv[ iSlot ], fLoaded ? pSoldier->sGridNo : -1, fLoaded ? pSoldier->pathing.bLevel : 0 );
		DeleteObj( &pSoldier->inv[ iSlot ] );
		HandleTacticalEffectsOfEquipmentChange( pSoldier, iSlot, usOld, NOTHING );		// the merc may stand in the running sector
	}

	static void SectorToMerc( SOLDIERTYPE *pSoldier )
	{
		if ( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE )
		{
			if ( gGameExternalOptions.fVehicleInventory )
				moveSectorInventoryToVehicle( pSoldier );
			return;
		}
		if ( AM_AN_EPC( pSoldier ) )
			return;
		UINT16 usHand = pSoldier->inv[ HANDPOS ].usItem;
		for ( size_t i = 0; i < pInventoryPoolList.size(); i++ )
		{
			if ( !pInventoryPoolList[i].fExists || !( pInventoryPoolList[i].usFlags & WORLD_ITEM_REACHABLE ) )
				continue;
			INT8 bSize = (INT8)pSoldier->inv.size();
			for ( INT8 b = 0; b < bSize && pInventoryPoolList[i].object.exists(); ++b )
			{
				if ( !CanItemFitInPosition( pSoldier, &pInventoryPoolList[i].object, b, FALSE ) )
					continue;
				if ( !pSoldier->inv[b].exists() )
					pInventoryPoolList[i].object.MoveThisObjectTo( pSoldier->inv[b], -1, pSoldier, b );
				else if ( pSoldier->inv[b].usItem == pInventoryPoolList[i].object.usItem )
					pSoldier->inv[b].AddObjectsToStack( pInventoryPoolList[i].object, -1, pSoldier, b );
			}
		}
		if ( usHand != pSoldier->inv[ HANDPOS ].usItem )
			HandleTacticalEffectsOfEquipmentChange( pSoldier, HANDPOS, usHand, pSoldier->inv[ HANDPOS ].usItem );
	}

	static BOOLEAN RunSectorKey( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, UINT8 ubOp, INT16 sX, INT16 sY, INT8 bZ, UINT32 uiFilter, std::string &sWhy )
	{
		BOOLEAN fMercKey = ubOp <= INVKEY_SECTOR_TO_MERC;
		sWhy = pSoldier != NULL ? ItemCmdsSectorRefusal( ubPlayer, pSoldier, sX, sY, bZ ) : std::string( "You have no merc in that sector." );
		if ( !sWhy.empty() && !fMercKey )
		{
			// Selling and deleting need no merc: any of the player's in that sector.
			for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
				if ( id->bActive && ControlOwnerOf( id ) == ubPlayer && ItemCmdsSectorRefusal( ubPlayer, id, sX, sY, bZ ).empty() )
				{
					pSoldier = id;
					sWhy.clear();
					break;
				}
		}
		if ( sWhy.empty() && ubOp == INVKEY_SELL_ALL && !gGameExternalOptions.fSellAll )
			sWhy = "Selling all items is switched off in the host's game.";
		if ( sWhy.empty() && gTacticalStatus.fEnemyInSector && sX == gWorldSectorX && sY == gWorldSectorY && bZ == gbWorldSectorZ )
			sWhy = "Not with enemies in the sector.";
		if ( sWhy.empty() && fMercKey && !OK_CONTROL_MERC( pSoldier ) )
			sWhy = Name( pSoldier ) + " cannot do that now.";
		if ( !sWhy.empty() )
			return FALSE;

		BOOLEAN	fTemp = SectorInvHostTemp( sX, sY, bZ, TRUE );
		INT32	iPrice = 0;
		UINT32	uiGone = 0;
		// What a merc puts down may join any stack; the other keys touch what the player's filter shows, as his stash.
		UINT32	uiShown = fMercKey && ubOp != INVKEY_SECTOR_TO_MERC ? IC_MAPFILTER_ALL : uiFilter;
		ControlApplying( +1 );
		BOOLEAN fDone = SectorInvHostRun( sX, sY, bZ, 0xFFFFFFFF, 0, 0, 0, uiShown, pSoldier, [&]( OBJECTTYPE * ) -> BOOLEAN
		{
			switch ( ubOp )
			{
				case INVKEY_ITEMS_TO_SECTOR:
					for ( INT32 i = BODYPOSFINAL; i < NUM_INV_SLOTS; i++ )
						SlotToSector( pSoldier, i );
					break;
				case INVKEY_PACK_TO_SECTOR:
					for ( INT32 i = BIGPOCK4POS; i <= BIGPOCK7POS; i++ )
						SlotToSector( pSoldier, i );
					for ( INT32 i = SMALLPOCK23POS; i < NUM_INV_SLOTS; i++ )
						SlotToSector( pSoldier, i );
					break;
				case INVKEY_ALL_TO_SECTOR:
					for ( INT32 i = HELMETPOS; i < NUM_INV_SLOTS; i++ )
						if ( pSoldier->inv[i].exists() && !HandleNailsVestFetish( pSoldier, i, NOTHING ) && ( !AM_A_ROBOT( pSoldier ) || i == ROBOT_INVENTORY_SLOT ) )
							SlotToSector( pSoldier, i );
					break;
				case INVKEY_SECTOR_TO_MERC:
					SectorToMerc( pSoldier );
					break;
				default:
					for ( size_t i = 0; i < pInventoryPoolList.size(); i++ )
						if ( pInventoryPoolList[i].object.exists() && ( pInventoryPoolList[i].usFlags & WORLD_ITEM_REACHABLE ) )
						{
							if ( ubOp == INVKEY_SELL_ALL )
								iPrice += SellItem( pInventoryPoolList[i].object, TRUE, TRUE );
							pInventoryPoolList[i].object.initialize();
							uiGone++;
						}
					break;
			}
			return TRUE;
		}, sWhy );
		ControlApplying( -1 );
		if ( fDone && iPrice > 0 )
			AddTransactionToPlayersBook( SOLD_ITEMS, 0, GetWorldTotalMin(), iPrice );
		SectorInvHostPublish();
		if ( fTemp )
			SectorInvHostTemp( sX, sY, bZ, FALSE );
		if ( fMercKey )
			DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		fTeamPanelDirty = TRUE;
		Log( "host: %s for player %u in %d,%d,%d as soldier %u: %s; %u entries gone, %d dollars", OpName( ubOp ), ubPlayer, sX, sY, bZ,
			(UINT32)(UINT16)pSoldier->ubID, fDone ? "done" : sWhy.c_str(), uiGone, iPrice );
		return fDone;
	}

	// The map screen's sector keys, host and client. The merc keys open the sector inventory and the merc's as the engine.
	BOOLEAN UISectorKey( UINT8 ubOp )
	{
		if ( !On() || ControlIsApplying() )
			return FALSE;
		SOLDIERTYPE *pSoldier = SectorInvSelectedMerc();
		if ( ubOp <= INVKEY_SECTOR_TO_MERC )
		{
			if ( pSoldier == NULL || pSoldier->sSectorX != sSelMapX || pSoldier->sSectorY != sSelMapY || pSoldier->bSectorZ != iCurrentMapSectorZ ||
				pSoldier->flags.fBetweenSectors || !OK_CONTROL_MERC( pSoldier ) )
				return TRUE;		// nothing, as the engine; not its bInSector = FALSE for a merc in the running sector
			if ( !fShowMapInventoryPool )
			{
				fShowMapInventoryPool = TRUE;
				CreateDestroyMapInventoryPoolButtons( TRUE );
			}
			fShowInventoryFlag = TRUE;
		}
		if ( CursorBusy() )
			return TRUE;
		if ( IsHost() )
		{
			std::string sWhy;
			if ( !RunSectorKey( LocalPlayerID(), pSoldier, ubOp, (INT16)sSelMapX, (INT16)sSelMapY, (INT8)iCurrentMapSectorZ, guiMapInventoryFilter, sWhy ) && !sWhy.empty() )
				ShowStatus( "Co-op: %s", sWhy.c_str() );
			SectorInvViewDirty();
			fMapPanelDirty = TRUE;
			return TRUE;
		}
		if ( !SyncHoldsCommand( "CMD_INV_KEY" ) )
			Send( pSoldier, ubOp, 0 );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: CMD_INV_KEY

	static BOOLEAN ArgOK( UINT8 ubOp, INT32 iArg )
	{
		switch ( ubOp )
		{
			case INVKEY_SWITCH_WEAPON:	return iArg >= 0 && iArg <= 2;
			case INVKEY_GOGGLES_SQUAD:
			case INVKEY_GOGGLES_ALIKE:	return iArg >= -1 && iArg < NUMBER_OF_SQUADS;
			case INVKEY_CRATES:			return iArg == AMMO_CRATE || iArg == AMMO_BOX;
			case INVKEY_TAKE:			return iArg > -1000 && iArg < MAXITEMS;
			case INVKEY_DROP:			return iArg == HANDPOS;
			case INVKEY_TRANSFORM:		return iArg >= 0 && iArg <= 4;
		}
		return TRUE;
	}

	BOOLEAN InvKeysHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT8	ubOp = msg.U8();
		INT32	iArg = (INT32)msg.U32();
		BOOLEAN	fMap = msg.U8() != 0;
		INT16	sX = (INT16)msg.U16();
		INT16	sY = (INT16)msg.U16();
		INT8	bZ = (INT8)msg.U8();
		UINT32	uiFilter = msg.U32();
		if ( !msg.OK() || ubOp >= INVKEY_OPS || !ArgOK( ubOp, iArg ) || ( IsSectorKey( ubOp ) && ( sX < 1 || sX > 16 || sY < 1 || sY > 16 || bZ < 0 || bZ > 3 ) ) )
		{
			Log( "host: bad CMD_INV_KEY from player %u (op %u, value %d)", ubPlayer, ubOp, iArg );
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = NULL;
		if ( usID < TOTAL_SOLDIERS )
			pSoldier = MercPtrs[ usID ];
		if ( pSoldier != NULL && ( !pSoldier->bActive || pSoldier->bTeam != OUR_TEAM || pSoldier->uiUniqueSoldierIdValue != uiUnique ) )
			pSoldier = NULL;
		Log( "host: CMD_INV_KEY seq %u from player %u: soldier %d (%s) %s, value %d%s", msg.Seq(), ubPlayer, pSoldier != NULL ? (INT32)usID : -1,
			Name( pSoldier ).c_str(), OpName( ubOp ), iArg, fMap ? "; map screen" : "" );
		if ( IsSectorKey( ubOp ) )
		{
			BOOLEAN fDone = RunSectorKey( ubPlayer, pSoldier, ubOp, sX, sY, bZ, uiFilter, sWhy );
			GroupsFlush( "the sector key" );
			return fDone;
		}

		if ( !fMap || ( pSoldier != NULL && pSoldier->bInSector ) )
		{
			pSoldier = fMap ? ControlCommandSoldierAnyOwner( ubPlayer, usID, uiUnique, "CMD_INV_KEY", sWhy ) :
				ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_INV_KEY", sWhy );
			if ( pSoldier == NULL )
				return FALSE;
			const char *pMode = ControlModeRefusal( ubTurnBased );
			sWhy = pMode != NULL ? std::string( pMode ) : ControlTurnRefusal( pSoldier );
			if ( !sWhy.empty() )
				return FALSE;
		}
		else if ( pSoldier == NULL || ( ubOp != INVKEY_SWAP_HANDS && ubOp != INVKEY_SWITCH_WEAPON && ubOp != INVKEY_GOGGLES ) )
		{
			sWhy = "That merc is not in the host's game.";
			return FALSE;
		}

		// As that merc selected; the host player's own description box stays (the transform keys use its globals).
		SoldierID	oldSelected = gusSelectedSoldier;
		UINT32		uiOldScreen = guiCurrentScreen, uiOldOverride = guiPendingOverrideEvent;
		OBJECTTYPE	*pOldDesc = gpItemDescObject, *pOldAttachment = gpItemDescOrigAttachmentObject;
		INT16		sAP = pSoldier->bActionPoints;
		gusSelectedSoldier = pSoldier->ubID;
		if ( pSoldier->bInSector )
			guiCurrentScreen = GAME_SCREEN;		// the host may be on its map screen (background tactical)
		gpItemDescObject = NULL;
		gfRunning = TRUE;
		gubRunPlayer = ubPlayer;
		gbRunSquad = ubOp == INVKEY_GOGGLES_SQUAD || ubOp == INVKEY_GOGGLES_ALIKE ? (INT8)iArg : pSoldier->bAssignment;
		ControlApplying( +1 );
		RunKey( pSoldier, ubOp, iArg );
		ControlApplying( -1 );
		gfRunning = FALSE;
		gpItemDescObject = pOldDesc;
		gpItemDescOrigAttachmentObject = pOldAttachment;
		guiCurrentScreen = uiOldScreen;
		guiPendingOverrideEvent = uiOldOverride;
		gusSelectedSoldier = oldSelected;
		GroupsFlush( "the inventory key" );
		Log( "host: CMD_INV_KEY soldier %u run: %s; ap %d -> %d", usID, OpName( ubOp ), sAP, pSoldier->bActionPoints );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids: "/pack" (both sides): the pack flags of every merc in the sector; "/packbutton zipper|pack": the panel's
	// two backpack buttons for the selected merc.

	BOOLEAN InvKeysChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 12, "/packbutton " ) == 0 )
		{
			SOLDIERTYPE *pSoldier = NULL;
			if ( gusSelectedSoldier != NOBODY )
				pSoldier = gusSelectedSoldier;
			if ( pSoldier == NULL || KeyRefused( pSoldier ) )
				return TRUE;
			if ( sText.compare( 12, std::string::npos, "zipper" ) != 0 )
				ChangeDropPackStatus( pSoldier, !pSoldier->flags.DropPackFlag );
			else if ( !UIInvKey( INVKEY_ZIPPER, pSoldier, !pSoldier->flags.ZipperFlag ) )
				ChangeZipperStatus( pSoldier, !pSoldier->flags.ZipperFlag );
			return TRUE;
		}
		if ( sText != "/pack" )
			return FALSE;
		std::string sAll;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			if ( gfWorldLoaded && id->bActive && id->bInSector )
			{
				std::vector<GROUP_FIELD> f;
				PackFields( id, f );
				sAll += ( sAll.empty() ? "" : "; " ) + std::to_string( (UINT32)(UINT16)id ) + ": " + GroupFieldsText( f );
			}
		Log( "%s: /pack %s", IsHost() ? "host" : "client", sAll.c_str() );
		ShowStatus( "/pack: logged." );
		return TRUE;
	}
}
