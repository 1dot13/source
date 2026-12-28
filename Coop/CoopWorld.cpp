#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "Campaign Types.h"
#include "Game Clock.h"
#include "Isometric Utils.h"
#include "LOS.h"
#include "jascreens.h"
#include "Map Information.h"
#include "opplist.h"
#include "Overhead.h"
#include "Queen Command.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Create.h"
#include "strategic.h"
#include "strategicmap.h"
#include "Strategic Movement.h"
#include "Strategic Pathing.h"

#include "Text.h"
#include "message.h"
#include "Font Control.h"
#include "Handle UI.h"
#include "Fade Screen.h"
#include "FileMan.h"
#include "GameSettings.h"
#include "Options Screen.h"
#include "SaveLoadGame.h"
#include "SaveLoadScreen.h"

void EscapeUILock();		// Tactical/Handle UI.cpp
extern INT32	gbSelectedSaveLocation;		// Ja2/SaveLoadScreen.cpp (no header)
extern UINT16	VAL_SLOT_START;
extern BOOLEAN	gfStartedFadingOut;
extern BOOLEAN	gfDoingQuickLoad;
UINT16 NumCapableEnemyInSector();		// Tactical/Overhead.cpp (Overhead.h declares it for UB only)
#include "worldman.h"
#include "renderworld.h"
#include "Soldier Find.h"


// The host runs the game logic; a client shows the host's results.
//
// Gates: while a client is in the host's game, the engine's AI, sight, noise, per-tile logic (mines, quests,
// interrupts), the clock and real-time "turn", NPC and custom timers and UB's strategic AI return at once on the
// client (hooks call ClientSkipsHostLogic / AtNewGridNo). Animation, paths and the UI still run there.
//
// Results, host -> clients (all with the host's sequence number, kept and replayed after a sync like MOVE):
// - TILE: a soldier reached a tile. Applied on a client at the host's tactical time of it (CoopPlayback.cpp), so
//   the client's soldier should reach the tile at the same tactical time. The difference sets its walk pace (below).
//   A client whose soldier is more than PACE_SNAP_TILES off puts it there and, if the host's soldier walks on,
//   plots to its destination again.
// - Pace: per walking soldier the client keeps the tactical time its soldier reached each tile and
//   the host's (from TILE); for a tile in both, error e = client - host (positive: late). Smoothed per soldier, it
//   scales the walking animation delay (AniDelay, from AdjustAniSpeed): late -> faster, early -> slower, within
//   PACE_MIN..PACE_MAX. Reset on a new path, a stop or a snap.
// - STOP: a soldier stopped (EVENT_StopMerc), or stopped advancing: on seeing someone the engine only halts a
//   walking soldier (fNoAPToFinishMove, path kept) without EVENT_StopMerc, so the host also watches every soldier
//   (HostWatchStops). The client stops it at the same tile without starting an animation (AnimClientStop): a
//   halted one keeps its walking animation, halted the same way; for a real stop the host's ANIM follows.
// - SIGHT: what changed in who sees whom since the last check (every SIGHT_INTERVAL): each soldier's visibility,
//   the player mercs' opplists and opponent counts, the players' public opplist and last known places. Values
//   are absolute, so replaying them is harmless. The host's record follows the game even with no client, so a
//   client that joins misses nothing between the sync save and the next check.
// - CLOCK: the game clock, when it changed (at most every CLOCK_INTERVAL); not kept, the next one comes soon.
// - Combat start: a notice to every client.
// - While the host's tactical stands still (a message box, the chat box, the map screen, a blocked loop) its
//   tactical time stands still, and a client's ExecuteOverhead waits at the same point (CoopPlayback.cpp; this).
// The environment (light level, temperature, weather, lamps) comes as ENV (CoopEnv.cpp): its events are strategic
// ones, which run only on the host; the client's EnvironmentController applies it as in single player.
//
// Animations and facing: CoopAnim.cpp. Vitals, soldiers coming and going, noise and spotting feedback: CoopSoldiers.cpp.
//
// Chat commands: "/soldiers": every soldier in the sector with team, place, facing, stance and visibility (to
// compare both sides). "/enemy <x> <y>" (host, test aid): a calm army soldier patrolling around that tile (placed
// as the engine's debug key places one); the clients get it as SOLDIER_NEW. "/enemy <x> <y> frozen": standing still,
// its AI does nothing and it gets no interrupt (AIFrozen; shot tests).
// "/combat [enemy]" (host, test aid): turn-based combat now, the player's team first (or the enemy's); needs an
// enemy that can fight in the sector (EnterCombatMode refuses otherwise).


#define SIGHT_INTERVAL			100		// ms
#define CLOCK_INTERVAL			250		// ms
#define MAX_SIGHT_ENTRIES		1000	// per message
#define PAUSED_TIME				200		// ms, client: waiting for the host this long counts as the host standing still
#define PACE_SNAP_TILES			2		// a client soldier further off the host's tile than this is put there
#define PACE_GAIN				800		// ms of error for a 100 % change of pace
#define PACE_MIN				67		// % of the animation delay (late: faster)
#define PACE_MAX				150		// % (early: slower)
#define PACE_KEEP				8		// tiles remembered per side
#define PAUSE_NOTICE_TIME		1500	// ms, client: tell the player after this long

// Engine state without a header (Strategic/Game Clock.cpp).
extern UINT32 guiGameClock;
extern UINT32 guiPreviousGameClock;

namespace coop
{
	enum SightKind
	{
		SIGHT_VISIBLE = 1,		// a: soldier; value: bVisible
		SIGHT_OPPLIST,			// a: player merc, b: opponent; value: bOppList[b]
		SIGHT_OPPCOUNT,			// a: player merc; value: bOppCnt
		SIGHT_PUBLIC,			// b: opponent; value: gbPublicOpplist[OUR_TEAM][b]
		SIGHT_PUBLIC_LOC,		// b: opponent; value: gsPublicLastKnownOppLoc[OUR_TEAM][b]
		SIGHT_PUBLIC_LEVEL,		// b: opponent; value: gbPublicLastKnownOppLevel[OUR_TEAM][b]
	};

	struct SIGHT_ENTRY
	{
		UINT8	ubKind;
		UINT16	usA;
		UINT16	usB;
		INT32	iValue;
	};

	// Host: the values last sent.
	static BOOLEAN				gfShadowValid = FALSE;
	static INT16				gsShadowSectorX = -1, gsShadowSectorY = -1;
	static INT8					gbShadowSectorZ = -1;
	static std::vector<INT8>	gShadowVisible;			// [soldier]
	static std::vector<INT8>	gShadowOpp;				// [merc - first][opponent]
	static std::vector<INT8>	gShadowOppCnt;			// [merc - first]
	static std::vector<INT8>	gShadowPublic;			// [opponent]
	static std::vector<INT32>	gShadowPublicLoc;
	static std::vector<INT8>	gShadowPublicLevel;
	static UINT32				guiLastSightScan = 0;
	static UINT32				guiLastClockSent = 0;
	static UINT32				guiLastClockValue = 0;
	static BOOLEAN				gfWasInCombat = FALSE;
	static std::vector<UINT8>	gWasAdvancing;			// [soldier]: walking and not halted, last frame
	static BOOLEAN				gfPauseShown = FALSE;

	struct TILE_TIME
	{
		INT32	sGridNo;
		UINT32	uiTac;
	};
	struct PACE
	{
		std::deque<TILE_TIME>	host;		// tiles the host's soldier reached, not yet reached here
		std::deque<TILE_TIME>	client;		// tiles reached here, not yet by the host's soldier
		INT32					iError;		// smoothed, ms; positive: late
		UINT32					uiPercent;	// of the animation delay
	};
	static std::map<UINT16, PACE>	gPace;		// client

	BOOLEAN ClientSkipsHostLogic()
	{
		return IsClient() && SessionIsConnected();
	}

	SOLDIERTYPE *WorldSoldier( UINT16 usID, UINT32 uiUnique )
	{
		if ( usID >= TOTAL_SOLDIERS || !gfWorldLoaded )
			return NULL;
		SOLDIERTYPE *pSoldier = MercPtrs[ usID ];
		if ( pSoldier == NULL || !pSoldier->bActive || !pSoldier->bInSector || pSoldier->uiUniqueSoldierIdValue != uiUnique )
			return NULL;
		return pSoldier;
	}

	// The map screen's inventory works on mercs in any sector, also when none is loaded.
	SOLDIERTYPE *TeamMerc( UINT16 usID, UINT32 uiUnique )
	{
		if ( usID >= TOTAL_SOLDIERS )
			return NULL;
		SOLDIERTYPE *pSoldier = MercPtrs[ usID ];
		if ( pSoldier == NULL || !pSoldier->bActive || pSoldier->bTeam != OUR_TEAM || pSoldier->uiUniqueSoldierIdValue != uiUnique )
			return NULL;
		return pSoldier;
	}

	// The map screen sets bInSector by hand for a merc in the selected sector, loaded or not (a right click on a sector
	// item, Map Screen Interface Map Inventory.cpp), so bInSector alone does not tell.
	BOOLEAN MercInLoadedSector( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL && gfWorldLoaded && pSoldier->bActive && pSoldier->bInSector && pSoldier->sSectorX == gWorldSectorX &&
			pSoldier->sSectorY == gWorldSectorY && pSoldier->bSectorZ == gbWorldSectorZ;
	}

	void WorldPutSoldier( SOLDIERTYPE *pSoldier, INT32 sGridNo )
	{
		INT16 sCellX, sCellY;

		// The tile it was walking to goes too (as EVENT_StopMerc does), or it walks back there; the animation stays.
		ConvertGridNoToCenterCellXY( sGridNo, &sCellX, &sCellY );
		pSoldier->EVENT_InternalSetSoldierPosition( sCellX, sCellY, TRUE, TRUE, FALSE );
		pSoldier->pathing.sDestXPos = (INT16)pSoldier->dXPos;
		pSoldier->pathing.sDestYPos = (INT16)pSoldier->dYPos;
		pSoldier->pathing.usPathIndex = pSoldier->pathing.usPathDataSize = 0;
	}

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: pace

	void WorldResetPace( UINT16 usID )
	{
		gPace.erase( usID );
	}

	// One side's soldier reached sGridNo at uiTac: match it with the other side's time for that tile.
	static void PaceNote( SOLDIERTYPE *pSoldier, INT32 sGridNo, UINT32 uiTac, BOOLEAN fHost )
	{
		PACE					&pace = gPace[ pSoldier->ubID ];
		std::deque<TILE_TIME>	&mine = fHost ? pace.host : pace.client;
		std::deque<TILE_TIME>	&other = fHost ? pace.client : pace.host;

		if ( pace.uiPercent == 0 )
			pace.uiPercent = 100;
		for ( size_t i = 0; i < other.size(); i++ )
		{
			if ( other[i].sGridNo != sGridNo )
				continue;
			INT32 iError = fHost ? (INT32)( other[i].uiTac - uiTac ) : (INT32)( uiTac - other[i].uiTac );
			other.erase( other.begin(), other.begin() + i + 1 );
			pace.iError = ( pace.iError + iError ) / 2;
			INT32 iPercent = 100 - ( pace.iError * 100 ) / PACE_GAIN;
			pace.uiPercent = (UINT32)( iPercent < PACE_MIN ? PACE_MIN : iPercent > PACE_MAX ? PACE_MAX : iPercent );
			if ( GetSettings().fDebugTiles )
				Log( "client: pace soldier %u at %d: %d ms late, smoothed %d, delay %u %%", (UINT16)pSoldier->ubID, sGridNo,
					iError, pace.iError, pace.uiPercent );
			return;
		}
		TILE_TIME entry = { sGridNo, uiTac };
		mine.push_back( entry );
		if ( mine.size() > PACE_KEEP )
			mine.pop_front();
	}

	INT16 AniDelay( SOLDIERTYPE *pSoldier, INT16 sDelay )
	{
		if ( !ClientSkipsHostLogic() || pSoldier == NULL || sDelay <= 0 || sDelay == 10000 )
			return sDelay;

		// Catching up with the playback point: every animation as fast as the client's tactical time runs.
		INT32 iDelay = ( (INT32)sDelay * 100 ) / (INT32)PlaybackRate();
		if ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING )
		{
			std::map<UINT16, PACE>::iterator it = gPace.find( pSoldier->ubID );
			if ( it != gPace.end() && it->second.uiPercent != 0 )
				iDelay = ( iDelay * (INT32)it->second.uiPercent ) / 100;
		}
		return (INT16)( iDelay < 1 ? 1 : iDelay );
	}

	BOOLEAN SoldierFrameDue( SOLDIERTYPE *pSoldier )
	{
		if ( !ClientSkipsHostLogic() || pSoldier->sAniDelay != 0 || !( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) )
			return TRUE;
		return PlaybackStepDue();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: hooks

	// Test aid (COOP_DEBUG_TILES): a soldier's walking state, to compare a walk's start and turns on both sides.
	void WorldLogWalk( const char *pWhat, SOLDIERTYPE *pSoldier )
	{
		if ( !GetSettings().fDebugTiles || pSoldier == NULL || !( IsHost() || ClientSkipsHostLogic() ) )
			return;
		Log( "%s: walk %s soldier %u at %d (%.1f,%.1f) dest %d (%d,%d), dir %d desired %d, anim %u frame %u code %u, delay %d, noap %d, turning %d, pending anim %u dir %u, path %u/%u",
			IsHost() ? "host" : "client", pWhat, (UINT16)pSoldier->ubID, pSoldier->sGridNo, pSoldier->dXPos, pSoldier->dYPos,
			pSoldier->pathing.sDestination, pSoldier->pathing.sDestXPos, pSoldier->pathing.sDestYPos, pSoldier->ubDirection,
			pSoldier->pathing.bDesiredDirection, pSoldier->usAnimState, pSoldier->usAniFrame, pSoldier->usAniCode, pSoldier->sAniDelay,
			pSoldier->flags.fNoAPToFinishMove, pSoldier->flags.fTurningUntilDone, pSoldier->usPendingAnimation,
			pSoldier->ubPendingDirection, pSoldier->pathing.usPathIndex, pSoldier->pathing.usPathDataSize );
	}

	BOOLEAN AtNewGridNo( SOLDIERTYPE *pSoldier )
	{
		if ( GetSettings().fDebugTiles && pSoldier != NULL && ( IsHost() || ClientSkipsHostLogic() ) )
			Log( "%s: tile soldier %u at %d -> %d, anim %u, delay %d, stealth %d, breath %d, life %d, agility %d, terrain %d, ap %d, noap %d, path %u/%u",
				IsHost() ? "host" : "client", (UINT16)pSoldier->ubID, pSoldier->sGridNo, pSoldier->pathing.sFinalDestination,
				pSoldier->usAnimState, pSoldier->sAniDelay, pSoldier->bStealthMode, pSoldier->bBreath, pSoldier->stats.bLife,
				pSoldier->stats.bAgility, pSoldier->bOverTerrainType, pSoldier->bActionPoints, pSoldier->flags.fNoAPToFinishMove,
				pSoldier->pathing.usPathIndex, pSoldier->pathing.usPathDataSize );
		if ( ClientSkipsHostLogic() )
		{
			if ( pSoldier != NULL )
				PaceNote( pSoldier, pSoldier->sGridNo, PlaybackClientTac(), FALSE );
			UpdateTreeVisibility();		// what the engine does on every way out of the tile logic
			return TRUE;
		}
		if ( !HostSends() || pSoldier == NULL )
			return FALSE;

		BOOLEAN		fMoving = ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) && pSoldier->pathing.sFinalDestination != pSoldier->sGridNo;
		CoopWriter	msg( COOP_MSG_TILE, NextSeq() );

		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U32( (UINT32)pSoldier->sGridNo );
		msg.U8( (UINT8)pSoldier->pathing.bLevel );
		msg.U8( fMoving ? 1 : 0 );
		msg.U32( (UINT32)pSoldier->pathing.sFinalDestination );
		msg.U16( pSoldier->usAnimState );
		SendToClients( msg );
		return FALSE;
	}

	// fHalted: the soldier keeps its walking animation but does not advance (fNoAPToFinishMove; the engine halts a
	// walker this way on seeing someone). Otherwise its stationary animation follows as ANIM.
	static void HostSendStop( SOLDIERTYPE *pSoldier, INT32 sGridNo, INT8 bDirection, BOOLEAN fHalted )
	{
		if ( !HostSends() || pSoldier == NULL || !pSoldier->bActive || !pSoldier->bInSector || TileIsOutOfBounds( sGridNo ) )
			return;

		CoopWriter msg( COOP_MSG_STOP, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U32( (UINT32)sGridNo );
		msg.U8( (UINT8)bDirection );
		msg.U8( fHalted ? 1 : 0 );
		msg.U16( pSoldier->usAnimState );		// a halted walker is frozen on this script step and frame
		msg.U16( pSoldier->usAniCode );
		msg.U16( pSoldier->usAniFrame );
		msg.U32( (UINT32)pSoldier->pathing.sFinalDestination );
		SendToClients( msg );
	}

	void StopMerc( SOLDIERTYPE *pSoldier, INT32 sGridNo, INT8 bDirection, void *pCaller )
	{
		// Diagnostic (run anim-fix3: a client's walk path went in the frame of a stance-change ANIM, with the final
		// destination set to its tile, as EVENT_StopMerc does): which engine code stops a soldier on a client. The caller
		// as an offset from the exe's start (tools/coop_symbolize.sh names it).
		if ( IsClient() && ClientSkipsHostLogic() && pSoldier != NULL )
			Log( "client: soldier %u stopped by the engine at %d (path %u/%u), caller +%08x", (UINT16)pSoldier->ubID, sGridNo,
				pSoldier->pathing.usPathIndex, pSoldier->pathing.usPathDataSize,
				(UINT32)( (size_t)pCaller - (size_t)GetModuleHandle( NULL ) ) );
		if ( HostSends() && pSoldier != NULL )
			Log( "host: STOP soldier %u at %d (path %u/%u, %s), caller +%08x", (UINT16)pSoldier->ubID, sGridNo,
				pSoldier->pathing.usPathIndex, pSoldier->pathing.usPathDataSize, gAnimControl[ pSoldier->usAnimState ].zAnimStr,
				(UINT32)( (size_t)pCaller - (size_t)GetModuleHandle( NULL ) ) );
		HostSendStop( pSoldier, sGridNo, bDirection, FALSE );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: sight, clock, combat

	template <typename T>
	static void Compare( std::vector<SIGHT_ENTRY> &entries, std::vector<T> &shadow, size_t uiIndex, T value,
		UINT8 ubKind, UINT16 usA, UINT16 usB )
	{
		if ( shadow[ uiIndex ] == value )
			return;
		shadow[ uiIndex ] = value;
		SIGHT_ENTRY entry = { ubKind, usA, usB, (INT32)value };
		entries.push_back( entry );
	}

	// iPlayer: only to that player (a repair); -1: to every client.
	static void HostSendSight( std::vector<SIGHT_ENTRY> &entries, INT32 iPlayer = -1 )
	{
		for ( size_t uiStart = 0; uiStart < entries.size(); uiStart += MAX_SIGHT_ENTRIES )
		{
			size_t		uiCount = entries.size() - uiStart < MAX_SIGHT_ENTRIES ? entries.size() - uiStart : MAX_SIGHT_ENTRIES;
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_SIGHT, uiSeq );

			msg.U16( (UINT16)uiCount );
			for ( size_t i = uiStart; i < uiStart + uiCount; i++ )
			{
				msg.U8( entries[i].ubKind );
				msg.U16( entries[i].usA );
				msg.U16( entries[i].usB );
				msg.U32( (UINT32)entries[i].iValue );
			}
			if ( iPlayer >= 0 )
			{
				SendToPlayer( (UINT8)iPlayer, msg );
				continue;
			}
			SendToClients( msg );

			// Log what a player notices: soldiers of other teams appearing or vanishing.
			for ( size_t i = uiStart; i < uiStart + uiCount; i++ )
			{
				if ( entries[i].ubKind == SIGHT_VISIBLE && MercPtrs[ entries[i].usA ] != NULL && MercPtrs[ entries[i].usA ]->bTeam != OUR_TEAM )
					Log( "host: seq %u soldier %u (team %d) visible %d", uiSeq, entries[i].usA, MercPtrs[ entries[i].usA ]->bTeam, entries[i].iValue );
			}
		}
	}

	static void HostScanSight()
	{
		UINT16 usFirst = gTacticalStatus.Team[ OUR_TEAM ].bFirstID;
		UINT16 usLast = gTacticalStatus.Team[ OUR_TEAM ].bLastID;
		size_t uiMercs = (size_t)( usLast - usFirst + 1 );

		// A new sector (or none): start over, without sending (a client gets a new sector by sync).
		if ( !gfWorldLoaded || gsShadowSectorX != gWorldSectorX || gsShadowSectorY != gWorldSectorY || gbShadowSectorZ != gbWorldSectorZ )
		{
			gfShadowValid = FALSE;
			gsShadowSectorX = gWorldSectorX;
			gsShadowSectorY = gWorldSectorY;
			gbShadowSectorZ = gbWorldSectorZ;
		}
		if ( !gfWorldLoaded )
			return;

		BOOLEAN fSend = gfShadowValid;
		if ( !gfShadowValid )
		{
			gShadowVisible.assign( TOTAL_SOLDIERS, 0 );
			gShadowOpp.assign( uiMercs * MAX_NUM_SOLDIERS, 0 );
			gShadowOppCnt.assign( uiMercs, 0 );
			gShadowPublic.assign( TOTAL_SOLDIERS, 0 );
			gShadowPublicLoc.assign( TOTAL_SOLDIERS, 0 );
			gShadowPublicLevel.assign( TOTAL_SOLDIERS, 0 );
			gfShadowValid = TRUE;
		}

		std::vector<SIGHT_ENTRY> entries;

		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[i];
			INT8 bVisible = ( pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector ) ? pSoldier->bVisible : 0;

			Compare<INT8>( entries, gShadowVisible, i, bVisible, SIGHT_VISIBLE, i, 0 );
			Compare<INT8>( entries, gShadowPublic, i, gbPublicOpplist[ OUR_TEAM ][i], SIGHT_PUBLIC, 0, i );
			Compare<INT32>( entries, gShadowPublicLoc, i, gsPublicLastKnownOppLoc[ OUR_TEAM ][i], SIGHT_PUBLIC_LOC, 0, i );
			Compare<INT8>( entries, gShadowPublicLevel, i, gbPublicLastKnownOppLevel[ OUR_TEAM ][i], SIGHT_PUBLIC_LEVEL, 0, i );
		}
		for ( UINT16 m = usFirst; m <= usLast; m++ )
		{
			SOLDIERTYPE *pMerc = MercPtrs[m];

			if ( pMerc == NULL || !pMerc->bActive )
				continue;
			Compare<INT8>( entries, gShadowOppCnt, m - usFirst, pMerc->aiData.bOppCnt, SIGHT_OPPCOUNT, m, 0 );
			for ( UINT16 j = 0; j < MAX_NUM_SOLDIERS; j++ )
				Compare<INT8>( entries, gShadowOpp, ( m - usFirst ) * MAX_NUM_SOLDIERS + j, pMerc->aiData.bOppList[j], SIGHT_OPPLIST, m, j );
		}

		if ( fSend && !entries.empty() && HostSends() )
			HostSendSight( entries );
	}

	// Host: the sight group's repair after a desync check (CoopGroups.cpp): that soldier's visibility and, for a player
	// merc, its whole opponent list, to that player only. Setting values is idempotent, so later changes sent to all
	// clients still apply on top.
	void WorldSendSightOf( UINT8 ubPlayer, SOLDIERTYPE *pSoldier )
	{
		std::vector<SIGHT_ENTRY>	entries;
		UINT16						usID = (UINT16)pSoldier->ubID;
		SIGHT_ENTRY					visible = { SIGHT_VISIBLE, usID, 0, (INT32)pSoldier->bVisible };

		entries.push_back( visible );
		if ( pSoldier->bTeam == OUR_TEAM )
		{
			SIGHT_ENTRY count = { SIGHT_OPPCOUNT, usID, 0, (INT32)pSoldier->aiData.bOppCnt };
			entries.push_back( count );
			for ( UINT16 j = 0; j < MAX_NUM_SOLDIERS; j++ )
			{
				SIGHT_ENTRY opp = { SIGHT_OPPLIST, usID, j, (INT32)pSoldier->aiData.bOppList[j] };
				entries.push_back( opp );
			}
		}
		HostSendSight( entries, ubPlayer );
		Log( "host: sight of soldier %u sent to %s (repair, %u entries)", usID, PlayerName( ubPlayer ).c_str(), (UINT32)entries.size() );
	}

	void WorldFlushSight()
	{
		if ( !IsHost() )
			return;
		guiLastSightScan = GetTickCount();
		HostScanSight();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The host's tactical runs or stands still

	BOOLEAN WorldClientPaused()
	{
		return PlaybackClientWaiting( PAUSED_TIME );
	}

	BOOLEAN OverheadRuns()
	{
		return PlaybackOverhead();
	}

	// Tell the player why everything stopped, if it lasts.
	static void ClientWatchPause()
	{
		if ( !PlaybackClientWaiting( 0 ) )
		{
			if ( gfPauseShown )
				ShowStatus( "The host's game goes on." );
			gfPauseShown = FALSE;
			return;
		}
		if ( !gfPauseShown && PlaybackClientWaiting( PAUSE_NOTICE_TIME ) && guiCurrentScreen == GAME_SCREEN )
		{
			ShowStatus( "Waiting: the host's game stands still." );
			gfPauseShown = TRUE;
		}
	}

	static void HostSendClock( BOOLEAN fNow = FALSE )
	{
		UINT32 uiNow = GetTickCount();

		if ( StrategicHostInStrategic() )
			return;		// the strategic group "time" carries the clock there (CoopStratGroups.cpp)
		if ( guiGameClock == guiLastClockValue || ( !fNow && uiNow - guiLastClockSent < CLOCK_INTERVAL ) )
			return;
		guiLastClockValue = guiGameClock;
		guiLastClockSent = uiNow;

		CoopWriter msg( COOP_MSG_CLOCK, NextSeq() );
		msg.U32( guiGameClock );
		SendToClients( msg );
	}

	void WorldFlushClock()
	{
		if ( IsHost() && HostSends() )
			HostSendClock( TRUE );
	}

	// A soldier that walked last frame and does not now: halted (walk animation, fNoAPToFinishMove) or standing.
	// Not one waiting for a blocked tile (fDelayedMovement): the engine plots a new path for it, which goes as MOVE.
	// Not one standing with path left (run anim-z1b): a stance change in a walk plays a standing
	// transition (PRONE UP) between two walking animations and keeps the path; the STOP took the client's path, so the
	// host's next walking ANIMs were ignored there. A real stop clears the path (EVENT_StopMerc); a pause with path
	// left comes as the non-moving ANIM, which keeps or drops the client's path by the host's (AnimClientPlace).
	static void HostWatchStops()
	{
		if ( gWasAdvancing.size() != TOTAL_SOLDIERS )
			gWasAdvancing.assign( TOTAL_SOLDIERS, 0 );

		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE	*pSoldier = MercPtrs[i];
			BOOLEAN		fHere = gfWorldLoaded && pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector;
			BOOLEAN		fAdvancing = fHere && ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) && !pSoldier->flags.fNoAPToFinishMove;

			BOOLEAN		fHalted = fHere && ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) && pSoldier->flags.fNoAPToFinishMove;
			BOOLEAN		fPathLeft = fHere && pSoldier->pathing.usPathIndex < pSoldier->pathing.usPathDataSize;
			if ( gWasAdvancing[i] && !fAdvancing && fHere && !pSoldier->flags.fDelayedMovement && ( fHalted || !fPathLeft ) )
				HostSendStop( pSoldier, pSoldier->sGridNo, (INT8)pSoldier->ubDirection,
					( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) && pSoldier->flags.fNoAPToFinishMove );
			gWasAdvancing[i] = fAdvancing ? 1 : 0;
		}
	}

	static void HostWatchCombat()
	{
		BOOLEAN fInCombat = ( gTacticalStatus.uiFlags & INCOMBAT ) ? TRUE : FALSE;

		if ( fInCombat == gfWasInCombat )
			return;
		gfWasInCombat = fInCombat;
		Log( "host: combat %s", fInCombat ? "started" : "ended" );		// the clients get it as COMBAT (CoopCombat.cpp)
	}

	static void HostRunPendingCombat();

	// Diagnostic (enemies drawn as black silhouettes on the client only, the first two times): the
	// engine's "ghost" shade (renderworld.cpp ~1062-1090). In the players' turn an enemy (not neutral, other side, not
	// fading) is drawn dark if its last rendered visibility is 0, or if the selected merc does not see it now
	// (bOppList != SEEN_CURRENTLY; not while CHARIOTS_OF_FIRE or BODYEXPLODING). Logged on both sides when that
	// decision changes for a drawn enemy (bVisible >= 0), with every player merc's opplist entry for it, and when it
	// stops being drawn ("out of view": not drawn, or not the players' turn), so the last line is the state now. Also
	// every change of the selected merc (a test step selects by portrait clicks).
	static void LogShade()
	{
		static INT8 gbShade[ TOTAL_SOLDIERS ];		// -1 not drawn or not the players' turn, 0 normal, 1 dark
		static BOOLEAN fInit = FALSE;
		static INT32 iLastSelected = -2;

		if ( !fInit )
		{
			memset( gbShade, -1, sizeof( gbShade ) );
			fInit = TRUE;
		}
		if ( !gfWorldLoaded )
			return;

		SOLDIERTYPE *pSel = ( gusSelectedSoldier != NOBODY ) ? MercPtrs[ (UINT16)gusSelectedSoldier ] : NULL;
		BOOLEAN fOurTurn = ( gTacticalStatus.ubCurrentTeam == gbPlayerNum );
		INT32 iSelected = pSel != NULL ? (INT32)(UINT16)pSel->ubID : -1;

		if ( iSelected != iLastSelected )
		{
			Log( "shade: selected merc now %d", iSelected );
			iLastSelected = iSelected;
		}

		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[i];
			INT8 bShade = -1;

			if ( pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector && pSoldier->bVisible >= 0 && fOurTurn &&
				!pSoldier->aiData.bNeutral && pSoldier->bSide != gbPlayerNum )
			{
				if ( pSoldier->flags.fBeginFade )
					continue;	// drawn with the fade shade, not the ghost one: keep the last decision
				bShade = ( pSoldier->bLastRenderVisibleValue == 0 ) ? 1 : 0;
				if ( pSel != NULL && pSel->aiData.bOppList[i] != SEEN_CURRENTLY &&
					pSoldier->usAnimState != CHARIOTS_OF_FIRE && pSoldier->usAnimState != BODYEXPLODING )
					bShade = 1;
			}
			if ( bShade == gbShade[i] )
				continue;
			gbShade[i] = bShade;
			if ( bShade < 0 )
			{
				Log( "shade: soldier %u out of view", i );
				continue;
			}

			std::string sOpp;
			for ( UINT16 m = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; m <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; m++ )
			{
				SOLDIERTYPE *pMerc = MercPtrs[m];
				if ( pMerc == NULL || !pMerc->bActive || !pMerc->bInSector )
					continue;
				char zBuf[ 64 ];
				sprintf( zBuf, "%s%u %d", sOpp.empty() ? "" : ", ", m, pMerc->aiData.bOppList[i] );
				sOpp += zBuf;
			}
			Log( "shade: soldier %u %s (selected %d, its opp %d; last render visible %d, visible %d; opp of mercs: %s)",
				i, bShade ? "dark" : "normal", pSel != NULL ? (int)(UINT16)pSel->ubID : -1,
				pSel != NULL ? pSel->aiData.bOppList[i] : 0, pSoldier->bLastRenderVisibleValue, pSoldier->bVisible,
				sOpp.c_str() );
		}
	}

	void WorldUpdate()
	{
		LogShade();
		if ( IsHost() )
			HostRunPendingCombat();
		if ( !IsHost() )
		{
			if ( ClientSkipsHostLogic() )
				ClientWatchPause();
			return;
		}

		if ( GetTickCount() - guiLastSightScan >= SIGHT_INTERVAL )
		{
			guiLastSightScan = GetTickCount();
			HostScanSight();
		}
		if ( !HostSends() )
			return;

		HostSendClock();
		HostWatchCombat();
		HostWatchStops();
	}

	void WorldStop()
	{
		gfShadowValid = FALSE;
		gfWasInCombat = FALSE;
		gfPauseShown = FALSE;
		gPace.clear();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientApplyTile( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		INT32	sGridNo = (INT32)msg.U32();
		UINT8	ubLevel = msg.U8();
		UINT8	ubMoving = msg.U8();
		INT32	sFinalDest = (INT32)msg.U32();
		UINT16	usAnim = msg.U16();

		if ( !msg.OK() || TileIsOutOfBounds( sGridNo ) || usAnim >= NUMANIMATIONSTATES )
			return;

		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL )
			return;
		if ( PythSpacesAway( pSoldier->sGridNo, sGridNo ) <= PACE_SNAP_TILES )
		{
			PaceNote( pSoldier, sGridNo, msg.TacTime(), TRUE );
			return;
		}

		// Safety net: a snap means the walks parted; logged. On along the host's path from its last MOVE (plan-movement-sync
		// no path search here).
		// Why did it not walk? What ExecuteOverhead asks before a soldier's next frame (Overhead.cpp:1189-1213).
		UINT32 uiSlots = 0;
		for ( UINT32 i = 0; i < guiNumMercSlots; i++ )
			uiSlots += MercSlots[ i ] == pSoldier;
		Log( "client: soldier %u before the correction: anim %u step %u, delay %d, counter %d, no AP to move %d, paused %d, slots %u, in sector %d, flags %08x",
			usID, pSoldier->usAnimState, pSoldier->usAniCode, pSoldier->sAniDelay, (INT32)pSoldier->timeCounters.UpdateCounter,
			pSoldier->flags.fNoAPToFinishMove, pSoldier->flags.fPauseAllAnimation, uiSlots, pSoldier->bInSector, pSoldier->flags.uiStatusFlags );
		WorldResetPace( usID );
		INT32 sWasAt = pSoldier->sGridNo;
		if ( ubMoving && !TileIsOutOfBounds( sFinalDest ) && ( gAnimControl[ usAnim ].uiFlags & ANIM_MOVING ) &&
			ControlClientPathFrom( pSoldier, sGridNo ) )
		{
			if ( !( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) )
				AnimClientWalk( pSoldier, usAnim );
			Log( "client: seq %u TILE soldier %u at %d here, %d on the host (level %u): put there, walks on along the host's path",
				msg.Seq(), usID, sWasAt, sGridNo, ubLevel );
		}
		else
		{
			Log( "client: seq %u TILE soldier %u at %d here, %d on the host (level %u): put there%s", msg.Seq(), usID, sWasAt, sGridNo,
				ubLevel, ubMoving ? ", stopped (the tile is not on the host's path known here)" : "" );
			AnimClientStop( pSoldier, sGridNo, (INT8)pSoldier->ubDirection, FALSE );
		}
	}

	static void ClientApplyStop( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		INT32	sGridNo = (INT32)msg.U32();
		UINT8	ubDirection = msg.U8();
		UINT8	ubHalted = msg.U8();
		UINT16	usAnim = msg.U16();
		UINT16	usCode = msg.U16();
		UINT16	usFrame = msg.U16();
		INT32	sFinal = (INT32)msg.U32();

		if ( !msg.OK() || TileIsOutOfBounds( sGridNo ) || ubDirection > 7 )
			return;

		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL )
			return;
		WorldResetPace( usID );
		// Every STOP (run anim-z1a: one for a standing soldier, unlogged, took its path).
		Log( "client: seq %u STOP soldier %u at %d (here at %d%s, path %u/%u)%s", msg.Seq(), usID, sGridNo, pSoldier->sGridNo,
			( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) ? ", walking" : "", pSoldier->pathing.usPathIndex,
			pSoldier->pathing.usPathDataSize, ubHalted ? ", halted" : "" );
		AnimClientStop( pSoldier, sGridNo, (INT8)ubDirection, ubHalted ? TRUE : FALSE );
		if ( ubHalted )
			AnimClientHaltFrame( pSoldier, usAnim, usCode, usFrame, msg.Seq() );
		// A halted merc keeps its destination, for the click on its portrait (CheckForMercContMove, UIContinueMove). Kept in the
		// engine's own field, so it is forgotten where the engine forgets it: a full stop (AnimClientStop, as EVENT_StopMerc),
		// a new path, an attack, the end of combat (ClientApplyCombat, as ExitCombatMode).
		if ( ubHalted && pSoldier->bTeam == OUR_TEAM && !TileIsOutOfBounds( sFinal ) )
			pSoldier->pathing.sFinalDestination = sFinal;
		// Step 3 row 7: the halt for points is the host's; this player still gets the engine's line and
		// the UI back for an own merc (HaltGuyFromNewGridNoBecauseOfNoAPs, Overhead.cpp:1996-2001).
		if ( ubHalted && pSoldier->bTeam == gbPlayerNum && ControlOwnerOf( pSoldier ) == LocalPlayerID() )
		{
			if ( gTacticalStatus.uiFlags & INCOMBAT )
				ScreenMsg( FONT_MCOLOR_LTYELLOW, MSG_INTERFACE, TacticalStr[ GUY_HAS_RUN_OUT_OF_APS_STR ], pSoldier->GetName() );
			UnSetUIBusy( pSoldier->ubID );
			Log( "client: seq %u soldier %u out of points: the line and the UI here; it was going to %d", msg.Seq(), usID, sFinal );
		}
	}

	static void ClientApplySight( CoopReader &msg )
	{
		UINT16 usCount = msg.U16();

		for ( UINT32 i = 0; i < usCount; i++ )
		{
			UINT8	ubKind = msg.U8();
			UINT16	usA = msg.U16();
			UINT16	usB = msg.U16();
			INT32	iValue = (INT32)msg.U32();

			if ( !msg.OK() )
				return;
			if ( usA >= TOTAL_SOLDIERS || usB >= TOTAL_SOLDIERS )
				continue;

			SOLDIERTYPE *pA = MercPtrs[ usA ];
			switch ( ubKind )
			{
				case SIGHT_VISIBLE:
					if ( pA != NULL && pA->bActive )
					{
						if ( pA->bTeam != OUR_TEAM && pA->bVisible != (INT8)iValue )
							Log( "client: seq %u soldier %u (team %d) visible %d", msg.Seq(), usA, pA->bTeam, iValue );
						pA->bVisible = (INT8)iValue;
					}
					break;
				case SIGHT_OPPLIST:
					if ( pA != NULL && pA->bActive && pA->bTeam == OUR_TEAM && usB < MAX_NUM_SOLDIERS )
						pA->aiData.bOppList[ usB ] = (INT8)iValue;
					break;
				case SIGHT_OPPCOUNT:
					if ( pA != NULL && pA->bActive && pA->bTeam == OUR_TEAM )
						pA->aiData.bOppCnt = (INT8)iValue;
					break;
				case SIGHT_PUBLIC:
					gbPublicOpplist[ OUR_TEAM ][ usB ] = (INT8)iValue;
					break;
				case SIGHT_PUBLIC_LOC:
					gsPublicLastKnownOppLoc[ OUR_TEAM ][ usB ] = iValue;
					break;
				case SIGHT_PUBLIC_LEVEL:
					gbPublicLastKnownOppLevel[ OUR_TEAM ][ usB ] = (INT8)iValue;
					break;
				default:
					break;
			}
		}
	}

	static void ClientApplyClock( CoopReader &msg )
	{
		UINT32 uiClock = msg.U32();

		if ( !msg.OK() )
			return;
		WorldSetClock( uiClock );
	}

	void WorldSetClock( UINT32 uiClock )
	{
		// What AdvanceClock does after moving the clock (Strategic/Game Clock.cpp).
		guiGameClock = uiClock;
		guiPreviousGameClock = uiClock;
		guiDay = guiGameClock / NUM_SEC_IN_DAY;
		guiHour = ( guiGameClock - guiDay * NUM_SEC_IN_DAY ) / NUM_SEC_IN_HOUR;
		guiMin = ( guiGameClock - ( guiDay * NUM_SEC_IN_DAY + guiHour * NUM_SEC_IN_HOUR ) ) / NUM_SEC_IN_MIN;
		swprintf( WORLDTIMESTR, L"%s %d, %02d:%02d", gpGameClockString[ STR_GAMECLOCK_DAY_NAME ], guiDay, guiHour, guiMin );
	}

	BOOLEAN WorldClientApply( CoopReader &msg )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_TILE:		ClientApplyTile( msg );		return TRUE;
			case COOP_MSG_STOP:		ClientApplyStop( msg );		return TRUE;
			case COOP_MSG_SIGHT:	ClientApplySight( msg );	return TRUE;
			case COOP_MSG_CLOCK:	ClientApplyClock( msg );	return TRUE;
			default:				return FALSE;
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	// Test aid "/enemy roof": a roof tile where a hit soldier standing there falls off, by the engine's own tests in
	// CheckSoldierHitRoof (Soldier Control.cpp): FindLowerLevel picks the free ground neighbour without a roof nearest
	// the facing; that tile and the next one in that direction must pass NewOKDestination. The soldier faces that
	// way (ubDir). Only tiles a merc can see (a standing soldier there), so both players watch the fall (the
	// old choice, by sittable tiles only, did not fall, and nobody saw it). NOWHERE: none. In H9 no roof is in sight of
	// the fixture's mercs (49,124; the nearest roof is ~48 tiles away, map file): the test teleports Wolf first.
	static INT32 RoofEdgeNearMercs( UINT8 &ubDir )
	{
		SOLDIERTYPE *pMerc = MercPtrs[ gTacticalStatus.Team[ OUR_TEAM ].bFirstID ];
		if ( pMerc == NULL || !pMerc->bActive || !pMerc->bInSector )
			return NOWHERE;
		INT32 sBest = NOWHERE, iBest = 0;

		for ( INT32 sGridNo = 0; sGridNo < WORLD_MAX; sGridNo++ )
		{
			if ( !IsLocationSittable( sGridNo, 1 ) )
				continue;
			for ( INT8 bFace = 0; bFace < NUM_WORLD_DIRECTIONS; bFace += 2 )
			{
				INT8 bLower;
				if ( !FindLowerLevel( pMerc, sGridNo, bFace, &bLower ) || bLower != bFace )
					continue;
				INT32 sNext = NewGridNo( sGridNo, DirectionInc( (UINT8)bFace ) );
				INT32 sBeyond = NewGridNo( sNext, DirectionInc( (UINT8)bFace ) );
				if ( !NewOKDestination( pMerc, sNext, TRUE, 0 ) || !NewOKDestination( pMerc, sBeyond, TRUE, 0 ) )
					continue;
				INT32 iDist = -1;		// to the nearest merc that sees a soldier standing there
				for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
				{
					SOLDIERTYPE *p = id;
					if ( p->bActive && p->bInSector && p->stats.bLife >= OKLIFE &&
						SoldierToVirtualSoldierLineOfSightTest( p, sGridNo, 1, ANIM_STAND, TRUE ) &&
						( iDist < 0 || PythSpacesAway( p->sGridNo, sGridNo ) < iDist ) )
						iDist = PythSpacesAway( p->sGridNo, sGridNo );
				}
				if ( iDist < 0 )
					continue;
				if ( sBest == NOWHERE || iDist < iBest )
				{
					sBest = sGridNo;
					iBest = iDist;
					ubDir = (UINT8)bFace;
				}
			}
		}
		return sBest;
	}

	// "/enemy ... frozen": the soldiers' unique ids (uiUniqueSoldierIdValue: a slot is reused, the id is not).
	static std::set<UINT32> gFrozenAI;

	BOOLEAN AIFrozen( const SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL && !gFrozenAI.empty() && gFrozenAI.count( pSoldier->uiUniqueSoldierIdValue ) ? TRUE : FALSE;
	}

	// As UIHandleNewBadMerc (Tactical/Handle UI.cpp), at a given tile; "roof": standing still on a roof edge.
	static void HostPlaceEnemy( const std::string &sArgsIn )
	{
		INT32	iX = -1, iY = -1;
		std::string sArgs = sArgsIn;
		BOOLEAN	fFrozen = FALSE;
		if ( sArgs.size() >= 7 && sArgs.compare( sArgs.size() - 7, 7, " frozen" ) == 0 )
		{
			fFrozen = TRUE;
			sArgs.resize( sArgs.size() - 7 );
		}
		// "... jeep", "... tank": as the enemy's reinforcements bring them (TacticalCreateEnemyJeep, TacticalCreateEnemyTank).
		BOOLEAN	fJeep = sArgs.size() >= 5 && sArgs.compare( sArgs.size() - 5, 5, " jeep" ) == 0;
		BOOLEAN	fTank = sArgs.size() >= 5 && sArgs.compare( sArgs.size() - 5, 5, " tank" ) == 0;
		if ( fJeep || fTank )
			sArgs.resize( sArgs.size() - 5 );
		BOOLEAN	fRoof = ( sArgs == "roof" );
		INT32	sGridNo;
		UINT8	ubRoofDir = NORTH;

		if ( fRoof )
		{
			sGridNo = gfWorldLoaded ? RoofEdgeNearMercs( ubRoofDir ) : NOWHERE;
			if ( sGridNo == NOWHERE )
			{
				ShowStatus( "/enemy roof: no roof edge in the mercs' view in this sector." );
				return;
			}
			iX = sGridNo % WORLD_COLS;
			iY = sGridNo / WORLD_COLS;
		}
		else if ( sscanf( sArgs.c_str(), "%d %d", &iX, &iY ) != 2 || iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS || !gfWorldLoaded )
		{
			ShowStatus( "Usage: /enemy <x> <y> [jeep|tank] [frozen] (a tile of the loaded sector) or /enemy roof [frozen]" );
			return;
		}
		sGridNo = iY * WORLD_COLS + iX;
		if ( !IsLocationSittable( sGridNo, fRoof ) )
		{
			ShowStatus( "/enemy: no room at %d,%d.", iX, iY );
			return;
		}

		SOLDIERTYPE *pSoldier = fJeep ? TacticalCreateEnemyJeep() : fTank ? TacticalCreateEnemyTank() : TacticalCreateArmyTroop();
		if ( pSoldier == NULL )
		{
			ShowStatus( "/enemy: no free soldier slot." );
			return;
		}
		if ( !gbWorldSectorZ )
		{
			SECTORINFO *pSector = &SectorInfo[ SECTOR( gWorldSectorX, gWorldSectorY ) ];
			if ( fJeep )
			{
				pSector->ubNumJeeps++;
				pSector->ubJeepsInBattle++;
			}
			else if ( fTank )
			{
				pSector->ubNumTanks++;
				pSector->ubTanksInBattle++;
			}
			else
			{
				pSector->ubNumTroops++;
				pSector->ubTroopsInBattle++;
			}
		}
		else
		{
			UNDERGROUND_SECTORINFO *pSector = FindUnderGroundSector( gWorldSectorX, gWorldSectorY, gbWorldSectorZ );
			if ( pSector )
			{
				pSector->ubNumTroops++;
				pSector->ubTroopsInBattle++;
			}
		}
		// Calm and patrolling near the tile (TacticalCreateArmyTroop sends it after the mercs instead).
		pSoldier->aiData.bOrders = FARPATROL;
		pSoldier->aiData.bAlertStatus = STATUS_GREEN;
		pSoldier->aiData.sNoiseGridno = NOWHERE;
		pSoldier->aiData.ubNoiseVolume = 0;
		pSoldier->aiData.sPatrolGrid[0] = sGridNo;
		pSoldier->aiData.bPatrolCnt = 1;
		pSoldier->aiData.bNextPatrolPnt = 0;
		pSoldier->SetSoldierHeight( 0 );
		pSoldier->ubStrategicInsertionCode = INSERTION_CODE_GRIDNO;
		pSoldier->usStrategicInsertionData = sGridNo;
		if ( fRoof || fFrozen )
			pSoldier->aiData.bOrders = STATIONARY;
		// A fixture load restores the id counter, so an id frozen before may come again: set or clear it per placement.
		if ( fFrozen )
			gFrozenAI.insert( pSoldier->uiUniqueSoldierIdValue );
		else
			gFrozenAI.erase( pSoldier->uiUniqueSoldierIdValue );
		UpdateMercInSector( pSoldier, gWorldSectorX, gWorldSectorY, gbWorldSectorZ );
		if ( fRoof )
		{
			pSoldier->SetSoldierHeight( (FLOAT)50 );		// up on the roof, as the climb's end (script code 408)
			pSoldier->EVENT_SetSoldierDirection( ubRoofDir );	// facing the edge: CheckSoldierHitRoof's direction
			pSoldier->EVENT_SetSoldierDesiredDirection( ubRoofDir );
		}
		AllTeamsLookForAll( NO_INTERRUPTS );
		ShowStatus( "Enemy soldier %u placed at %d,%d%s%s.", (UINT16)pSoldier->ubID, iX, iY, fRoof ? " on the roof" : "", fFrozen ? ", frozen" : "" );
	}

	// Test aid: the engine's own entry into turn-based combat, as when someone is spotted. Run from tactical's frame:
	// the chat box that typed it is a screen of its own (MP_CHAT_SCREEN).
	static INT32 giPendingCombat = -1;		// team to start, -1: none

	static void HostStartCombat( UINT8 ubTeam )
	{
		if ( !gfWorldLoaded )
			return ShowStatus( "/combat: no sector loaded." );
		if ( gTacticalStatus.uiFlags & INCOMBAT )
			return ShowStatus( "/combat: already in combat." );
		if ( NumCapableEnemyInSector() == 0 )
			return ShowStatus( "/combat: no enemy that can fight here (place one with /enemy)." );

		EnterCombatMode( ubTeam );
		ShowStatus( "/combat: %s, %s first.", ( gTacticalStatus.uiFlags & INCOMBAT ) ? "combat started" : "combat NOT started",
			ubTeam == OUR_TEAM ? "players" : "enemies" );
	}

	// Test aid "/sector <x> <y>" (fixtures): the mercs of the loaded sector go there as the map screen's teleport cheat
	// moves them (mapscreen.cpp, Ctrl+T), then the sector is loaded. No battle check: enemies there meet them in tactical.
	static INT16 gsPendingSectorX = 0, gsPendingSectorY = 0;
	static BOOLEAN gfPendingSectorEmpty = FALSE;		// "empty": no garrison there (strategic counts set to 0 first)

	static void HostRunPendingSector()
	{
		if ( gsPendingSectorX == 0 || guiCurrentScreen != GAME_SCREEN )
			return;
		INT16 sX = gsPendingSectorX, sY = gsPendingSectorY;
		gsPendingSectorX = gsPendingSectorY = 0;
		if ( gfPendingSectorEmpty )
		{
			// The garrison comes from these counts, not from the map: with them 0 nobody is placed, and the strategic
			// and tactical sides agree (removing soldiers one by one would leave the counts).
			SECTORINFO *pSector = &SectorInfo[ SECTOR( sX, sY ) ];
			Log( "host: /sector: %c%d emptied (troops %u, elites %u, admins %u, tanks %u, jeeps %u, robots %u)", 'A' + sY - 1, sX,
				pSector->ubNumTroops, pSector->ubNumElites, pSector->ubNumAdmins, pSector->ubNumTanks, pSector->ubNumJeeps, pSector->ubNumRobots );
			pSector->ubNumTroops = pSector->ubNumElites = pSector->ubNumAdmins = pSector->ubNumCreatures = 0;
			pSector->ubTroopsInBattle = pSector->ubElitesInBattle = pSector->ubAdminsInBattle = pSector->ubCreaturesInBattle = 0;
			pSector->ubNumTanks = pSector->ubNumJeeps = pSector->ubNumRobots = 0;
			gfPendingSectorEmpty = FALSE;
		}

		INT16 sPrevX = sX > gWorldSectorX ? sX - 1 : sX < gWorldSectorX ? sX + 1 : sX;
		INT16 sPrevY = sX != gWorldSectorX ? sY : sY > gWorldSectorY ? sY - 1 : sY + 1;
		std::vector<UINT8> groups;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( !pSoldier->bActive || !pSoldier->bInSector || pSoldier->stats.bLife <= 0 )
				continue;
			ClearMvtForThisSoldierAndGang( pSoldier );
			if ( pSoldier->ubGroupID == 0 )
				AddPlayerToGroup( CreateNewPlayerGroupDepartingFromSector( (INT8)pSoldier->sSectorX, (INT8)pSoldier->sSectorY ), pSoldier );
			if ( std::find( groups.begin(), groups.end(), pSoldier->ubGroupID ) == groups.end() )
				groups.push_back( pSoldier->ubGroupID );
		}
		Log( "host: /sector %d %d: %u group(s), from %d %d", sX, sY, (UINT32)groups.size(), sPrevX, sPrevY );
		for ( size_t i = 0; i < groups.size(); i++ )
			PlaceGroupInSector( groups[i], sPrevX, sPrevY, sX, sY, 0, FALSE );
		CheckAndHandleUnloadingOfCurrentWorld();
		SetCurrentWorldSector( sX, sY, 0 );
		ShowStatus( "/sector: now in %c%d.", 'A' + sY - 1, sX );
	}

	// Test aids (fixture saves): "/fixsave <name>" saves the game to the fixture slot (FixtureSlot: the file
	// SavedGames/fix-<name>.sav, description "fix:<name>"), as the Alt+S key does (CanGameBeSaved, guiPreviousOptionScreen
	// = GAME_SCREEN: the save records it as the screen to load into; without it test fixtures loaded on the map
	// screen). The fixture script copies the file to coop-work/saves. "/fixload <name>": the test has put
	// fix-<name>.sav into SavedGames; the aid refuses unless that file's description is "fix:<name>", then loads it as
	// the tactical Alt+L key prepares a load (Turn Based Input.cpp) and as co-op's own sync load starts one
	// (CoopSync.cpp ClientStartFade: the slot in gbSaveGameArray and gbSelectedSaveLocation, the fade with
	// DoneFadeOutForSaveLoadScreen). With players connected the load is co-op's planned sync ("the host loads a saved
	// game", SectorLoadStarts). Host only, tactical only; run from WorldUpdate, not inside the chat box's key handling.
	static std::string gsPendingFixSave, gsPendingFixLoad;

	static std::wstring FixDesc( const std::string &sName )
	{
		return L"fix:" + std::wstring( sName.begin(), sName.end() );
	}

	static BOOLEAN FixtureDescIs( UINT8 ubSlot, const std::wstring &sWant, std::wstring &sFound )
	{
		CHAR8 zName[ 512 ];
		CreateSavedGameFileNameFromNumber( ubSlot, zName );
		HWFILE hFile = FileOpen( zName, FILE_ACCESS_READ | FILE_OPEN_EXISTING, FALSE );
		if ( !hFile )
		{
			sFound = L"(no such file)";
			return FALSE;
		}
		SAVED_GAME_HEADER header;
		UINT32 uiRead = 0;
		BOOLEAN fRead = FileRead( hFile, &header, sizeof( header ), &uiRead ) && uiRead == sizeof( header );
		FileClose( hFile );
		if ( !fRead )
		{
			sFound = L"(header not readable)";
			return FALSE;
		}
		header.sSavedGameDesc[ SIZE_OF_SAVE_GAME_DESC - 1 ] = 0;
		sFound = header.sSavedGameDesc;
		return sFound == sWant;
	}

	static void HostRunPendingFix()
	{
		if ( guiCurrentScreen != GAME_SCREEN || ( gsPendingFixSave.empty() && gsPendingFixLoad.empty() ) )
			return;
		if ( !gsPendingFixSave.empty() )
		{
			std::string sName = gsPendingFixSave;
			gsPendingFixSave.clear();
			if ( !CanGameBeSaved() )
			{
				Log( "host: /fixsave %s: the game can not be saved now", sName.c_str() );
				ShowStatus( "/fixsave %s: can not save now.", sName.c_str() );
				return;
			}
			std::wstring sDesc = FixDesc( sName );
			CHAR16 zDesc[ SIZE_OF_SAVE_GAME_DESC ];
			wcsncpy( zDesc, sDesc.c_str(), SIZE_OF_SAVE_GAME_DESC - 1 );
			zDesc[ SIZE_OF_SAVE_GAME_DESC - 1 ] = 0;
			guiPreviousOptionScreen = GAME_SCREEN;
			BOOLEAN fOK = SaveGame( FixtureSlot( sName ), zDesc );
			if ( !fOK )
				gTacticalStatus.uiFlags &= ~LOADING_SAVED_GAME;		// as DoQuickSave does after a failure
			Log( "host: /fixsave %s: %s", sName.c_str(), fOK ? "saved to fix-<name>.sav" : "the save FAILED" );
			ShowStatus( "/fixsave %s: %s", sName.c_str(), fOK ? "saved." : "FAILED." );
			return;
		}
		std::string sName = gsPendingFixLoad;
		gsPendingFixLoad.clear();
		UINT8 ubSlot = FixtureSlot( sName );
		std::wstring sFound;
		if ( !FixtureDescIs( ubSlot, FixDesc( sName ), sFound ) )
		{
			std::string sShown( sFound.begin(), sFound.end() );
			Log( "host: /fixload %s: refused, the file's description is \"%s\"", sName.c_str(), sShown.c_str() );
			ShowStatus( "/fixload %s: refused (\"%s\").", sName.c_str(), sShown.c_str() );
			return;
		}
		if ( gTacticalStatus.uiFlags & ENGAGED_IN_CONV )
		{
			Log( "host: /fixload %s: refused, a conversation is on", sName.c_str() );
			ShowStatus( "/fixload %s: refused (conversation).", sName.c_str() );
			return;
		}
		Log( "host: /fixload %s: loading fix-%s.sav", sName.c_str(), sName.c_str() );
		gTacticalStatus.ubDisablePlayerInterrupts = FALSE;
		gfSaveGame = FALSE;
		gfCameDirectlyFromGame = TRUE;
		SetOptionsPreviousScreen( GAME_SCREEN );
		EscapeUILock();
		PauseTime( FALSE );
		gbSaveGameArray[ ubSlot ] = TRUE;						// LoadSavedGame checks it
		gbSelectedSaveLocation = ubSlot - VAL_SLOT_START;		// the load uses VAL_SLOT_START + this
		gFadeOutDoneCallback = DoneFadeOutForSaveLoadScreen;
		FadeOutNextFrame();
		gfStartedFadingOut = TRUE;
		gfDoingQuickLoad = TRUE;
	}

	static void HostRunPendingCombat()
	{
		HostRunPendingFix();
		HostRunPendingSector();
		if ( giPendingCombat < 0 || guiCurrentScreen != GAME_SCREEN )
			return;
		UINT8 ubTeam = (UINT8)giPendingCombat;
		giPendingCombat = -1;
		HostStartCombat( ubTeam );
	}

	BOOLEAN WorldChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 8, "/combat " ) == 0 || sText == "/combat" )
		{
			std::string sArgs = sText.size() > 8 ? sText.substr( 8 ) : "";
			if ( !IsHost() )
				ShowStatus( "Only the host can start combat." );
			else if ( sArgs != "" && sArgs != "enemy" )
				ShowStatus( "Usage: /combat [enemy]" );
			else
				giPendingCombat = ( sArgs == "enemy" ) ? ENEMY_TEAM : OUR_TEAM;
			return TRUE;
		}
		if ( sText.compare( 0, 9, "/fixsave " ) == 0 || sText.compare( 0, 9, "/fixload " ) == 0 )
		{
			BOOLEAN fSave = sText[ 4 ] == 's';
			std::string sName = sText.substr( 9 );
			BOOLEAN fNameOK = !sName.empty() && sName.size() <= 32 &&
				std::all_of( sName.begin(), sName.end(), []( char c ) { return isalnum( (unsigned char)c ) || c == '-' || c == '_'; } );
			if ( !IsHost() )
				ShowStatus( "/fixsave, /fixload: host only (test aid)." );
			else if ( !fNameOK )
				ShowStatus( "Usage: /fixsave <name>, /fixload <name> (letters, digits, - and _)" );
			else if ( fSave )
				gsPendingFixSave = sName;
			else
				gsPendingFixLoad = sName;
			return TRUE;
		}
		if ( sText.compare( 0, 8, "/sector " ) == 0 )
		{
			int iX = 0, iY = 0;
			char zOpt[16] = "";
			int iArgs = sscanf( sText.c_str() + 8, "%d %d %15s", &iX, &iY, zOpt );
			if ( !IsHost() )
				ShowStatus( "/sector: host only (test aid)." );
			else if ( iArgs < 2 || iX < 1 || iX > 16 || iY < 1 || iY > 16 || ( iArgs == 3 && strcmp( zOpt, "empty" ) != 0 ) )
				ShowStatus( "Usage: /sector <x 1-16> <y 1-16> [empty] (H9: /sector 9 8)" );
			else
			{
				gsPendingSectorX = (INT16)iX;
				gsPendingSectorY = (INT16)iY;
				gfPendingSectorEmpty = ( iArgs == 3 );
			}
			return TRUE;
		}
		if ( sText == "/camera" )
		{
			Log( "%s: /camera: centre %d,%d (after /look: its x,y)", IsHost() ? "host" : "client", gsRenderCenterX / CELL_X_SIZE, gsRenderCenterY / CELL_Y_SIZE );
			return TRUE;
		}
		if ( sText.compare( 0, 6, "/look " ) == 0 )
		{
			int iX = -1, iY = -1;		// test aid, both sides: center the view on a tile (screenshots, watching)
			if ( sscanf( sText.c_str() + 6, "%d %d", &iX, &iY ) == 2 && iX >= 0 && iY >= 0 && iX < WORLD_COLS && iY < WORLD_ROWS && gfWorldLoaded )
			{
				// The aid centers even when the tile is already on screen (LocateGridNo returns then; this is
				// InternalLocateGridNo with force). Before, the host logged every /look but its view never moved:
				// SetRenderCenter does nothing while gfIgnoreScrolling is set (menus, stance adjusting); logged.
				INT32	sGridNo = iY * WORLD_COLS + iX;
				BOOLEAN	fOnScreen = GridNoOnScreen( sGridNo );
				INT16	sCellX, sCellY;
				ConvertGridNoToCenterCellXY( sGridNo, &sCellX, &sCellY );
				SetRenderCenter( sCellX, sCellY );
				Log( "%s: /look %d %d (on screen before %d, scrolling ignored %d, screen %u)", IsHost() ? "host" : "client", iX, iY,
					fOnScreen, gfIgnoreScrolling, guiCurrentScreen );
			}
			else
				ShowStatus( "Usage: /look <x> <y>" );
			return TRUE;
		}
		if ( sText == "/roofs off" || sText == "/roofs on" )
		{
			// Test aid, both sides, view only: all roofs hidden or shown, as the engine's Alt+Q cheat (Turn Based
			// Input.cpp), so the inside of buildings can be watched (wall blood is only on inside walls).
			BOOLEAN fHide = ( sText == "/roofs off" );
			if ( gfWorldLoaded )
			{
				for ( INT32 x = 0; x < WORLD_MAX; x++ )
					for ( UINT16 usType = FIRSTROOF; usType <= LASTSLANTROOF; usType++ )
						HideStructOfGivenType( x, usType, fHide );
				InvalidateWorldRedundency();
				SetRenderFlags( RENDER_FLAG_FULL );
				Log( "%s: %s", IsHost() ? "host" : "client", sText.c_str() );
			}
			return TRUE;
		}
		if ( sText.compare( 0, 7, "/enemy " ) == 0 || sText == "/enemy" )
		{
			if ( IsHost() )
				HostPlaceEnemy( sText.size() > 7 ? sText.substr( 7 ) : "" );
			else
				ShowStatus( "Only the host can place enemies." );
			return TRUE;
		}
		if ( sText != "/soldiers" )
			return FALSE;


		UINT32 uiCount = 0;
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[i];
			INT16 sX, sY;

			if ( pSoldier == NULL || !pSoldier->bActive || !pSoldier->bInSector || !gfWorldLoaded )
				continue;
			uiCount++;
			ConvertGridNoToXY( pSoldier->sGridNo, &sX, &sY );
			UINT8 ubHeight = gAnimControl[ pSoldier->usAnimState ].ubEndHeight;
			ShowStatus( "soldier %u team %d at %d,%d level %d, dir %u %s, visible %d, life %d, public %d, breath %d, ap %d", i, pSoldier->bTeam, sX, sY,
				pSoldier->pathing.bLevel, pSoldier->ubDirection, ubHeight == ANIM_STAND ? "stand" : ubHeight == ANIM_CROUCH ? "crouch" :
				ubHeight == ANIM_PRONE ? "prone" : "other", pSoldier->bVisible, pSoldier->stats.bLife, gbPublicOpplist[ OUR_TEAM ][i],
				pSoldier->bBreath, pSoldier->bActionPoints );
		}
		ShowStatus( "%u soldiers in the sector, day %u %02u:%02u", uiCount, GetWorldDay(), GetWorldHour(), guiMin );
		return TRUE;
	}
}
