#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Disease.h"
#include "GameSettings.h"
#include "Handle Items.h"
#include "Interface.h"
#include "Isometric Utils.h"
#include "Item Types.h"
#include "Items.h"
#include "message.h"
#include "Overhead.h"
#include "Rotting Corpses.h"
#include "Soldier Control.h"
#include "worldman.h"

// Using the item in hand on a place or a person: HandleItem's branches that are
// no attack: toolkit, gas can, jar, handcuffs, camera, items applied to others, blood bag, splint, can and string,
// remote trigger and X-ray detector, mines, bombs and tripwire, a blade at a place. One order for all of them,
// CMD_ITEM_USE "hand" (CoopWorldCmds.cpp); the host runs HandleItem. What it opens later for the merc (the bomb,
// trigger and corpse boxes) goes to the merc's player (CoopTrapBox.cpp). This file: which branch an item takes, and
// what the engine keeps in one global for one player:
// - Shift ("plant the next one too"): gfShiftBombPlant is set by every HandleItem and read after the walk, the
//   animation and the box. Kept per merc here (ShiftKeySet, ShiftKeyOf).
// - The last tripwire network (gubLastTripwire): per player (TripwireChosen, TripwireLast).
// - The lines an action prints after the walk ("could not apply ...") belong to the merc's player: MercLines, around
//   the pending action's run (Overhead.cpp).
// The state group "marks": handcuffed, X-rayed, diseases with their splints.

namespace coop
{
	static BOOLEAN					gfOrderShift = FALSE;	// host: the Shift key of the order HandleItem runs for
	static std::map<UINT32, BOOLEAN>	gShift;				// host: per merc (unique id), the Shift of its newest order
	static std::map<UINT8, UINT8>	gLastTripwire;			// host: per player, the box's last answer for a tripwire
	static SOLDIERTYPE				*gpLinesOf = NULL;		// host: whose pending action runs

	// HandleItem's branch for that item, in its order; NULL: an attack, a branch of its own kind, or nothing at all.
	const char *HandUseName( SOLDIERTYPE *pSoldier, UINT16 usItem, INT32 sTile, INT8 bLevel )
	{
		if ( usItem == NONE || usItem >= MAXITEMS || TileIsOutOfBounds( sTile ) )
			return NULL;
		UINT32 uiClass = Item[ usItem ].usItemClass;
		if ( uiClass == IC_GUN || uiClass == IC_THROWING_KNIFE || uiClass == IC_PUNCH || uiClass == IC_MEDKIT )
			return NULL;
		SoldierID	usThere = WhoIsThere2( sTile, bLevel );
		SOLDIERTYPE	*pThere = NULL;
		if ( usThere != NOBODY )
			pThere = usThere;
		SoldierID	usPerson = WhoIsThere2( sTile, pSoldier->pathing.bLevel );
		if ( ItemIsToolkit( usItem ) )
			return "toolkit";
		if ( ItemIsGascan( usItem ) )
			return "gas can";
		if ( ItemIsJar( usItem ) )
			return "jar";
		if ( gGameExternalOptions.fAllowPrisonerSystem && HasItemFlag( usItem, HANDCUFFS ) && pThere != NULL && pThere->bVisible >= 0 )
			return "handcuffs";
		if ( HasItemFlag( usItem, CAMERA ) )
			return "camera";
		if ( ItemCanBeAppliedToOthers( usItem ) && usPerson != NOBODY && usPerson->bVisible != 0 )
			return "apply to a person";
		if ( HasItemFlag( usItem, EMPTY_BLOOD_BAG ) )
			return "blood bag";
		if ( HasItemFlag( usItem, MEDICAL_SPLINT ) )
			return "splint";
		if ( ItemIsCanAndString( usItem ) )
			return "can and string";
		if ( Item[ usItem ].ubCursor == REMOTECURS )
			return "remote";
		if ( Item[ usItem ].ubCursor == BOMBCURS )
			return "bomb";
		if ( Item[ usItem ].ubCursor == INVALIDCURS && ( ItemIsTripwire( usItem ) ||
			HasAttachmentOfClass( &pSoldier->inv[ HANDPOS ], ( AC_DETONATOR | AC_REMOTEDET | AC_DEFUSE ) ) ) )
			return "bomb";
		if ( uiClass == IC_BLADE && pThere == NULL )
			return "blade at a place";
		return NULL;
	}

	// TRUE: an item that only fights (no branch above): what is refused about it is worth a line to the player.
	BOOLEAN HandItemFights( UINT16 usItem )
	{
		return usItem == NONE || ( Item[ usItem ].usItemClass & ( IC_GUN | IC_BLADE | IC_THROWING_KNIFE | IC_LAUNCHER | IC_THROWN | IC_PUNCH | IC_GRENADE ) ) != 0;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Shift, the last tripwire network

	void HandUseOrderShift( BOOLEAN fShift )
	{
		gfOrderShift = fShift;
	}

	void ShiftKeySet( SOLDIERTYPE *pSoldier, BOOLEAN &fShift )
	{
		if ( !IsActive() || !IsHost() || pSoldier == NULL )
			return;
		if ( HostRunsClientAttack() )
			fShift = gfOrderShift;		// the engine read this computer's key
		gShift[ pSoldier->uiUniqueSoldierIdValue ] = fShift;
	}

	void ShiftKeyOf( SOLDIERTYPE *pSoldier, BOOLEAN &fShift )
	{
		if ( !IsActive() || !IsHost() || pSoldier == NULL )
			return;
		std::map<UINT32, BOOLEAN>::iterator it = gShift.find( pSoldier->uiUniqueSoldierIdValue );
		fShift = it != gShift.end() ? it->second : FALSE;
	}

	void TripwireChosen( SOLDIERTYPE *pSoldier, UINT8 ubNetwork )
	{
		if ( IsActive() && IsHost() && pSoldier != NULL )
			gLastTripwire[ ControlOwnerOf( pSoldier ) ] = ubNetwork;
	}

	void TripwireLast( SOLDIERTYPE *pSoldier, UINT8 &ubNetwork )
	{
		if ( !IsActive() || !IsHost() || pSoldier == NULL )
			return;
		std::map<UINT8, UINT8>::iterator it = gLastTripwire.find( ControlOwnerOf( pSoldier ) );
		ubNetwork = it != gLastTripwire.end() ? it->second : 0;
	}

	void HandUseStop()
	{
		gShift.clear();
		gLastTripwire.clear();
		gfOrderShift = FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The lines of an action after the walk

	MercLines::MercLines( SOLDIERTYPE *pSoldier )
	{
		pOld = gpLinesOf;
		gpLinesOf = pSoldier != NULL && pSoldier->bTeam == OUR_TEAM && TrapMercIsClients( pSoldier ) ? pSoldier : NULL;
	}

	MercLines::~MercLines()
	{
		gpLinesOf = pOld;
	}

	// From ScreenMsgCaptured, no command running. TRUE: the line went to the merc's player, not shown here.
	BOOLEAN HandUseLine( UINT16 usColor, UINT8 ubPriority, const CHAR16 *pText )
	{
		if ( gpLinesOf == NULL || ubPriority == MSG_CHAT || !SessionIsConnected() )
			return FALSE;
		WorldBoxLineTo( ControlOwnerOf( gpLinesOf ), usColor, ubPriority, pText );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The state group "marks" (CoopGroups.cpp)

	void MarksFields( SOLDIERTYPE *pSoldier, GROUP_FIELDS &f )
	{
		BOOLEAN fXRayed = ( pSoldier->ubMiscSoldierFlags & SOLDIER_MISC_XRAYED ) != 0;
		GroupFieldAdd( f, "pow", ( pSoldier->usSoldierFlagMask & SOLDIER_POW ) ? 1 : 0, 1, 0 );
		GroupFieldAdd( f, "xrayed", fXRayed ? 1 : 0, 1, 0 );
		// Diseases: the player's mercs only (what their panels show and what a splint needs).
		BOOLEAN fOurs = pSoldier->bTeam == OUR_TEAM;
		for ( int i = 0; i < NUM_DISEASES; i++ )
			GroupFieldAdd( f, "disease", fOurs ? pSoldier->sDiseasePoints[i] : 0, 2, 0 );
		for ( int i = 0; i < NUM_DISEASES; i++ )
			GroupFieldAdd( f, "diseaseflag", fOurs ? (INT8)pSoldier->sDiseaseFlag[i] : 0, 1, 0 );
	}

	void MarksApply( SOLDIERTYPE *pSoldier, const GROUP_FIELDS &f, UINT32 uiSeq )
	{
		BOOLEAN fPow = f[0].iValue ? TRUE : FALSE;
		if ( fPow != ( ( pSoldier->usSoldierFlagMask & SOLDIER_POW ) != 0 ) )
			Log( "client: seq %u soldier %u %s", uiSeq, (UINT16)pSoldier->ubID, fPow ? "handcuffed" : "no longer handcuffed" );
		if ( fPow )
			pSoldier->usSoldierFlagMask |= SOLDIER_POW;
		else
			pSoldier->usSoldierFlagMask &= ~SOLDIER_POW;
		if ( f[1].iValue )
			pSoldier->ubMiscSoldierFlags |= SOLDIER_MISC_XRAYED;
		else
			pSoldier->ubMiscSoldierFlags &= ~SOLDIER_MISC_XRAYED;
		if ( pSoldier->bTeam != OUR_TEAM )
			return;
		for ( int i = 0; i < NUM_DISEASES; i++ )
		{
			pSoldier->sDiseasePoints[i] = (INT16)f[ 2 + i ].iValue;
			pSoldier->sDiseaseFlag[i] = (UINT8)f[ 2 + NUM_DISEASES + i ].iValue;
		}
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL1 );
	}
}
