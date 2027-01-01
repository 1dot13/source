#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "GameSettings.h"
#include "Handle UI.h"
#include "Interface.h"
#include "Item Types.h"
#include "Items.h"
#include "Map Information.h"
#include "opplist.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Sound Control.h"
#include "TeamTurns.h"

// Co-op interrupts.
// Only the improved interrupt system (IIS) is supported.
//
// Options (host): co-op does not run with IIS off or with ALLOW_INSTANT_INTERRUPTS_ON_SPOTTING on (that brings back
// the old system's selected-merc rule, StandardInterruptConditionsMet). Checked when the host opens co-op and every
// frame while a game is loaded (a load brings the save's feature flags): co-op closes then, with the reason.
//
// Pending interrupt per soldier (host): the engine keeps one pending type for everyone
// (gTacticalStatus.ubInterruptPending, DeductPoints) and resolves it for whichever soldier calls
// ResolvePendingInterrupt next; its UNDEFINED type (stance, turn, doors, ...) for the selected soldier only
// (ExecuteOverhead). With several players acting at once that is the wrong soldier. Here the type is kept per
// soldier: DeductPoints records it, ResolvePendingInterrupt runs with that soldier's own type in the global, the
// UNDEFINED check takes the player merc that has one. The engine's resets of the flag clear the table. Outside these
// calls the global holds "some soldier has one" (a reader: the turncoat radio skill, CanUseSkill).
//
// Other walkers (host): an interrupt stops only the soldier that caused it (StartInterrupt). While another team
// acts in turn-based combat, a player merc that still walks is stopped at its next tile by the engine's own stop
// for interrupts (HandleAtNewGridNo). It does not walk on afterwards (single player's rule).
//
// Several players in one interrupt: the engine needs nothing (one player team). Each player acts with their own
// mercs the interrupt freed (bMoved FALSE); the end-turn vote counts only those players (CoopCombat.cpp). The client
// gets the out-of-turn list in COMBAT, so its UI greys out mercs that may not act (OK_INTERRUPT_MERC). On both sides:
// a new players' interrupt shows "Interrupt for Wolf (Ann), Vinny (Ben).", selects one's own first freed merc and
// moves to the interrupted soldier (client); a side with no freed merc keeps its UI locked until it ends.

extern SoldierID gubLastInterruptedGuy;

namespace coop
{
	static UINT8		gubPending[ TOTAL_SOLDIERS ];	// host: pending interrupt type per soldier
	static BOOLEAN		gfPendingOn = FALSE;			// host: the table is in use
	static BOOLEAN		gfInResolve = FALSE;			// host: inside our own call of ResolvePendingInterrupt
	static BOOLEAN		gfHostLocked = FALSE;			// host: our UI lock for an interrupt without a merc of ours
	static std::vector<UINT16>	gLastList;				// the out-of-turn list last seen (host) or applied (client)

	static std::string MercName( SOLDIERTYPE *pSoldier )
	{
		if ( pSoldier->ubProfile != NO_PROFILE )
			return WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname );
		return "soldier " + std::to_string( (UINT32)(UINT16)pSoldier->ubID );
	}

	// "" when the options allow co-op, else the reason.
	std::string InterruptOptionsProblem()
	{
		if ( !UsingImprovedInterruptSystem() )
			return "Co-op needs the improved interrupt system (a new-game option of this save).";
		if ( gGameExternalOptions.fAllowInstantInterruptsOnSight )
			return "Co-op needs ALLOW_INSTANT_INTERRUPTS_ON_SPOTTING = FALSE (Ja2_Options.ini).";
		return "";
	}

	static BOOLEAN PendingOn()
	{
		return IsHost() && SessionIsConnected();
	}

	// Host: the table in use from now on. A type pending from before co-op belongs to nobody known: dropped (not when
	// DeductPoints starts it: the global then holds the type it has just set, recorded next).
	static void PendingStart( BOOLEAN fFromSet )
	{
		if ( gfPendingOn )
			return;
		memset( gubPending, DISABLED_INTERRUPT, sizeof( gubPending ) );
		if ( !fFromSet && gTacticalStatus.ubInterruptPending != DISABLED_INTERRUPT )
		{
			Log( "host: interrupt pending from before co-op (type %u) dropped", gTacticalStatus.ubInterruptPending );
			gTacticalStatus.ubInterruptPending = DISABLED_INTERRUPT;
		}
		gfPendingOn = TRUE;
	}

	// The global between our calls: the first pending type of anyone, or none.
	static void PendingSummary()
	{
		UINT8 ubAny = DISABLED_INTERRUPT;
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS && ubAny == DISABLED_INTERRUPT; i++ )
			ubAny = gubPending[i];
		gTacticalStatus.ubInterruptPending = ubAny;
	}

	void InterruptPendingSet( SOLDIERTYPE *pSoldier, UINT8 ubType )
	{
		if ( !PendingOn() || pSoldier == NULL || pSoldier->ubID >= TOTAL_SOLDIERS )
			return;
		PendingStart( TRUE );
		gubPending[ pSoldier->ubID ] = ubType;
		PendingSummary();
	}

	void InterruptPendingCleared()
	{
		if ( !gfPendingOn )
			return;
		memset( gubPending, DISABLED_INTERRUPT, sizeof( gubPending ) );
		gTacticalStatus.ubInterruptPending = DISABLED_INTERRUPT;
	}

	INT8 InterruptResolve( SOLDIERTYPE *pSoldier, UINT8 ubType )
	{
		if ( gfInResolve || !PendingOn() || pSoldier == NULL || pSoldier->ubID >= TOTAL_SOLDIERS )
			return -1;
		PendingStart( FALSE );
		// Its first branch clears the flag and the list outside turn-based combat: the whole table too.
		if ( !( gTacticalStatus.uiFlags & TURNBASED ) || !( gTacticalStatus.uiFlags & INCOMBAT ) )
		{
			memset( gubPending, DISABLED_INTERRUPT, sizeof( gubPending ) );
			return -1;
		}

		UINT8 ubOwn = gubPending[ pSoldier->ubID ];
		gTacticalStatus.ubInterruptPending = ubOwn;
		gfInResolve = TRUE;
		BOOLEAN fActs = gTacticalStatus.ubCurrentTeam == pSoldier->bTeam;		// before: an interrupt switches the team
		BOOLEAN fStarted = ResolvePendingInterrupt( pSoldier, ubType );
		gfInResolve = FALSE;
		// Not started: the engine either kept the type or cleared it (nobody reached the reaction time).
		gubPending[ pSoldier->ubID ] = fStarted ? (UINT8)DISABLED_INTERRUPT : gTacticalStatus.ubInterruptPending;
		// Logged when the engine looked for interrupters (its team acts; the UNDEFINED check repeats every frame
		// in another team's turn, as in single player, the type kept).
		if ( ubOwn != DISABLED_INTERRUPT && ubOwn != UNTRIGGERED_INTERRUPT && ( ubOwn == ubType || ubType == INSTANT_INTERRUPT ) && fActs )
			Log( "host: interrupt check for %s (%u), type %u: %s", MercName( pSoldier ).c_str(), (UINT16)pSoldier->ubID, ubType,
				fStarted ? "interrupted" : "nobody" );
		PendingSummary();
		return fStarted ? 1 : 0;
	}

	BOOLEAN InterruptUndefinedSoldier( SOLDIERTYPE **ppSoldier, UINT16 usSelected )
	{
		if ( !PendingOn() )
			return GetSoldier( ppSoldier, usSelected );
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			if ( gubPending[ (UINT16)id ] == UNDEFINED_INTERRUPT && MercPtrs[ (UINT16)id ] != NULL )
			{
				*ppSoldier = MercPtrs[ (UINT16)id ];
				return TRUE;
			}
		}
		return FALSE;
	}

	BOOLEAN InterruptHaltsWalker( SOLDIERTYPE *pSoldier )
	{
		if ( !IsHost() || !SessionIsConnected() || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM )
			return FALSE;
		if ( !( gTacticalStatus.uiFlags & TURNBASED ) || !( gTacticalStatus.uiFlags & INCOMBAT ) ||
			gTacticalStatus.ubCurrentTeam == OUR_TEAM )
			return FALSE;
		if ( !( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) || pSoldier->flags.fNoAPToFinishMove ||
			gTacticalStatus.fInterruptOccurred || pSoldier->sGridNo == pSoldier->pathing.sFinalDestination )
			return FALSE;
		Log( "host: %s (%u) stopped at %d: team %u acts (interrupt)", MercName( pSoldier ).c_str(), (UINT16)pSoldier->ubID,
			pSoldier->sGridNo, gTacticalStatus.ubCurrentTeam );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	static BOOLEAN Freed( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector && pSoldier->stats.bLife >= OKLIFE &&
			!pSoldier->bCollapsed && !pSoldier->aiData.bMoved;
	}

	static BOOLEAN PlayersInterrupt()
	{
		return ( gTacticalStatus.uiFlags & TURNBASED ) && ( gTacticalStatus.uiFlags & INCOMBAT ) &&
			gTacticalStatus.ubCurrentTeam == OUR_TEAM && gubOutOfTurnPersons > 0;
	}

	// My first freed merc, top of the list first (the engine starts with LATEST_INTERRUPT_GUY), or NULL.
	static SOLDIERTYPE *MyFirstFreed()
	{
		for ( UINT16 i = gubOutOfTurnPersons; i >= 1 && i < MAXMERCS; i-- )
		{
			UINT16 usID = gubOutOfTurnOrder[i];
			SOLDIERTYPE *pSoldier = usID < TOTAL_SOLDIERS ? MercPtrs[ usID ] : NULL;
			if ( pSoldier != NULL && pSoldier->bTeam == OUR_TEAM && Freed( pSoldier ) && ControlOwnerOf( pSoldier ) == LocalPlayerID() )
				return pSoldier;
		}
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( Freed( pSoldier ) && ControlOwnerOf( pSoldier ) == LocalPlayerID() )
				return pSoldier;
		}
		return NULL;
	}

	// A players' interrupt in which I have no merc: my UI stays locked.
	BOOLEAN InterruptLocksMe()
	{
		return PlayersInterrupt() && MyFirstFreed() == NULL;
	}

	static std::vector<UINT16> CurrentList()
	{
		std::vector<UINT16> list;
		for ( UINT16 i = 1; i <= gubOutOfTurnPersons && i < MAXMERCS; i++ )
			list.push_back( gubOutOfTurnOrder[i] );
		return list;
	}

	// Both sides, when the out-of-turn list changed: a new players' interrupt is shown (line, selection, locator).
	static void ShowInterrupt()
	{
		std::string sLine, sWaitFor;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( !Freed( pSoldier ) )
				continue;
			std::string sPlayer = PlayerName( ControlOwnerOf( pSoldier ) );
			sLine += ( sLine.empty() ? "" : ", " ) + MercName( pSoldier ) + " (" + sPlayer + ")";
			if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() && sWaitFor.find( sPlayer ) == std::string::npos )
				sWaitFor += ( sWaitFor.empty() ? "" : ", " ) + sPlayer;
		}
		Log( "%s: players' interrupt: %s; interrupted %u", IsHost() ? "host" : "client", sLine.c_str(), (UINT16)gubLastInterruptedGuy );
		ShowStatus( "Interrupt for %s.", sLine.c_str() );

		SOLDIERTYPE *pMine = MyFirstFreed();
		if ( pMine == NULL )
		{
			ShowStatus( "Interrupt: %s acts.", sWaitFor.c_str() );
			return;
		}
		if ( gusSelectedSoldier != pMine->ubID && !Freed( gusSelectedSoldier < TOTAL_SOLDIERS ? MercPtrs[ (UINT16)gusSelectedSoldier ] : NULL ) )
			SelectSoldier( pMine->ubID, FALSE, TRUE );
		if ( gusSelectedSoldier < TOTAL_SOLDIERS && MercPtrs[ (UINT16)gusSelectedSoldier ] != NULL )
			Log( "%s: interrupt: selected %s (%u)", IsHost() ? "host" : "client", MercName( MercPtrs[ (UINT16)gusSelectedSoldier ] ).c_str(),
				(UINT16)gusSelectedSoldier );
		if ( IsClient() )
		{
			// What StartInterrupt does on the host for its own UI.
			if ( (UINT16)gubLastInterruptedGuy < TOTAL_SOLDIERS )
				SlideTo( gubLastInterruptedGuy, SETLOCATOR );
			fInterfacePanelDirty = DIRTYLEVEL2;
			PlayJA2Sample( ENDTURN_1, RATE_11025, MIDVOLUME, 1, MIDDLEPAN );
		}
	}

	void InterruptListApplied()
	{
		std::vector<UINT16> list = CurrentList();
		if ( list == gLastList )
			return;
		gLastList = list;
		if ( PlayersInterrupt() )
			ShowInterrupt();
	}

	// Host, every frame.
	void InterruptUpdate()
	{
		if ( !IsHost() )
			return;

		if ( gfWorldLoaded )
		{
			std::string sWhy = InterruptOptionsProblem();
			if ( !sWhy.empty() )
			{
				Log( "host: %s", sWhy.c_str() );
				SessionClose( sWhy.c_str() );
				ShowStatus( "Co-op is closed: %s", sWhy.c_str() );
				return;
			}
		}
		if ( !SessionIsConnected() || ClientPlayerIDs().empty() )
			return;

		InterruptListApplied();

		BOOLEAN fLock = InterruptLocksMe();
		if ( fLock && !gfHostLocked )
		{
			gfHostLocked = TRUE;
			guiPendingOverrideEvent = LU_BEGINUILOCK;
			Log( "host: UI locked (players' interrupt without a merc of mine)" );
		}
		else if ( !fLock && gfHostLocked )
		{
			gfHostLocked = FALSE;
			// Back to the players' turn: unlock. Another team's turn: the engine's own lock stays.
			if ( ( gTacticalStatus.uiFlags & TURNBASED ) && ( gTacticalStatus.uiFlags & INCOMBAT ) &&
				gTacticalStatus.ubCurrentTeam == OUR_TEAM )
				guiPendingOverrideEvent = LU_ENDUILOCK;
			Log( "host: UI lock of the interrupt ended" );
		}
	}

	// A soldier in the sector by merc nickname, soldier id, or "enemy" (the first enemy alive); NULL: none.
	static SOLDIERTYPE *ChatSoldier( const char *pArg )
	{
		int iID = -1;
		if ( !strcmp( pArg, "enemy" ) )
		{
			for ( SoldierID id = gTacticalStatus.Team[ ENEMY_TEAM ].bFirstID; id <= gTacticalStatus.Team[ ENEMY_TEAM ].bLastID && iID < 0; ++id )
			{
				SOLDIERTYPE *pSoldier = id;
				if ( pSoldier->bActive && pSoldier->bInSector && pSoldier->stats.bLife >= OKLIFE )
					iID = (UINT16)id;
			}
		}
		else if ( sscanf( pArg, "%d", &iID ) != 1 )
		{
			for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			{
				SOLDIERTYPE *pSoldier = id;
				if ( pSoldier->bActive && pSoldier->ubProfile != NO_PROFILE &&
					_stricmp( WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ).c_str(), pArg ) == 0 )
					iID = (UINT16)id;
			}
		}
		if ( iID < 0 || iID >= TOTAL_SOLDIERS || MercPtrs[ iID ] == NULL || !MercPtrs[ iID ]->bActive || !MercPtrs[ iID ]->bInSector )
			return NULL;
		return MercPtrs[ iID ];
	}

	// Host aid "/face <soldier> <target>": the first turns to the second at once (as "/enemy roof" sets a facing) and
	// looks (HandleSight, no interrupt). For the interrupt test: whether a placed enemy sees the mercs otherwise depends
	// on its random facing (it only heard Vinny, and IIS ignores hearing for a walk 3+ tiles away).
	static void ChatFace( const char *pArgs )
	{
		char zWho[64], zTarget[64];
		if ( sscanf( pArgs, "%63s %63s", zWho, zTarget ) != 2 || !gfWorldLoaded )
			return ShowStatus( "Usage: /face <merc|soldier id|enemy> <merc|soldier id|enemy>" );
		SOLDIERTYPE *pWho = ChatSoldier( zWho ), *pTarget = ChatSoldier( zTarget );
		if ( pWho == NULL || pTarget == NULL || pWho == pTarget )
			return ShowStatus( "/face: no such soldier here." );
		UINT8 ubDir = (UINT8)GetDirectionToGridNoFromGridNo( pWho->sGridNo, pTarget->sGridNo );
		pWho->EVENT_SetSoldierDirection( ubDir );
		pWho->EVENT_SetSoldierDesiredDirection( ubDir );
		HandleSight( pWho, SIGHT_LOOK );
		Log( "host: /face %s (%u) to %s (%u): dir %u, sees it: %d", MercName( pWho ).c_str(), (UINT16)pWho->ubID,
			MercName( pTarget ).c_str(), (UINT16)pTarget->ubID, ubDir, pWho->aiData.bOppList[ (UINT16)pTarget->ubID ] );
		ShowStatus( "/face: %s faces %s (sight %d).", MercName( pWho ).c_str(), MercName( pTarget ).c_str(),
			pWho->aiData.bOppList[ (UINT16)pTarget->ubID ] );
	}

	// Host aid "/disarm <soldier>": every weapon and explosive of that soldier is deleted (the slots go to the clients as
	// usual, SLOT). For the interrupt test: unarmed it still sees, walks and spends AP.
	static void ChatDisarm( const char *pArgs )
	{
		char zWho[64];
		SOLDIERTYPE *pWho = sscanf( pArgs, "%63s", zWho ) == 1 && gfWorldLoaded ? ChatSoldier( zWho ) : NULL;
		if ( pWho == NULL )
			return ShowStatus( "Usage: /disarm <merc|soldier id|enemy>" );
		UINT32 uiDeleted = 0;
		for ( UINT32 i = 0; i < pWho->inv.size(); i++ )
		{
			UINT16 usItem = pWho->inv[i].usItem;
			if ( usItem != NOTHING && ( Item[ usItem ].usItemClass & ( IC_WEAPON | IC_EXPLOSV | IC_THROWN ) ) )
			{
				DeleteObj( &pWho->inv[i] );
				uiDeleted++;
			}
		}
		DirtyMercPanelInterface( pWho, DIRTYLEVEL2 );
		Log( "host: /disarm %s (%u): %u items deleted", MercName( pWho ).c_str(), (UINT16)pWho->ubID, uiDeleted );
		ShowStatus( "/disarm: %s, %u items deleted.", MercName( pWho ).c_str(), uiDeleted );
	}

	// Host aid "/intcount <merc|soldier id|enemy> <merc|soldier id|enemy>": fills the interrupt counter of the first
	// for the second, so the engine's own path (DeductPoints, ResolvePendingInterrupt) starts an interrupt at the
	// target's next action that costs AP, provided the first sees it (or heard it, for an attack or within 2 tiles) and
	// has 4 AP. A test aid: interrupts otherwise depend on AP spent, agility and injuries.
	BOOLEAN InterruptChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 8, "/disarm " ) == 0 )
		{
			if ( !IsHost() )
				ShowStatus( "/disarm: host only (test aid)." );
			else
				ChatDisarm( sText.c_str() + 8 );
			return TRUE;
		}
		if ( sText.compare( 0, 6, "/face " ) == 0 )
		{
			if ( !IsHost() )
				ShowStatus( "/face: host only (test aid)." );
			else
				ChatFace( sText.c_str() + 6 );
			return TRUE;
		}
		if ( sText.compare( 0, 10, "/intcount " ) != 0 )
			return FALSE;
		if ( !IsHost() )
			return ShowStatus( "/intcount: host only (test aid)." ), TRUE;

		char zWho[64], zTarget[64];
		if ( sscanf( sText.c_str() + 10, "%63s %63s", zWho, zTarget ) != 2 || !gfWorldLoaded )
			return ShowStatus( "Usage: /intcount <merc|soldier id|enemy> <merc|soldier id|enemy>" ), TRUE;
		SOLDIERTYPE *pWho = ChatSoldier( zWho ), *pTarget = ChatSoldier( zTarget );
		if ( pWho == NULL || pTarget == NULL || pWho == pTarget )
			return ShowStatus( "/intcount: no such soldier here." ), TRUE;

		// 200: above any reaction time (25 base, at most ~4x with penalties), room below 255 for one more action.
		UINT16 usTarget = (UINT16)pTarget->ubID;
		pWho->aiData.ubInterruptCounter[ usTarget ] = 200;
		Log( "host: /intcount %s (%u) for soldier %u: counter 200, sees it: %d, ap %d", MercName( pWho ).c_str(), (UINT16)pWho->ubID,
			usTarget, pWho->aiData.bOppList[ usTarget ], pWho->bActionPoints );
		ShowStatus( "/intcount: %s interrupts %s at its next action (sight %d, ap %d).", MercName( pWho ).c_str(),
			MercName( pTarget ).c_str(), pWho->aiData.bOppList[ usTarget ], pWho->bActionPoints );
		return TRUE;
	}

	void InterruptStop()
	{
		gfPendingOn = FALSE;
		gfInResolve = FALSE;
		gfHostLocked = FALSE;
		gLastList.clear();
	}
}
