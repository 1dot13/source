#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <algorithm>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Data.h"
#include "AIInternals.h"
#include "Animation Control.h"
#include "GameSettings.h"
#include "Handle Doors.h"
#include "Handle Items.h"
#include "Handle UI.h"
#include "english.h"
#include "input.h"
#include "Interactive Tiles.h"
#include "Interface.h"
#include "Interface Cursors.h"
#include "Interface Items.h"
#include "Isometric Utils.h"
#include "Item Types.h"
#include "Items.h"
#include "Keys.h"
#include "Map Information.h"
#include "Campaign Types.h"
#include "Overhead.h"
#include "PATHAI.H"
#include "Points.h"
#include "Rotting Corpses.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Functions.h"
#include "Soldier macros.h"
#include "Soldier Profile.h"
#include "Structure Wrap.h"
#include "structure.h"
#include "Text.h"
#include "worlddef.h"
#include "worldman.h"
#include "Soldier Add.h"
#include "soldier tile.h"
#include "Vehicles.h"
#include "Squads.h"
#include "Quests.h"
#include "MiniGame.h"
#include "gameloop.h"
#include "renderworld.h"
#include "screenids.h"

// Client commands 3: a client's
// doors, containers and switches (with the door menu), climbs and jumps, wire fence cuts and first aid run on the host,
// through the engine functions its own UI calls; the client sees the results through what exists (MOVE, ANIM, DIR,
// VITALS, DOOR, MAP_CHANGE, ITEM_VIS, SLOT).
//
// Interactive tiles (CMD_INTERACT): the move click on a door, container or switch (UIHandleCMoveMerc's interactive tile
// branch, Handle UI.cpp) sends the tile, the structure's base tile and whether it was open on the client. The host finds
// the same openable structure by tile and base tile (structure ids are not the same on both sides), refuses it if its
// open state changed (first command wins), checks the action points in turn-based combat as the UI's move cursor does
// (DrawUIMovementPath + SelectedMercCanAffordMove: the object's cost, the path, the stance change), and runs the UI's
// own approach (UIInteractiveTileApproach: interact at once, or walk there with the pending action, as the UI).
//
// The door menu (DOOR_MENU, CMD_DOOR): where the engine opens it for a client's merc on the host (InteractWithOpenableStruct
// -> InitDoorOpenMenu: a locked door or container, after the merc arrived and the trap check ran), the host sends it to
// that player instead; the merc waits. The client opens the engine's own menu (its buttons enabled from its mirrored
// merc), and the button goes back as CMD_DOOR; the host runs the button's code (DoorMenuRunChoice, Interface.cpp: the
// menu's AP check, InteractWithClosedDoor; the roll at the animation's end is the host's). A menu closed without a button
// tells the host too. A new order for the merc or the player leaving drops the host's wait.
//
// Climbs (CMD_CLIMB): SOLDIERTYPE::BeginSoldierClimb... (roof up, roof down, fence, window, wall) on a client go to the
// host, which runs the UI's checks ('j' and 'J' keys, Turn Based Input.cpp: stance, backpack, action points) and the
// same function. The fence hop a walk makes on its path (HandleGotoNewGridNo) is part of the walk (WalkClimb).
//
// Item use (CMD_ITEM_USE): the attack click with a med kit in hand (first aid on a merc, or oneself) or with wire
// cutters at a cuttable fence (UIAttack, before its attack checks) goes to the host, which calls HandleItem as the UI
// does (ControlRunHandleItem): walk, pending action, first aid or the cut; its rolls and AP are the host's.
//
// Vehicles (CMD_VEHICLE): a client's entry (the click on a vehicle, the vehicle menu's seat), seat swap
// (the menu, already in that vehicle) and exit (the team panel's button) go to the host, which runs the UI's own code:
// entry as CheckForAndHandleHandleVehicleInteractiveClick (Turn Based Input.cpp) and VehicleSelection::Functions
// (VehicleMenu.cpp): the tile beside the vehicle, its action points, then a walk with MERC_ENTER_VEHICLE pending or
// EVENT_SoldierEnterVehicle at once; swap SwapVehicleSeat; exit ExitVehicle. Clients see it as VEHICLE_SEAT
// (CoopSoldiers.cpp) and the moves and animations.
//
// Refused on a client (not commands yet): jumping over a person (JUMPOVER mode), auto bandage (the host's: it bandages
// every player's mercs).
//
// Test aids (both sides; run from tactical's frame, the chat box being a screen of its own):
//   /interact <merc> <x> <y>		the move click on the openable structure at that tile (door, container, switch)
//   /doormenu <merc> <open|key|lockpick|crowbar|explode|examine|boot|untrap|cancel>
//									the button to press when that merc's door menu opens here
//   /climb <merc> <up|down|fence|window|wall>	the climb as the keys start it (SOLDIERTYPE::BeginSoldierClimb...)
//   /use <merc> <x> <y>			the attack click with the item in hand at that tile (UIHandleMercAttack)
//   /fence <x> <y>					log whether a cuttable or a cut wire fence is there
//   /vitals <merc>					log the merc's tile, level, life, bleeding, breath, action points, animation
//   /mta <merc>					log the merc's multi-turn action (kind, tile, APs still owed)
//   /plan <x> <y> <build|remove> <structure> <tile>	a fortification plan node as Ctrl+A / Ctrl+B add it
//   /viewlevel <0|1>				this side's roof view (gsInterfaceLevel), as the roof key sets it

// Engine functions and values without a header.
INT8 UIInteractiveTileApproach( SOLDIERTYPE *pSoldier, INT32 sIntTileGridNo, STRUCTURE *pStructure, INT32 *psDestGridNo, UINT8 *pubDirection );	// Handle UI.cpp
UINT8 DoorMenuRunChoice( SOLDIERTYPE *pSoldier, BOOLEAN fClosingDoor, INT32 iIcon );		// Interface.cpp
INT8 DoorMenuAidPress( SOLDIERTYPE *pSoldier, INT32 iIcon );								// Interface.cpp
void UIHandleMercAttack( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTargetSoldier, INT32 usMapPos );	// Handle UI.cpp
extern BOOLEAN	gfInOpenDoorMenu;		// Interface.cpp
extern BOOLEAN	gfInItemPickupMenu;		// Interface Items.cpp
extern BOOLEAN	gfRequesterSurgeryBloodBag;		// Handle UI.cpp: the client's surgery answer asked for a blood bag
BOOLEAN			SurgeryUseBloodBag( SOLDIERTYPE *pDoctor, SOLDIERTYPE *pPatient );	// Handle UI.cpp

#define DOOR_MENU_CLOSED		0xFF		// CMD_DOOR's button: the menu closed without one

extern void		AddFortificationPlanNode( INT32 sGridNo, INT8 sLevel, INT16 sFortificationStructure, UINT8 usFortificationTileLibraryIndex, BOOLEAN fAdd );	// Handle Items.cpp
extern int		gMiniGame;		// Minigame.cpp: the game SetNextGame chose
void			CoopGetFortificationPlan( UINT8 ubSector, std::vector<INT32> &aNodes );			// Handle Items.cpp
void			CoopSetFortificationPlan( UINT8 ubSector, const std::vector<INT32> &aNodes );	// Handle Items.cpp

namespace coop
{
	enum ItemUseKind		// CMD_ITEM_USE
	{
		USE_FIRST_AID = 0,	// med kit in hand at a soldier (HandleItem's IC_MEDKIT branch)
		USE_CUT_FENCE,		// wire cutters in hand at a cuttable wire fence (its wire cutter branch)
		USE_FORTIFY,		// a (de)construction item at a tile: build or remove (its fortification branch)
		USE_INTERACTIVE,	// no item cursor at an interactive spot: hack, file, tap, soda, minigame, various (its first branch)
		USE_HAND,			// any other item in hand that is no attack (HandUseName, CoopHandUse.cpp)
	};

	static BOOLEAN gfAidShift = FALSE;		// test aid "/use ... shift"

	static const char *UseKindName( UINT8 ubKind )
	{
		static const char *aNames[] = { "first aid", "cut fence", "build or remove", "interactive action", "hand item" };
		return ubKind <= USE_HAND ? aNames[ ubKind ] : "?";
	}

	static const char *ClimbName( UINT8 ubKind )
	{
		static const char *aNames[] = { "roof up", "roof down", "fence", "window", "wall" };
		return ubKind < NUM_CLIMB_KINDS ? aNames[ ubKind ] : "?";
	}

	static const struct { const char *pName; INT32 iIcon; } gDoorButtons[] =
	{
		{ "open", OPEN_DOOR_ICON }, { "key", USE_KEYRING_ICON }, { "lockpick", LOCKPICK_DOOR_ICON },
		{ "crowbar", USE_CROWBAR_ICON }, { "explode", EXPLOSIVE_DOOR_ICON }, { "examine", EXAMINE_DOOR_ICON },
		{ "boot", BOOT_DOOR_ICON }, { "untrap", UNTRAP_DOOR_ICON }, { "cancel", CANCEL_ICON },
	};

	static const char *ButtonName( INT32 iIcon )
	{
		if ( iIcon == DOOR_MENU_CLOSED )
			return "closed without a choice";
		for ( size_t i = 0; i < sizeof( gDoorButtons ) / sizeof( gDoorButtons[0] ); i++ )
			if ( gDoorButtons[i].iIcon == iIcon )
				return gDoorButtons[i].pName;
		return "?";
	}

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL && pSoldier->ubProfile != NO_PROFILE ? WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ) : "?";
	}

	static const char *AnimName( UINT16 usAnim )
	{
		return usAnim < NUMANIMATIONSTATES ? gAnimControl[ usAnim ].zAnimStr : "?";
	}

	static const char *ModeRefusal( UINT8 ubTurnBased )
	{
		if ( ( ubTurnBased ? TRUE : FALSE ) == ControlInTurnBasedCombat() )
			return NULL;
		return ControlInTurnBasedCombat() ? "Combat started before the order reached the host. Order again."
			: "Combat ended before the order reached the host. Order again.";
	}

	// The openable structure piece at that tile whose base is at that tile (structure ids differ between the sides).
	static STRUCTURE *OpenableAt( INT32 sGridNo, INT32 sBaseGridNo )
	{
		if ( TileIsOutOfBounds( sGridNo ) )
			return NULL;
		for ( STRUCTURE *p = gpWorldLevelData[ sGridNo ].pStructureHead; p != NULL; p = p->pNext )
		{
			if ( !( p->fFlags & STRUCTURE_OPENABLE ) )
				continue;
			STRUCTURE *pBase = FindBaseStructure( p );
			if ( pBase != NULL && pBase->sGridNo == sBaseGridNo )
				return p;
		}
		return NULL;
	}

	static INT32 BaseOf( STRUCTURE *pStructure )
	{
		STRUCTURE *pBase = FindBaseStructure( pStructure );
		return pBase != NULL ? pBase->sGridNo : pStructure->sGridNo;		// never sBaseGridNo (a union with the hit points)
	}

	static const char *StructKind( STRUCTURE *pStructure )
	{
		if ( pStructure->fFlags & STRUCTURE_ANYDOOR )
			return "door";
		if ( pStructure->fFlags & STRUCTURE_SWITCH )
			return "switch";
		return "container";
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Interactive tiles (CMD_INTERACT)

	BOOLEAN UIInteract( SOLDIERTYPE *pSoldier, INT32 sIntTileGridNo, STRUCTURE *pStructure )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM || pStructure == NULL )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier );
			return TRUE;
		}
		if ( SyncHoldsCommand( "CMD_INTERACT" ) )
			return TRUE;
		INT32	sBase = BaseOf( pStructure );
		UINT8	ubOpen = ( pStructure->fFlags & STRUCTURE_OPEN ) ? 1 : 0;
		CoopWriter msg( COOP_MSG_CMD_INTERACT, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U32( (UINT32)sIntTileGridNo );
		msg.U32( (UINT32)sBase );
		msg.U8( ubOpen );
		msg.U16( pSoldier->usUIMovementMode );
		msg.U8( gUIUseReverse ? 1 : 0 );
		SendToHost( msg );
		Log( "client: CMD_INTERACT soldier %u (%s) at %d (base %d, %s, open %u), mode %u", (UINT16)pSoldier->ubID, Name( pSoldier ).c_str(),
			sIntTileGridNo, sBase, StructKind( pStructure ), ubOpen, pSoldier->usUIMovementMode );
		return TRUE;
	}

	// The UI's order at an interactive tile (UIHandleCMoveMerc's branch), for a client's merc (or the host's aid):
	// the turn-based cost check, then UIInteractiveTileApproach and, if the merc must walk, the UI's walk with the
	// pending action. sHow: what ran.
	static BOOLEAN HostInteractOrder( SOLDIERTYPE *pSoldier, INT32 sGridNo, STRUCTURE *pStructure, UINT16 usMode, BOOLEAN fReverse,
		std::string &sWhy, std::string &sHow )
	{
		if ( usMode >= NUMANIMATIONSTATES )
			usMode = pSoldier->usUIMovementMode;
		pSoldier->usUIMovementMode = usMode;
		// Turn-based: what the UI's move cursor checks before the click is taken (DrawUIMovementPath with
		// MOVEUI_TARGET_INTTILES, Handle UI.cpp; SelectedMercCanAffordMove: EnoughPoints of that total).
		if ( ControlInTurnBasedCombat() )
		{
			INT16	sAP = 0;
			UINT8	ubDir = 0;
			sAP = ( pStructure != NULL ) ? GetAPsToOpenDoor( pSoldier ) : 0;
			INT32 sAction = FindAdjacentGridEx( pSoldier, sGridNo, &ubDir, NULL, FALSE, TRUE );
			if ( sAction == -1 )
				sAction = sGridNo;
			INT32 iPath = sAction != pSoldier->sGridNo ? PlotPath( pSoldier, sAction, NO_COPYROUTE, FALSE, TEMPORARY, usMode, NOT_STEALTH,
				FORWARD, pSoldier->bActionPoints ) : 0;
			INT32 iCost = sAP + iPath + GetAPsToChangeStance( pSoldier, ANIM_STAND );
			Log( "host: interactive order of soldier %u: cursor check: cost %d (object %d, path %d to %d), ap %d", (UINT16)pSoldier->ubID, iCost, sAP,
				iPath, sAction, pSoldier->bActionPoints );
			if ( !EnoughPoints( pSoldier, (INT16)iCost, 0, TRUE ) )
				return FALSE;		// the engine's line says why (captured)
		}
		INT32	sDest = NOWHERE;
		UINT8	ubDir = 0xff;
		ControlApplying( +1 );
		INT8 bApproach = UIInteractiveTileApproach( pSoldier, sGridNo, pStructure, &sDest, &ubDir );
		BOOLEAN fPath = FALSE;
		if ( bApproach == 2 )
		{
			// The UI's walk (UIHandleCMoveMerc after its approach): its movement mode and reverse, no earlier action.
			if ( ( gTacticalStatus.uiFlags & REALTIME ) || !( gTacticalStatus.uiFlags & INCOMBAT ) )
				pSoldier->flags.fUIMovementFast = FALSE;
			pSoldier->bReverse = fReverse;
			pSoldier->aiData.ubPendingAction = NO_PENDING_ACTION;
			fPath = pSoldier->EVENT_InternalGetNewSoldierPath( sDest, pSoldier->usUIMovementMode, TRUE, pSoldier->flags.fNoAPToFinishMove );
			StartInteractiveObject( sGridNo, pStructure->usStructureID, pSoldier, ubDir );
		}
		ControlApplying( -1 );
		char zHow[160];
		if ( bApproach == 0 )
			return FALSE;		// "no path" (captured)
		if ( bApproach == 1 )
			_snprintf( zHow, sizeof( zHow ), "at once (facing %u), animation %s", ubDir, AnimName( pSoldier->usAnimState ) );
		else
			_snprintf( zHow, sizeof( zHow ), "walk to %d (path %s), pending action %u", sDest, fPath ? "found" : "NOT found",
				pSoldier->aiData.ubPendingAction );
		zHow[ sizeof( zHow ) - 1 ] = 0;
		sHow = zHow;
		if ( bApproach == 2 && !fPath )
		{
			sWhy = Name( pSoldier ) + " cannot get there.";
			return FALSE;
		}
		return TRUE;
	}

	static BOOLEAN HostCmdInteract( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		INT32	sGridNo = (INT32)msg.U32();
		INT32	sBase = (INT32)msg.U32();
		UINT8	ubOpen = msg.U8();
		UINT16	usMode = msg.U16();
		UINT8	ubReverse = msg.U8();
		if ( !msg.OK() || TileIsOutOfBounds( sGridNo ) || TileIsOutOfBounds( sBase ) )
		{
			Log( "host: bad CMD_INTERACT from player %u", ubPlayer );
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_INTERACT", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_INTERACT seq %u from player %u: soldier %u (%s) at %d (base %d), open %u, %s, ap %d", msg.Seq(), ubPlayer, usID,
			Name( pSoldier ).c_str(), sGridNo, sBase, ubOpen, ubTurnBased ? "turn-based" : "real time", pSoldier->bActionPoints );
		const char *pMode = ModeRefusal( ubTurnBased );
		if ( pMode != NULL )
		{
			sWhy = pMode;
			return FALSE;
		}
		sWhy = ControlTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;
		STRUCTURE *pStructure = OpenableAt( sGridNo, sBase );
		if ( pStructure == NULL )
		{
			Log( "host: CMD_INTERACT soldier %u: no openable structure at %d with base %d here", usID, sGridNo, sBase );
			sWhy = "There is nothing to open there on the host.";
			return FALSE;
		}
		UINT8 ubOpenHere = ( pStructure->fFlags & STRUCTURE_OPEN ) ? 1 : 0;
		if ( ubOpenHere != ubOpen )
		{
			Log( "host: CMD_INTERACT soldier %u: the %s at %d is %s here", usID, StructKind( pStructure ), sGridNo, ubOpenHere ? "open" : "closed" );
			sWhy = std::string( "The " ) + StructKind( pStructure ) + " was " + ( ubOpenHere ? "opened" : "closed" ) + " meanwhile.";
			return FALSE;
		}
		std::string sHow;
		BOOLEAN fDone = HostInteractOrder( pSoldier, sGridNo, pStructure, usMode, ubReverse ? TRUE : FALSE, sWhy, sHow );
		Log( "host: CMD_INTERACT soldier %u %s: %s %s at %d, %s", usID, fDone ? "run" : "not run", StructKind( pStructure ),
			ubOpen ? "open" : "closed", sGridNo, sHow.empty() ? "-" : sHow.c_str() );
		return fDone;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The door menu (DOOR_MENU, CMD_DOOR)

	struct HOST_DOOR_MENU		// host: a door menu sent to a player, waiting for its button
	{
		UINT8	ubPlayer;
		UINT32	uiUnique;
		UINT32	uiMenu;
		INT32	sBase;			// the door's (or container's) base tile
		INT32	sSoldierGrid;	// where the merc waits
		BOOLEAN	fClosing;
	};
	static std::map<UINT16, HOST_DOOR_MENU>	gHostDoorMenus;
	static UINT32							guiNextDoorMenu = 1;

	struct CLIENT_DOOR_MENU		// client: the host's menu open here
	{
		BOOLEAN	fActive = FALSE;
		BOOLEAN	fAnswered = FALSE;
		UINT16	usID = 0;
		UINT32	uiUnique = 0;
		UINT32	uiMenu = 0;
	};
	static CLIENT_DOOR_MENU	gClientDoorMenu;
	static BOOLEAN			gfOpeningHostMenu = FALSE;		// client: InitDoorOpenMenu runs for the host's DOOR_MENU

	BOOLEAN DoorMenuOpens( SOLDIERTYPE *pSoldier, STRUCTURE *pStructure, UINT8 ubDirection, BOOLEAN fClosingDoor )
	{
		if ( !ControlHooksOn() || pSoldier == NULL || pStructure == NULL )
			return FALSE;
		if ( IsClient() )
		{
			if ( gfOpeningHostMenu )
				return FALSE;
			Log( "client: door menu for soldier %u at %d not opened here (the host opens it, DOOR_MENU)", (UINT16)pSoldier->ubID, pStructure->sGridNo );
			return TRUE;
		}
		if ( pSoldier->bTeam == OUR_TEAM && HostAwayMenuRefused( pSoldier, "door" ) )
			return TRUE;
		if ( pSoldier->bTeam != OUR_TEAM || ControlOwnerOf( pSoldier ) == LocalPlayerID() )
			return FALSE;
		HOST_DOOR_MENU m;
		m.ubPlayer = ControlOwnerOf( pSoldier );
		m.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		m.uiMenu = guiNextDoorMenu++;
		m.sBase = BaseOf( pStructure );
		m.sSoldierGrid = pSoldier->sGridNo;
		m.fClosing = fClosingDoor;
		gHostDoorMenus[ (UINT16)pSoldier->ubID ] = m;
		// InitDoorOpenMenu unlocks the UI as the menu opens (UnSetUIBusy): the player's lock ends first.
		UnSetUIBusy( pSoldier->ubID );

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_DOOR_MENU, uiSeq );
		msg.U16( pSoldier->ubID );
		msg.U32( m.uiUnique );
		msg.U32( m.uiMenu );
		msg.U32( (UINT32)m.sBase );
		msg.U8( ubDirection );
		msg.U8( fClosingDoor ? 1 : 0 );
		SendToPlayer( m.ubPlayer, msg );
		Log( "host: seq %u DOOR_MENU to player %u: soldier %u (%s) at %d, %s at %d, menu %u; the merc waits", uiSeq, m.ubPlayer,
			(UINT16)pSoldier->ubID, Name( pSoldier ).c_str(), pSoldier->sGridNo, StructKind( pStructure ), m.sBase, m.uiMenu );
		return TRUE;
	}

	static void ClientSendDoor( UINT16 usID, UINT32 uiUnique, UINT32 uiMenu, INT32 iIcon, const char *pWhy )
	{
		CoopWriter msg( COOP_MSG_CMD_DOOR, NextSeq() );
		msg.U16( usID );
		msg.U32( uiUnique );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U32( uiMenu );
		msg.U8( (UINT8)iIcon );
		SendToHost( msg );
		Log( "client: CMD_DOOR menu %u soldier %u: %s%s%s", uiMenu, usID, ButtonName( iIcon ), pWhy != NULL ? " - " : "", pWhy != NULL ? pWhy : "" );
	}

	static void ClientApplyDoorMenu( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT32	uiMenu = msg.U32();
		INT32	sBase = (INT32)msg.U32();
		UINT8	ubDirection = msg.U8();
		UINT8	ubClosing = msg.U8();
		if ( !msg.OK() || TileIsOutOfBounds( sBase ) )
		{
			Log( "client: seq %u bad DOOR_MENU", msg.Seq() );
			return;
		}
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		STRUCTURE	*pStructure = NULL;
		std::string	sNot;
		if ( pSoldier == NULL || ControlOwnerOf( pSoldier ) != LocalPlayerID() )
			sNot = "not my merc here";
		else if ( guiCurrentScreen != GAME_SCREEN )
			sNot = "not in tactical";
		else if ( gfInOpenDoorMenu || gfInItemPickupMenu )
			sNot = "another menu is open";
		else if ( gpItemPointer != NULL )
			sNot = "an item is on my cursor";
		else if ( ( pStructure = OpenableAt( sBase, sBase ) ) == NULL )
			sNot = "no door or container there here";
		if ( sNot.empty() )
		{
			gfOpeningHostMenu = TRUE;
			BOOLEAN fOpened = InitDoorOpenMenu( pSoldier, pStructure, ubDirection, ubClosing ? TRUE : FALSE );
			gfOpeningHostMenu = FALSE;
			if ( !fOpened )
				sNot = "the menu could not open";
		}
		if ( !sNot.empty() )
		{
			Log( "client: seq %u DOOR_MENU menu %u soldier %u at %d: not opened (%s)", msg.Seq(), uiMenu, usID, sBase, sNot.c_str() );
			ClientSendDoor( usID, uiUnique, uiMenu, DOOR_MENU_CLOSED, sNot.c_str() );
			ShowStatus( "Co-op: the door menu could not open (%s).", sNot.c_str() );
			return;
		}
		gClientDoorMenu.fActive = TRUE;
		gClientDoorMenu.fAnswered = FALSE;
		gClientDoorMenu.usID = usID;
		gClientDoorMenu.uiUnique = uiUnique;
		gClientDoorMenu.uiMenu = uiMenu;
		Log( "client: seq %u DOOR_MENU menu %u soldier %u (%s) at %d: %s at %d, menu opened (ap %d)", msg.Seq(), uiMenu, usID,
			Name( pSoldier ).c_str(), pSoldier->sGridNo, StructKind( pStructure ), sBase, pSoldier->bActionPoints );
	}

	BOOLEAN DoorMenuChoice( SOLDIERTYPE *pSoldier, INT32 iIcon )
	{
		if ( !IsClient() || !ControlHooksOn() || pSoldier == NULL )
			return FALSE;
		if ( !gClientDoorMenu.fActive || gClientDoorMenu.usID != (UINT16)pSoldier->ubID || gClientDoorMenu.fAnswered )
		{
			Log( "client: door menu button %s for soldier %u: not the host's menu, nothing done", ButtonName( iIcon ), (UINT16)pSoldier->ubID );
			return TRUE;
		}
		if ( iIcon < 0 || iIcon >= NUM_ICONS )
			iIcon = DOOR_MENU_CLOSED;
		gClientDoorMenu.fAnswered = TRUE;
		ClientSendDoor( gClientDoorMenu.usID, gClientDoorMenu.uiUnique, gClientDoorMenu.uiMenu, iIcon, NULL );
		return TRUE;
	}

	void DoorMenuClosed( SOLDIERTYPE *pSoldier )
	{
		if ( !IsClient() || !gClientDoorMenu.fActive )
			return;
		if ( !gClientDoorMenu.fAnswered )
			ClientSendDoor( gClientDoorMenu.usID, gClientDoorMenu.uiUnique, gClientDoorMenu.uiMenu, DOOR_MENU_CLOSED, "the menu closed" );
		gClientDoorMenu.fActive = FALSE;
	}

	// Host: what a door menu button needs in the inventory (the menu enables it only then: PopupDoorOpenMenu,
	// Interface.cpp). The client's menu was built from its mirror; the item may be gone here (first command wins).
	static const char *DoorButtonItemMissing( SOLDIERTYPE *pSoldier, INT32 iIcon )
	{
		switch ( iIcon )
		{
			case USE_KEYRING_ICON:		return SoldierHasKey( pSoldier, ANYKEY ) ? NULL : "a key";
			case USE_CROWBAR_ICON:		return FindUsableCrowbar( pSoldier ) != NO_SLOT ? NULL : "a crowbar";
			case LOCKPICK_DOOR_ICON:	return FindLocksmithKit( pSoldier ) != NO_SLOT ? NULL : "a locksmith kit";
			case EXPLOSIVE_DOOR_ICON:	return FindLockBomb( pSoldier ) != NO_SLOT ? NULL : "a lock bomb";
			default:					return NULL;
		}
	}

	static BOOLEAN HostCmdDoor( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT32	uiMenu = msg.U32();
		INT32	iIcon = (INT32)msg.U8();
		if ( !msg.OK() )
		{
			Log( "host: bad CMD_DOOR from player %u", ubPlayer );
			sWhy = "The host could not read the door menu's choice.";
			return FALSE;
		}
		std::map<UINT16, HOST_DOOR_MENU>::iterator it = gHostDoorMenus.find( usID );
		if ( it == gHostDoorMenus.end() || it->second.uiMenu != uiMenu || it->second.ubPlayer != ubPlayer )
		{
			Log( "host: CMD_DOOR seq %u from player %u: soldier %u menu %u: no such menu waits here (%s)", msg.Seq(), ubPlayer, usID, uiMenu,
				ButtonName( iIcon ) );
			if ( iIcon == DOOR_MENU_CLOSED )
				return TRUE;
			sWhy = "That door menu is no longer open on the host. Order again.";
			return FALSE;
		}
		HOST_DOOR_MENU m = it->second;
		gHostDoorMenus.erase( it );
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_DOOR", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_DOOR seq %u from player %u: soldier %u (%s) menu %u: %s, door %d, %s, ap %d", msg.Seq(), ubPlayer, usID,
			Name( pSoldier ).c_str(), uiMenu, ButtonName( iIcon ), m.sBase, ubTurnBased ? "turn-based" : "real time", pSoldier->bActionPoints );
		if ( iIcon == DOOR_MENU_CLOSED )
			return TRUE;
		BOOLEAN fKnown = FALSE;
		for ( size_t i = 0; i < sizeof( gDoorButtons ) / sizeof( gDoorButtons[0] ); i++ )
			fKnown |= ( gDoorButtons[i].iIcon == iIcon );
		if ( !fKnown )
		{
			sWhy = "The host does not know that door menu button.";
			return FALSE;
		}
		const char *pMode = ModeRefusal( ubTurnBased );
		if ( pMode != NULL )
		{
			sWhy = pMode;
			return FALSE;
		}
		if ( iIcon != CANCEL_ICON )
		{
			sWhy = ControlTurnRefusal( pSoldier );
			if ( !sWhy.empty() )
				return FALSE;
			if ( pSoldier->sGridNo != m.sSoldierGrid )
			{
				sWhy = Name( pSoldier ) + " is no longer at the door.";
				return FALSE;
			}
			STRUCTURE *pStructure = OpenableAt( m.sBase, m.sBase );
			if ( pStructure == NULL || ( pStructure->fFlags & STRUCTURE_OPEN ) )
			{
				Log( "host: CMD_DOOR soldier %u: the door at %d is %s here", usID, m.sBase, pStructure == NULL ? "gone" : "open" );
				sWhy = "The door was opened meanwhile.";
				return FALSE;
			}
			const char *pMissing = DoorButtonItemMissing( pSoldier, iIcon );
			if ( pMissing != NULL )
			{
				sWhy = Name( pSoldier ) + " has no " + pMissing + " on the host.";
				return FALSE;
			}
		}
		ControlApplying( +1 );
		UINT8 ubHandled = DoorMenuRunChoice( pSoldier, m.fClosing, iIcon );
		ControlApplying( -1 );
		Log( "host: CMD_DOOR soldier %u run: %s, handled %u, door code %u, animation %s", usID, ButtonName( iIcon ), ubHandled,
			pSoldier->aiData.ubDoorHandleCode, AnimName( pSoldier->usAnimState ) );
		if ( iIcon != CANCEL_ICON && ubHandled == 2 )
		{
			sWhy = Name( pSoldier ) + ": not enough action points for that.";
			return FALSE;
		}
		return TRUE;
	}

	const char *ControlModeRefusal( UINT8 ubTurnBased )
	{
		return ModeRefusal( ubTurnBased );
	}

	void WorldCmdsHostOtherCommand( UINT16 usCmd, UINT16 usID )
	{
		if ( !IsHost() || usCmd == COOP_MSG_CMD_DOOR || usCmd == COOP_MSG_CMD_SECTOR_SORT || usCmd == COOP_MSG_CMD_SECTOR_FLAGS || usCmd == COOP_MSG_CMD_MODES )
			return;
		std::map<UINT16, HOST_DOOR_MENU>::iterator it = gHostDoorMenus.find( usID );
		if ( it == gHostDoorMenus.end() )
			return;
		Log( "host: door menu %u of soldier %u dropped (a new order: %s)", it->second.uiMenu, usID, MsgTypeName( usCmd ) );
		gHostDoorMenus.erase( it );
	}

	void WorldCmdsPlayerLeft( UINT8 ubPlayer )
	{
		for ( std::map<UINT16, HOST_DOOR_MENU>::iterator it = gHostDoorMenus.begin(); it != gHostDoorMenus.end(); )
		{
			if ( it->second.ubPlayer == ubPlayer )
				it = gHostDoorMenus.erase( it );
			else
				++it;
		}
	}

	void WorldCmdsClientBeforeLoad()
	{
		if ( !IsClient() )
			return;
		if ( gfInOpenDoorMenu )
		{
			Log( "client: the door menu closes (the host's game loads)" );
			CancelOpenDoorMenu();
			HandleOpenDoorMenu();		// pops it down; a host menu not answered is closed there (DoorMenuClosed)
		}
		gClientDoorMenu.fActive = FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Climbs (CMD_CLIMB)

	static UINT32 guiWalkClimb = 0;
	WalkClimb::WalkClimb()	{ guiWalkClimb++; }
	WalkClimb::~WalkClimb()	{ guiWalkClimb--; }

	static BOOLEAN gfJumpChecked = FALSE;		// host: IsValidJumpLocation runs for a client's order

	BOOLEAN JumpIsClients()
	{
		return gfJumpChecked;
	}

	BOOLEAN UIClimb( SOLDIERTYPE *pSoldier, UINT8 ubKind, INT32 sTarget )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || guiWalkClimb > 0 || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier );
			return TRUE;
		}
		if ( SyncHoldsCommand( "CMD_CLIMB" ) )
			return TRUE;
		CoopWriter msg( COOP_MSG_CMD_CLIMB, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U8( ubKind );
		msg.U32( (UINT32)pSoldier->sGridNo );
		msg.U8( (UINT8)pSoldier->pathing.bLevel );
		msg.U8( pSoldier->ubDirection );
		msg.U32( (UINT32)sTarget );
		SendToHost( msg );
		Log( "client: CMD_CLIMB soldier %u (%s) %s at %d level %d, facing %u, to %d", (UINT16)pSoldier->ubID, Name( pSoldier ).c_str(),
			ClimbName( ubKind ), pSoldier->sGridNo, pSoldier->pathing.bLevel, pSoldier->ubDirection, sTarget );
		return TRUE;
	}

	// The UI's checks before the climb function ('j' and 'J' keys, Turn Based Input.cpp; the climb button and the stance
	// drag call the same functions): stance, backpack, the kind's option, its action and breath points. FALSE: sWhy or
	// the engine's line (captured) says why.
	static BOOLEAN HostClimbChecks( SOLDIERTYPE *pSoldier, UINT8 ubKind, INT32 sTarget, std::string &sWhy )
	{
		if ( ubKind == CLIMB_JUMP )
		{
			// UIHandleJumpOver's check and the click's (Turn Based Input.cpp, JUMPOVER_MODE), the merc's level, the player's keys.
			INT16 sOldLevel = gsInterfaceLevel;
			gsInterfaceLevel = pSoldier->pathing.bLevel;
			gfJumpChecked = TRUE;
			BOOLEAN fOK = IsValidJumpLocation( pSoldier, sTarget, FALSE );
			gfJumpChecked = FALSE;
			gsInterfaceLevel = sOldLevel;
			if ( !fOK )
			{
				sWhy = Name( pSoldier ) + " cannot jump there.";
				return FALSE;
			}
			return EnoughPoints( pSoldier, GetAPsToJumpOver( pSoldier ), 0, TRUE );
		}
		if ( !IsValidStance( pSoldier, ANIM_CROUCH ) )
		{
			sWhy = Name( pSoldier ) + " cannot climb now (collapsed?).";
			return FALSE;
		}
		if ( !pSoldier->CanClimbWithCurrentBackpack() )
		{
			sWhy = WideToUtf8( NewInvMessage[ NIV_NO_CLIMB ] );
			return FALSE;
		}
		INT8 bDirection = 0;
		switch ( ubKind )
		{
			case CLIMB_ROOF_UP:
				return EnoughPoints( pSoldier, GetAPsToClimbRoof( pSoldier, FALSE ), GetBPsToClimbRoof( pSoldier, FALSE ), TRUE );
			case CLIMB_ROOF_DOWN:
				return EnoughPoints( pSoldier, GetAPsToClimbRoof( pSoldier, TRUE ), GetBPsToClimbRoof( pSoldier, TRUE ), TRUE );
			case CLIMB_FENCE:
				if ( !FindFenceJumpDirection( pSoldier, pSoldier->sGridNo, pSoldier->ubDirection, &bDirection ) )
				{
					sWhy = Name( pSoldier ) + " faces no fence to hop.";
					return FALSE;
				}
				return EnoughPoints( pSoldier, GetAPsToJumpFence( pSoldier, FALSE ), GetBPsToJumpFence( pSoldier, FALSE ), TRUE );
			case CLIMB_WINDOW:
				if ( !gGameExternalOptions.fCanJumpThroughWindows || AM_A_ROBOT( pSoldier ) )
				{
					sWhy = "Jumping through windows is off.";
					return FALSE;
				}
				if ( !FindWindowJumpDirection( pSoldier, pSoldier->sGridNo, pSoldier->ubDirection, &bDirection ) )
				{
					sWhy = Name( pSoldier ) + " faces no window to jump through.";
					return FALSE;
				}
				return EnoughPoints( pSoldier, GetAPsToJumpFence( pSoldier, FALSE ), GetBPsToJumpFence( pSoldier, FALSE ), TRUE );
			case CLIMB_WALL:
				if ( !gGameExternalOptions.fCanClimbOnWalls )
				{
					sWhy = "Climbing walls is off.";
					return FALSE;
				}
				if ( !FindWallJumpDirection( pSoldier, pSoldier->sGridNo, pSoldier->ubDirection, &bDirection ) )
				{
					sWhy = Name( pSoldier ) + " faces no wall to climb.";
					return FALSE;
				}
				return EnoughPoints( pSoldier, GetAPsToJumpWall( pSoldier, FALSE ), GetBPsToJumpWall( pSoldier, FALSE ), TRUE );
		}
		sWhy = "The host does not know that climb.";
		return FALSE;
	}

	static void RunClimb( SOLDIERTYPE *pSoldier, UINT8 ubKind, INT32 sTarget )
	{
		switch ( ubKind )
		{
			case CLIMB_ROOF_UP:		pSoldier->BeginSoldierClimbUpRoof();	break;
			case CLIMB_ROOF_DOWN:	pSoldier->BeginSoldierClimbDownRoof();	break;
			case CLIMB_FENCE:		pSoldier->BeginSoldierClimbFence();		break;
			case CLIMB_WINDOW:		pSoldier->BeginSoldierClimbWindow();	break;
			case CLIMB_WALL:		pSoldier->BeginSoldierClimbWall();		break;
			case CLIMB_JUMP:		JumpOverTo( pSoldier, sTarget );		break;
		}
	}

	static BOOLEAN HostCmdClimb( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT8	ubKind = msg.U8();
		INT32	sGridNo = (INT32)msg.U32();
		INT8	bLevel = (INT8)msg.U8();
		UINT8	ubDirection = msg.U8();
		INT32	sTarget = (INT32)msg.U32();
		if ( !msg.OK() || ubKind >= NUM_CLIMB_KINDS || TileIsOutOfBounds( sGridNo ) || ( ubKind == CLIMB_JUMP && TileIsOutOfBounds( sTarget ) ) )
		{
			Log( "host: bad CMD_CLIMB from player %u", ubPlayer );
			sWhy = "The host could not read the climb order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_CLIMB", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_CLIMB seq %u from player %u: soldier %u (%s) %s at %d level %d (here %d level %d), facing %u (here %u), %s, ap %d",
			msg.Seq(), ubPlayer, usID, Name( pSoldier ).c_str(), ClimbName( ubKind ), sGridNo, bLevel, pSoldier->sGridNo, pSoldier->pathing.bLevel,
			ubDirection, pSoldier->ubDirection, ubTurnBased ? "turn-based" : "real time", pSoldier->bActionPoints );
		const char *pMode = ModeRefusal( ubTurnBased );
		if ( pMode != NULL )
		{
			sWhy = pMode;
			return FALSE;
		}
		sWhy = ControlTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;
		if ( pSoldier->sGridNo != sGridNo || pSoldier->pathing.bLevel != bLevel )
		{
			sWhy = Name( pSoldier ) + " is not where your screen shows it on the host. Order again.";
			return FALSE;
		}
		if ( !HostClimbChecks( pSoldier, ubKind, sTarget, sWhy ) )
			return FALSE;
		UINT16	usAnim = pSoldier->usAnimState, usPending = pSoldier->usPendingAnimation;
		INT32	sOldGrid = pSoldier->sGridNo;
		INT8	bOldLevel = pSoldier->pathing.bLevel;
		ControlApplying( +1 );
		RunClimb( pSoldier, ubKind, sTarget );
		ControlApplying( -1 );
		BOOLEAN fStarted = pSoldier->usAnimState != usAnim || pSoldier->usPendingAnimation != usPending || pSoldier->sGridNo != sOldGrid ||
			pSoldier->pathing.bLevel != bOldLevel;
		Log( "host: CMD_CLIMB soldier %u %s: %s, animation %s -> %s, pending %u, to %d", usID, fStarted ? "run" : "not started", ClimbName( ubKind ),
			AnimName( usAnim ), AnimName( pSoldier->usAnimState ), pSoldier->usPendingAnimation, pSoldier->sTempNewGridNo );
		if ( !fStarted )
		{
			if ( sWhy.empty() )
				sWhy = Name( pSoldier ) + " cannot climb there.";
			return FALSE;
		}
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Exchange of places (CMD_SWAP; before, the swap reached the clients only by the desync repair)

	static const char *SwapKindName( UINT8 ubKind )
	{
		return ubKind == SWAP_KEY ? "X key" : ubKind == SWAP_CLICK ? "click" : "?";
	}

	BOOLEAN UISwap( SOLDIERTYPE *pSoldier1, SOLDIERTYPE *pSoldier2, UINT8 ubKind )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || pSoldier1 == NULL || pSoldier2 == NULL || pSoldier1->bTeam != OUR_TEAM )
			return FALSE;
		if ( ControlOwnerOf( pSoldier1 ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier1 );
			return TRUE;
		}
		if ( SyncHoldsCommand( "CMD_SWAP" ) )
			return TRUE;
		CoopWriter msg( COOP_MSG_CMD_SWAP, NextSeq() );
		msg.U16( pSoldier1->ubID );
		msg.U32( pSoldier1->uiUniqueSoldierIdValue );
		msg.U16( pSoldier2->ubID );
		msg.U32( pSoldier2->uiUniqueSoldierIdValue );
		msg.U8( ubKind );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		SendToHost( msg );
		Log( "client: CMD_SWAP soldier %u (%s) with soldier %u (%s), %s, at %d and %d", (UINT16)pSoldier1->ubID, Name( pSoldier1 ).c_str(),
			(UINT16)pSoldier2->ubID, Name( pSoldier2 ).c_str(), SwapKindName( ubKind ), pSoldier1->sGridNo, pSoldier2->sGridNo );
		return TRUE;
	}

	// The UI's checks (the X key, Turn Based Input.cpp: life, reach in one tile, no enemy, CanExchangePlaces; the move
	// mode click: ValidQuickExchangePosition was the client's, CanExchangePlaces again here), then the engine's swap and,
	// for the key, its action points.
	static BOOLEAN HostCmdSwap( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT16	usOther = msg.U16();
		UINT32	uiOther = msg.U32();
		UINT8	ubKind = msg.U8();
		UINT8	ubTurnBased = msg.U8();
		if ( !msg.OK() || ubKind > SWAP_CLICK || usOther >= TOTAL_SOLDIERS )
		{
			Log( "host: bad CMD_SWAP from player %u", ubPlayer );
			sWhy = "The host could not read the exchange order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_SWAP", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		SOLDIERTYPE *pOther = MercPtrs[ usOther ];
		if ( pOther == NULL || !pOther->bActive || !pOther->bInSector || pOther->uiUniqueSoldierIdValue != uiOther || pOther == pSoldier )
		{
			sWhy = "The soldier to exchange places with is not there on the host.";
			return FALSE;
		}
		Log( "host: CMD_SWAP seq %u from player %u: soldier %u (%s) at %d with soldier %u (%s) at %d, %s, %s, ap %d and %d", msg.Seq(), ubPlayer,
			usID, Name( pSoldier ).c_str(), pSoldier->sGridNo, usOther, Name( pOther ).c_str(), pOther->sGridNo, SwapKindName( ubKind ),
			ubTurnBased ? "turn-based" : "real time", pSoldier->bActionPoints, pOther->bActionPoints );
		const char *pMode = ModeRefusal( ubTurnBased );
		if ( pMode != NULL )
		{
			sWhy = pMode;
			return FALSE;
		}
		sWhy = ControlTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;
		if ( pSoldier->stats.bLife < OKLIFE || pOther->stats.bLife < OKLIFE )
		{
			sWhy = Name( pSoldier ) + " cannot exchange places now.";
			return FALSE;
		}
		if ( !pOther->aiData.bNeutral && pOther->bSide != gbPlayerNum )
		{
			sWhy = "No exchange of places with an enemy.";
			return FALSE;
		}
		if ( !CanSoldierReachGridNoInGivenTileLimit( pSoldier, pOther->sGridNo, 1, pSoldier->pathing.bLevel ) )
		{
			sWhy = Name( pSoldier ) + " is not next to " + Name( pOther ) + " on the host.";
			return FALSE;
		}
		if ( !CanExchangePlaces( pSoldier, pOther, FALSE ) )
		{
			sWhy = Name( pSoldier ) + " cannot exchange places with " + Name( pOther ) + " (action points, or one is moving).";
			return FALSE;
		}
		INT32 sOld = pSoldier->sGridNo;
		ControlApplying( +1 );
		SwapMercPositions( pSoldier, pOther );
		if ( ubKind == SWAP_KEY && pSoldier->sGridNo != sOld )
		{
			DeductPoints( pSoldier, APBPConstants[ AP_EXCHANGE_PLACES ], 0 );
			DeductPoints( pOther, APBPConstants[ AP_EXCHANGE_PLACES ], 0 );
		}
		ControlApplying( -1 );
		if ( pSoldier->sGridNo == sOld )
		{
			sWhy = Name( pSoldier ) + " and " + Name( pOther ) + " cannot exchange places there.";
			return FALSE;
		}
		return TRUE;
	}

	void MercsSwapped( SOLDIERTYPE *pSoldier1, SOLDIERTYPE *pSoldier2 )
	{
		if ( !IsHost() || !ControlHooksOn() || pSoldier1 == NULL || pSoldier2 == NULL )
			return;
		Log( "host: soldiers %u and %u exchanged places: now at %d and %d", (UINT16)pSoldier1->ubID, (UINT16)pSoldier2->ubID, pSoldier1->sGridNo,
			pSoldier2->sGridNo );
		// As the /teleport aid: a STOP puts each one on its tile on the clients (a walk swap's new paths follow as MOVE).
		StopMerc( pSoldier1, pSoldier1->sGridNo, (INT8)pSoldier1->ubDirection, NULL );
		StopMerc( pSoldier2, pSoldier2->sGridNo, (INT8)pSoldier2->ubDirection, NULL );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Vehicles (CMD_VEHICLE)

	static const char *VehicleOpName( UINT8 ubOp )
	{
		return ubOp == VEHICLE_OP_ENTER ? "enter" : ubOp == VEHICLE_OP_SWAP ? "swap seat" : ubOp == VEHICLE_OP_EXIT ? "exit" : "?";
	}

	BOOLEAN UIVehicle( SOLDIERTYPE *pSoldier, UINT8 ubOp, SOLDIERTYPE *pVehicle, UINT8 ubSeat )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier );
			return TRUE;
		}
		if ( SyncHoldsCommand( "CMD_VEHICLE" ) )
			return TRUE;
		CoopWriter msg( COOP_MSG_CMD_VEHICLE, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U8( ubOp );
		msg.U16( pVehicle != NULL ? (UINT16)pVehicle->ubID : (UINT16)NOBODY );
		msg.U32( pVehicle != NULL ? pVehicle->uiUniqueSoldierIdValue : 0 );
		msg.U8( ubSeat );
		SendToHost( msg );
		Log( "client: CMD_VEHICLE soldier %u (%s) %s, vehicle %d, seat %u", (UINT16)pSoldier->ubID, Name( pSoldier ).c_str(),
			VehicleOpName( ubOp ), pVehicle != NULL ? (INT32)pVehicle->ubID : -1, ubSeat );
		return TRUE;
	}

	// The entry part of the two UI functions (their code, from the sweet spot on).
	static BOOLEAN HostEnterVehicle( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pVehicle, UINT8 ubSeat, std::string &sWhy )
	{
		if ( !OK_ENTERABLE_VEHICLE( pVehicle ) || !OKUseVehicle( pVehicle->ubProfile ) ||
			( pSoldier->flags.uiStatusFlags & ( SOLDIER_DRIVER | SOLDIER_PASSENGER | SOLDIER_VEHICLE ) ) )
		{
			sWhy = Name( pSoldier ) + " cannot get into that vehicle.";
			return FALSE;
		}
		UINT8	ubDirection;
		INT32	sActionGridNo = FindGridNoFromSweetSpotWithStructDataFromSoldier( pSoldier, pSoldier->usUIMovementMode, 5, &ubDirection, 0, pVehicle, TRUE );
		if ( TileIsOutOfBounds( sActionGridNo ) )
		{
			sWhy = Name( pSoldier ) + " cannot reach that vehicle.";
			return FALSE;
		}
		INT16 sAPCost = PlotPath( pSoldier, sActionGridNo, NO_COPYROUTE, FALSE, TEMPORARY, (UINT16)pSoldier->usUIMovementMode, NOT_STEALTH, FORWARD,
			pSoldier->bActionPoints );
		if ( !EnoughPoints( pSoldier, sAPCost, 0, FALSE ) )
		{
			sWhy = Name( pSoldier ) + " has not enough action points to get there.";
			return FALSE;
		}
		if ( pSoldier->sGridNo != sActionGridNo )
		{
			pSoldier->aiData.ubPendingAction = MERC_ENTER_VEHICLE;
			pSoldier->aiData.sPendingActionData2 = pVehicle->sGridNo;
			pSoldier->aiData.bPendingActionData3 = ubDirection;
			pSoldier->aiData.uiPendingActionData4 = ubSeat;
			pSoldier->aiData.ubPendingActionAnimCount = 0;
			pSoldier->EVENT_InternalGetNewSoldierPath( sActionGridNo, pSoldier->usUIMovementMode, 3, pSoldier->flags.fNoAPToFinishMove );
		}
		else
			pSoldier->EVENT_SoldierEnterVehicle( pVehicle->sGridNo, ubDirection, ubSeat );
		return TRUE;
	}

	static BOOLEAN HostCmdVehicle( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT8	ubOp = msg.U8();
		UINT16	usVehicle = msg.U16();
		UINT32	uiVehicleUnique = msg.U32();
		UINT8	ubSeat = msg.U8();
		if ( !msg.OK() || ubOp > VEHICLE_OP_EXIT || ubSeat >= MAXPASSENGERS )
		{
			Log( "host: bad CMD_VEHICLE from player %u", ubPlayer );
			sWhy = "The host could not read the vehicle order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_VEHICLE", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		SOLDIERTYPE *pVehicle = NULL;
		if ( ubOp != VEHICLE_OP_EXIT )
		{
			pVehicle = usVehicle < TOTAL_SOLDIERS ? MercPtrs[ usVehicle ] : NULL;
			if ( pVehicle == NULL || !pVehicle->bActive || pVehicle->uiUniqueSoldierIdValue != uiVehicleUnique ||
				!( pVehicle->flags.uiStatusFlags & SOLDIER_VEHICLE ) )
			{
				sWhy = "That vehicle is not there on the host any more.";
				return FALSE;
			}
		}
		Log( "host: CMD_VEHICLE seq %u from player %u: soldier %u (%s) %s, vehicle %u, seat %u, %s, ap %d", msg.Seq(), ubPlayer, usID,
			Name( pSoldier ).c_str(), VehicleOpName( ubOp ), usVehicle, ubSeat, ubTurnBased ? "turn-based" : "real time", pSoldier->bActionPoints );
		const char *pMode = ModeRefusal( ubTurnBased );
		if ( pMode != NULL )
		{
			sWhy = pMode;
			return FALSE;
		}
		sWhy = ControlTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;

		BOOLEAN fDone = FALSE;
		ControlApplying( +1 );
		switch ( ubOp )
		{
			case VEHICLE_OP_ENTER:
				fDone = HostEnterVehicle( pSoldier, pVehicle, ubSeat, sWhy );
				break;
			case VEHICLE_OP_SWAP:
				if ( !( pSoldier->flags.uiStatusFlags & ( SOLDIER_DRIVER | SOLDIER_PASSENGER ) ) || pSoldier->iVehicleId != pVehicle->bVehicleID )
					sWhy = Name( pSoldier ) + " is not in that vehicle on the host.";
				else if ( !( fDone = SwapVehicleSeat( pVehicle, pSoldier, ubSeat ) ) )
					sWhy = Name( pSoldier ) + " cannot take that seat.";
				else
					StratGroupsFlushTeam( "seat swap" );		// the passenger list (a driver change also comes as VEHICLE_SEAT)
				break;
			case VEHICLE_OP_EXIT:
				if ( !( pSoldier->flags.uiStatusFlags & ( SOLDIER_DRIVER | SOLDIER_PASSENGER ) ) )
					sWhy = Name( pSoldier ) + " is not in a vehicle on the host.";
				else if ( !( fDone = ExitVehicle( pSoldier ) ) )
					sWhy = Name( pSoldier ) + " cannot get out now (action points?).";
				break;
		}
		ControlApplying( -1 );
		Log( "host: CMD_VEHICLE soldier %u %s: %s%s%s", usID, VehicleOpName( ubOp ), fDone ? "run" : "refused", sWhy.empty() ? "" : ": ",
			sWhy.c_str() );
		return fDone;
	}

	void AutoBandageStep( const char *pStep )
	{
		if ( IsActive() )
			Log( "%s: auto bandage %s", IsHost() ? "host" : "client", pStep );
		BandageStepSent( pStep );
	}

	BOOLEAN ClientRefusesAutoBandage()
	{
		if ( !IsClient() || !ControlHooksOn() )
			return FALSE;
		Log( "client: auto bandage refused (the host starts it)" );
		ShowStatus( "Co-op: auto bandage is the host's: the host starts it (it bandages every player's mercs)." );
		return TRUE;
	}

	// Sector exits: a client opens single player's exit window; its OK goes to the
	// host and the owners' vote (CoopExit.cpp). Refused only while a sync load is under way.
	BOOLEAN ClientRefusesSectorExit( UINT8 ubDirection )
	{
		if ( !IsClient() || !ControlHooksOn() || !SyncClientBusy() )
			return FALSE;
		Log( "client: sector exit refused (direction %u; a sync load is under way)", ubDirection );
		ShowStatus( "Co-op: wait for the load to finish, then leave the sector." );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Item use: first aid, wire fence cut, build or remove, interactive actions (CMD_ITEM_USE)

	BOOLEAN WorldCmdsUIItemUse( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget, INT32 sTargetGridNo, INT8 bTargetLevel, INT32 usMapPos,
		UINT16 usItem )
	{
		if ( TileIsOutOfBounds( sTargetGridNo ) )
			return FALSE;
		// HandleItem's own branch choice (Handle Items.cpp): an item with no cursor (or none) at an interactive spot first
		// (:389, the spot under the cursor at the merc's level); then IC_MEDKIT; wire cutters with nobody and no corpse at
		// the tile and a cuttable fence there; then a (de)construction item (:1221; wire cutters that found no fence fall
		// through to it). The host runs the whole HandleItem: the kind only names the order and picks the host's checks.
		SoldierID usThere = WhoIsThere2( sTargetGridNo, bTargetLevel );
		UINT16 usStruct = 0;
		UINT8 ubKind;
		const char *pHandUse = NULL;
		if ( ( usItem == NONE || Item[ usItem ].ubCursor == INVALIDCURS ) && !TileIsOutOfBounds( usMapPos ) &&
			InteractiveActionPossibleAtGridNo( usMapPos, (UINT8)pSoldier->pathing.bLevel, usStruct ) != INTERACTIVE_STRUCTURE_NO_ACTION )
			ubKind = USE_INTERACTIVE;
		else if ( usItem == NOTHING )
			return FALSE;
		else if ( Item[ usItem ].usItemClass == IC_MEDKIT )
			ubKind = USE_FIRST_AID;
		else if ( ItemIsWirecutters( usItem ) && usThere == NOBODY && GetCorpseAtGridNo( sTargetGridNo, bTargetLevel ) == NULL &&
			IsCuttableWireFenceAtGridNo( sTargetGridNo ) )
			ubKind = USE_CUT_FENCE;
		else if ( IsStructureDeconstructItem( usItem, sTargetGridNo, pSoldier ) || IsStructureConstructItem( usItem, sTargetGridNo, pSoldier ) )
			ubKind = USE_FORTIFY;
		else if ( ( pHandUse = HandUseName( pSoldier, usItem, sTargetGridNo, bTargetLevel ) ) != NULL )
			ubKind = USE_HAND;
		else
			return FALSE;
		SOLDIERTYPE *pThere = NULL;
		if ( usThere != NOBODY )
			pThere = usThere;
		// The surgery box's answer (SurgeryRequesterCallback, just before this on the same call; or an earlier yes for this
		// patient: no box then, as single player): 0 no surgery, 1 surgery, 2 surgery with a blood bag. The host sets its
		// surgery target and uses the bag of its copy (the box ran here, the healing runs there).
		UINT8 ubSurgery = 0;
		if ( ubKind == USE_FIRST_AID && pThere != NULL && gTacticalStatus.ubLastRequesterSurgeryTargetID == pThere->ubID )
			ubSurgery = gfRequesterSurgeryBloodBag ? 2 : 1;
		gfRequesterSurgeryBloodBag = FALSE;		// once: a later order for the same patient asks for no second bag
		if ( SyncHoldsCommand( "CMD_ITEM_USE" ) )
			return TRUE;
		if ( ubKind == USE_HAND )
			ModesClientScan( TRUE );		// a bayonet is the item only in its weapon mode
		BOOLEAN fShift = _KeyDown( SHIFT ) || gfAidShift ? TRUE : FALSE;		// HandleItem: plant the next one too
		CoopWriter msg( COOP_MSG_CMD_ITEM_USE, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U8( ubKind );
		msg.U16( usItem );
		msg.U16( pThere != NULL ? (UINT16)pThere->ubID : 0xFFFF );
		msg.U32( pThere != NULL ? pThere->uiUniqueSoldierIdValue : 0 );
		msg.U32( (UINT32)sTargetGridNo );
		msg.U8( (UINT8)bTargetLevel );
		msg.U32( (UINT32)usMapPos );
		msg.U8( (UINT8)gsInterfaceLevel );
		msg.U8( ubSurgery );
		msg.U8( fShift ? 1 : 0 );
		msg.U8( (UINT8)pSoldier->aiData.bAimTime );		// a blade's cost counts it
		SendToHost( msg );
		Log( "client: CMD_ITEM_USE soldier %u (%s) %s with item %u at %d level %d (soldier %d there), surgery %u, shift %u", (UINT16)pSoldier->ubID,
			Name( pSoldier ).c_str(), pHandUse != NULL ? pHandUse : UseKindName( ubKind ), usItem, sTargetGridNo, bTargetLevel,
			pThere != NULL ? (INT32)(UINT16)pThere->ubID : -1, ubSurgery, fShift ? 1 : 0 );
		// HandleItem's end for the UI: back to the move cursor. With Shift the engine sets the action cursor again once
		// the next bomb is in the hand: it stays here.
		if ( ubKind == USE_HAND && !HasItemFlag( usItem, CAMERA ) && !( fShift && Item[ usItem ].usItemClass == IC_BOMB ) )
			guiPendingOverrideEvent = A_CHANGE_TO_MOVE;
		return TRUE;
	}

	static BOOLEAN HostCmdItemUse( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT8	ubKind = msg.U8();
		UINT16	usItem = msg.U16();
		UINT16	usTarget = msg.U16();
		UINT32	uiTargetUnique = msg.U32();
		INT32	sTarget = (INT32)msg.U32();
		INT8	bLevel = (INT8)msg.U8();
		INT32	sMapPos = (INT32)msg.U32();
		INT8	bInterfaceLevel = (INT8)msg.U8();
		UINT8	ubSurgery = msg.U8();
		UINT8	ubShift = msg.U8();
		INT8	bAim = (INT8)msg.U8();
		if ( !msg.OK() || ubSurgery > 2 || ubKind > USE_HAND || bAim < 0 || TileIsOutOfBounds( sTarget ) || TileIsOutOfBounds( sMapPos ) || bLevel < 0 || bLevel > 1 ||
			bInterfaceLevel < 0 || bInterfaceLevel > 1 || usItem >= MAXITEMS )
		{
			Log( "host: bad CMD_ITEM_USE from player %u", ubPlayer );
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_ITEM_USE", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_ITEM_USE seq %u from player %u: soldier %u (%s) %s with item %u at %d level %d (soldier %d), %s, ap %d", msg.Seq(),
			ubPlayer, usID, Name( pSoldier ).c_str(), UseKindName( ubKind ), usItem, sTarget, bLevel,
			usTarget == 0xFFFF ? -1 : (INT32)usTarget, ubTurnBased ? "turn-based" : "real time", pSoldier->bActionPoints );
		const char *pMode = ModeRefusal( ubTurnBased );
		if ( pMode != NULL )
		{
			sWhy = pMode;
			return FALSE;
		}
		sWhy = ControlTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;
		UINT16 usHere = pSoldier->GetUsedWeaponNumber( &pSoldier->inv[ HANDPOS ] );
		if ( usHere != usItem )
		{
			Log( "host: CMD_ITEM_USE soldier %u: item %u in hand here, %u on the client", usID, usHere, usItem );
			sWhy = Name( pSoldier ) + " has another item in hand on the host.";
			return FALSE;
		}
		SOLDIERTYPE *pPatient = NULL;
		if ( usTarget != 0xFFFF )
		{
			// UIHandleMercAttack takes the target soldier's tile: where it is now on the host.
			SOLDIERTYPE *pTarget = WorldSoldier( usTarget, uiTargetUnique );
			if ( pTarget == NULL || !pTarget->bActive || !pTarget->bInSector )
			{
				sWhy = "The target is gone.";
				return FALSE;
			}
			sTarget = pTarget->sGridNo;
			bLevel = pTarget->pathing.bLevel;
			pPatient = pTarget;
		}
		if ( ubKind == USE_FIRST_AID && Item[ usItem ].usItemClass != IC_MEDKIT )
		{
			sWhy = "That item gives no first aid.";
			return FALSE;
		}
		if ( ubKind == USE_CUT_FENCE && ( !ItemIsWirecutters( usItem ) || !IsCuttableWireFenceAtGridNo( sTarget ) ) )
		{
			Log( "host: CMD_ITEM_USE soldier %u: no cuttable fence at %d here (cut: %d)", usID, sTarget, IsCutWireFenceAtGridNo( sTarget ) );
			sWhy = "There is no fence to cut there (any more).";
			return FALSE;
		}
		if ( ubKind == USE_FORTIFY && !IsStructureDeconstructItem( usItem, sTarget, pSoldier ) && !IsStructureConstructItem( usItem, sTarget, pSoldier ) )
		{
			sWhy = "That item builds or removes nothing.";
			return FALSE;
		}
		UINT16 usStruct = 0;
		if ( ubKind == USE_INTERACTIVE && ( ( usItem != NONE && Item[ usItem ].ubCursor != INVALIDCURS ) ||
			InteractiveActionPossibleAtGridNo( sMapPos, (UINT8)pSoldier->pathing.bLevel, usStruct ) == INTERACTIVE_STRUCTURE_NO_ACTION ) )
		{
			sWhy = "There is nothing to do there.";
			return FALSE;
		}
		if ( ubKind == USE_FIRST_AID )
		{
			// The client's surgery box answer (SurgeryRequesterCallback ran there): the target the bandage start reads
			// (Soldier Control.cpp, fDoingSurgery) and the blood bag, as the callback does in single player.
			gTacticalStatus.ubLastRequesterSurgeryTargetID = ubSurgery != 0 && pPatient != NULL ? pPatient->ubID : NOBODY;
			BOOLEAN fBag = ubSurgery == 2 && pPatient != NULL && SurgeryUseBloodBag( pSoldier, pPatient );
			if ( ubSurgery != 0 )
				Log( "host: CMD_ITEM_USE soldier %u: surgery on soldier %d%s", usID, pPatient != NULL ? (INT32)(UINT16)pPatient->ubID : -1,
					ubSurgery == 2 ? ( fBag ? ", a blood bag used" : ", no blood bag here" ) : "" );
		}
		const char *pHandUse = NULL;
		if ( ubKind == USE_HAND )
		{
			pHandUse = HandUseName( pSoldier, usItem, sTarget, bLevel );
			if ( pHandUse == NULL )
			{
				sWhy = "That item does nothing there.";
				return FALSE;
			}
			pSoldier->aiData.bAimTime = min( bAim, (INT8)AllowedAimingLevels( pSoldier, sTarget ) );
		}
		HandUseOrderShift( ubShift ? TRUE : FALSE );
		INT32 iResult = ControlRunHandleItem( pSoldier, sTarget, bLevel, usItem, sMapPos, bInterfaceLevel );
		HandUseOrderShift( FALSE );
		if ( iResult < 0 )
		{
			Log( "host: CMD_ITEM_USE soldier %u: HandleItem %d", usID, iResult );
			sWhy = ControlHandleItemFailure( pSoldier, iResult );
			return FALSE;
		}
		Log( "host: CMD_ITEM_USE soldier %u run: %s at %d, pending action %u, animation %s", usID,
			pHandUse != NULL ? pHandUse : UseKindName( ubKind ), sTarget, pSoldier->aiData.ubPendingAction, AnimName( pSoldier->usAnimState ) );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Dispatch

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The fortification plan (CMD_FORT_PLAN; one shared plan per sector, kept by
	// the host). Ctrl+A / Ctrl+B (Turn Based Input.cpp) call AddFortificationPlanNode; on a client the node goes to the
	// host, which adds it to its plan (and its plan file) as single player does. The structure chosen with Ctrl+Alt+A
	// stays each player's own (it comes with the node).

	BOOLEAN UIFortPlanNode( INT32 sGridNo, INT8 sLevel, INT16 sStructure, UINT8 usTileIndex, BOOLEAN fAdd )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() )
			return FALSE;
		if ( SyncHoldsCommand( "CMD_FORT_PLAN" ) )
			return TRUE;
		CoopWriter msg( COOP_MSG_CMD_FORT_PLAN, NextSeq() );
		msg.U16( 0xFFFF );		// no soldier (every command starts with one)
		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		msg.U32( (UINT32)sGridNo );
		msg.U8( (UINT8)sLevel );
		msg.U8( fAdd ? 1 : 0 );
		msg.U16( (UINT16)sStructure );
		msg.U8( usTileIndex );
		SendToHost( msg );
		Log( "client: CMD_FORT_PLAN %s node at %d level %d (structure %d, tile %u)", fAdd ? "build" : "remove", sGridNo, sLevel,
			sStructure, usTileIndex );
		return TRUE;
	}

	static BOOLEAN HostCmdFortPlan( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		INT16	sSectorX = (INT16)msg.U16();
		INT16	sSectorY = (INT16)msg.U16();
		INT8	bSectorZ = (INT8)msg.U8();
		INT32	sGridNo = (INT32)msg.U32();
		INT8	bLevel = (INT8)msg.U8();
		UINT8	ubAdd = msg.U8();
		INT16	sStructure = (INT16)msg.U16();
		UINT8	ubTile = msg.U8();
		if ( !msg.OK() || TileIsOutOfBounds( sGridNo ) || bLevel < 0 || bLevel > 1 || ubAdd > 1 )
		{
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		if ( !gfWorldLoaded || sSectorX != gWorldSectorX || sSectorY != gWorldSectorY || bSectorZ != gbWorldSectorZ )
		{
			sWhy = "The host has another sector loaded.";
			return FALSE;
		}
		Log( "host: CMD_FORT_PLAN seq %u from player %u: %s node at %d level %d (structure %d, tile %u)", msg.Seq(), ubPlayer,
			ubAdd ? "build" : "remove", sGridNo, bLevel, sStructure, ubTile );
		ControlApplying( +1 );
		AddFortificationPlanNode( sGridNo, bLevel, sStructure, ubTile, ubAdd != 0 );
		ControlApplying( -1 );
		return TRUE;
	}

	// The host's plan of the loaded sector to the clients (FORT_PLAN): the plan file is each
	// player profile's own and not in the save, so a client's plan view showed its own file. After every change and
	// load on the host, and to a player after its sync; a client's LoadSectorFortificationPlan skips its file and keeps
	// this, its own plan files stay untouched (CoopSetFortificationPlan: memory only). Several hundred nodes fit easily.
	#define FORT_PLAN_MAX_NODES		4000

	static UINT32 FortPlanHash( const std::vector<INT32> &aNodes )		// for the log: both sides must agree
	{
		UINT32 uiHash = 2166136261u;
		for ( size_t i = 0; i < aNodes.size(); i++ )
			uiHash = ( uiHash ^ (UINT32)aNodes[i] ) * 16777619u;
		return uiHash;
	}

	static void HostSendFortPlan( INT32 iPlayer, const char *pWhy )
	{
		if ( !IsHost() || !IsActive() || !gWorldSectorX || !gWorldSectorY )
			return;
		std::vector<INT32> aNodes;
		CoopGetFortificationPlan( SECTOR( gWorldSectorX, gWorldSectorY ), aNodes );
		UINT32 uiCount = (UINT32)( aNodes.size() / 5 );
		if ( uiCount > FORT_PLAN_MAX_NODES )
		{
			Log( "host: FORT_PLAN of %u nodes not sent (more than %u)", uiCount, FORT_PLAN_MAX_NODES );
			return;
		}
		UINT32 uiSeq = NextSeq();
		CoopWriter msg( COOP_MSG_FORT_PLAN, uiSeq );
		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		msg.U16( (UINT16)uiCount );
		for ( UINT32 i = 0; i < uiCount; i++ )
		{
			msg.U32( (UINT32)aNodes[i * 5] );
			msg.U8( (UINT8)aNodes[i * 5 + 1] );
			msg.U8( (UINT8)aNodes[i * 5 + 2] );
			msg.U32( (UINT32)aNodes[i * 5 + 3] );
			msg.U8( (UINT8)aNodes[i * 5 + 4] );
		}
		if ( iPlayer < 0 )
			SendToClients( msg );
		else
			SendToPlayer( (UINT8)iPlayer, msg );
		Log( "host: seq %u FORT_PLAN %s to %s: sector %d,%d,%d, %u nodes, hash %08x", uiSeq, pWhy,
			iPlayer < 0 ? "all" : PlayerName( (UINT8)iPlayer ).c_str(), gWorldSectorX, gWorldSectorY, gbWorldSectorZ, uiCount,
			FortPlanHash( aNodes ) );
	}

	void FortPlanChanged( const char *pWhy )
	{
		HostSendFortPlan( -1, pWhy );
	}

	void FortPlanPlayerSynced( UINT8 ubPlayer )
	{
		HostSendFortPlan( ubPlayer, "sync" );
	}

	void WorldCmdsClientFortPlan( CoopReader &msg )
	{
		INT16	sSectorX = (INT16)msg.U16();
		INT16	sSectorY = (INT16)msg.U16();
		INT8	bSectorZ = (INT8)msg.U8();
		UINT16	usCount = msg.U16();
		std::vector<INT32> aNodes;
		for ( UINT16 i = 0; i < usCount && msg.OK(); i++ )
		{
			aNodes.push_back( (INT32)msg.U32() );
			aNodes.push_back( (INT8)msg.U8() );
			aNodes.push_back( msg.U8() );
			aNodes.push_back( (INT32)msg.U32() );
			aNodes.push_back( msg.U8() );
		}
		if ( !msg.OK() || sSectorX < 1 || sSectorX > 16 || sSectorY < 1 || sSectorY > 16 )
		{
			Log( "client: seq %u FORT_PLAN unreadable", msg.Seq() );
			return;
		}
		CoopSetFortificationPlan( SECTOR( sSectorX, sSectorY ), aNodes );
		Log( "client: seq %u FORT_PLAN sector %d,%d,%d: %u nodes, hash %08x", msg.Seq(), sSectorX, sSectorY, bSectorZ, usCount,
			FortPlanHash( aNodes ) );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Minigames and pictures of interactive actions (MINIGAME; shown on the acting player's screen only).
	// The result runs on the host (Lua HandleInteractiveActionResult: the $1, facts, lines). Its screen switch
	// (SetPendingNewScreen( MINIGAME_SCREEN ) after SetMiniGameType, or DisplayPictureTactical) for a client's merc goes
	// to that player instead; the host's screen does not change.

	static SOLDIERTYPE	*gpInteractiveActor = NULL;		// host: the merc whose interactive result runs now

	void InteractiveResultActor( SOLDIERTYPE *pSoldier )
	{
		gpInteractiveActor = pSoldier;
	}

	static INT32 ActorsClient()
	{
		if ( !IsHost() || !IsActive() || gpInteractiveActor == NULL || gpInteractiveActor->bTeam != OUR_TEAM )
			return -1;
		UINT8 ubOwner = ControlOwnerOf( gpInteractiveActor );
		return ubOwner == LocalPlayerID() ? -1 : (INT32)ubOwner;
	}

	static void HostSendMinigame( UINT8 ubPlayer, UINT8 ubGame, const std::string &sPicture, BOOLEAN fStretch )
	{
		UINT32 uiSeq = NextSeq();
		CoopWriter msg( COOP_MSG_MINIGAME, uiSeq );
		msg.U8( ubGame );
		msg.Str( sPicture, COOP_MAX_TEXT_LENGTH );
		msg.U8( fStretch ? 1 : 0 );
		SendToPlayer( ubPlayer, msg );
		Log( "host: seq %u MINIGAME to player %u: game %u%s%s (soldier %u)", uiSeq, ubPlayer, ubGame, sPicture.empty() ? "" : ", picture ",
			sPicture.c_str(), (UINT16)gpInteractiveActor->ubID );
	}

	BOOLEAN ScreenForActingPlayer( UINT32 uiScreen )
	{
		INT32 iPlayer = ActorsClient();
		if ( iPlayer < 0 || uiScreen != MINIGAME_SCREEN )
			return FALSE;
		HostSendMinigame( (UINT8)iPlayer, (UINT8)gMiniGame, "", FALSE );
		return TRUE;
	}

	BOOLEAN PictureForActingPlayer( const char *pPicture, BOOLEAN fStretch )
	{
		INT32 iPlayer = ActorsClient();
		if ( iPlayer < 0 || pPicture == NULL )
			return FALSE;
		HostSendMinigame( (UINT8)iPlayer, PICTURE, pPicture, fStretch );
		return TRUE;
	}

	void WorldCmdsClientMinigame( CoopReader &msg )
	{
		UINT8		ubGame = msg.U8();
		std::string	sPicture = msg.Str( COOP_MAX_TEXT_LENGTH );
		UINT8		ubStretch = msg.U8();
		if ( !msg.OK() || ubGame > PICTURE )
			return;
		// As the Lua functions do on their own side: only from tactical (DisplayPictureTactical checks it too).
		if ( guiCurrentScreen != GAME_SCREEN )
		{
			Log( "client: seq %u MINIGAME %u not shown: not in tactical", msg.Seq(), ubGame );
			return;
		}
		Log( "client: seq %u MINIGAME %u%s%s shown", msg.Seq(), ubGame, sPicture.empty() ? "" : ", picture ", sPicture.c_str() );
		if ( ubGame == PICTURE )
			SetInteractivePicture( sPicture, ubStretch != 0 );
		SetNextGame( ubGame );
		SetPendingNewScreen( MINIGAME_SCREEN );
	}

	BOOLEAN WorldCmdsIsCommand( UINT16 usCmd )
	{
		return usCmd == COOP_MSG_CMD_INTERACT || usCmd == COOP_MSG_CMD_DOOR || usCmd == COOP_MSG_CMD_CLIMB || usCmd == COOP_MSG_CMD_ITEM_USE ||
			usCmd == COOP_MSG_CMD_VEHICLE || usCmd == COOP_MSG_CMD_FORT_PLAN || usCmd == COOP_MSG_CMD_SWAP;
	}

	BOOLEAN WorldCmdsHostRun( UINT8 ubPlayer, UINT16 usCmd, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		switch ( usCmd )
		{
			case COOP_MSG_CMD_INTERACT:	return HostCmdInteract( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_DOOR:		return HostCmdDoor( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_CLIMB:	return HostCmdClimb( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_ITEM_USE:	return HostCmdItemUse( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_VEHICLE:	return HostCmdVehicle( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_FORT_PLAN:	return HostCmdFortPlan( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_SWAP:		return HostCmdSwap( ubPlayer, msg, usID, sWhy );
		}
		return FALSE;
	}

	BOOLEAN WorldCmdsClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_DOOR_MENU )
			return FALSE;
		ClientApplyDoorMenu( msg );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids

	static std::vector<std::string>	gAids;			// waiting for tactical
	struct AUTO_DOOR
	{
		BOOLEAN	fActive = FALSE;
		UINT16	usID = 0;
		INT32	iIcon = CANCEL_ICON;
	};
	static AUTO_DOOR	gAutoDoor;

	static const char *Side()
	{
		return IsHost() ? "host" : "client";
	}

	static SOLDIERTYPE *AidMerc( const char *zWho )
	{
		int iID = -1;
		if ( sscanf( zWho, "%d", &iID ) == 1 )
		{
			if ( iID < 0 || iID >= TOTAL_SOLDIERS )
				return NULL;
			SOLDIERTYPE *pSoldier = MercPtrs[ iID ];
			return pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector ? pSoldier : NULL;
		}
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && pSoldier->bInSector && pSoldier->ubProfile != NO_PROFILE &&
				_stricmp( WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ).c_str(), zWho ) == 0 )
				return pSoldier;
		}
		return NULL;
	}

	static BOOLEAN AidTile( int iX, int iY, INT32 &sGridNo )
	{
		if ( iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS )
			return FALSE;
		sGridNo = iY * WORLD_COLS + iX;
		return TRUE;
	}

	// The move click on the openable structure at a tile (UIHandleCMoveMerc's interactive tile branch).
	static void AidInteract( const std::string &sArgs )
	{
		char	zWho[64];
		int		iX = -1, iY = -1;
		INT32	sGridNo;
		if ( sscanf( sArgs.c_str(), "%63s %d %d", zWho, &iX, &iY ) != 3 || !AidTile( iX, iY, sGridNo ) )
			return ShowStatus( "Usage: /interact <merc> <x> <y>" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/interact: no merc '%s' here.", zWho );
		STRUCTURE *pStructure = FindStructure( sGridNo, STRUCTURE_OPENABLE );
		if ( pStructure == NULL )
		{
			Log( "%s: /interact soldier %u at %d: nothing openable there", Side(), (UINT16)pSoldier->ubID, sGridNo );
			return ShowStatus( "/interact: nothing to open at %d,%d.", iX, iY );
		}
		Log( "%s: /interact soldier %u (at %d, ap %d) at %d: %s, base %d, %s", Side(), (UINT16)pSoldier->ubID, pSoldier->sGridNo,
			pSoldier->bActionPoints, sGridNo, StructKind( pStructure ), BaseOf( pStructure ), ( pStructure->fFlags & STRUCTURE_OPEN ) ? "open" : "closed" );
		if ( ( gTacticalStatus.uiFlags & REALTIME ) || !( gTacticalStatus.uiFlags & INCOMBAT ) )
			pSoldier->usUIMovementMode = pSoldier->GetMoveStateBasedOnStance( gAnimControl[ pSoldier->usAnimState ].ubEndHeight );
		if ( !UIInteract( pSoldier, sGridNo, pStructure ) )
		{
			// The host's own merc: the UI's branch.
			std::string sWhy, sHow;
			BOOLEAN fDone = HostInteractOrder( pSoldier, sGridNo, pStructure, pSoldier->usUIMovementMode, FALSE, sWhy, sHow );
			Log( "%s: /interact soldier %u %s: %s %s", Side(), (UINT16)pSoldier->ubID, fDone ? "run" : "not run", sHow.c_str(), sWhy.c_str() );
		}
		ShowStatus( "/interact: %s at %d,%d.", Name( pSoldier ).c_str(), iX, iY );
	}

	static void AidDoorMenu( const std::string &sArgs )
	{
		char zWho[64], zButton[32];
		if ( sscanf( sArgs.c_str(), "%63s %31s", zWho, zButton ) != 2 )
			return ShowStatus( "Usage: /doormenu <merc> <open|key|lockpick|crowbar|explode|examine|boot|untrap|cancel>" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/doormenu: no merc '%s' here.", zWho );
		INT32 iIcon = -1;
		for ( size_t i = 0; i < sizeof( gDoorButtons ) / sizeof( gDoorButtons[0] ); i++ )
			if ( !_stricmp( gDoorButtons[i].pName, zButton ) )
				iIcon = gDoorButtons[i].iIcon;
		if ( iIcon < 0 )
			return ShowStatus( "/doormenu: no button '%s'.", zButton );
		gAutoDoor.fActive = TRUE;
		gAutoDoor.usID = (UINT16)pSoldier->ubID;
		gAutoDoor.iIcon = iIcon;
		Log( "%s: /doormenu soldier %u: %s set for its next door menu", Side(), (UINT16)pSoldier->ubID, ButtonName( iIcon ) );
		ShowStatus( "/doormenu: %s presses %s at its next door menu.", Name( pSoldier ).c_str(), ButtonName( iIcon ) );
	}

	static void AidClimb( const std::string &sArgs )
	{
		char zWho[64], zKind[16];
		int iX = -1, iY = -1;
		INT32 sTarget = NOWHERE;
		int iArgs = sscanf( sArgs.c_str(), "%63s %15s %d %d", zWho, zKind, &iX, &iY );
		if ( iArgs < 2 || ( !_stricmp( zKind, "jump" ) && !AidTile( iX, iY, sTarget ) ) )
			return ShowStatus( "Usage: /climb <merc> <up|down|fence|window|wall|jump <x> <y>>" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/climb: no merc '%s' here.", zWho );
		static const char *aKinds[] = { "up", "down", "fence", "window", "wall", "jump" };
		UINT8 ubKind = NUM_CLIMB_KINDS;
		for ( UINT8 i = 0; i < NUM_CLIMB_KINDS; i++ )
			if ( !_stricmp( aKinds[i], zKind ) )
				ubKind = i;
		if ( ubKind == NUM_CLIMB_KINDS )
			return ShowStatus( "/climb: no climb '%s'.", zKind );
		Log( "%s: /climb soldier %u (at %d level %d, facing %u, ap %d): %s", Side(), (UINT16)pSoldier->ubID, pSoldier->sGridNo,
			pSoldier->pathing.bLevel, pSoldier->ubDirection, pSoldier->bActionPoints, ClimbName( ubKind ) );
		RunClimb( pSoldier, ubKind, sTarget );
		ShowStatus( "/climb: %s %s.", Name( pSoldier ).c_str(), ClimbName( ubKind ) );
	}

	// "/swap <merc> <other> [click]": what the X key does with the cursor on the other soldier (Turn Based Input.cpp 'x':
	// UISwap, else CanExchangePlaces, the swap and both soldiers' action points), or the move mode click (no points).
	static void AidSwap( const std::string &sArgs )
	{
		char zWho[64], zOther[64], zKind[16] = "";
		if ( sscanf( sArgs.c_str(), "%63s %63s %15s", zWho, zOther, zKind ) < 2 )
			return ShowStatus( "Usage: /swap <merc> <other merc or soldier id> [click]" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho ), *pOther = AidMerc( zOther );
		if ( pSoldier == NULL || pOther == NULL || pSoldier == pOther )
			return ShowStatus( "/swap: no merc '%s' or '%s' here.", zWho, zOther );
		UINT8 ubKind = !_stricmp( zKind, "click" ) ? SWAP_CLICK : SWAP_KEY;
		Log( "%s: /swap soldier %u at %d with soldier %u at %d (%s), ap %d and %d", Side(), (UINT16)pSoldier->ubID, pSoldier->sGridNo,
			(UINT16)pOther->ubID, pOther->sGridNo, ubKind == SWAP_CLICK ? "click" : "X key", pSoldier->bActionPoints, pOther->bActionPoints );
		if ( UISwap( pSoldier, pOther, ubKind ) )
			return ShowStatus( "/swap: sent." );
		if ( !CanExchangePlaces( pSoldier, pOther, TRUE ) )
			return ShowStatus( "/swap: CanExchangePlaces says no." );
		SwapMercPositions( pSoldier, pOther );
		if ( ubKind == SWAP_KEY )
		{
			DeductPoints( pSoldier, APBPConstants[ AP_EXCHANGE_PLACES ], 0 );
			DeductPoints( pOther, APBPConstants[ AP_EXCHANGE_PLACES ], 0 );
		}
		ShowStatus( "/swap: %s at %d, %s at %d.", Name( pSoldier ).c_str(), pSoldier->sGridNo, Name( pOther ).c_str(), pOther->sGridNo );
	}

	// The attack click with the item in hand at a tile, at the soldier there if any (UIHandleMercAttack).
	static void AidUse( const std::string &sArgs )
	{
		char	zWho[64];
		char	zShift[16] = "";
		int		iX = -1, iY = -1;
		INT32	sGridNo;
		if ( sscanf( sArgs.c_str(), "%63s %d %d %15s", zWho, &iX, &iY, zShift ) < 3 || !AidTile( iX, iY, sGridNo ) )
			return ShowStatus( "Usage: /use <merc> <x> <y> [shift]" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/use: no merc '%s' here.", zWho );
		UINT16 usItem = pSoldier->inv[ HANDPOS ].usItem;		// nothing: an interactive spot
		SoldierID usThere = WhoIsThere2( sGridNo, (INT8)gsInterfaceLevel );
		SOLDIERTYPE *pThere = NULL;
		if ( usThere != NOBODY )
			pThere = usThere;
		Log( "%s: /use soldier %u (at %d, ap %d) item %u at %d (soldier %d there)", Side(), (UINT16)pSoldier->ubID, pSoldier->sGridNo,
			pSoldier->bActionPoints, usItem, sGridNo, pThere != NULL ? (INT32)(UINT16)pThere->ubID : -1 );
		gusCurMousePos = (UINT32)sGridNo;
		gfAidShift = !_stricmp( zShift, "shift" );
		UIHandleMercAttack( pSoldier, pThere, sGridNo );
		gfAidShift = FALSE;
		ShowStatus( "/use: %s's item %u at %d,%d.", Name( pSoldier ).c_str(), usItem, iX, iY );
	}

	static void AidFence( const std::string &sArgs )
	{
		int		iX = -1, iY = -1;
		INT32	sGridNo;
		if ( sscanf( sArgs.c_str(), "%d %d", &iX, &iY ) != 2 || !AidTile( iX, iY, sGridNo ) )
			return ShowStatus( "Usage: /fence <x> <y>" );
		Log( "%s: /fence %d,%d: cuttable %d, cut %d", Side(), iX, iY, IsCuttableWireFenceAtGridNo( sGridNo ) ? 1 : 0,
			IsCutWireFenceAtGridNo( sGridNo ) ? 1 : 0 );
		ShowStatus( "/fence %d,%d: logged.", iX, iY );
	}

	static void AidVitals( const std::string &sArgs )
	{
		char zWho[64];
		if ( sscanf( sArgs.c_str(), "%63s", zWho ) != 1 )
			return ShowStatus( "Usage: /vitals <merc>" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/vitals: no merc '%s' here.", zWho );
		Log( "%s: /vitals soldier %u: at %d level %d, life %d/%d, bleeding %d, breath %d, ap %d, animation %s, healable %d", Side(), (UINT16)pSoldier->ubID,
			pSoldier->sGridNo, pSoldier->pathing.bLevel, pSoldier->stats.bLife, pSoldier->stats.bLifeMax, pSoldier->bBleeding, pSoldier->bBreath,
			pSoldier->bActionPoints, AnimName( pSoldier->usAnimState ), pSoldier->iHealableInjury );
		ShowStatus( "/vitals: %s logged.", Name( pSoldier ).c_str() );
	}

	static void AidMta( const std::string &sArgs )
	{
		char zWho[64];
		if ( sscanf( sArgs.c_str(), "%63s", zWho ) != 1 )
			return ShowStatus( "Usage: /mta <merc>" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/mta: no merc '%s' here.", zWho );
		Log( "%s: /mta soldier %u: action %u at %d, aps owed %d, ap %d, %s", Side(), (UINT16)pSoldier->ubID, pSoldier->usMultiTurnAction,
			pSoldier->sMTActionGridNo, pSoldier->bOverTurnAPS, pSoldier->bActionPoints, AnimName( pSoldier->usAnimState ) );
		ShowStatus( "/mta: %s logged.", Name( pSoldier ).c_str() );
	}

	static void AidPlan( const std::string &sArgs )
	{
		int iX = -1, iY = -1, iStruct = 0, iTile = 0;
		char zKind[16];
		INT32 sGridNo;
		if ( sscanf( sArgs.c_str(), "%d %d %15s %d %d", &iX, &iY, zKind, &iStruct, &iTile ) != 5 || !AidTile( iX, iY, sGridNo ) ||
			( strcmp( zKind, "build" ) != 0 && strcmp( zKind, "remove" ) != 0 ) )
			return ShowStatus( "Usage: /plan <x> <y> <build|remove> <structure> <tile>" );
		Log( "%s: /plan %s node at %d (structure %d, tile %d)", Side(), zKind, sGridNo, iStruct, iTile );
		AddFortificationPlanNode( sGridNo, (INT8)gsInterfaceLevel, (INT16)iStruct, (UINT8)iTile, strcmp( zKind, "build" ) == 0 );
		ShowStatus( "/plan: %s at %d,%d.", zKind, iX, iY );
	}

	static void AidViewLevel( const std::string &sArgs )
	{
		int iLevel = -1;
		if ( sscanf( sArgs.c_str(), "%d", &iLevel ) != 1 || iLevel < 0 || iLevel > 1 )
			return ShowStatus( "Usage: /viewlevel <0|1>" );
		gsInterfaceLevel = (INT16)iLevel;
		SetRenderFlags( RENDER_FLAG_FULL );
		Log( "%s: /viewlevel %d", Side(), iLevel );
		ShowStatus( "/viewlevel: %d.", iLevel );
	}

	// Vehicles. "/car <x> <y> [ice]" (host): a Hummer (the ice cream truck) there, free to use. "/fuel <n>" (host): in every vehicle here. "/seat <merc> <enter|swap> <seat>", "/seat <merc> exit": the vehicle menu's click and the
	// panel's exit. "/drive <merc> <x> <y> [ram]": the driver's click (ram: Shift). "/cars": every vehicle with its people, the same line on both sides when
	// they agree; then this player's own view.
	static void AidCar( const std::string &sArgs )
	{
		if ( !IsHost() )
			return ShowStatus( "/car: host only (test aid)." );
		int		iX = -1, iY = -1;
		char	zKind[8] = "";
		sscanf( sArgs.c_str(), "%d %d %7s", &iX, &iY, zKind );
		BOOLEAN fIce = !strcmp( zKind, "ice" );
		SetFactTrue( fIce ? FACT_OK_USE_ICECREAM : FACT_OK_USE_HUMMER );
		TalkChatCommand( ( fIce ? "/npc 162 " : "/npc 160 " ) + std::to_string( iX ) + " " + std::to_string( iY ) );
	}

	static void AidFuel( const std::string &sArgs )
	{
		int iFuel = atoi( sArgs.c_str() );
		if ( !IsHost() || iFuel < 1 || iFuel > 100 )
			return ShowStatus( "Usage (host): /fuel <1-100>" );
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE *p = MercPtrs[i];
			if ( p == NULL || !p->bActive || !p->bInSector || !( p->flags.uiStatusFlags & SOLDIER_VEHICLE ) )
				continue;
			p->bBreath = (INT8)iFuel;
			p->sBreathRed = (INT16)( iFuel * 100 );		// a vehicle: 10000 is full (AddFuelToVehicle)
		}
		ShowStatus( "/fuel: %d.", iFuel );
	}

	// "/eshoot <soldier id> <merc> [gun|burst|gunburst]" (host): that enemy fires at the merc as its AI's order does (AIMain.cpp, AI_ACTION_FIRE_GUN:
	// HandleItem); "gun": a tank takes its machine gun into the hand first. "/edrive <soldier id> <x> <y>" (host): its path there.
	static SOLDIERTYPE *AidEnemy( int iID )
	{
		SOLDIERTYPE *p = iID >= 0 && iID < TOTAL_SOLDIERS ? MercPtrs[ iID ] : NULL;
		return IsHost() && p != NULL && p->bActive && p->bInSector && p->bTeam == ENEMY_TEAM && p->stats.bLife > 0 ? p : NULL;
	}

	static void AidEnemyShoot( const std::string &sArgs )
	{
		int		iID = -1;
		char	zWho[64] = "", zHow[16] = "";
		int		n = sscanf( sArgs.c_str(), "%d %63s %15s", &iID, zWho, zHow );
		SOLDIERTYPE *pEnemy = n >= 2 ? AidEnemy( iID ) : NULL, *pMerc = n >= 2 ? AidMerc( zWho ) : NULL;
		if ( pEnemy == NULL || pMerc == NULL )
			return ShowStatus( "Usage (host): /eshoot <enemy's id> <merc> [gun|burst|gunburst]" );
		if ( !strncmp( zHow, "gun", 3 ) )
		{
			INT8 bSlot = FindObj( pEnemy, MINIMI );
			if ( bSlot != NO_SLOT && bSlot != HANDPOS )
				RearrangePocket( pEnemy, HANDPOS, bSlot, FOREVER );
		}
		BOOLEAN fBurst = strstr( zHow, "burst" ) != NULL;
		// As the tank's AI (DecideAction.cpp ~10056): its machine gun has no burst, only autofire; without a count of rounds it never fires and never ends.
		pEnemy->bWeaponMode = fBurst ? WM_AUTOFIRE : WM_NORMAL;
		pEnemy->bDoBurst = fBurst ? 1 : 0;
		pEnemy->bDoAutofire = fBurst ? 6 : 0;
		pEnemy->bActionPoints = pEnemy->bInitialActionPoints = 200;
		pEnemy->bTargetLevel = pMerc->pathing.bLevel;
		INT32 iCode = HandleItem( pEnemy, pMerc->sGridNo, pMerc->pathing.bLevel, pEnemy->inv[ HANDPOS ].usItem, FALSE );
		Log( "host: /eshoot %d at %s: item %u, burst %d, HandleItem %d", iID, zWho, pEnemy->inv[ HANDPOS ].usItem, fBurst, iCode );
		ShowStatus( "/eshoot: %s.", iCode == ITEM_HANDLE_OK ? "fires" : "refused" );
	}

	static void AidEnemyDrive( const std::string &sArgs )
	{
		int		iID = -1, iX = -1, iY = -1;
		INT32	sGridNo;
		SOLDIERTYPE *pEnemy = sscanf( sArgs.c_str(), "%d %d %d", &iID, &iX, &iY ) == 3 && AidTile( iX, iY, sGridNo ) ? AidEnemy( iID ) : NULL;
		if ( pEnemy == NULL )
			return ShowStatus( "Usage (host): /edrive <enemy's id> <x> <y>" );
		pEnemy->usUIMovementMode = WALKING;
		pEnemy->bActionPoints = pEnemy->bInitialActionPoints = 100;
		BOOLEAN fDone = pEnemy->EVENT_InternalGetNewSoldierPath( sGridNo, WALKING, FALSE, TRUE );
		ShowStatus( "/edrive: %d to %d,%d: %s.", iID, iX, iY, fDone ? "ordered" : "refused" );
	}

	static void AidSeat( const std::string &sArgs )
	{
		char	zWho[64], zOp[16];
		int		iSeat = 0;
		int		n = sscanf( sArgs.c_str(), "%63s %15s %d", zWho, zOp, &iSeat );
		SOLDIERTYPE *pSoldier = n >= 2 ? AidMerc( zWho ) : NULL;
		UINT8	ubOp = n < 2 ? 0xFF : !strcmp( zOp, "enter" ) ? VEHICLE_OP_ENTER : !strcmp( zOp, "swap" ) ? VEHICLE_OP_SWAP : !strcmp( zOp, "exit" ) ? VEHICLE_OP_EXIT : 0xFF;
		if ( pSoldier == NULL || ubOp == 0xFF )
			return ShowStatus( "Usage: /seat <merc> <enter|swap|exit> [seat]" );
		SOLDIERTYPE *pVehicle = NULL;
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS && ubOp != VEHICLE_OP_EXIT; i++ )		// its own, else the nearest
			if ( MercPtrs[i] != NULL && MercPtrs[i]->bActive && MercPtrs[i]->bInSector && OK_ENTERABLE_VEHICLE( MercPtrs[i] ) &&
				( ubOp == VEHICLE_OP_ENTER || MercPtrs[i]->bVehicleID == pSoldier->iVehicleId ) &&
				( pVehicle == NULL || PythSpacesAway( pSoldier->sGridNo, MercPtrs[i]->sGridNo ) < PythSpacesAway( pSoldier->sGridNo, pVehicle->sGridNo ) ) )
				pVehicle = MercPtrs[i];
		if ( pVehicle == NULL && ubOp != VEHICLE_OP_EXIT )
			return ShowStatus( "/seat: no vehicle here." );
		if ( UIVehicle( pSoldier, ubOp, pVehicle, (UINT8)iSeat ) )
			return ShowStatus( "/seat: %s %s, sent to the host.", zWho, zOp );
		std::string	sWhy;
		BOOLEAN		fDone = ubOp == VEHICLE_OP_ENTER ? HostEnterVehicle( pSoldier, pVehicle, (UINT8)iSeat, sWhy ) :
			ubOp == VEHICLE_OP_SWAP ? SwapVehicleSeat( pVehicle, pSoldier, (UINT8)iSeat ) : ExitVehicle( pSoldier );
		ShowStatus( "/seat: %s %s: %s %s", zWho, zOp, fDone ? "done" : "refused", sWhy.c_str() );
	}

	static void AidDrive( const std::string &sArgs )
	{
		char	zWho[64], zRam[8] = "";
		int		iX = -1, iY = -1;
		INT32	sGridNo;
		int		n = sscanf( sArgs.c_str(), "%63s %d %d %7s", zWho, &iX, &iY, zRam );
		SOLDIERTYPE *pSoldier = n >= 3 && AidTile( iX, iY, sGridNo ) ? AidMerc( zWho ) : NULL;
		SOLDIERTYPE *pVehicle = pSoldier != NULL && ( pSoldier->flags.uiStatusFlags & SOLDIER_DRIVER ) ? GetSoldierStructureForVehicle( pSoldier->iVehicleId ) : NULL;
		if ( pVehicle == NULL )
			return ShowStatus( "/drive: usage /drive <merc> <x> <y> [ram], or %s is not at a wheel.", n >= 1 ? zWho : "nobody" );
		if ( !strcmp( zRam, "ram" ) )
			pVehicle->usSoldierFlagMask2 |= SOLDIER_RAM_THROUGH_OBSTACLES;
		else
			pVehicle->usSoldierFlagMask2 &= ~SOLDIER_RAM_THROUGH_OBSTACLES;
		pVehicle->usUIMovementMode = pVehicle->GetMoveStateBasedOnStance( gAnimControl[ pVehicle->usAnimState ].ubEndHeight );
		if ( ControlInTurnBasedCombat() )		// as the click (UIHandleCMoveMerc)
			SetUIBusy( pVehicle->ubID );
		BOOLEAN fDone = pVehicle->EVENT_InternalGetNewSoldierPath( sGridNo, pVehicle->usUIMovementMode, TRUE, pVehicle->flags.fNoAPToFinishMove );
		ShowStatus( "/drive: %s to %d: %s.", Name( pVehicle ).c_str(), sGridNo, fDone ? "ordered" : "refused here" );
	}

	static void AidCars( const std::string & )
	{
		std::string sText;
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE *p = MercPtrs[i];
			if ( p == NULL || !p->bActive || !p->bInSector || !( p->flags.uiStatusFlags & SOLDIER_VEHICLE ) || pVehicleList == NULL ||
				p->bVehicleID < 0 || p->bVehicleID >= ubNumberOfVehicles )
				continue;
			char z[ 200 ];
			_snprintf( z, sizeof(z) - 1, " [%s %u team %d at %d facing %u life %d fuel %d ap %d squad %d", Name( p ).c_str(), i, p->bTeam, p->sGridNo, p->ubDirection,
				p->stats.bLife, p->bBreath, p->bActionPoints, p->bAssignment );
			z[ sizeof(z) - 1 ] = 0;
			sText += z;
			UINT16 usSurface = p->usAnimSurface;		// what the renderer asks (renderworld.cpp): this side's, not compared
			Log( "%s: /cars drawn %u: visible %d, last %d, fade %d, anim %u, surface %u %s, node %d, structure %d, in slots %d", Side(), i, p->bVisible,
				p->bLastRenderVisibleValue, p->flags.fBeginFade, p->usAnimState, usSurface,
				usSurface < NUMANIMATIONSURFACETYPES && gAnimSurfaceDatabase[ usSurface ].hVideoObject != NULL ? "loaded" : "NOT LOADED",
				p->pLevelNode != NULL, p->pLevelNode != NULL && p->pLevelNode->pStructureData != NULL,
				std::count( MercSlots, MercSlots + guiNumMercSlots, p ) );
			const VEHICLETYPE &v = pVehicleList[ p->bVehicleID ];
			for ( int s = 0; s < MAXPASSENGERS; s++ )
				if ( v.pPassengers[s] != NULL )
				{
					SOLDIERTYPE *q = v.pPassengers[s];
					_snprintf( z, sizeof(z) - 1, ", seat %d %s%s at %d assignment %d vehicle %d", s, Name( q ).c_str(),
						( q->flags.uiStatusFlags & SOLDIER_DRIVER ) && (UINT16)v.ubDriver == (UINT16)q->ubID ? " (driver)" : "", q->sGridNo, q->bAssignment, q->iVehicleId );
					z[ sizeof(z) - 1 ] = 0;
					sText += z;
				}
			sText += "]";
		}
		Log( "%s: /cars:%s", Side(), sText.empty() ? " none" : sText.c_str() );
		Log( "%s: /cars view: squad %d, selected %d", Side(), CurrentSquad(), gusSelectedSoldier != NOBODY ? (INT32)(UINT16)gusSelectedSoldier : -1 );
		ShowStatus( "/cars: see the log." );
	}

	static void RunAid( const std::string &sText )
	{
		size_t uiSpace = sText.find( ' ' );
		std::string sCmd = sText.substr( 0, uiSpace ), sArgs = uiSpace == std::string::npos ? "" : sText.substr( uiSpace + 1 );
		if ( sCmd == "/interact" )
			AidInteract( sArgs );
		else if ( sCmd == "/doormenu" )
			AidDoorMenu( sArgs );
		else if ( sCmd == "/swap" )
			AidSwap( sArgs );
		else if ( sCmd == "/climb" )
			AidClimb( sArgs );
		else if ( sCmd == "/use" )
			AidUse( sArgs );
		else if ( sCmd == "/fence" )
			AidFence( sArgs );
		else if ( sCmd == "/vitals" )
			AidVitals( sArgs );
		else if ( sCmd == "/mta" )
			AidMta( sArgs );
		else if ( sCmd == "/plan" )
			AidPlan( sArgs );
		else if ( sCmd == "/viewlevel" )
			AidViewLevel( sArgs );
		else if ( sCmd == "/car" )
			AidCar( sArgs );
		else if ( sCmd == "/fuel" )
			AidFuel( sArgs );
		else if ( sCmd == "/eshoot" )
			AidEnemyShoot( sArgs );
		else if ( sCmd == "/edrive" )
			AidEnemyDrive( sArgs );
		else if ( sCmd == "/seat" )
			AidSeat( sArgs );
		else if ( sCmd == "/drive" )
			AidDrive( sArgs );
		else if ( sCmd == "/cars" )
			AidCars( sArgs );
	}

	BOOLEAN WorldCmdsChatCommand( const std::string &sText )
	{
		static const char *aNames[] = { "/interact ", "/doormenu ", "/climb ", "/swap ", "/use ", "/fence ", "/vitals ", "/mta ", "/plan ", "/viewlevel ", "/car ", "/fuel ", "/eshoot ", "/edrive ", "/seat ", "/drive ", "/cars" };
		for ( size_t i = 0; i < sizeof( aNames ) / sizeof( aNames[0] ); i++ )
		{
			if ( sText.compare( 0, strlen( aNames[i] ), aNames[i] ) != 0 )
				continue;
			gAids.push_back( sText );
			ShowStatus( "%s: runs in tactical.", aNames[i] );
			return TRUE;
		}
		return FALSE;
	}

	void WorldCmdsUpdate()
	{
		if ( guiCurrentScreen != GAME_SCREEN || !gfWorldLoaded )
			return;
		// The answer set by "/doormenu": once that merc's door menu is open here (a client: the host's menu).
		if ( gAutoDoor.fActive && gfInOpenDoorMenu && gAutoDoor.usID < TOTAL_SOLDIERS )
		{
			INT8 bPressed = DoorMenuAidPress( MercPtrs[ gAutoDoor.usID ], gAutoDoor.iIcon );
			if ( bPressed >= 0 )
			{
				gAutoDoor.fActive = FALSE;
				Log( "%s: /doormenu of soldier %u answered: %s %s", Side(), gAutoDoor.usID, ButtonName( gAutoDoor.iIcon ),
					bPressed ? "pressed" : "NOT pressed (the button is disabled)" );
				if ( !bPressed )
				{
					DoorMenuAidPress( MercPtrs[ gAutoDoor.usID ], CANCEL_ICON );
					Log( "%s: /doormenu of soldier %u: the menu cancelled instead", Side(), gAutoDoor.usID );
				}
			}
		}
		if ( gAids.empty() || gfInOpenDoorMenu || gfInItemPickupMenu )
			return;
		std::string sText = gAids.front();
		gAids.erase( gAids.begin() );
		RunAid( sText );
	}

	void WorldCmdsStop()
	{
		gHostDoorMenus.clear();
		gClientDoorMenu = CLIENT_DOOR_MENU();
		gfOpeningHostMenu = FALSE;
		gAids.clear();
		gAutoDoor = AUTO_DOOR();
	}
}
