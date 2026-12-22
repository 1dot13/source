#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <string>
#include <vector>

#include "types.h"
#include "Game Clock.h"
#include "Overhead Types.h"
#include "Isometric Utils.h"
#include "jascreens.h"
#include "Map Information.h"
#include "Meanwhile.h"
#include "Overhead.h"
#include "screenids.h"
#include "strategicmap.h"
#include "worlddef.h"

// Base JA2's meanwhile scenes (the host decides, skip is host only; the
// scene's lines and talking heads on clients come with NPC talk). The host runs the scene as
// in single player. Its two sector loads (to the scene's sector and back) reach the clients as planned syncs
// (SECTOR_LOADING, CoopSync.cpp); the sync may be taken during the scene's conversation (HostCannotSaveReason). Here:
// the clients' notice of the host's "Meanwhile....." box, the refused ESC on a client, the client's camera on the scene,
// and the return with no sector loaded (TrashWorld: no SECTOR_LOADING, so a planned sync).

extern INT32	gusMeanWhileGridNo[];
extern void		InternalLocateGridNo( INT32 sGridNo, BOOLEAN fForce );

namespace coop
{
	static BOOLEAN	gfMeanwhileLocated = FALSE;		// client: the camera went to this scene's spot after the last load
	static BOOLEAN	gfMeanwhileShowAll = FALSE;		// client: SHOW_ALL_MERCS set here for the scene

	// The host sets SHOW_ALL_MERCS at the scene's fade-in (DoneFadeInMeanwhile, Meanwhile.cpp:651-658: not for
	// INTERROGATION) and clears it in EndMeanwhile (:861-863). The fade-in comes after the scene's sync is saved, so the
	// flag never reaches a client: no merc of ours is in the scene's sector, nobody sees Deidranna and Elliot there, and
	// they stay hidden. The client sets the flag itself with the scene's camera.
	static void MeanwhileClientShowAllOff( const char *pWhy )
	{
		if ( !gfMeanwhileShowAll )
			return;
		gfMeanwhileShowAll = FALSE;
		gTacticalStatus.uiFlags &= ~SHOW_ALL_MERCS;
		Log( "client: meanwhile: all soldiers shown no more (%s)", pWhy );
	}

	void MeanwhileHostBox()
	{
		if ( !IsHost() || !SessionIsConnected() )
			return;
		std::vector<UINT8> players = ClientPlayerIDs();
		for ( size_t i = 0; i < players.size(); i++ )
			SendNotice( players[i], "Meanwhile... the host decides whether to watch or skip the scene." );
		Log( "host: meanwhile %u: the box is up; %u player(s) told", (UINT32)GetMeanwhileID(), (UINT32)players.size() );
	}

	BOOLEAN MeanwhileClientSkipRefused()
	{
		if ( !IsClient() || !SessionIsConnected() )
			return FALSE;
		ShowStatus( "Only the host can skip a meanwhile scene." );
		Log( "client: ESC in meanwhile %u: refused (the host skips)", (UINT32)GetMeanwhileID() );
		return TRUE;
	}

	void MeanwhileHostReturnNoWorld()
	{
		if ( !IsHost() || !SessionIsConnected() )
			return;
		Log( "host: meanwhile %u ended with no sector loaded: planned sync for every client", (UINT32)GetMeanwhileID() );
		SyncHostPlannedForAll( "the host left a meanwhile scene with no sector loaded" );
	}

	void MeanwhileHostEvent( const char *pWhat, UINT8 ubID, UINT32 uiMinute )
	{
		if ( !IsActive() )
			return;
		Log( "%s: meanwhile %u %s: game minute %u (now %u)", IsHost() ? "host" : "client", (UINT32)ubID, pWhat, uiMinute,
			GetWorldTotalMin() );
	}

	void MeanwhileSyncLoaded()
	{
		gfMeanwhileLocated = FALSE;
	}

	void MeanwhileUpdate()
	{
		if ( !IsClient() )
			return;
		if ( !gfInMeanwhile )
		{
			gfMeanwhileLocated = FALSE;
			MeanwhileClientShowAllOff( "the scene is over" );
			return;
		}
		// The scene's sync save carries ENGAGED_IN_CONV (set from the box's OK to EndMeanwhile); the client's dialogue
		// handler then pauses and locks the pause (Dialogue Control.cpp:510-520, reason 14) and locks the UI. The
		// host's EndMeanwhile clears the flag, but only a save brings it here, and the save's load waits for a free map
		// screen (AllowedToExitFromMapscreenTo: PauseStateLocked): a client stuck there for good. A
		// host sync waiting here means the host's state moved on: leave the scene's conversation (the engine's handler
		// unlocks the pause and the UI when the flag goes; unlocked here too in case it does not run on this screen).
		// Not before the last lines are heard: the load waits for them, the scene's people stay in view.
		if ( SyncClientLoadPending() && !TalkClientLinesLeft() )
		{
			BOOLEAN fConv = ( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) != 0;
			BOOLEAN fLocked = PauseStateLocked();
			gTacticalStatus.uiFlags &= ~ENGAGED_IN_CONV;
			if ( fLocked )
				UnLockPauseState();
			gfInMeanwhile = FALSE;
			MeanwhileClientShowAllOff( "a host sync waits" );
			Log( "client: meanwhile %u: a host sync waits: the scene's conversation left here (conversation %d, pause lock %d)",
				(UINT32)GetMeanwhileID(), fConv, fLocked );
			return;
		}
		if ( gfMeanwhileLocated || !gfWorldLoaded || guiCurrentScreen != GAME_SCREEN || SyncClientSectorLoading() )
			return;
		gfMeanwhileLocated = TRUE;
		UINT8 ubID = GetMeanwhileID();
		INT32 sGridNo = gusMeanWhileGridNo[ ubID ];
		if ( TileIsOutOfBounds( sGridNo ) )
		{
			Log( "client: meanwhile %u: spot %d out of the map, camera not moved", (UINT32)ubID, sGridNo );
			return;
		}
		InternalLocateGridNo( sGridNo, TRUE );
		BOOLEAN fShowAll = ( ubID != INTERROGATION );
		if ( fShowAll && !( gTacticalStatus.uiFlags & SHOW_ALL_MERCS ) )
		{
			gTacticalStatus.uiFlags |= SHOW_ALL_MERCS;
			gfMeanwhileShowAll = TRUE;
		}
		Log( "client: meanwhile %u in %s: camera to %d, all soldiers shown %d", (UINT32)ubID,
			StrategicSectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str(), sGridNo, fShowAll );
	}
}
