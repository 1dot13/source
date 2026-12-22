#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <string>

#include "types.h"
#include "Soldier Control.h"
#include "Auto Bandage.h"
#include "Overhead.h"
#include "screenids.h"

extern BOOLEAN	gfBeginningAutoBandage;		// Auto Bandage.cpp
extern UINT32	guiAutoBandageSeconds;

// Auto bandage run by a client while the host is away. The engine's auto bandage (Auto Bandage.cpp) is the host's: its box comes after a won battle from
// tactical's own frame (HandleAutoBandagePending, gamescreen.cpp), "yes" puts the whole engine into bandage mode
// (gTacticalStatus.fAutoBandageMode: the medics' AI in HandleTeamServices, the game paused, faster animations) and
// shows the panel with Done, which locks the screen. With the host on its map screen or laptop (the background):
//   - the background tick runs the pending check, so the box comes; it goes to the first player in tactical by the
//     host away box route (TrapBoxOpening); that player's "yes" runs the box's callback on the host;
//   - the host runs bandage mode in the background (BandageBackground: HandleTeamServices and the time count, as
//     HandleAutoBandage does), without its tactical UI (no screen lock, no mouse region, no panel);
//   - that player (the bandager) gets BANDAGE begins and runs the engine's AutoBandage( TRUE ) for the panel: its
//     tactical frame is the engine's HandleAutoBandage (picture, panel, keys), without the medics' logic and without
//     the pause or the time warp (the host's clock comes by message);
//   - the bandager's ESC (before the end), Enter, Space or Done (after) go to the host as CMD_BANDAGE_END; the host
//     ends bandage mode (AutoBandage( FALSE ): its time warp) and sends BANDAGE ends; "complete" goes the same way;
//   - "some mercs could not be bandaged" goes to the bandager as a line;
//   - the host's way back to tactical waits for the end (MapExitRefused); the bandager leaving the game ends it.
// The host in tactical: unchanged (the host's panel; clients see the medics as before).

namespace coop
{
	enum { BANDAGE_BEGINS = 0, BANDAGE_COMPLETE = 1, BANDAGE_ENDS = 2 };

	static BOOLEAN	gfLocalUI = TRUE;		// this side shows the panel and locks its screen (set at the start)
	static UINT8	gubBandager = 0;		// host: the player who runs the panel (0: the host itself)
	static BOOLEAN	gfView = FALSE;			// client: the panel of the host's bandage is up
	static BOOLEAN	gfApplyingEnd = FALSE;	// client: the host's "ends" runs AutoBandage( FALSE )

	static const char *StepName( UINT8 ubOp )
	{
		return ubOp == BANDAGE_BEGINS ? "begins" : ubOp == BANDAGE_COMPLETE ? "complete" : ubOp == BANDAGE_ENDS ? "ends" : "?";
	}

	// Host: the bandage runs with its panel at a client.
	BOOLEAN BandageRemote()
	{
		return IsActive() && IsHost() && gTacticalStatus.fAutoBandageMode && gubBandager != 0;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Engine hooks (Auto Bandage.cpp)

	void BandageBegins()
	{
		gfLocalUI = TRUE;
		gubBandager = 0;
		if ( !IsActive() )
			return;
		if ( IsHost() && StrategicHostBackground() && guiCurrentScreen != GAME_SCREEN )
		{
			gubBandager = TimeFirstOtherInTactical();
			gfLocalUI = FALSE;
			Log( "host: auto bandage in the background (screen %u): the panel is %s's", guiCurrentScreen,
				gubBandager != 0 ? PlayerName( gubBandager ).c_str() : "nobody's" );
		}
	}

	BOOLEAN BandageLocalUI()
	{
		return gfLocalUI;
	}

	BOOLEAN BandageLogicHere()
	{
		return !ClientSkipsHostLogic();
	}

	BOOLEAN BandageEndRequest()
	{
		if ( !IsActive() || IsHost() || !gfView || gfApplyingEnd )
			return FALSE;
		CoopWriter msg( COOP_MSG_CMD_BANDAGE_END, NextSeq() );
		SendToHost( msg );
		Log( "client: auto bandage: the end asked of the host" );
		return TRUE;
	}

	BOOLEAN BandageFailedNotice( const CHAR16 *pText )
	{
		// Called after the mode is off (AutoBandage( FALSE )): the bandager of the bandage that ends stays set until the next begins.
		if ( !IsActive() || !IsHost() || gubBandager == 0 )
			return FALSE;
		SendNotice( gubBandager, "%s", WideToUtf8( pText ).c_str() );
		Log( "host: auto bandage: \"some could not be bandaged\" went to %s", PlayerName( gubBandager ).c_str() );
		return TRUE;
	}

	// From AutoBandageStep (begins, complete, ends): the host tells the bandager.
	void BandageStepSent( const char *pStep )
	{
		if ( !IsActive() || !IsHost() || gubBandager == 0 )
			return;
		UINT8 ubOp = !strcmp( pStep, "begins" ) ? BANDAGE_BEGINS : !strcmp( pStep, "complete" ) ? BANDAGE_COMPLETE : BANDAGE_ENDS;
		UINT32 uiSeq = NextSeq();
		CoopWriter msg( COOP_MSG_BANDAGE, uiSeq );
		msg.U8( ubOp );
		SendToPlayer( gubBandager, msg );
		Log( "host: seq %u BANDAGE %s to %s", uiSeq, pStep, PlayerName( gubBandager ).c_str() );
		// gubBandager and gfLocalUI stay until the next BandageBegins: AutoBandage( FALSE ) still asks them after "ends"
		// (the mouse region, the "could not be bandaged" box).
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	// From HostBackgroundTick, before ExecuteOverhead.
	void BandageBackground()
	{
		if ( gTacticalStatus.fAutoBandageMode )
		{
			if ( gfLocalUI )
				return;		// a bandage begun in tactical (the host cannot leave its panel)
			// As HandleAutoBandage, without its picture, panel and keys (the bandager has them).
			if ( gfBeginningAutoBandage )
			{
				SoldierID soldier = gTacticalStatus.Team[ OUR_TEAM ].bFirstID;
				for ( ; soldier <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++soldier )
				{
					if ( soldier->bActive && soldier->bInSector && soldier->aiData.bAction != 0 )
						soldier->aiData.bAction = 0;	// shadooow's fix for a hanging auto bandage
				}
				gfBeginningAutoBandage = FALSE;
			}
			HandleTeamServices( OUR_TEAM );
			if ( guiAutoBandageSeconds <= 120 )
				guiAutoBandageSeconds += 5;
			if ( gubBandager != 0 && !TimePlayerInTactical( gubBandager ) )
			{
				Log( "host: auto bandage: %s is no longer in tactical: it ends", PlayerName( gubBandager ).c_str() );
				AutoBandage( FALSE );
			}
			return;
		}
		// The box after a won battle (tactical's frame asks only while the host is there).
		if ( gTacticalStatus.fAutoBandagePending && TimeFirstOtherInTactical() != 0 )
			HandleAutoBandagePending();
	}

	// CMD_BANDAGE_END.
	void BandageHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		if ( !IsHost() )
			return;
		if ( !BandageRemote() || ubPlayer != gubBandager )
		{
			Log( "host: CMD_BANDAGE_END seq %u from %s ignored (bandage %d, bandager %u)", msg.Seq(), PlayerName( ubPlayer ).c_str(),
				(int)gTacticalStatus.fAutoBandageMode, gubBandager );
			return;
		}
		Log( "host: CMD_BANDAGE_END seq %u from %s: it ends", msg.Seq(), PlayerName( ubPlayer ).c_str() );
		AutoBandage( FALSE );
	}

	// The host's way back to tactical waits for the end.
	BOOLEAN BandageKeepsHostAway()
	{
		if ( !BandageRemote() )
			return FALSE;
		Log( "host: own map screen exit to tactical refused: %s runs the auto bandage", PlayerName( gubBandager ).c_str() );
		ShowStatus( "%s is bandaging: back to tactical after the end.", PlayerName( gubBandager ).c_str() );
		return TRUE;
	}

	void BandagePlayerLeft( UINT8 ubPlayer )
	{
		if ( BandageRemote() && ubPlayer == gubBandager )
		{
			Log( "host: auto bandage: the bandager left: it ends" );
			AutoBandage( FALSE );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: BANDAGE (on arrival)

	void BandageClientReceived( CoopReader &msg )
	{
		UINT8 ubOp = msg.U8();
		if ( !msg.OK() )
		{
			Log( "client: seq %u bad BANDAGE", msg.Seq() );
			return;
		}
		Log( "client: seq %u BANDAGE %s (view %d, screen %u)", msg.Seq(), StepName( ubOp ), (int)gfView, guiCurrentScreen );
		switch ( ubOp )
		{
			case BANDAGE_BEGINS:
				if ( gfView || guiCurrentScreen != GAME_SCREEN )
					break;
				gfView = TRUE;
				AutoBandage( TRUE );
				Log( "client: auto bandage panel up" );
				break;
			case BANDAGE_COMPLETE:
				if ( gfView )
					SetAutoBandageComplete();
				break;
			case BANDAGE_ENDS:
				if ( !gfView )
					break;
				gfApplyingEnd = TRUE;
				AutoBandage( FALSE );
				gfApplyingEnd = FALSE;
				gfView = FALSE;
				Log( "client: auto bandage panel closed" );
				break;
		}
	}
}
