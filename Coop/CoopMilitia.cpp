#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>

#include "types.h"
#include "ai.h"
#include "AIInternals.h"
#include "Animation Control.h"
#include "GameSettings.h"
#include "gameloop.h"
#include "Handle UI.h"
#include "Interface.h"
#include "Isometric Utils.h"
#include "Map Information.h"
#include "Map Screen Interface.h"
#include "Militia Control.h"
#include "opplist.h"
#include "Overhead.h"
#include "Points.h"
#include "screenids.h"
#include "Soldier Add.h"
#include "Soldier Control.h"
#include "Soldier Create.h"
#include "Soldier macros.h"
#include "strategic.h"
#include "worlddef.h"

// Orders to militia in tactical (first part).
//
// The engine: a talk click on a militia soldier (HandleTalkInitFor, PlayerSoldierStartTalking) faces the two and opens
// the order menu for the selected merc; its lines act on the soldier (pTMilitiaSoldier) or on all militia; "move to"
// stops the soldier and gives a cursor whose click names the place (HandleRadioCursorClick).
//
// Co-op: a client's talk click is CMD_TALK START as before; where the host's engine would open the menu, it tells the
// merc's player to (TALK MENU, CoopTalk.cpp). The menu and the cursor are that player's own; the line chosen, and the
// place, go to the host as CMD_MILITIA_ORDER. There the menu's own code runs as if that merc were selected
// (MilitiaControlOrder, HandleRadioCursorClick), with its checks (radio or a line of sight). The militia's walks and
// stances come back as every soldier's do. Any player may order militia: the last order counts.

extern SOLDIERTYPE	*pTMilitiaSoldier;		// Soldier Control.cpp
extern BOOLEAN		fShowMilitiaControlMenu;
extern INT32		giAssignHighLine;
void MilitiaControlOrder( INT32 iValue, INT32 iReason );		// Militia Control.cpp

namespace coop
{
	#define MILITIA_MOVE_HERE	MAX_MILCON_STRING_COUNT		// after the menu's lines: the place of "move to"

	static BOOLEAN	gfRunning = FALSE;		// host: a client's order runs

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL ? WideToUtf8( pSoldier->GetName() ) : std::string( "?" );
	}

	static const char *OrderName( UINT8 ubOrder )
	{
		static const char *aNames[] = { "attack", "hold", "retreat", "come to me", "get down", "crouch", "take cover", "move to",
			"all attack", "all hold", "all retreat", "all come to me", "all spread", "all get down", "all crouch", "all take cover" };
		return ubOrder < sizeof(aNames) / sizeof(aNames[0]) ? aNames[ ubOrder ] : ubOrder == MILITIA_MOVE_HERE ? "move here" : "?";
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// As if that merc were selected (host, a client's merc)

	ActsAsSelected::ActsAsSelected( SOLDIERTYPE *pSoldier )
	{
		fOn = TrapMercIsClients( pSoldier );
		usMerc = fOn ? (UINT16)pSoldier->ubID : (UINT16)NOBODY;
		usOld = (UINT16)gusSelectedSoldier;
		if ( fOn )
			gusSelectedSoldier = pSoldier->ubID;
	}

	ActsAsSelected::~ActsAsSelected()
	{
		if ( fOn && (UINT16)gusSelectedSoldier == usMerc )		// else the engine selected somebody
			gusSelectedSoldier = (SoldierID)usOld;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void Send( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pMilitia, UINT8 ubOrder, INT32 sTile )
	{
		if ( SyncHoldsCommand( "CMD_MILITIA_ORDER" ) )
			return;
		CoopWriter msg( COOP_MSG_CMD_MILITIA_ORDER, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U16( pMilitia->ubID );
		msg.U32( pMilitia->uiUniqueSoldierIdValue );
		msg.U8( ubOrder );
		msg.U32( (UINT32)sTile );
		msg.U8( (UINT8)gsInterfaceLevel );
		SendToHost( msg );
		Log( "client: CMD_MILITIA_ORDER soldier %u (%s) to soldier %u: %s, tile %d", (UINT16)pSoldier->ubID, Name( pSoldier ).c_str(),
			(UINT16)pMilitia->ubID, OrderName( ubOrder ), sTile );
	}

	static BOOLEAN ClientOrders( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pMilitia )
	{
		return IsClient() && ControlHooksOn() && !ControlIsApplying() && pSoldier != NULL && pMilitia != NULL;
	}

	BOOLEAN UIMilitiaOrder( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pMilitia, INT32 iOrder, BOOLEAN fCanCommunicate, BOOLEAN fAllowSectorOrder )
	{
		if ( !ClientOrders( pSoldier, pMilitia ) || iOrder < 0 || iOrder >= MILCON_MENU_CANCEL )
			return FALSE;
		// A line the engine would not run now (shaded): nothing, the menu stays.
		if ( iOrder == MILCON_MENU_MOVE_TO ? ControlInTurnBasedCombat() : iOrder < MILCON_MENU_ALL_ATTACK ? !fCanCommunicate : !fAllowSectorOrder )
		{
			Log( "client: militia order %d not possible now (sight or radio %d, all %d): the menu stays", iOrder, fCanCommunicate, fAllowSectorOrder );
			return FALSE;
		}
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier );
			return TRUE;
		}
		Send( pSoldier, pMilitia, (UINT8)iOrder, NOWHERE );
		if ( iOrder == MILCON_MENU_MOVE_TO )
			guiPendingOverrideEvent = R_CHANGE_TO_RADIO;		// the cursor is mine
		return TRUE;
	}

	BOOLEAN UIMilitiaMove( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pMilitia, INT32 sTile )
	{
		if ( !ClientOrders( pSoldier, pMilitia ) )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier );
			return TRUE;
		}
		Send( pSoldier, pMilitia, MILITIA_MOVE_HERE, sTile );
		BeginMultiPurposeLocator( sTile, (INT8)gsInterfaceLevel, FALSE );
		return TRUE;
	}

	BOOLEAN MilitiaOrderIsClients()
	{
		return gfRunning;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	BOOLEAN MilitiaHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT16	usMilitia = msg.U16();
		UINT32	uiMilitia = msg.U32();
		UINT8	ubOrder = msg.U8();
		INT32	sTile = (INT32)msg.U32();
		INT8	bLevel = (INT8)msg.U8();
		if ( !msg.OK() || usMilitia >= TOTAL_SOLDIERS || ( ubOrder >= MILCON_MENU_CANCEL && ubOrder != MILITIA_MOVE_HERE ) ||
			bLevel < 0 || bLevel > 1 || ( ubOrder == MILITIA_MOVE_HERE && TileIsOutOfBounds( sTile ) ) )
		{
			Log( "host: bad CMD_MILITIA_ORDER from player %u (order %u, soldier %u, tile %d)", ubPlayer, ubOrder, usMilitia, sTile );
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_MILITIA_ORDER", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		SOLDIERTYPE *pMilitia = WorldSoldier( usMilitia, uiMilitia );
		Log( "host: CMD_MILITIA_ORDER seq %u from player %u: soldier %u (%s) to soldier %u: %s, tile %d, ap %d", msg.Seq(), ubPlayer, usID,
			Name( pSoldier ).c_str(), usMilitia, OrderName( ubOrder ), sTile, pSoldier->bActionPoints );
		if ( pMilitia == NULL || !pMilitia->bActive || !pMilitia->bInSector || pMilitia->bTeam != MILITIA_TEAM || pMilitia->bSide != pSoldier->bSide ||
			!gGameExternalOptions.fAllowTacticalMilitiaCommand )
		{
			sWhy = "That militia soldier is not there any more.";
			return FALSE;
		}
		const char *pMode = ControlModeRefusal( ubTurnBased );
		if ( pMode != NULL )
		{
			sWhy = pMode;
			return FALSE;
		}
		sWhy = ControlTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;

		SOLDIERTYPE	*pOldMilitia = pTMilitiaSoldier;
		BOOLEAN		fOldMenu = fShowMilitiaControlMenu;
		INT32		iOldLine = giAssignHighLine;
		INT16		sOldLevel = gsInterfaceLevel;
		UINT32		uiOldOverride = guiPendingOverrideEvent;
		BOOLEAN		fDone = FALSE;
		pTMilitiaSoldier = pMilitia;
		gsInterfaceLevel = bLevel;
		gfRunning = TRUE;
		ControlApplying( 1 );
		{
			ActsAsSelected selected( pSoldier );
			if ( ubOrder == MILITIA_MOVE_HERE )
			{
				// Its points went with the menu's line. HandleRadioCursorClick's own test, for the answer.
				BOOLEAN	fClimb = FALSE;
				INT32	sClimb = NOWHERE;
				if ( pMilitia->stats.bLife >= OKLIFE && EstimatePathCostToLocation( pMilitia, sTile, bLevel, FALSE, &fClimb, &sClimb ) > 0 )
				{
					UINT32 uiEvent = 0;
					HandleRadioCursorClick( sTile, &uiEvent );
					fDone = TRUE;
				}
				else
					sWhy = "The militia cannot get there.";
			}
			else if ( EnoughPoints( pSoldier, APBPConstants[ AP_TALK ], 0, TRUE ) )		// the talk click checked them
			{
				fShowMilitiaControlMenu = TRUE;		// an order that ran closes the menu
				MilitiaControlOrder( ubOrder, MSYS_CALLBACK_REASON_LBUTTON_UP );
				fDone = !fShowMilitiaControlMenu;
				if ( !fDone )
					sWhy = Name( pSoldier ) + " cannot reach the militia (no radio, not in sight).";
			}
		}
		ControlApplying( -1 );
		gfRunning = FALSE;
		guiPendingOverrideEvent = uiOldOverride;
		gsInterfaceLevel = sOldLevel;
		giAssignHighLine = iOldLine;
		fShowMilitiaControlMenu = fOldMenu;
		pTMilitiaSoldier = pOldMilitia;
		Log( "host: CMD_MILITIA_ORDER soldier %u %s: %s, orders %d, attitude %d, final %d, ap %d", usMilitia, fDone ? "run" : "refused",
			OrderName( ubOrder ), pMilitia->aiData.bOrders, pMilitia->aiData.bAttitude, pMilitia->pathing.sFinalDestination, pSoldier->bActionPoints );
		return fDone;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids: "/militiaman <x> <y>" (host): a regular militia soldier on that tile, standing still, not in the strategic
	// count. "/order <merc> <soldier id> <line number> [<x> <y>]": a line of the menu (Map Screen Interface.h), or with a
	// tile the click of "move to".

	static void HostPlaceMilitia( INT32 sGridNo )
	{
		if ( !IsLocationSittable( sGridNo, 0 ) )
			return ShowStatus( "/militiaman: no room there." );
		SOLDIERTYPE *pSoldier = TacticalCreateMilitia( SOLDIER_CLASS_REG_MILITIA, gWorldSectorX, gWorldSectorY );
		if ( pSoldier == NULL )
			return ShowStatus( "/militiaman: no free soldier slot." );
		pSoldier->aiData.bOrders = STATIONARY;
		pSoldier->ubStrategicInsertionCode = INSERTION_CODE_GRIDNO;
		pSoldier->usStrategicInsertionData = sGridNo;
		UpdateMercInSector( pSoldier, gWorldSectorX, gWorldSectorY, gbWorldSectorZ );
		AllTeamsLookForAll( NO_INTERRUPTS );
		ShowStatus( "Militia soldier %u placed at %d,%d.", (UINT32)(UINT16)pSoldier->ubID, pSoldier->sGridNo % WORLD_COLS, pSoldier->sGridNo / WORLD_COLS );
	}

	BOOLEAN MilitiaChatCommand( const std::string &sText )
	{
		int iX = -1, iY = -1;
		if ( sText.compare( 0, 12, "/militiaman " ) == 0 )
		{
			if ( !IsHost() || !gfWorldLoaded || sscanf( sText.c_str() + 12, "%d %d", &iX, &iY ) != 2 || iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS )
				ShowStatus( "Usage (host): /militiaman <x> <y>" );
			else
				HostPlaceMilitia( iY * WORLD_COLS + iX );
			return TRUE;
		}
		if ( sText.compare( 0, 7, "/order " ) != 0 )
			return FALSE;
		char	zWho[64] = "";
		int		iTarget = -1, iOrder = -1;
		int		iArgs = sscanf( sText.c_str() + 7, "%63s %d %d %d %d", zWho, &iTarget, &iOrder, &iX, &iY );
		SOLDIERTYPE *pSoldier = NULL;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			if ( id->bActive && id->bInSector && !_stricmp( Name( id ).c_str(), zWho ) )
				pSoldier = id;
		SOLDIERTYPE *pMilitia = iTarget >= 0 && iTarget < TOTAL_SOLDIERS ? MercPtrs[ iTarget ] : NULL;
		if ( iArgs < 3 || pSoldier == NULL || pMilitia == NULL || !pMilitia->bActive || pMilitia->bTeam != MILITIA_TEAM || iOrder < 0 || iOrder >= MILCON_MENU_CANCEL )
		{
			ShowStatus( "Usage: /order <merc> <militia soldier id> <line 0-15> [<x> <y>]" );
			return TRUE;
		}
		pTMilitiaSoldier = pMilitia;
		SoldierID old = gusSelectedSoldier;
		gusSelectedSoldier = pSoldier->ubID;
		if ( iArgs == 5 )
		{
			UINT32 uiEvent = 0;
			HandleRadioCursorClick( iY * WORLD_COLS + iX, &uiEvent );
		}
		else
			MilitiaControlOrder( iOrder, MSYS_CALLBACK_REASON_LBUTTON_UP );
		gusSelectedSoldier = old;
		ShowStatus( "/order: %s to soldier %d: %s.", Name( pSoldier ).c_str(), iTarget, iArgs == 5 ? "move here" : OrderName( (UINT8)iOrder ) );
		return TRUE;
	}
}
