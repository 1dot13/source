#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Arms Dealer Init.h"
#include "gameloop.h"
#include "GameSettings.h"
#include "Interface.h"
#include "Interface Control.h"
#include "interface Dialogue.h"
#include "Interface Items.h"
#include "Interface Panels.h"
#include "Item Types.h"
#include "Items.h"
#include "Isometric Utils.h"
#include "jascreens.h"
#include "MessageBoxScreen.h"
#include "Overhead.h"
#include "screenids.h"
#include "ShopKeeper Interface.h"
#include "Soldier Add.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Squads.h"
#include "worlddef.h"
#include "mousesystem.h"
#include "Weapons.h"
#include "LaptopSave.h"
#include "Game Clock.h"
#include "Handle Items.h"

// Trading for clients.
//
// The client runs the engine's shop screen; the host runs every deal with the engine's own PerformTransaction, without a
// screen (CoopShopHostDeal, Tactical/ShopKeeper Interface.cpp).
// - Every way into a shop ends at EnterShopKeeperInterfaceScreen: for a client's merc the host's screen stays; it runs the
//   entry's host logic and sends SHOP OPEN (the dealer, his list and status, the table: repaired and given items).
// - The loan: while the shop is open its player's mercs' slots change on that client only. The host refuses other item
//   orders for them. The client takes a SLOT only for a slot it has not changed (a gun that cools on the host).
// - CMD_SHOP DEAL: the changed slots, the table, what is bought, the account's money. The host checks that nothing was made
//   or lost (Ledger), the goods, the price and the account, then deals. SHOP RESULT: the table, the slots the deal changed,
//   the dealer's list and status, his words.
// - CMD_SHOP CLOSE: the changed slots and what is left over (pockets, else the ground; or the ground). The same check;
//   refused: the host keeps its own slots and gives its own copy of the table to the merc. SHOP CLOSED, then every slot.
// - SHOP END: combat, a hurt merc or dealer: the client leaves at once and closes. No answer for 20 s: as refused.
// - One shop at a time, game-wide, as the talk. The screen counts as away from tactical.
//
// Test aids (chat): "/shoplog" (both: the dealer's list, the table, the cash, the balance), "/shopbuy <n> [count]" (the
// click on entry n of the dealer's list), "/shopsell <merc> <slot>" (the click on that slot), "/shopdeal", "/shopdone".
// "/shopyes <0|1>": the answer to the next account box. The chat box does not open over the shop: "/shopscript
// log,buy 0 2,yes 1,deal,log,done" keeps the steps until this side's shop is open.

// Tactical/ShopKeeper Interface.cpp
void		CoopShopHostOpen( INT8 bDealer, SoldierID usCiv, SOLDIERTYPE *pMerc, std::vector<INVENTORY_IN_SLOT> &table, BOOLEAN &fDelayed );
BOOLEAN		CoopShopTakeGiven( OBJECTTYPE &obj );
BOOLEAN		CoopShopHostDeal( INT8 bDealer, SoldierID usCiv, SOLDIERTYPE *pMerc, std::vector<INVENTORY_IN_SLOT> &table,
	std::vector<INVENTORY_IN_SLOT> &offers, UINT32 uiMoney, UINT32 uiValue, UINT32 uiCost, UINT8 ubDealerFlags,
	std::vector<UINT16> &quotes, BOOLEAN &fDone, BOOLEAN &fTransmitter, const char *&pWhy );
void		CoopShopGiveBack( SOLDIERTYPE *pMerc, OBJECTTYPE &obj, BOOLEAN fGround );
void		CoopShopHostClosed();
void		CoopShopClientTable( std::vector<INVENTORY_IN_SLOT> &table, std::vector<INVENTORY_IN_SLOT> &offers );
void		CoopShopClientSetTable( const std::vector<INVENTORY_IN_SLOT> &table, const std::vector<INVENTORY_IN_SLOT> &repairs, BOOLEAN fStock );
void		CoopShopClientAnswer( const std::vector<UINT16> &quotes, BOOLEAN fDone, BOOLEAN fTransmitter );
void		CoopShopClientDelayed( BOOLEAN fDelayed );
BOOLEAN		CoopShopHoldsItem();
void		CoopShopAbort( std::vector<OBJECTTYPE> &left );
INT8		CoopShopDealer();
void		CoopShopAidPick( int iEntry );
BOOLEAN		InvPanelClickAid( UINT8 ubSlot, UINT8 ubHow );		// Tactical/Interface Panels.cpp
extern SoldierID	gusIDOfCivTrader;
extern BOOLEAN		gfWorldLoaded;
extern SOLDIERTYPE	*gpSMCurrentMerc;
extern OBJECTTYPE	*gpItemPointer;
SoldierID	CoopShopDealerSoldier( INT8 bDealer, SoldierID usCiv );
void		SelectDealersInventoryRegionCallBack( MOUSE_REGION *pRegion, INT32 iReason );
void		PerformTransaction( UINT32 uiMoneyFromPlayersAccount );
void		ExitSKIRequested();
extern std::vector<INVENTORY_IN_SLOT>	gpTempDealersInventory;
extern MOUSE_REGION						gDealersInventoryMouseRegions[];
extern BOOLEAN							gfSKIScreenEntry;
void		HandleTacticalEffectsOfEquipmentChange( SOLDIERTYPE *pSoldier, UINT32 uiInvPos, UINT16 usOldItem, UINT16 usNewItem );
void		DailyUpdateOfArmsDealersInventory();
extern BOOLEAN							gfInMsgBox;

#define SHOP_MAX_OBJECT		65536
#define SHOP_END_WAIT		20000		// ms: the client's CLOSE after END
#define SHOP_ENTER_WAIT		15000		// ms: the client's own screen after OPEN

namespace coop
{
	enum { SHOP_OPEN = 1, SHOP_RESULT, SHOP_END, SHOP_CLOSED };
	enum { SHOPCMD_DEAL = 1, SHOPCMD_CLOSE };
	enum { DEAL_DONE = 0, DEAL_TALK, DEAL_REFUSED };		// DEAL_TALK: the dealer only answered (he has not enough cash)

	typedef std::vector<INVENTORY_IN_SLOT>	ITEMS;
	typedef std::pair<UINT16, UINT8>		SLOT_KEY;		// soldier, slot

	struct SLOT_CHANGE
	{
		UINT16		usID;
		UINT8		ubSlot;
		UINT16		usBefore;		// the host's slot as this client knew it
		UINT8		ubBefore;
		OBJECTTYPE	obj;
	};

	// Host: the client's shop.
	struct HOST_SHOP
	{
		BOOLEAN		fActive = FALSE;
		BOOLEAN		fSent = FALSE;			// OPEN went out
		BOOLEAN		fEnding = FALSE;
		UINT32		uiEndAt = 0;
		UINT8		ubPlayer = 0;
		UINT16		usMerc = NOBODY;
		UINT32		uiMerc = 0;
		INT8		bDealer = -1;
		UINT16		usCiv = NOBODY;
		UINT16		usDealer = NOBODY;		// the dealer's soldier
		INT8		bMercLife = 0;
		INT8		bDealerLife = 0;
		BOOLEAN		fInCombat = FALSE;		// it opened in combat
		ITEMS		table;					// what is on the table as the host knows it
	};
	static HOST_SHOP	gHost;
	static BOOLEAN		gfRestockWaits = FALSE;
	static BOOLEAN		gfHostUnpaused = FALSE;		// ShopFrame took the screen's own pause off

	// My own shop screen (host or client), for the early end
	static BOOLEAN		gfOwn = FALSE;
	static UINT16		gusOwnMerc = NOBODY;
	static UINT16		gusOwnDealer = NOBODY;
	static INT8			gbOwnMercLife = 0;
	static INT8			gbOwnDealerLife = 0;
	static BOOLEAN		gfOwnInCombat = FALSE;

	// Client
	static BOOLEAN		gfPending = FALSE;		// OPEN came, my screen waits for the talk panel's end
	static UINT32		guiPendingSince = 0;
	static BOOLEAN		gfOpen = FALSE;			// the loan: from OPEN to CLOSED
	static BOOLEAN		gfEntering = FALSE;
	static BOOLEAN		gfWait = FALSE;			// DEAL sent, no answer yet
	static BOOLEAN		gfClosing = FALSE;		// CLOSE sent
	static BOOLEAN		gfDelayed = FALSE;
	static BOOLEAN		gfGiven = FALSE;
	static OBJECTTYPE	gGiven;
	static UINT16		gusMerc = NOBODY;
	static UINT32		guiMerc = 0;
	static INT8			gbDealer = -1;
	static UINT16		gusCiv = NOBODY;
	static ITEMS		gTable;					// OPEN's table, for the screen's entry
	static std::map<SLOT_KEY, OBJECTTYPE>	gBase;	// my mercs' slots as the host has them
	static std::vector<SLOT_CHANGE>			gSent;	// the slots of the DEAL under way
	static std::vector<OBJECTTYPE>			gLeft;	// for CLOSE: pockets, else the ground
	static std::vector<OBJECTTYPE>			gDrops;	// for CLOSE: the ground
	static INT32		giAidYes = -1;
	static INT8			gbLastDealer = -1;		// "/shoplog" after the shop

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL ? WideToUtf8( pSoldier->GetName() ) : "?";
	}

	static SOLDIERTYPE *Merc( UINT16 usID, UINT32 uiUnique )
	{
		SOLDIERTYPE *p = usID < TOTAL_SOLDIERS ? MercPtrs[ usID ] : NULL;
		return p != NULL && p->bActive && p->uiUniqueSoldierIdValue == uiUnique ? p : NULL;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Messages

	static void WriteObject( CoopWriter &msg, OBJECTTYPE &obj )
	{
		std::vector<UINT8> bytes;
		if ( obj.exists() && !SyncObjectToBytes( obj, bytes ) )
			Log( "shop: item %u could not be written, sent as empty", obj.usItem );
		msg.Bytes( bytes.data(), (UINT32)bytes.size() );
	}

	static BOOLEAN ReadObject( CoopReader &msg, OBJECTTYPE &obj )
	{
		UINT32		uiLength = 0;
		const UINT8	*pData = msg.Bytes( uiLength, SHOP_MAX_OBJECT );
		if ( !msg.OK() )
			return FALSE;
		obj.initialize();
		return uiLength == 0 || SyncObjectFromBytes( pData, uiLength, obj );
	}

	static void WriteItems( CoopWriter &msg, ITEMS &items )
	{
		msg.U16( (UINT16)items.size() );
		for ( size_t i = 0; i < items.size(); i++ )
		{
			msg.U16( (UINT16)items[ i ].sItemIndex );
			msg.U32( items[ i ].uiFlags );
			msg.U8( items[ i ].ubLocationOfObject );
			msg.U16( (UINT16)items[ i ].bSlotIdInOtherLocation );
			msg.U8( items[ i ].ubIdOfMercWhoOwnsTheItem );
			msg.U32( items[ i ].uiItemPrice );
			msg.U32( items[ i ].uiRepairDoneTime );
			WriteObject( msg, items[ i ].ItemObject );
		}
	}

	static BOOLEAN ReadItems( CoopReader &msg, ITEMS &items )
	{
		UINT16 usCount = msg.U16();
		items.clear();
		for ( UINT16 i = 0; i < usCount && msg.OK(); i++ )
		{
			INVENTORY_IN_SLOT slot;
			slot.fActive = TRUE;
			slot.sItemIndex = (INT16)msg.U16();
			slot.uiFlags = msg.U32();
			slot.ubLocationOfObject = msg.U8();
			slot.bSlotIdInOtherLocation = (INT16)msg.U16();
			slot.ubIdOfMercWhoOwnsTheItem = msg.U8();
			slot.uiItemPrice = msg.U32();
			slot.uiRepairDoneTime = msg.U32();
			if ( !ReadObject( msg, slot.ItemObject ) || !slot.ItemObject.exists() || slot.ItemObject.usItem != (UINT16)slot.sItemIndex )
				return FALSE;
			items.push_back( slot );
		}
		return msg.OK();
	}

	static void WriteObjects( CoopWriter &msg, std::vector<OBJECTTYPE> &objects )
	{
		msg.U16( (UINT16)objects.size() );
		for ( size_t i = 0; i < objects.size(); i++ )
			WriteObject( msg, objects[ i ] );
	}

	static BOOLEAN ReadObjects( CoopReader &msg, std::vector<OBJECTTYPE> &objects )
	{
		UINT16 usCount = msg.U16();
		objects.clear();
		for ( UINT16 i = 0; i < usCount && msg.OK(); i++ )
		{
			OBJECTTYPE obj;
			if ( !ReadObject( msg, obj ) )
				return FALSE;
			objects.push_back( obj );
		}
		return msg.OK();
	}

	static void WriteSlots( CoopWriter &msg, std::vector<SLOT_CHANGE> &slots )
	{
		msg.U16( (UINT16)slots.size() );
		for ( size_t i = 0; i < slots.size(); i++ )
		{
			msg.U16( slots[ i ].usID );
			msg.U8( slots[ i ].ubSlot );
			msg.U16( slots[ i ].usBefore );
			msg.U8( slots[ i ].ubBefore );
			WriteObject( msg, slots[ i ].obj );
		}
	}

	static BOOLEAN ReadSlots( CoopReader &msg, std::vector<SLOT_CHANGE> &slots )
	{
		UINT16 usCount = msg.U16();
		slots.clear();
		for ( UINT16 i = 0; i < usCount && msg.OK(); i++ )
		{
			SLOT_CHANGE c;
			c.usID = msg.U16();
			c.ubSlot = msg.U8();
			c.usBefore = msg.U16();
			c.ubBefore = msg.U8();
			if ( !ReadObject( msg, c.obj ) )
				return FALSE;
			slots.push_back( c );
		}
		return msg.OK();
	}

	// The dealer's list and status.
	static void WriteDealer( CoopWriter &msg, INT8 bDealer )
	{
		ARMS_DEALER_STATUS &status = gArmsDealerStatus[ bDealer ];
		msg.U32( status.uiArmsDealersCash );
		msg.U8( status.ubSpecificDealerFlags );
		msg.U8( status.fOutOfBusiness ? 1 : 0 );
		msg.U8( status.fRepairDelayBeenUsed ? 1 : 0 );
		msg.U8( status.fHasSoldSomethingToPlayer ? 1 : 0 );
		msg.U32( status.uiTimePlayerLastInSKI );
		DealerItemList &items = gArmsDealersInventory[ bDealer ];
		UINT16 usCount = 0;
		for ( DealerItemList::iterator it = items.begin(); it != items.end(); ++it )
			if ( it->ItemIsInInventory() )
				usCount++;
		msg.U16( usCount );
		for ( DealerItemList::iterator it = items.begin(); it != items.end(); ++it )
		{
			if ( !it->ItemIsInInventory() )
				continue;
			msg.U16( (UINT16)it->bItemCondition );
			msg.U32( it->uiRepairDoneTime );
			msg.U8( it->ubOwnerProfileId );
			WriteObject( msg, it->object );
		}
	}

	static BOOLEAN ReadDealer( CoopReader &msg, INT8 bDealer )
	{
		ARMS_DEALER_STATUS &status = gArmsDealerStatus[ bDealer ];
		status.uiArmsDealersCash = msg.U32();
		status.ubSpecificDealerFlags = msg.U8();
		status.fOutOfBusiness = msg.U8() != 0;
		status.fRepairDelayBeenUsed = msg.U8() != 0;
		status.fHasSoldSomethingToPlayer = msg.U8() != 0;
		status.uiTimePlayerLastInSKI = msg.U32();
		UINT16			usCount = msg.U16();
		DealerItemList	items;
		for ( UINT16 i = 0; i < usCount && msg.OK(); i++ )
		{
			DEALER_SPECIAL_ITEM item;
			item.bItemCondition = (INT16)msg.U16();
			item.uiRepairDoneTime = msg.U32();
			item.ubOwnerProfileId = msg.U8();
			if ( !ReadObject( msg, item.object ) )
				return FALSE;
			items.push_back( item );
		}
		if ( !msg.OK() )
			return FALSE;
		gArmsDealersInventory[ bDealer ].swap( items );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Nothing made or lost: what a set of objects holds, by item (attachments, a launcher's grenade and a pack's pockets
	// too), money by amount, ammunition by rounds (a repairman takes the rounds out of a gun, magazines stack together).

	typedef std::map<UINT16, INT64> LEDGER;

	static void LedgerAdd( LEDGER &ledger, OBJECTTYPE &obj, INT32 iSign )
	{
		if ( !obj.exists() || obj.usItem >= gMAXITEMS_READ )
			return;
		const UINT32	uiClass = Item[ obj.usItem ].usItemClass;
		for ( int i = 0; i < obj.ubNumberOfObjects; i++ )
		{
			StackedObjectData *pData = obj[ i ];
			if ( uiClass == IC_MONEY )
				ledger[ obj.usItem ] += (INT64)iSign * pData->data.money.uiMoneyAmount;
			else if ( uiClass == IC_AMMO )
				ledger[ obj.usItem ] += (INT64)iSign * pData->data.ubShotsLeft;
			else
				ledger[ obj.usItem ] += iSign;
			if ( uiClass == IC_GUN && !ItemIsSingleShotRocketLauncher( obj.usItem ) && pData->data.gun.usGunAmmoItem != NONE )
			{
				BOOLEAN fRounds = Item[ pData->data.gun.usGunAmmoItem ].usItemClass == IC_AMMO;
				ledger[ pData->data.gun.usGunAmmoItem ] += (INT64)iSign * ( fRounds ? pData->data.gun.ubGunShotsLeft : 1 );
			}
			for ( attachmentList::iterator it = pData->attachments.begin(); it != pData->attachments.end(); ++it )
				LedgerAdd( ledger, *it, iSign );
			if ( obj.IsActiveLBE( i ) )
			{
				LBENODE *pNode = obj.GetLBEPointer( i );
				for ( UINT32 k = 0; pNode != NULL && k < pNode->inv.size(); k++ )
					LedgerAdd( ledger, pNode->inv[ k ], iSign );
			}
		}
	}

	// The table's own items; one with a merc's slot is only a copy of the slot's.
	static void LedgerTable( LEDGER &ledger, ITEMS &items, INT32 iSign )
	{
		for ( size_t i = 0; i < items.size(); i++ )
			if ( items[ i ].bSlotIdInOtherLocation == -1 )
				LedgerAdd( ledger, items[ i ].ItemObject, iSign );
	}

	static std::string LedgerProblem( LEDGER &ledger )
	{
		std::string sText;
		for ( LEDGER::iterator it = ledger.begin(); it != ledger.end(); ++it )
			if ( it->second != 0 )
				sText += ( sText.empty() ? "" : ", " ) + std::string( "item " ) + std::to_string( it->first ) + ( it->second > 0 ? " +" : " " ) +
					std::to_string( (long long)it->second );
		return sText;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Both: who is lent, who trades

	static BOOLEAN DealerRepairs( INT8 bDealer )
	{
		return bDealer >= 0 && armsDealerInfo[ bDealer ].ubTypeOfArmsDealer == ARMS_DEALER_REPAIRS;
	}

	static BOOLEAN LentTo( SOLDIERTYPE *pSoldier, UINT8 ubPlayer )
	{
		return pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector && pSoldier->bTeam == OUR_TEAM &&
			!( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE ) && ControlOwnerOf( pSoldier ) == ubPlayer;
	}

	BOOLEAN ShopLends( SOLDIERTYPE *pSoldier )
	{
		return IsHost() && gHost.fActive && LentTo( pSoldier, gHost.ubPlayer );
	}

	std::string ShopLentText()
	{
		return PlayerName( gHost.ubPlayer ) + " is trading: wait until the shop is closed.";
	}

	BOOLEAN ShopMercAllowed( SOLDIERTYPE *pSoldier, BOOLEAN fEngine )
	{
		if ( !IsActive() )
			return fEngine;
		if ( IsHost() && gHost.fActive && ControlIsApplying() )		// a client's deal on the host: its own squad there
		{
			SOLDIERTYPE *pMerc = Merc( gHost.usMerc, gHost.uiMerc );
			return pMerc != NULL && LentTo( pSoldier, gHost.ubPlayer ) && pSoldier->bAssignment == pMerc->bAssignment;
		}
		return fEngine && ControlOwnerOf( pSoldier ) == LocalPlayerID();
	}

	// A shop is open or opens: "Ann is trading with Tony."; empty: none.
	std::string ShopBusyText()
	{
		if ( !IsHost() )
			return "";
		if ( gHost.fActive )
			return PlayerName( gHost.ubPlayer ) + " is trading.";
		if ( guiCurrentScreen == SHOPKEEPER_SCREEN || guiPendingScreen == SHOPKEEPER_SCREEN || gfOwn )
			return PlayerName( LocalPlayerID() ) + " is trading.";
		return "";
	}

	// The dealer stands still while his shop is open (the game does not pause).
	BOOLEAN ShopHoldsDealer( SOLDIERTYPE *pSoldier )
	{
		if ( !IsHost() || pSoldier == NULL )
			return FALSE;
		return ( gHost.fActive && (UINT16)pSoldier->ubID == gHost.usDealer ) || ( gfOwn && (UINT16)pSoldier->ubID == gusOwnDealer );
	}

	// DailyUpdateOfArmsDealersInventory: the list under an open shop stays; the restock comes at its end.
	BOOLEAN ShopDefersRestock()
	{
		if ( ShopBusyText().empty() )
			return FALSE;
		if ( !gfRestockWaits )
			Log( "host: shop: the dealers' daily restock waits for the shop's end" );
		gfRestockWaits = TRUE;
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	static void SendOp( UINT8 ubOp, const std::string &sText = "" )
	{
		CoopWriter msg( COOP_MSG_SHOP, NextSeq() );
		msg.U8( ubOp );
		msg.Str( sText, COOP_MAX_TEXT_LENGTH );
		SendToPlayer( gHost.ubPlayer, msg );
	}

	// EnterShopKeeperInterfaceScreen and its non-NPC twin. TRUE: handled (a client's shop, or refused).
	BOOLEAN ShopOpens( INT8 bDealer, UINT16 usCiv, SOLDIERTYPE *pMerc )
	{
		if ( !IsActive() )
			return FALSE;
		if ( IsClient() )
		{
			if ( gfEntering )
				return FALSE;
			Log( "client: shop: an entry without the host's OPEN is not run (dealer %d)", (INT32)bDealer );
			return TRUE;
		}
		if ( pMerc == NULL )
		{
			UINT16 usTalk = TalkMerc();
			pMerc = usTalk < TOTAL_SOLDIERS ? MercPtrs[ usTalk ] : NULL;
		}
		std::string sBusy = ShopBusyText();
		UINT8		ubPlayer = pMerc != NULL ? ControlOwnerOf( pMerc ) : LocalPlayerID();
		if ( !sBusy.empty() )
		{
			Log( "host: shop: dealer %d for %s refused: %s", (INT32)bDealer, Name( pMerc ).c_str(), sBusy.c_str() );
			if ( ubPlayer == LocalPlayerID() )
				ShowStatus( "%s", sBusy.c_str() );
			else
				SendNotice( ubPlayer, "%s", sBusy.c_str() );
			return TRUE;
		}
		if ( ubPlayer == LocalPlayerID() )
			return FALSE;
		SoldierID	idCiv = usCiv;
		SoldierID	idDealer = bDealer >= 0 ? CoopShopDealerSoldier( bDealer, idCiv ) : SoldierID( NOBODY );
		if ( bDealer < 0 || (UINT16)idDealer >= TOTAL_SOLDIERS )
		{
			Log( "host: shop: dealer %d not found", (INT32)bDealer );
			return TRUE;
		}
		gHost = HOST_SHOP();
		gHost.fActive = TRUE;
		gbLastDealer = bDealer;
		gHost.ubPlayer = ubPlayer;
		gHost.usMerc = (UINT16)pMerc->ubID;
		gHost.uiMerc = pMerc->uiUniqueSoldierIdValue;
		gHost.bDealer = bDealer;
		gHost.usCiv = usCiv;
		gHost.usDealer = (UINT16)idDealer;
		gHost.bMercLife = pMerc->stats.bLife;
		gHost.fInCombat = ( gTacticalStatus.uiFlags & INCOMBAT ) != 0;
		gHost.bDealerLife = MercPtrs[ (UINT16)idDealer ]->stats.bLife;
		Log( "host: shop: %s's %s and dealer %d (%s)", PlayerName( ubPlayer ).c_str(), Name( pMerc ).c_str(), (INT32)bDealer,
			Name( MercPtrs[ (UINT16)idDealer ] ).c_str() );
		return TRUE;		// OPEN goes from ShopUpdate: a given item comes after this call (Handle Items.cpp)
	}

	static void HostSendOpen( SOLDIERTYPE *pMerc )
	{
		BOOLEAN		fDelayed = FALSE;
		OBJECTTYPE	given;
		ControlApplying( +1 );
		CoopShopHostOpen( gHost.bDealer, gHost.usCiv, pMerc, gHost.table, fDelayed );
		ControlApplying( -1 );
		BOOLEAN		fGiven = CoopShopTakeGiven( given );
		GroupsFlush( "SHOP OPEN" );
		CoopWriter	msg( COOP_MSG_SHOP, NextSeq() );
		msg.U8( SHOP_OPEN );
		msg.U8( (UINT8)gHost.bDealer );
		msg.U16( gHost.usCiv );
		msg.U16( gHost.usMerc );
		msg.U32( gHost.uiMerc );
		msg.U8( fDelayed ? 1 : 0 );
		msg.U8( fGiven ? 1 : 0 );
		WriteObject( msg, given );
		WriteItems( msg, gHost.table );
		WriteDealer( msg, gHost.bDealer );
		SendToPlayer( gHost.ubPlayer, msg );
		gHost.fSent = TRUE;
		Log( "host: shop: OPEN to player %u: %u on the table%s, %u bytes", gHost.ubPlayer, (UINT32)gHost.table.size(),
			fGiven ? " and a given item" : "", (UINT32)msg.Data().size() );
		if ( fGiven )
		{
			INVENTORY_IN_SLOT slot;
			slot.fActive = TRUE;
			slot.sItemIndex = given.usItem;
			slot.ItemObject = given;
			slot.bSlotIdInOtherLocation = -1;
			slot.ubIdOfMercWhoOwnsTheItem = pMerc->ubProfile;
			gHost.table.push_back( slot );
		}
	}

	static void HostOver( const char *pWhy )
	{
		Log( "host: shop: over (%s)", pWhy );
		gHost = HOST_SHOP();
	}

	// The host's own copy of the table back to the merc: the client left, did not close, or its close was refused.
	static void HostGiveTableBack( const char *pWhy )
	{
		SOLDIERTYPE *pMerc = Merc( gHost.usMerc, gHost.uiMerc );
		UINT32		uiItems = 0;
		if ( pMerc != NULL && pMerc->bInSector )
			for ( size_t i = 0; i < gHost.table.size(); i++ )
				if ( gHost.table[ i ].bSlotIdInOtherLocation == -1 )
				{
					CoopShopGiveBack( pMerc, gHost.table[ i ].ItemObject, FALSE );
					uiItems++;
				}
		Log( "host: shop: %u items of the table back to %s (%s)", uiItems, Name( pMerc ).c_str(), pWhy );
		gHost.table.clear();
	}

	// CLOSED first (the client's loan ends), then every slot of its mercs as the host has them.
	static void HostClosed( const char *pWhy )
	{
		SendOp( SHOP_CLOSED );
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
			if ( LentTo( MercPtrs[ i ], gHost.ubPlayer ) )
				GroupsSendAllSlotsTo( gHost.ubPlayer, MercPtrs[ i ], " (the shop closed)" );
		HostOver( pWhy );
		CoopShopHostClosed();
	}

	static void HostEnd( const std::string &sWhy )
	{
		if ( gHost.fEnding )
			return;
		Log( "host: shop: ends: %s", sWhy.c_str() );
		gHost.fEnding = TRUE;
		gHost.uiEndAt = GetTickCount();
		if ( gHost.fSent )
			SendOp( SHOP_END, "The shop closed: " + sWhy + "." );
		else
		{
			SendNotice( gHost.ubPlayer, "The shop did not open: %s.", sWhy.c_str() );
			OBJECTTYPE given;
			SOLDIERTYPE *pMerc = Merc( gHost.usMerc, gHost.uiMerc );
			if ( CoopShopTakeGiven( given ) && pMerc != NULL )
				CoopShopGiveBack( pMerc, given, FALSE );
			HostOver( "not opened" );
		}
	}

	static std::string EndReason( SOLDIERTYPE *pMerc, INT8 bMercLife, UINT16 usDealer, INT8 bDealerLife, BOOLEAN fInCombat )
	{
		SOLDIERTYPE *pDealer = usDealer < TOTAL_SOLDIERS ? MercPtrs[ usDealer ] : NULL;
		if ( !fInCombat && ( gTacticalStatus.uiFlags & INCOMBAT ) )
			return "combat started";
		if ( pMerc == NULL || !pMerc->bInSector || !gfWorldLoaded )
			return "the merc is not there any more";
		if ( pMerc->stats.bLife < bMercLife )
			return Name( pMerc ) + " was hurt";
		if ( pDealer == NULL || !pDealer->bActive || !pDealer->bInSector || pDealer->stats.bLife < bDealerLife )
			return "the dealer was hurt or is gone";
		return "";
	}

	static void HostUpdate()
	{
		if ( gfRestockWaits && ShopBusyText().empty() )
		{
			gfRestockWaits = FALSE;
			Log( "host: shop: the dealers' daily restock now" );
			DailyUpdateOfArmsDealersInventory();
		}
		if ( !gHost.fActive )
			return;
		SOLDIERTYPE *pMerc = Merc( gHost.usMerc, gHost.uiMerc );
		if ( gHost.fEnding )
		{
			if ( GetTickCount() - gHost.uiEndAt > SHOP_END_WAIT )
			{
				HostGiveTableBack( "no CLOSE from the client" );
				HostClosed( "the client did not close it" );
			}
			return;
		}
		std::string sWhy = EndReason( pMerc, gHost.bMercLife, gHost.usDealer, gHost.bDealerLife, gHost.fInCombat );
		if ( !sWhy.empty() )
			HostEnd( sWhy );
		else if ( !gHost.fSent )
			HostSendOpen( pMerc );
	}

	// The client's slots into the host's mercs, after the checks. What the slots held before comes back in old.
	static BOOLEAN HostTakeSlots( std::vector<SLOT_CHANGE> &slots, LEDGER &ledger, std::vector<SLOT_CHANGE> &old, std::string &sWhy )
	{
		old.clear();
		std::map<SLOT_KEY, BOOLEAN> seen;
		for ( size_t i = 0; i < slots.size(); i++ )
		{
			SLOT_CHANGE	&c = slots[ i ];
			SOLDIERTYPE	*p = c.usID < TOTAL_SOLDIERS ? MercPtrs[ c.usID ] : NULL;
			SLOT_KEY	key( c.usID, c.ubSlot );
			if ( !LentTo( p, gHost.ubPlayer ) || c.ubSlot >= p->inv.size() || seen.count( key ) )
			{
				sWhy = "The host could not read the trade.";
				return FALSE;
			}
			seen[ key ] = TRUE;
			OBJECTTYPE &now = p->inv[ c.ubSlot ];
			if ( now.usItem != c.usBefore || now.ubNumberOfObjects != c.ubBefore )
			{
				Log( "host: shop: %s slot %u holds item %u x%u, the client knew %u x%u", Name( p ).c_str(), c.ubSlot, now.usItem,
					now.ubNumberOfObjects, c.usBefore, c.ubBefore );
				sWhy = "The items of " + Name( p ) + " changed on the host.";
				return FALSE;
			}
			LedgerAdd( ledger, now, -1 );
			LedgerAdd( ledger, c.obj, +1 );
		}
		std::string sProblem = LedgerProblem( ledger );
		if ( !sProblem.empty() )
		{
			Log( "host: shop: the client's items do not add up: %s", sProblem.c_str() );
			sWhy = "The host's items differ from yours.";
			return FALSE;
		}
		for ( size_t i = 0; i < slots.size(); i++ )
		{
			SLOT_CHANGE	was = slots[ i ];
			SOLDIERTYPE	*p = MercPtrs[ slots[ i ].usID ];
			was.obj = p->inv[ slots[ i ].ubSlot ];
			old.push_back( was );
			p->inv[ slots[ i ].ubSlot ] = slots[ i ].obj;
			if ( was.obj.usItem != slots[ i ].obj.usItem )
				HandleTacticalEffectsOfEquipmentChange( p, slots[ i ].ubSlot, was.obj.usItem, slots[ i ].obj.usItem );
		}
		return TRUE;
	}

	static void HostSendResult( UINT8 ubResult, const std::string &sWhy, ITEMS &table, ITEMS &repairs, std::vector<SLOT_CHANGE> &slots,
		const std::vector<UINT16> &quotes, BOOLEAN fTransmitter )
	{
		CoopWriter msg( COOP_MSG_SHOP, NextSeq() );
		msg.U8( SHOP_RESULT );
		msg.U8( ubResult );
		msg.Str( sWhy, COOP_MAX_TEXT_LENGTH );
		msg.U8( fTransmitter ? 1 : 0 );
		msg.U16( (UINT16)quotes.size() );
		for ( size_t i = 0; i < quotes.size(); i++ )
			msg.U16( quotes[ i ] );
		WriteSlots( msg, slots );
		WriteItems( msg, table );
		WriteItems( msg, repairs );
		WriteDealer( msg, gHost.bDealer );
		SendToPlayer( gHost.ubPlayer, msg );
	}

	static BOOLEAN HostDeal( CoopReader &msg, SOLDIERTYPE *pMerc, std::string &sWhy )
	{
		UINT32						uiMoney = msg.U32();
		UINT32						uiValue = msg.U32();
		UINT32						uiCost = msg.U32();
		UINT8						ubFlags = msg.U8();
		std::vector<SLOT_CHANGE>	slots, old, changed;
		ITEMS						table, offers;
		std::vector<UINT16>			quotes;
		const BOOLEAN				fRepairs = DealerRepairs( gHost.bDealer );
		if ( !ReadSlots( msg, slots ) || !ReadItems( msg, table ) || !ReadItems( msg, offers ) )
			sWhy = "The host could not read the trade.";
		else if ( gHost.fEnding )
			sWhy = "The shop is closing.";

		LEDGER ledger;
		LedgerTable( ledger, gHost.table, -1 );
		LedgerTable( ledger, table, +1 );
		if ( fRepairs )
			LedgerTable( ledger, offers, +1 );
		if ( sWhy.empty() )
			HostTakeSlots( slots, ledger, old, sWhy );
		// A table item with a slot is a copy of that slot.
		for ( int n = 0; n < ( fRepairs ? 2 : 1 ) && sWhy.empty(); n++ )
		{
			ITEMS &items = n == 0 ? table : offers;
			for ( size_t i = 0; i < items.size() && sWhy.empty(); i++ )
			{
				if ( items[ i ].bSlotIdInOtherLocation == -1 )
					continue;
				SoldierID	idOwner = GetSoldierIDFromMercID( items[ i ].ubIdOfMercWhoOwnsTheItem );
				SOLDIERTYPE	*pOwner = (UINT16)idOwner < TOTAL_SOLDIERS ? MercPtrs[ (UINT16)idOwner ] : NULL;
				INT16		sSlot = items[ i ].bSlotIdInOtherLocation;
				if ( !LentTo( pOwner, gHost.ubPlayer ) || sSlot < 0 || (UINT32)sSlot >= pOwner->inv.size() ||
					pOwner->inv[ sSlot ].usItem != items[ i ].ItemObject.usItem ||
					pOwner->inv[ sSlot ].ubNumberOfObjects != items[ i ].ItemObject.ubNumberOfObjects )
					sWhy = "The host's items differ from yours.";
				else
					items[ i ].ItemObject = pOwner->inv[ sSlot ];
			}
		}

		BOOLEAN		fDone = FALSE, fTransmitter = FALSE, fRun = FALSE;
		std::map<SLOT_KEY, std::pair<UINT32, UINT16> > before;		// hash, item
		if ( sWhy.empty() )
		{
			for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
				if ( LentTo( MercPtrs[ i ], gHost.ubPlayer ) )
					for ( UINT32 s = 0; s < MercPtrs[ i ]->inv.size() && s < 256; s++ )
						before[ SLOT_KEY( i, (UINT8)s ) ] = std::make_pair( GroupsObjectHash( MercPtrs[ i ]->inv[ s ] ), MercPtrs[ i ]->inv[ s ].usItem );
			const char *pWhy = NULL;
			fRun = CoopShopHostDeal( gHost.bDealer, gHost.usCiv, pMerc, table, offers, uiMoney, uiValue, uiCost, ubFlags, quotes, fDone,
				fTransmitter, pWhy );
			if ( !fRun )
				sWhy = pWhy != NULL ? pWhy : "The host refused the trade.";
		}
		if ( !fRun )
		{
			// The slots as they were: nothing of this order counts, and the client still knows the host's slots as before.
			for ( size_t i = 0; i < old.size(); i++ )
			{
				SOLDIERTYPE	*p = MercPtrs[ old[ i ].usID ];
				UINT16		usNow = p->inv[ old[ i ].ubSlot ].usItem;
				p->inv[ old[ i ].ubSlot ] = old[ i ].obj;
				if ( usNow != old[ i ].obj.usItem )
					HandleTacticalEffectsOfEquipmentChange( p, old[ i ].ubSlot, usNow, old[ i ].obj.usItem );
			}
			// Repairs that got done during the check: on the host's table, and the client's.
			ITEMS fresh;
			for ( size_t i = 0; i < table.size(); i++ )
				if ( ( table[ i ].uiFlags & ARMS_INV_ITEM_REPAIRED ) && table[ i ].bSlotIdInOtherLocation == -1 )
				{
					BOOLEAN fKnown = FALSE;
					for ( size_t k = 0; k < gHost.table.size() && !fKnown; k++ )
						fKnown = ( gHost.table[ k ].uiFlags & ARMS_INV_ITEM_REPAIRED ) && gHost.table[ k ].uiRepairDoneTime == table[ i ].uiRepairDoneTime &&
							GroupsObjectHash( gHost.table[ k ].ItemObject ) == GroupsObjectHash( table[ i ].ItemObject );
					if ( !fKnown )
						fresh.push_back( table[ i ] );
				}
			gHost.table.insert( gHost.table.end(), fresh.begin(), fresh.end() );
			ITEMS none;
			HostSendResult( DEAL_REFUSED, sWhy, fresh, none, changed, quotes, FALSE );
			return FALSE;
		}

		for ( std::map<SLOT_KEY, std::pair<UINT32, UINT16> >::iterator it = before.begin(); it != before.end(); ++it )
		{
			OBJECTTYPE &now = MercPtrs[ it->first.first ]->inv[ it->first.second ];
			if ( GroupsObjectHash( now ) == it->second.first )
				continue;
			SLOT_CHANGE c;
			c.usID = it->first.first;
			c.ubSlot = it->first.second;
			c.usBefore = 0;
			c.ubBefore = 0;
			c.obj = now;
			changed.push_back( c );
			DirtyMercPanelInterface( MercPtrs[ c.usID ], DIRTYLEVEL2 );
			if ( now.usItem != it->second.second )
				HandleTacticalEffectsOfEquipmentChange( MercPtrs[ c.usID ], c.ubSlot, it->second.second, now.usItem );
		}
		gHost.table = table;
		if ( fRepairs )
			gHost.table.insert( gHost.table.end(), offers.begin(), offers.end() );
		HostSendResult( fDone ? DEAL_DONE : DEAL_TALK, "", table, offers, changed, quotes, fTransmitter );
		Log( "host: shop: deal of player %u: %s, value %u, cost %u, from the account %u; %u on the table, %u slots changed, dealer's cash %u",
			gHost.ubPlayer, fDone ? "done" : "the dealer answers", uiValue, uiCost, uiMoney, (UINT32)table.size(), (UINT32)changed.size(),
			gArmsDealerStatus[ gHost.bDealer ].uiArmsDealersCash );
		return TRUE;
	}

	static BOOLEAN HostClose( CoopReader &msg, SOLDIERTYPE *pMerc, std::string &sWhy )
	{
		std::vector<SLOT_CHANGE>	slots, old;
		std::vector<OBJECTTYPE>		left, drops;
		if ( !ReadSlots( msg, slots ) || !ReadObjects( msg, left ) || !ReadObjects( msg, drops ) )
			sWhy = "The host could not read the trade.";
		else if ( pMerc == NULL )
			sWhy = "The merc is not there any more.";
		LEDGER ledger;
		LedgerTable( ledger, gHost.table, -1 );
		for ( size_t i = 0; i < left.size(); i++ )
			LedgerAdd( ledger, left[ i ], +1 );
		for ( size_t i = 0; i < drops.size(); i++ )
			LedgerAdd( ledger, drops[ i ], +1 );
		if ( sWhy.empty() )
			HostTakeSlots( slots, ledger, old, sWhy );
		if ( !sWhy.empty() )
		{
			HostGiveTableBack( sWhy.c_str() );
			HostClosed( "the client's close was refused" );
			return FALSE;
		}
		gHost.table.clear();
		for ( size_t i = 0; i < left.size(); i++ )
			CoopShopGiveBack( pMerc, left[ i ], FALSE );
		for ( size_t i = 0; i < drops.size(); i++ )
			CoopShopGiveBack( pMerc, drops[ i ], TRUE );
		Log( "host: shop: closed by player %u: %u slots changed, %u items to pockets, %u to the ground", gHost.ubPlayer, (UINT32)slots.size(),
			(UINT32)left.size(), (UINT32)drops.size() );
		HostClosed( "closed" );
		return TRUE;
	}

	BOOLEAN ShopIsCommand( UINT16 usCmd )
	{
		return usCmd == COOP_MSG_CMD_SHOP;
	}

	BOOLEAN ShopHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubOp = msg.U8();
		if ( !msg.OK() || !gHost.fActive || gHost.ubPlayer != ubPlayer || usID != gHost.usMerc || uiUnique != gHost.uiMerc || !gHost.fSent )
		{
			Log( "host: CMD_SHOP op %u from player %u: no such shop", (UINT32)ubOp, ubPlayer );
			sWhy = "The shop is closed on the host.";
			return FALSE;
		}
		SOLDIERTYPE *pMerc = Merc( usID, uiUnique );
		ControlApplying( +1 );
		BOOLEAN fDone = FALSE;
		if ( ubOp == SHOPCMD_CLOSE )
			fDone = HostClose( msg, pMerc, sWhy );
		else if ( ubOp == SHOPCMD_DEAL && pMerc != NULL )
			fDone = HostDeal( msg, pMerc, sWhy );
		else
			sWhy = "The host could not read the trade.";
		ControlApplying( -1 );
		return fDone;
	}

	void ShopPlayerLeft( UINT8 ubPlayer )
	{
		if ( !IsHost() || !gHost.fActive || gHost.ubPlayer != ubPlayer )
			return;
		HostGiveTableBack( "the player left" );
		HostOver( "the player left" );
	}

	// That player loaded the host's game: its shop screen and loan are gone.
	void ShopHostPlayerSynced( UINT8 ubPlayer )
	{
		if ( !IsHost() || !gHost.fActive || gHost.ubPlayer != ubPlayer || !gHost.fSent )
			return;
		HostGiveTableBack( "the player loaded the game" );
		HostOver( "the player loaded the game" );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	// A save holds no table of a client's shop: what lies only there goes back to its merc first, and the shop closes.
	// A table that only shows what is in the mercs' slots loses nothing: the trade goes on.
	void ShopHostBeforeSave()
	{
		if ( !IsHost() || !gHost.fActive )
			return;
		if ( !gHost.fSent )
			return HostEnd( "the host saves the game" );		// a given item waits for OPEN
		UINT32 uiOnly = 0;
		for ( size_t i = 0; i < gHost.table.size(); i++ )
			if ( gHost.table[ i ].bSlotIdInOtherLocation == -1 )
				uiOnly++;
		if ( uiOnly == 0 )
			return Log( "host: shop: a save of the game, nothing only on the table" );
		SendNotice( gHost.ubPlayer, "The shop closed: the host saves the game." );
		HostGiveTableBack( "a save of the game" );
		HostClosed( "a save of the game" );
	}

	// The shop and its table were the old game's.
	void ShopHostGameLoads()
	{
		if ( gHost.fActive )
			HostOver( "the host loads a saved game" );
	}

	BOOLEAN ShopClientOpen()
	{
		return IsClient() && gfOpen;
	}

	BOOLEAN ShopClientWaits()
	{
		return IsClient() && ( gfWait || gfClosing );
	}

	BOOLEAN ShopPauses()
	{
		return !IsClient();
	}

	BOOLEAN ShopRefuses( const char *pWhat )
	{
		if ( !ShopClientOpen() )
			return FALSE;
		ShowStatus( "%s is not possible for clients while trading.", pWhat );
		return TRUE;
	}

	static void TakeBase()
	{
		gBase.clear();
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
			if ( LentTo( MercPtrs[ i ], LocalPlayerID() ) )
				for ( UINT32 s = 0; s < MercPtrs[ i ]->inv.size() && s < 256; s++ )
					gBase[ SLOT_KEY( i, (UINT8)s ) ] = MercPtrs[ i ]->inv[ s ];
	}

	static std::vector<SLOT_CHANGE> ChangedSlots()
	{
		std::vector<SLOT_CHANGE> slots;
		for ( std::map<SLOT_KEY, OBJECTTYPE>::iterator it = gBase.begin(); it != gBase.end(); ++it )
		{
			SOLDIERTYPE *p = MercPtrs[ it->first.first ];
			if ( p == NULL || !p->bActive || it->first.second >= p->inv.size() )
				continue;
			OBJECTTYPE &now = p->inv[ it->first.second ];
			if ( GroupsObjectHash( now ) == GroupsObjectHash( it->second ) )
				continue;
			SLOT_CHANGE c;
			c.usID = it->first.first;
			c.ubSlot = it->first.second;
			c.usBefore = it->second.usItem;
			c.ubBefore = it->second.ubNumberOfObjects;
			c.obj = now;
			slots.push_back( c );
		}
		return slots;
	}

	// The host's SLOT for one of my mercs while my shop is open. TRUE: not applied: I changed that slot (the loan).
	BOOLEAN ShopKeepsSlot( SOLDIERTYPE *pSoldier, UINT8 ubSlot, OBJECTTYPE &obj )
	{
		if ( !ShopClientOpen() || pSoldier == NULL )
			return FALSE;
		std::map<SLOT_KEY, OBJECTTYPE>::iterator it = gBase.find( SLOT_KEY( (UINT16)pSoldier->ubID, ubSlot ) );
		if ( it == gBase.end() )
			return FALSE;
		if ( GroupsObjectHash( pSoldier->inv[ ubSlot ] ) != GroupsObjectHash( it->second ) )
			return TRUE;
		it->second = obj;
		return FALSE;
	}

	// An inventory slot's click in my shop (SMInvClickCallback): carrying gear with things in its pockets stays on: its
	// pockets would move with it into a node the host does not have.
	BOOLEAN ShopSlotRefused( SOLDIERTYPE *pSoldier, UINT8 ubSlot, INT32 iReason )
	{
		if ( !ShopClientOpen() || pSoldier == NULL || !( iReason & MSYS_CALLBACK_REASON_LBUTTON_DWN ) || ubSlot >= pSoldier->inv.size() )
			return FALSE;
		BOOLEAN fHeld = gpItemPointer != NULL && gpItemPointer->exists() && gpItemPointer->IsActiveLBE( 0 );
		if ( pSoldier->inv[ ubSlot ].exists() && pSoldier->inv[ ubSlot ].IsActiveLBE( 0 ) )
			fHeld = TRUE;
		if ( UsingNewInventorySystem() && IsSlotAnLBESlot( ubSlot ) )
		{
			std::vector<INT8> pockets;
			GetLBESlots( ubSlot, pockets );
			for ( size_t i = 0; i < pockets.size() && !fHeld; i++ )
				fHeld = pockets[ i ] >= 0 && (UINT32)pockets[ i ] < pSoldier->inv.size() && pSoldier->inv[ pockets[ i ] ].exists();
		}
		if ( fHeld )
			ShowStatus( "Empty its pockets first: carrying gear with items in it stays on while a client trades." );
		return fHeld;
	}

	static void ClientSend( UINT8 ubOp, CoopWriter &msg )
	{
		SendToHost( msg );
		Log( "client: CMD_SHOP %s, %u bytes", ubOp == SHOPCMD_DEAL ? "DEAL" : "CLOSE", (UINT32)msg.Data().size() );
	}

	// PerformTransaction, after its own refusals: a client's deal goes to the host.
	BOOLEAN ShopDealGoes( UINT32 uiMoney, UINT32 uiValue, UINT32 uiCost )
	{
		if ( !ShopClientOpen() )
			return FALSE;
		if ( gfWait || gfClosing )
			return TRUE;
		if ( CoopShopHoldsItem() )
		{
			ShowStatus( "Put the item on the cursor down first." );
			return TRUE;
		}
		ITEMS table, offers;
		CoopShopClientTable( table, offers );
		gSent = ChangedSlots();
		CoopWriter msg( COOP_MSG_CMD_SHOP, NextSeq() );
		msg.U16( gusMerc );
		msg.U32( guiMerc );
		msg.U8( SHOPCMD_DEAL );
		msg.U32( uiMoney );
		msg.U32( uiValue );
		msg.U32( uiCost );
		msg.U8( gArmsDealerStatus[ gbDealer ].ubSpecificDealerFlags );
		WriteSlots( msg, gSent );
		WriteItems( msg, table );
		WriteItems( msg, offers );
		gfWait = TRUE;
		Log( "client: shop: deal: value %u, cost %u, from the account %u; %u on the table, %u chosen, %u slots changed", uiValue, uiCost,
			uiMoney, (UINT32)table.size(), (UINT32)offers.size(), (UINT32)gSent.size() );
		ClientSend( SHOPCMD_DEAL, msg );
		return TRUE;
	}

	// ShopkeeperAddItemToPool on a client: the host does it at the close.
	BOOLEAN ShopClientDrops( OBJECTTYPE *pObject )
	{
		if ( !ShopClientOpen() )
			return FALSE;
		gDrops.push_back( *pObject );
		pObject->initialize();
		return TRUE;
	}

	void ShopClientFillTable()
	{
		if ( ShopClientOpen() && !gTable.empty() )
			CoopShopClientSetTable( gTable, ITEMS(), FALSE );
		gTable.clear();
	}

	// ExitShopKeeperInterface's end, or the screen could not open.
	void ShopLeft()
	{
		gfOwn = FALSE;
		gfHostUnpaused = FALSE;
		if ( !ShopClientOpen() || gfClosing )
			return;
		if ( gfGiven )
		{
			gLeft.push_back( gGiven );		// the screen did not open
			gfGiven = FALSE;
		}
		for ( size_t i = 0; i < gTable.size(); i++ )
			gLeft.push_back( gTable[ i ].ItemObject );
		gTable.clear();
		std::vector<SLOT_CHANGE> slots = ChangedSlots();
		CoopWriter msg( COOP_MSG_CMD_SHOP, NextSeq() );
		msg.U16( gusMerc );
		msg.U32( guiMerc );
		msg.U8( SHOPCMD_CLOSE );
		WriteSlots( msg, slots );
		WriteObjects( msg, gLeft );
		WriteObjects( msg, gDrops );
		gfClosing = TRUE;
		gfWait = FALSE;
		Log( "client: shop: closed here: %u slots changed, %u items left over, %u for the ground", (UINT32)slots.size(), (UINT32)gLeft.size(),
			(UINT32)gDrops.size() );
		gLeft.clear();
		gDrops.clear();
		ClientSend( SHOPCMD_CLOSE, msg );
	}

	static BOOLEAN OwnScreen()
	{
		return ( guiTacticalInterfaceFlags & INTERFACE_SHOPKEEP_INTERFACE ) != 0;
	}

	static void ClientApplyShop( CoopReader &msg )
	{
		UINT8 ubOp = msg.U8();
		if ( ubOp == SHOP_OPEN )
		{
			gbDealer = (INT8)msg.U8();
			gusCiv = msg.U16();
			gusMerc = msg.U16();
			guiMerc = msg.U32();
			gfDelayed = msg.U8() != 0;
			gfGiven = msg.U8() != 0;
			if ( gbDealer < 0 || !ReadObject( msg, gGiven ) || !ReadItems( msg, gTable ) || !ReadDealer( msg, gbDealer ) )
			{
				Log( "client: seq %u bad SHOP OPEN", msg.Seq() );
				return;
			}
			gfOpen = gfPending = TRUE;
			gbLastDealer = gbDealer;
			gfWait = gfClosing = FALSE;
			gLeft.clear();
			gDrops.clear();
			guiPendingSince = GetTickCount();
			TakeBase();
			Log( "client: seq %u SHOP OPEN: dealer %d, %s; %u items in his list, %u on the table%s", msg.Seq(), (INT32)gbDealer,
				Name( Merc( gusMerc, guiMerc ) ).c_str(), (UINT32)gArmsDealersInventory[ gbDealer ].size(), (UINT32)gTable.size(),
				gfGiven ? ", a given item" : "" );
			return;
		}
		if ( !gfOpen )
		{
			Log( "client: seq %u SHOP op %u: no shop here", msg.Seq(), (UINT32)ubOp );
			return;
		}
		if ( ubOp == SHOP_RESULT )
		{
			UINT8						ubResult = msg.U8();
			std::string					sWhy = msg.Str( COOP_MAX_TEXT_LENGTH );
			BOOLEAN						fTransmitter = msg.U8() != 0;
			UINT16						usQuotes = msg.U16();
			std::vector<UINT16>			quotes;
			std::vector<SLOT_CHANGE>	slots;
			ITEMS						table, repairs;
			for ( UINT16 i = 0; i < usQuotes && msg.OK(); i++ )
				quotes.push_back( msg.U16() );
			if ( !ReadSlots( msg, slots ) || !ReadItems( msg, table ) || !ReadItems( msg, repairs ) || !ReadDealer( msg, gbDealer ) )
			{
				Log( "client: seq %u bad SHOP RESULT", msg.Seq() );
				return;
			}
			if ( gfClosing || !OwnScreen() )
			{
				Log( "client: seq %u SHOP RESULT %u after my shop closed", msg.Seq(), (UINT32)ubResult );
				return;
			}
			gfWait = FALSE;
			if ( ubResult != DEAL_REFUSED )
			{
				for ( size_t i = 0; i < gSent.size(); i++ )		// the host has them now
					gBase[ SLOT_KEY( gSent[ i ].usID, gSent[ i ].ubSlot ) ] = gSent[ i ].obj;
				for ( size_t i = 0; i < slots.size(); i++ )
				{
					SOLDIERTYPE *p = slots[ i ].usID < TOTAL_SOLDIERS ? MercPtrs[ slots[ i ].usID ] : NULL;
					if ( p == NULL || slots[ i ].ubSlot >= p->inv.size() )
						continue;
					p->inv[ slots[ i ].ubSlot ] = slots[ i ].obj;
					gBase[ SLOT_KEY( slots[ i ].usID, slots[ i ].ubSlot ) ] = slots[ i ].obj;
				}
			}
			gSent.clear();
			if ( ubResult == DEAL_DONE )
				CoopShopClientSetTable( table, repairs, TRUE );
			else if ( ubResult == DEAL_REFUSED )
			{
				// My table stays (the host's news on it: repairs done just now); what I chose goes back to the dealer's new list.
				ITEMS mine, chosen;
				CoopShopClientTable( mine, chosen );
				mine.insert( mine.end(), table.begin(), table.end() );
				CoopShopClientSetTable( mine, chosen, TRUE );
				ShowStatus( "%s", sWhy.c_str() );
			}
			CoopShopClientAnswer( quotes, ubResult == DEAL_DONE, fTransmitter );
			Log( "client: seq %u SHOP RESULT %s%s: %u on the table, %u slots, %u words, dealer's cash %u", msg.Seq(),
				ubResult == DEAL_DONE ? "done" : ubResult == DEAL_TALK ? "the dealer answers" : "refused: ", sWhy.c_str(), (UINT32)table.size(),
				(UINT32)slots.size(), (UINT32)quotes.size(), gArmsDealerStatus[ gbDealer ].uiArmsDealersCash );
			return;
		}
		if ( ubOp == SHOP_END )
		{
			std::string sWhy = msg.Str( COOP_MAX_TEXT_LENGTH );
			Log( "client: seq %u SHOP END: %s", msg.Seq(), sWhy.c_str() );
			ShowStatus( "%s", sWhy.c_str() );
			gfWait = FALSE;
			if ( gfClosing )
				return;
			if ( gfPending )
			{
				gfPending = FALSE;
				ShopLeft();
			}
			else if ( OwnScreen() )
				CoopShopAbort( gLeft );		// ShopLeft at the screen's exit
			return;
		}
		if ( ubOp == SHOP_CLOSED )
		{
			Log( "client: seq %u SHOP CLOSED", msg.Seq() );
			if ( OwnScreen() )
			{
				std::vector<OBJECTTYPE> none;
				CoopShopAbort( none );
			}
			gfOpen = gfPending = gfWait = gfClosing = gfGiven = FALSE;
			gBase.clear();
			gTable.clear();
			gLeft.clear();
			gDrops.clear();
		}
	}

	BOOLEAN ShopClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_SHOP )
			return FALSE;
		ClientApplyShop( msg );
		return TRUE;
	}

	void ShopClientSyncLoaded()
	{
		if ( !IsClient() || !gfOpen )
			return;
		Log( "client: shop: forgotten (a sync was loaded)" );
		gfOpen = gfPending = gfWait = gfClosing = gfGiven = gfOwn = FALSE;
		gBase.clear();
		gTable.clear();
	}

	// The host loads a saved game: this trade was the old game's. The screen closes without an order to the host, else the
	// new game waits for the player to leave the shop.
	void ShopClientHostGameLoads()
	{
		if ( !IsClient() || !gfOpen )
			return;
		Log( "client: shop: closed (the host loads a saved game)" );
		ShopClientSyncLoaded();
		if ( OwnScreen() )
		{
			std::vector<OBJECTTYPE> none;
			CoopShopAbort( none );
		}
		ShowStatus( "The shop closed: the host loads a saved game." );
	}

	// My shop opens or is open: other screens wait.
	BOOLEAN ShopKeepsInTactical()
	{
		return IsClient() && gfOpen;
	}

	static void ClientUpdate()
	{
		if ( !gfPending || SyncClientBusy() )
			return;
		SOLDIERTYPE *pMerc = Merc( gusMerc, guiMerc );
		BOOLEAN fFree = guiCurrentScreen == GAME_SCREEN && guiPendingScreen == NO_PENDING_SCREEN && !gfInTalkPanel && !gfInMsgBox &&
			!TalkClientLinesLeft();
		if ( !fFree && GetTickCount() - guiPendingSince < SHOP_ENTER_WAIT )
			return;
		gfPending = FALSE;
		if ( !fFree || pMerc == NULL )
		{
			Log( "client: shop: my screen could not open (screen %u, %s)", guiCurrentScreen, pMerc != NULL ? "busy" : "no merc" );
			ShopLeft();
			return;
		}
		if ( gpItemPointer != NULL )
			CancelItemPointer();
		SelectSoldier( pMerc->ubID, FALSE, TRUE );
		CoopShopClientDelayed( gfDelayed );
		gfEntering = TRUE;
		if ( gusCiv != (UINT16)NOBODY )
			EnterShopKeeperInterfaceScreen_NonNPC( gbDealer, gusCiv );
		else
			EnterShopKeeperInterfaceScreen( armsDealerInfo[ gbDealer ].ubShopKeeperID );
		gfEntering = FALSE;
		if ( gfGiven )
		{
			AddItemToPlayersOfferAreaAfterShopKeeperOpen( &gGiven );
			gfGiven = FALSE;
		}
		StrategicOwnAway( "my shop" );
		Log( "client: shop: my screen opens (%s, dealer %d)", Name( pMerc ).c_str(), (INT32)gbDealer );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Both: my own shop screen, each frame (ShopKeeperScreenHandle)

	void ShopFrame()
	{
		if ( !IsActive() )
			return;
		if ( !gfOwn && OwnScreen() )
		{
			gfOwn = TRUE;
			gbLastDealer = CoopShopDealer();
			gusOwnMerc = (UINT16)gusSelectedSoldier;
			gusOwnDealer = (UINT16)CoopShopDealerSoldier( CoopShopDealer(), gusIDOfCivTrader );
			gfOwnInCombat = ( gTacticalStatus.uiFlags & INCOMBAT ) != 0;
			gbOwnMercLife = gusOwnMerc < TOTAL_SOLDIERS ? MercPtrs[ gusOwnMerc ]->stats.bLife : 0;
			gbOwnDealerLife = gusOwnDealer < TOTAL_SOLDIERS ? MercPtrs[ gusOwnDealer ]->stats.bLife : 0;
		}
		if ( !IsHost() )
			return;
		// As the laptop (LaptopFrame): single player's pause holds only while nobody else is in tactical.
		if ( StrategicHostBackground() && !gfHostUnpaused )
		{
			UnPauseGame();
			gfHostUnpaused = TRUE;
			Log( "host: shop: the clock runs (others are in tactical)" );
		}
		else if ( !StrategicHostBackground() && gfHostUnpaused )
		{
			PauseGame();
			gfHostUnpaused = FALSE;
			Log( "host: shop: the clock stops (nobody else is in tactical)" );
		}
		HostBackgroundTick();
		HostDequeGameEvents();
		if ( gfOwn && OwnScreen() )
		{
			SOLDIERTYPE	*pMerc = gusOwnMerc < TOTAL_SOLDIERS ? MercPtrs[ gusOwnMerc ] : NULL;
			std::string	sWhy = EndReason( pMerc, gbOwnMercLife, gusOwnDealer, gbOwnDealerLife, gfOwnInCombat );
			if ( sWhy.empty() )
				return;
			gfOwn = FALSE;
			Log( "host: shop: my own ends: %s", sWhy.c_str() );
			ShowStatus( "The shop closed: %s.", sWhy.c_str() );
			std::vector<OBJECTTYPE> left;
			CoopShopAbort( left );
			for ( size_t i = 0; i < left.size() && pMerc != NULL; i++ )
				CoopShopGiveBack( pMerc, left[ i ], FALSE );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids

	static std::string gsAid;
	static std::deque<std::string>	gScript;		// "/shopscript": the steps, one by one once my shop is open
	static UINT32		guiScriptAt = 0;

	static void AidLog()
	{
		const char	*pSide = IsHost() ? "host" : "client";
		INT8		bDealer = IsHost() && gHost.fActive ? gHost.bDealer : IsClient() && gfOpen ? gbDealer : OwnScreen() ? CoopShopDealer() : gbLastDealer;
		if ( bDealer < 0 )
			return Log( "%s: /shoplog: no dealer", pSide );
		std::string sList;
		UINT32		uiCount = 0;
		if ( OwnScreen() )
		{
			for ( size_t i = 0; i < gpTempDealersInventory.size(); i++, uiCount++ )
				if ( i < 40 )
					sList += " " + std::to_string( i ) + ":" + std::to_string( gpTempDealersInventory[ i ].sItemIndex ) + "x" +
						std::to_string( gpTempDealersInventory[ i ].ItemObject.ubNumberOfObjects );
		}
		LEDGER stock;
		for ( DealerItemList::iterator it = gArmsDealersInventory[ bDealer ].begin(); it != gArmsDealersInventory[ bDealer ].end(); ++it )
			if ( it->ItemIsInInventory() )
				LedgerAdd( stock, it->object, +1 );
		UINT64 uiHash = 14695981039346656037ULL;
		for ( LEDGER::iterator it = stock.begin(); it != stock.end(); ++it )
			uiHash = ( uiHash ^ ( (UINT64)it->first << 32 ^ (UINT64)it->second ) ) * 1099511628211ULL;
		ITEMS table, offers;
		CoopShopClientTable( table, offers );
		std::string sTable;
		for ( size_t i = 0; i < table.size(); i++ )
			sTable += " " + std::to_string( table[ i ].sItemIndex ) + "x" + std::to_string( table[ i ].ItemObject.ubNumberOfObjects ) + "($" +
				std::to_string( table[ i ].uiItemPrice ) + ")";
		Log( "%s: /shoplog: dealer %d cash %u stock %08X, balance %d, table:%s; chosen %u; list:%s", pSide, (INT32)bDealer,
			gArmsDealerStatus[ bDealer ].uiArmsDealersCash, (UINT32)( uiHash ^ uiHash >> 32 ), LaptopSaveInfo.iCurrentBalance, sTable.c_str(),
			(UINT32)offers.size(), sList.c_str() );
	}

	static void RunAid()
	{
		if ( gsAid.empty() && !gScript.empty() && guiCurrentScreen == SHOPKEEPER_SCREEN && OwnScreen() && !ShopClientWaits() &&
			GetTickCount() - guiScriptAt >= 1000 )
		{
			gsAid = gScript.front();
			gScript.pop_front();
			guiScriptAt = GetTickCount();
		}
		if ( gsAid.empty() )
			return;
		const char *pSide = IsHost() ? "host" : "client";
		if ( gsAid == "/shoplog" )
		{
			gsAid.clear();
			return AidLog();
		}
		if ( gsAid.compare( 0, 9, "/shopyes " ) == 0 )
		{
			giAidYes = atoi( gsAid.c_str() + 9 ) != 0 ? 1 : 0;
			gsAid.clear();
			return;
		}
		if ( guiCurrentScreen != SHOPKEEPER_SCREEN || !OwnScreen() )
			return;		// it waits for the shop screen
		std::string sAid;
		sAid.swap( gsAid );
		int iA = -1, iB = 1;
		char zName[ 64 ] = "";
		if ( sscanf( sAid.c_str(), "/shopbuy %d %d", &iA, &iB ) >= 1 )
		{
			// The click on the list's first region with the page put to the entry (SelectDealersInventoryRegionCallBack).
			for ( int i = 0; i < iB; i++ )
				CoopShopAidPick( iA );
			Log( "%s: %s", pSide, sAid.c_str() );
		}
		else if ( sscanf( sAid.c_str(), "/shopsell %63s %d", zName, &iA ) == 2 )
		{
			for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
			{
				SOLDIERTYPE *p = MercPtrs[ i ];
				if ( !p->bActive || !p->bInSector || _stricmp( Name( p ).c_str(), zName ) != 0 )
					continue;
				if ( gpSMCurrentMerc != p )
					SetSMPanelCurrentMerc( p->ubID );
				InvPanelClickAid( (UINT8)iA, 0 );
				Log( "%s: %s: slot now item %u, cursor %s", pSide, sAid.c_str(), p->inv[ iA ].usItem, CoopShopHoldsItem() ? "holds an item" : "empty" );
			}
		}
		else if ( sAid == "/shopdeal" )
		{
			Log( "%s: /shopdeal", pSide );
			PerformTransaction( 0 );
		}
		else if ( sAid == "/shopdone" )
		{
			Log( "%s: /shopdone", pSide );
			ExitSKIRequested();
		}
		else
			ShowStatus( "Usage: /shoplog, /shopbuy <n> [count], /shopsell <merc> <slot>, /shopdeal, /shopdone, /shopyes <0|1>" );
	}

	// DoSkiMessageBox: the test aid's answer to the account box, instead of the box (-1: none).
	INT32 ShopAidAnswer()
	{
		INT32 iAnswer = giAidYes;
		giAidYes = -1;
		return iAnswer;
	}

	BOOLEAN ShopChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 5, "/shop" ) != 0 )
			return FALSE;
		if ( sText.compare( 0, 12, "/shopscript " ) != 0 )
		{
			gsAid = sText;
			return TRUE;
		}
		gScript.clear();
		std::string sRest = sText.substr( 12 );
		while ( !sRest.empty() )
		{
			size_t uiEnd = sRest.find( ',' );
			std::string sStep = sRest.substr( 0, uiEnd );
			gScript.push_back( "/shop" + sStep );
			sRest = uiEnd == std::string::npos ? "" : sRest.substr( uiEnd + 1 );
		}
		return TRUE;
	}

	void ShopUpdate()
	{
		RunAid();
		if ( IsHost() )
			HostUpdate();
		else if ( IsClient() )
			ClientUpdate();
	}

	void ShopStop()
	{
		if ( gHost.fActive )
			HostGiveTableBack( "co-op closes" );
		gHost = HOST_SHOP();
		gfOpen = gfPending = gfWait = gfClosing = gfGiven = gfEntering = FALSE;
		gfRestockWaits = FALSE;
		gfHostUnpaused = FALSE;
		gBase.clear();
		gTable.clear();
		gSent.clear();
		gLeft.clear();
		gDrops.clear();
		gsAid.clear();
		gScript.clear();
		giAidYes = -1;
	}
}
