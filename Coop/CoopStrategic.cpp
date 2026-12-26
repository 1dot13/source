#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <map>
#include <string>

#include "types.h"
#include "Assignments.h"
#include "Campaign Types.h"
#include "Dialogue Control.h"
#include "Event Pump.h"
#include "finances.h"
#include "Game Clock.h"
#include "gameloop.h"
#include "gamescreen.h"
#include "Interface Items.h"
#include "jascreens.h"
#include "laptop.h"
#include "Font Control.h"
#include "Render Dirty.h"
#include "Sound Control.h"
#include "soundman.h"
#include "vsurface.h"
#include "LaptopSave.h"
#include "Map Information.h"
#include "Map Screen Helicopter.h"
#include "Map Screen Interface.h"
#include "Map Screen Interface Bottom.h"
#include "Map Screen Interface Map.h"
#include "Map Screen Interface Map Inventory.h"
#include "Map Screen Interface TownMine Info.h"
#include "mapscreen.h"
#include "Meanwhile.h"
#include "Merc Contract.h"
#include "Merc Hiring.h"
#include "Game Event Hook.h"
#include "Overhead.h"
#include "merc entering.h"
extern BOOLEAN	gfHandleHeli;			// Merc Entering.cpp
extern BOOLEAN	gfTacticalDoHeliRun;	// gamescreen.cpp
extern UINT32	guiLastTacticalRealTime;	// Strategic Turns.cpp
extern BOOLEAN	gfMeanwhileTryingToStart;	// Meanwhile.cpp
extern BOOLEAN	gfContractRenewalSquenceOn;	// Merc Contract.cpp
extern BOOLEAN	gfLockPauseState;			// Game Clock.cpp
extern BOOLEAN	gfPauseDueToPlayerGamePause;
#include "Tactical Turns.h"
#include "rt time defines.h"
#include "Timer Control.h"
#ifdef JA2UB
#include "Ja25_Tactical.h"
#endif
#include "PreBattle Interface.h"
#include "Queen Command.h"
#include "Quests.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Squads.h"
#include "strategic.h"
#include "strategicmap.h"
#include "Strategic Movement.h"
#include "Strategic Pathing.h"
#include "ub_config.h"
#include "worlddef.h"
#include "physics.h"
#include "environment.h"
#include "interface Dialogue.h"
#include "Bullets.h"

// Screens (only
// the host switches between tactical and the map screen, clients follow).
//
// Mode: TACTICAL (GAME_SCREEN) or STRATEGIC (MAP_SCREEN, LAPTOP_SCREEN). Message boxes, fades, the chat box, options
// and the other screens keep the last mode. The host watches its own screen every frame (whatever caused the switch:
// a button, a key, a world event) and sends SCREEN (mode, its loaded sector) when the mode changes, and again after it
// took a sync (the client's load drops what it had applied; the save itself remembers the host's screen).
//
// SCREEN is a result in the client's playback queue at the host's tactical time, kept for re-queueing after a sync
// like ENV: every result before the switch is applied first. The host's tactical time stands still off tactical, so
// everything the host sends from the map screen carries the time of the switch and is applied at once. (The client's
// own time is not set back to the host's: it reaches the switch's time before applying it, and may be up to the
// playback's extrapolation past it; setting it back would make it run that time twice.)
//
// The client follows, retrying each frame while it cannot yet:
//   to STRATEGIC: from tactical as the map button does (gfEnteringMapScreen); on its laptop or map screen nothing.
//   to TACTICAL: its laptop closes (fExitingLaptopFlag, as the laptop's exit button); on the map screen local UI the
//     exit check refuses on is closed (route plotting, sector inventory), then the exit to tactical is requested;
//     while the exit check refuses (a talking face, a popup, an item on the cursor) it waits and logs why. Only into
//     the sector the client has loaded: a different sector comes as the host's savegame.
// A client's own switches are refused with a line on screen: the map screen entry in tactical (every path ends at
// gfEnteringMapScreen == 2 in MainGameScreenHandle), the map screen's exit to tactical (button, ESC, any caller of
// RequestTriggerExitFromMapscreen) and loads (the load screen exit, quick load). Its laptop and options stay local.
//
// Different screens, first step: while the host plays tactical a client may
// go to the map screen and the laptop on its own and come back when it likes (MapEntryRefused, MapExitRefused allow
// it then). The host going to strategic still takes everyone along; when it comes back, a client that left tactical
// on its own stays (gfOwnAway; a battle's pre-battle panel and the start clear it: StrategicPulledIn), the others
// follow from the map screen (a laptop is never closed: an alert instead). While a
// client is away (StrategicClientAway) it applies the host's state on arrival and drops what is only shown
// (CoopControl.cpp); back in tactical its playback point jumps to the host's time, and the host checks it at once
// (CoopTime.cpp, PLAYER_STATE's mode). Alerts while away: combat starts, the players' turn (an interrupt too), the
// host's sector change (StrategicAlert: the status line, a sound, the laptop's alert strip).
//
// Client gates: strategic code that changes state runs only on the host (ClientSkipsHostLogicAt in the engine hooks);
// each gate logs its first skip, and the counts go to the log when the client arrives on a screen.
//
// Test aids (chat): "/quest laptop" (host: ends UB's QUEST_FIX_LAPTOP: the laptop's web pages work), "/money <n>"
// (host: a deposit, as the laptop's cheat key; "/money set <balance>"), "/contract <merc> <hours>" (host: the contract ends that many hours
// from now; its events are not moved), "/sectorinfo [x y]" (both: ownership, garrison, militia,
// enemies and mercs of a sector, default the loaded one); "/militia <x> <y> <n>" (host: green militia of a sector),
// "/fact <id> <value>" (host: one quest fact); "/squad <merc> <n|new>" (host: the merc into squad n or the first
// empty one), "/route <merc> <x> <y>" (host: plot and confirm a route; the squad leaves at once), "/enemies <x> <y> <n>"
// (host: a sector's garrison: n troops, nothing else), "/group enemy <x> <y> <n>" and "/group remove [<id>]" (host: a
// stationary enemy group made and removed, for the quiet group create and remove on a client); "/landing <x> <y>" (host:
// the arrival sector of hired mercs, as a save or Lua's SetDefaultArrivalSector sets it), "/arrive
// <merc> <minutes>" (host: the merc's squad between sectors, or the hired merc in transit, arrives that many minutes from
// now: the arrival event moved as the engine moves it, so a test waits in tactical for seconds, not hours).

// Engine state without a header (Laptop/laptop.cpp).
extern BOOLEAN	fExitingLaptopFlag;

namespace coop
{
	enum ScreenMode
	{
		SCREEN_NONE = 0,		// not known / keeps the last
		SCREEN_TACTICAL,
		SCREEN_STRATEGIC,
	};

	static const char *ModeText( UINT8 ubMode )
	{
		return ubMode == SCREEN_TACTICAL ? "tactical" : ubMode == SCREEN_STRATEGIC ? "strategic" : "none";
	}

	static UINT8 ModeOfScreen( UINT32 uiScreen )
	{
		if ( uiScreen == GAME_SCREEN )
			return SCREEN_TACTICAL;
		if ( uiScreen == MAP_SCREEN || uiScreen == LAPTOP_SCREEN || uiScreen == SHOPKEEPER_SCREEN )	// a shop: away too
			return SCREEN_STRATEGIC;
		return SCREEN_NONE;
	}

	static std::string SectorText( INT16 sX, INT16 sY, INT8 bZ )
	{
		char zText[32];
		if ( sX < 1 || sX > 16 || sY < 1 || sY > 16 )
			_snprintf( zText, sizeof(zText), "none (%d,%d,%d)", sX, sY, bZ );
		else if ( bZ == 0 )
			_snprintf( zText, sizeof(zText), "%c%d", 'A' + sY - 1, sX );
		else
			_snprintf( zText, sizeof(zText), "%c%d level %d", 'A' + sY - 1, sX, bZ );
		zText[ sizeof(zText) - 1 ] = '\0';
		return zText;
	}

	std::string StrategicSectorText( INT16 sX, INT16 sY, INT8 bZ )
	{
		return SectorText( sX, sY, bZ );
	}

	// Client gates.
	static std::map<std::string, UINT32>	gGateSkips;

	BOOLEAN ClientSkipsHostLogicAt( const char *pWhere )
	{
		if ( !ClientSkipsHostLogic() )
			return FALSE;
		UINT32 &uiCount = gGateSkips[ pWhere ];
		if ( uiCount++ == 0 )
			Log( "client: gate: %s skipped (host logic; first time)", pWhere );
		return TRUE;
	}

	// The UB custom map scan on a client: SetUpValidCampaignSectors sets fCampaignSector
	// for the campaign sectors, AddCustomMap clears it again unless the sector is visited or loaded here
	// (Strategic Movement Costs.cpp AddCustomMap). A client runs it after every sync load, with the synced sector loaded
	// or visited; the host never reloads: H10 1 on the client, 0 on the host (STRAT_CHECK differed, repaired).
	static std::vector<SECTORINFO>	gSectorsBeforeScan;
	static BOOLEAN					gfSectorScanKept = FALSE;

	void SectorScanBegin()
	{
		gfSectorScanKept = ClientSkipsHostLogic();
		if ( gfSectorScanKept )
			gSectorsBeforeScan = SectorInfo;
	}

	void SectorScanEnd()
	{
		if ( !gfSectorScanKept )
			return;
		gfSectorScanKept = FALSE;
		if ( gSectorsBeforeScan.size() != SectorInfo.size() )
		{
			Log( "client: custom map scan: sector list size changed (%u -> %u), scan result kept",
				(UINT32)gSectorsBeforeScan.size(), (UINT32)SectorInfo.size() );
			return;
		}
		UINT32 uiChanged = 0;
		std::string sText;
		for ( size_t i = 0; i < SectorInfo.size(); i++ )
		{
			if ( memcmp( &SectorInfo[i], &gSectorsBeforeScan[i], sizeof(SECTORINFO) ) == 0 )
				continue;
			if ( uiChanged++ < 8 )
				sText += std::string( sText.empty() ? "" : ", " ) + SectorText( (INT16)( i % 16 + 1 ), (INT16)( i / 16 + 1 ), 0 );
		}
		SectorInfo = gSectorsBeforeScan;
		Log( "client: custom map scan: %u sectors changed here, the host's values kept (%s)", uiChanged, sText.c_str() );
	}

	static void LogGateCounts()
	{
		if ( gGateSkips.empty() )
			return;
		std::string sText;
		for ( std::map<std::string, UINT32>::iterator it = gGateSkips.begin(); it != gGateSkips.end(); ++it )
			sText += ( sText.empty() ? "" : ", " ) + it->first + " " + std::to_string( it->second );
		Log( "client: gates skipped so far: %s", sText.c_str() );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	static UINT8	gubHostMode = SCREEN_NONE;		// the world's mode (sent in SCREEN): tactical while the loaded sector runs
	static UINT8	gubHostPlayer = SCREEN_NONE;	// the host player's own screen mode (the vote table's "who is where")
	static BOOLEAN	gfHostBackground = FALSE;		// the host is on strategic, the loaded sector runs for others
	static UINT32	guiBgFrames = 0, guiBgTac = 0, guiBgReal = 0, guiBgMuted = 0, guiBgTurns = 0;
	static UINT32		guiBgEventMuted = 0;		// of these, from the queued game events (HostDequeGameEvents)
	static BOOLEAN	gfHostResend = FALSE;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	static void HostSend( const char *pWhy )
	{
		gfHostResend = FALSE;
		if ( !HostSends() )
			return;

		StratGroupsFlush( "SCREEN" );		// the strategic state as it is at the switch
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_SCREEN, uiSeq );

		msg.U8( gubHostMode );
		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		msg.U8( gfWorldLoaded ? 1 : 0 );
		SendToClients( msg );
		Log( "host: seq %u SCREEN %s, sector %s (screen %u, %s)", uiSeq, ModeText( gubHostMode ),
			SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str(), guiCurrentScreen, pWhy );
	}

	static void HostUpdate()
	{
		UINT8 ubNow = ModeOfScreen( guiCurrentScreen );

		if ( ubNow == SCREEN_NONE )
			ubNow = gubHostPlayer;		// boxes, fades, chat, options: the last mode
		gubHostPlayer = ubNow;
		// the host on strategic while another player is in tactical: the
		// loaded sector runs on (HostBackgroundTick on the map screen); nobody in tactical: it freezes as in single player.
		BOOLEAN fBackground = ubNow == SCREEN_STRATEGIC && gfWorldLoaded && TimeOthersInTactical() && !IsPreBattleInterfaceActive();
		if ( fBackground != gfHostBackground )
		{
			gfHostBackground = fBackground;
			if ( fBackground )
			{
				guiBgFrames = 0;
				guiBgTac = PlaybackLocalTac();
				guiBgReal = GetTickCount();
				guiBgMuted = guiSoundMuted;
				guiBgEventMuted = 0;
				guiBgTurns = 0;
				Log( "host: background tactical on (screen %u; in tactical: others)", guiCurrentScreen );
			}
			else
			{
				if ( ( guiCurrentScreen == MAP_SCREEN || guiCurrentScreen == LAPTOP_SCREEN ) && giTimeCompressMode == TIME_COMPRESS_X1 )
					SetGameTimeCompressionLevel( TIME_COMPRESS_X0 );	// as the map screen's entry: the clock stops with nobody in tactical
				Log( "host: background tactical off (screen %u): tactical time ran %u ms of %u ms (%u frames, %u real-time turns, %u sounds not played, %u of them from game events)",
					guiCurrentScreen, PlaybackLocalTac() - guiBgTac, GetTickCount() - guiBgReal, guiBgFrames, guiBgTurns, guiSoundMuted - guiBgMuted, guiBgEventMuted );
			}
		}
		if ( fBackground )
			ubNow = SCREEN_TACTICAL;	// the world's mode: clients stay where they are
		if ( gubHostMode == SCREEN_NONE )
		{
			gubHostMode = ubNow;
			if ( ubNow != SCREEN_NONE )
				Log( "host: screen mode %s (screen %u)", ModeText( ubNow ), guiCurrentScreen );
			return;
		}
		if ( ubNow != gubHostMode )
		{
			gubHostMode = ubNow;
			Log( "host: screen mode %s (screen %u)", ModeText( ubNow ), guiCurrentScreen );
			HostSend( "switched" );
		}
		else if ( gfHostResend )
			HostSend( "again after a sync" );
	}

	BOOLEAN StrategicHostInStrategic()
	{
		return IsHost() && gubHostMode == SCREEN_STRATEGIC;
	}

	BOOLEAN BackgroundTimers()
	{
		return gfHostBackground;
	}

	// The sector runs while this player is on the map screen or the laptop: a panel made now (the turn's end closes the
	// inventory, UIHandleEndTurn) would draw its buttons there. EnterTacticalScreen makes it.
	BOOLEAN NoTacticalPanelNow()
	{
		return ( guiCurrentScreen == MAP_SCREEN || guiCurrentScreen == LAPTOP_SCREEN ) && ( StrategicHostBackground() || ClientSkipsHostLogic() );
	}

	BOOLEAN StrategicHostBackground()
	{
		return IsHost() && gfHostBackground;
	}

	HostMuteScope::HostMuteScope()
	{
		fWas = gfSoundMuteScope;
		if ( StrategicHostBackground() )
			gfSoundMuteScope = TRUE;
	}

	HostMuteScope::~HostMuteScope()
	{
		gfSoundMuteScope = fWas;
	}

	// The map screen's and the laptop's DequeAllGameEvents: the queued shots (S_FIREWEAPON) of the loaded sector sound
	// there, after HostBackgroundTick's scope ended.
	void HostDequeGameEvents()
	{
		HostMuteScope	mute;
		UINT32			uiMuted = guiSoundMuted;
		DequeAllGameEvents( TRUE );
		guiBgEventMuted += guiSoundMuted - uiMuted;
	}

	// Host, each map screen frame (after HandleStrategicTurn, before DequeAllGameEvents): the loaded sector's tactical
	// logic from MainGameScreenHandle without the picture, the input and the screen's own boxes.
	void HostBackgroundTick()
	{
		if ( !IsHost() || !gfHostBackground || ( guiCurrentScreen != MAP_SCREEN && guiCurrentScreen != LAPTOP_SCREEN && guiCurrentScreen != SHOPKEEPER_SCREEN ) || !gfWorldLoaded )
			return;
		guiBgFrames++;
		HostMuteScope	mute;
		// The clock runs in real time while others play (tactical time must flow). The map
		// screen's entry sets X0 (mapscreen.cpp:4810: the clock stops); X1 here, X0 again when the background ends.
		if ( giTimeCompressMode == TIME_COMPRESS_X0 )
		{
			SetGameTimeCompressionLevel( TIME_COMPRESS_X1 );
			static UINT32 uiFailed = 0;
			if ( giTimeCompressMode == TIME_COMPRESS_X0 )
			{
				if ( uiFailed++ == 0 )
					Log( "host: background: the clock could not be set to real time (screen %u; logged once)", guiCurrentScreen );
			}
			else
				Log( "host: background: the clock runs in real time (X1; screen %u)", guiCurrentScreen );
		}
		if ( gTacticalStatus.fEnemySightingOnTheirTurn &&
			( GetJA2Clock() - gTacticalStatus.uiTimeSinceDemoOn > 3000 || !ClientPlayerIDs().empty() ) )
		{
			// As MainGameScreenHandle: the pause on an enemy sighting in their turn ends (at once in multiplayer).
			if ( gTacticalStatus.ubCurrentTeam != gbPlayerNum )
				gTacticalStatus.ubEnemySightingOnTheirTurnEnemyID->AdjustNoAPToFinishMove( FALSE );
			gTacticalStatus.ubEnemySightingOnTheirTurnEnemyID->flags.fPauseAllAnimation = FALSE;
			gTacticalStatus.fEnemySightingOnTheirTurn = FALSE;
		}
		EnvironmentController( TRUE );
		HandleWaitTimerForNPCTrigger();
		CheckCustomizableTimer();	// the timed story events
		SimulateWorld();
		// HandleStrategicTurn's tactical part (Strategic Turns.cpp): it returns on the map screen without compression, so
		// the sector's real-time turn (bomb timers, gas and smoke, bleeding, corpses, reinforcements joining) runs here.
		if ( !GamePaused() && !( ( gTacticalStatus.uiFlags & TURNBASED ) && ( gTacticalStatus.uiFlags & INCOMBAT ) ) )
		{
			if ( GetJA2Clock() - guiLastTacticalRealTime > NUM_REAL_SEC_PER_TACTICAL_TURN )
			{
				HandleTacticalEndTurn();
				guiBgTurns++;
				Log( "host: background real-time turn %u (screen %u)", guiBgTurns, guiCurrentScreen );
				guiLastTacticalRealTime = GetJA2Clock();
			}
		}
		else
			guiLastTacticalRealTime = GetJA2Clock();
		BandageBackground();		// auto bandage with its panel at a client (CoopBandage.cpp)
		UpdateBullets();
		ExecuteOverhead();
#ifdef JA2UB
		HandlePowerGenAlarm();		// item 2: the power plant alarm
#endif
		// Item 2: hired mercs arriving in the loaded sector only ask for a run (gfTacticalDoHeliRun, Merc Hiring.cpp);
		// MainGameScreenHandle starts it. Started here without its camera move (the host is not looking).
		if ( gfTacticalDoHeliRun && !gfHandleHeli )
		{
			Log( "host: background, the helicopter run starts" );
			gfIngagedInDrop = FALSE;
			StartHelicopterRun();
			gfTacticalDoHeliRun = FALSE;
		}
		HandleHeliDrop();			// item 2: hired mercs drop in (its UI lock ends with the drop)
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The host's laptop with the clock running (option C). Single player pauses
	// the game on the laptop (laptop.cpp EnterLaptop); here the pause holds only while nobody else is in tactical. With
	// the clock running, the loaded sector runs (HostBackgroundTick) and the state events with it (UpdateClock lets the
	// laptop through, Game Clock.cpp). A box or panel of the world takes the host to the map screen first: a world box
	// (it waits for the map screen, CoopBox.cpp), the contract renewal sequence, a pre-battle quote or panel, a meanwhile
	// scene.

	static BOOLEAN	gfLaptopUnpaused = FALSE;	// co-op took the laptop's own pause off
	static std::string	gsLaptopLeave;			// why the host must leave the laptop ("": it need not)

	BOOLEAN LaptopClockRuns()
	{
		return IsHost() && gfHostBackground && guiCurrentScreen == LAPTOP_SCREEN;
	}

	void LaptopMustLeave( const char *pWhy )
	{
		if ( !IsHost() || guiCurrentScreen != LAPTOP_SCREEN || !gsLaptopLeave.empty() )
			return;
		gsLaptopLeave = pWhy;
	}

	BOOLEAN LaptopFrame()
	{
		if ( !IsHost() || !IsActive() )
			return FALSE;
		if ( gfHostBackground && !gfLaptopUnpaused && GamePaused() && !gfLockPauseState && !gfPauseDueToPlayerGamePause )
		{
			UnPauseGame();
			gfLaptopUnpaused = TRUE;
			Log( "host: laptop: the clock runs (others are in tactical)" );
		}
		else if ( !gfHostBackground && gfLaptopUnpaused )
		{
			PauseGame();
			gfLaptopUnpaused = FALSE;
			Log( "host: laptop: the clock stops (nobody else is in tactical)" );
		}
		HostBackgroundTick();
		if ( gsLaptopLeave.empty() )
		{
			if ( gfContractRenewalSquenceOn )
				gsLaptopLeave = "the contract renewal sequence";
			else if ( gfMeanwhileTryingToStart )
				gsLaptopLeave = "a meanwhile scene";
			else if ( IsPreBattleInterfaceActive() )
				gsLaptopLeave = "the pre-battle panel";
		}
		if ( gsLaptopLeave.empty() )
			return FALSE;
		static std::string sLogged;
		if ( sLogged != gsLaptopLeave )
		{
			sLogged = gsLaptopLeave;
			Log( "host: laptop: to the map screen for %s", gsLaptopLeave.c_str() );
			ShowStatus( "Co-op: to the map screen for %s.", gsLaptopLeave.c_str() );
		}
		return TRUE;
	}

	void LaptopLeft()
	{
		if ( gfLaptopUnpaused )
			Log( "host: laptop left with the clock running" );
		gfLaptopUnpaused = FALSE;
		gsLaptopLeave.clear();
	}

	static UINT8	gubHostModeSeen = SCREEN_NONE;		// client: the host's mode from its last SCREEN (kept over a sync)

	void StrategicSyncTaken()
	{
		if ( IsHost() )
			gfHostResend = TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static UINT8		gubWanted = SCREEN_NONE;
	static INT16		gsWantX = 0, gsWantY = 0;
	static INT8			gbWantZ = 0;
	static UINT32		guiWantedSince = 0;
	static BOOLEAN		gfArrived = TRUE;
	static BOOLEAN		gfOwnMapEntry = FALSE;		// co-op asked for the map screen (the entry is not refused)
	static BOOLEAN		gfOwnExitRequest = FALSE;	// co-op's own exit request runs now
	static std::string	gsWaitLogged;
	static BOOLEAN		gfWaitShown = FALSE;
	static UINT8		gubClientMode = SCREEN_NONE;	// this game's mode (boxes, chat, options keep the last)
	static BOOLEAN		gfOwnAway = FALSE;			// the player left tactical on its own (not the host's SCREEN, a battle or the start)
	static BOOLEAN		gfWasAway = FALSE;			// off tactical while the host plays tactical (StrategicClientAway)
	static UINT32		guiAwaySince = 0;
	static BOOLEAN		gfBackToMap = FALSE;		// a sync load ended in tactical; this game was on the map screen or laptop
	static BOOLEAN		gfAlertCombat = FALSE, gfAlertTurn = FALSE;		// what the last away alert saw
	static std::string	gsAlert;					// the laptop's alert strip (LaptopAlertDraw)
	static UINT32		guiAlertSince = 0;
	static BOOLEAN		gfAlertDrawn = FALSE;
	static void			ClientAwayUpdate();

	static UINT8 ClientMode()
	{
		UINT8 ubHere = ModeOfScreen( guiCurrentScreen );
		if ( ubHere != SCREEN_NONE )
			gubClientMode = ubHere;
		return gubClientMode;
	}

	UINT8 StrategicLocalMode()
	{
		UINT8 ubMode = IsHost() ? gubHostPlayer : ClientMode();
		return ubMode == SCREEN_TACTICAL ? COOP_MODE_TACTICAL : ubMode == SCREEN_STRATEGIC ? COOP_MODE_STRATEGIC : 0;
	}

	BOOLEAN StrategicHostInTactical()
	{
		if ( IsHost() )
			return gubHostMode == SCREEN_TACTICAL;
		return IsClient() && gubHostModeSeen == SCREEN_TACTICAL;
	}

	// Off tactical (map screen, laptop, a box over them) while the host plays tactical, not following the host back.
	BOOLEAN StrategicClientAway()
	{
		return IsClient() && ClientSkipsHostLogic() && gubHostModeSeen == SCREEN_TACTICAL && ClientMode() == SCREEN_STRATEGIC && gfArrived;
	}

	void StrategicAlert( const char *pFormat, ... )
	{
		char	zText[256];
		va_list	argptr;
		va_start( argptr, pFormat );
		vsnprintf( zText, sizeof(zText), pFormat, argptr );
		va_end( argptr );
		zText[ sizeof(zText) - 1 ] = '\0';
		Log( "%s: alert: %s", IsHost() ? "host" : "client", zText );
		ShowStatus( "%s", zText );
		// Not a sound of the sector: heard on the away host too (HostMuteScope).
		BOOLEAN fMuted = gfSoundMuteScope;
		gfSoundMuteScope = FALSE;
		PlayJA2Sample( EMAIL_ALERT, RATE_11025, HIGHVOLUME, 1, MIDDLEPAN );
		gfSoundMuteScope = fMuted;
		gsAlert = zText;
		guiAlertSince = GetTickCount();
	}

	// The playback point moves only while tactical runs (CoopPlayback.cpp): off tactical the host's results are applied
	// as they arrive ("Playback on a switch"). Not while following the host back to
	// tactical: results after its SCREEN wait for this game's tactical time again.
	BOOLEAN StrategicAppliesOnArrival()
	{
		if ( !IsClient() || ClientMode() != SCREEN_STRATEGIC )
			return FALSE;
		return !( gubWanted == SCREEN_TACTICAL && !gfArrived );
	}

	static void ClientWait( const std::string &sWhy, BOOLEAN fTellPlayer )
	{
		if ( sWhy != gsWaitLogged )
		{
			gsWaitLogged = sWhy;
			Log( "client: following the host to %s: waiting, %s", ModeText( gubWanted ), sWhy.c_str() );
		}
		if ( fTellPlayer && !gfWaitShown && GetTickCount() - guiWantedSince >= 1000 )
		{
			gfWaitShown = TRUE;
			ShowStatus( "The host went to %s: %s.", ModeText( gubWanted ), sWhy.c_str() );
		}
	}

	// Why AllowedToExitFromMapscreenTo( MAP_EXIT_TO_TACTICAL ) says no (Strategic/Map Screen Interface Bottom.cpp, the
	// same checks in its order). fPlayer: the player can clear it.
	static std::string MapExitReason( BOOLEAN &fPlayer )
	{
		fPlayer = FALSE;
		if ( fLeavingMapScreen )
			return "the map screen is being left";
		if ( !gfAtLeastOneMercWasHired )
			return "no merc was ever hired";
		if ( gbExitingMapScreenToWhere != -1 && gbExitingMapScreenToWhere != MAP_EXIT_TO_TACTICAL )
			return "the map screen is going elsewhere (exit " + std::to_string( (int)gbExitingMapScreenToWhere ) + ")";
		if ( !DialogueQueueIsEmpty() )
			return "someone is talking";
		if ( PauseStateLocked() )
			return "an event has locked the time";
		fPlayer = TRUE;
		if ( fMapInventoryItem )
			return "put down the item on the cursor";
		if ( fShowUpdateBox || fShowTownInfo || sSelectedMilitiaTown != 0 )
			return "close the open box (update, town info or militia)";
		fPlayer = FALSE;
		if ( gfContractRenewalSquenceOn )
			return "contract renewals are running";
		if ( fDisableDueToBattleRoster || fDisableMapInterfaceDueToBattle || IsPreBattleInterfaceActive() )
			return "a battle is about to start";
		if ( !CanGoToTacticalInSector( sSelMapX, sSelMapY, (UINT8)iCurrentMapSectorZ ) )
			return "no merc can go to tactical in " + SectorText( sSelMapX, sSelMapY, (INT8)iCurrentMapSectorZ );
		fPlayer = TRUE;
		if ( fShowMapInventoryPool )
			return "close the sector inventory";
		fPlayer = FALSE;
		return "the map screen refuses (another reason)";
	}

	static void ClientMapToTactical()
	{
		if ( !gfWorldLoaded || gsWantX != gWorldSectorX || gsWantY != gWorldSectorY || gbWantZ != gbWorldSectorZ )
		{
			ClientWait( "the host is in " + SectorText( gsWantX, gsWantY, gbWantZ ) + ", this game has " +
				( gfWorldLoaded ? SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ) : std::string( "no sector" ) ) +
				" loaded (a sector change comes as the host's game)", FALSE );
			return;
		}
		if ( gbExitingMapScreenToWhere == MAP_EXIT_TO_TACTICAL || fLeavingMapScreen )
			return;		// under way

		// Local UI that must not stay open or that the exit check refuses on (the map screen's ESC closes them the same way).
		if ( GetSelectedDestChar() != -1 || fPlotForHelicopter || fPlotForMilitia )
		{
			AbortMovementPlottingMode();
			Log( "client: route plotting aborted (the host went to tactical)" );
		}
		if ( fShowMapInventoryPool && !fMapInventoryItem && !InSectorStackPopup() && !InItemStackPopup() )
		{
			fShowMapInventoryPool = FALSE;
			CreateDestroyMapInventoryPoolButtons( FALSE );
			Log( "client: sector inventory closed (the host went to tactical)" );
		}
		if ( sSelMapX != gWorldSectorX || sSelMapY != gWorldSectorY || iCurrentMapSectorZ != gbWorldSectorZ )
			ChangeSelectedMapSector( gWorldSectorX, gWorldSectorY, gbWorldSectorZ );

		gfOwnExitRequest = TRUE;
		RequestTriggerExitFromMapscreen( MAP_EXIT_TO_TACTICAL );
		gfOwnExitRequest = FALSE;

		if ( gbExitingMapScreenToWhere == MAP_EXIT_TO_TACTICAL )
		{
			Log( "client: following the host to tactical in %s", SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str() );
			return;
		}
		BOOLEAN		fPlayer;
		std::string	sWhy = MapExitReason( fPlayer );
		ClientWait( sWhy, fPlayer );
	}

	static void ClientFollow()
	{
		if ( gubWanted == SCREEN_NONE || gfArrived || !ClientSkipsHostLogic() || SyncClientBusy() )
			return;
		if ( guiPendingScreen != NO_PENDING_SCREEN )
			return;		// a switch is under way

		if ( ModeOfScreen( guiCurrentScreen ) == gubWanted )
		{
			Log( "client: now %s (screen %u), %u ms after the host's SCREEN was applied", ModeText( gubWanted ), guiCurrentScreen,
				GetTickCount() - guiWantedSince );
			LogGateCounts();
			gfArrived = TRUE;
			gfOwnMapEntry = FALSE;
			return;
		}

		if ( gubWanted == SCREEN_STRATEGIC )
		{
			if ( guiCurrentScreen != GAME_SCREEN )
				return ClientWait( "screen " + std::to_string( guiCurrentScreen ) + " is open", FALSE );
			// A meanwhile scene that ends on the host's map screen: its people stay in view until the last line is heard; then
			// the host's game, here by now, loads (the map screen came at once, the load after the lines).
			if ( gfInMeanwhile && TalkClientLinesLeft() )
				return ClientWait( "the scene's last lines", FALSE );
			if ( !gfOwnMapEntry )
			{
				gfOwnMapEntry = TRUE;
				if ( !gfEnteringMapScreen )
					gfEnteringMapScreen = TRUE;		// as GoToMapScreenFromTactical (Tactical/Interface Panels.cpp)
				Log( "client: following the host to the map screen" );
			}
			return;
		}

		// To tactical.
		if ( guiCurrentScreen == LAPTOP_SCREEN )
		{
			if ( !fExitingLaptopFlag )
			{
				fExitingLaptopFlag = TRUE;		// as the laptop's exit button; LeaveLapTopScreen goes to the map screen
				Log( "client: closing my laptop (the host went to tactical)" );
				ShowStatus( "The host went to tactical: your laptop closes." );
			}
			return;
		}
		if ( guiCurrentScreen == MAP_SCREEN )
			return ClientMapToTactical();
		ClientWait( "screen " + std::to_string( guiCurrentScreen ) + " is open", FALSE );
	}

	static void ClientApplyScreen( CoopReader &msg )
	{
		UINT8	ubMode = msg.U8();
		INT16	sX = (INT16)msg.U16();
		INT16	sY = (INT16)msg.U16();
		INT8	bZ = (INT8)msg.U8();
		UINT8	ubLoaded = msg.U8();

		if ( !msg.OK() || ( ubMode != SCREEN_TACTICAL && ubMode != SCREEN_STRATEGIC ) )
		{
			Log( "client: bad SCREEN from the host" );
			return;
		}
		Log( "client: seq %u SCREEN %s, host in %s%s (here: screen %u, %s, tactical time %u, host's %u)", msg.Seq(), ModeText( ubMode ),
			SectorText( sX, sY, bZ ).c_str(), ubLoaded ? "" : " (not loaded)", guiCurrentScreen,
			ModeText( ModeOfScreen( guiCurrentScreen ) ), PlaybackClientTac(), msg.TacTime() );
		gubHostModeSeen = ubMode;
		if ( ubMode != gubWanted || gfArrived )
		{
			guiWantedSince = GetTickCount();
			gsWaitLogged.clear();
			gfWaitShown = FALSE;
		}
		if ( ubMode != gubWanted )
			gfOwnMapEntry = FALSE;
		gubWanted = ubMode;
		gsWantX = sX;
		gsWantY = sY;
		gbWantZ = bZ;
		gfArrived = FALSE;
		if ( ubMode == SCREEN_TACTICAL && ClientMode() == SCREEN_STRATEGIC && ( gfOwnAway || ( guiCurrentScreen == LAPTOP_SCREEN && !fExitingLaptopFlag ) ) )
		{
			// Own pace: a client that left tactical on its own, or is on its laptop, stays.
			Log( "client: the host is back in tactical; this game stays on screen %u (%s)", guiCurrentScreen,
				gfOwnAway ? "it left tactical on its own" : "the laptop is not closed" );
			gfArrived = TRUE;
			gfOwnAway = TRUE;		// from now on it is away by its own choice
			StrategicAlert( "The host is back in tactical: the game runs. Come back when you like." );
			return;
		}
		ClientFollow();		// at once if it can (the rest of this frame's queue is applied after it)
	}

	BOOLEAN StrategicClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_SCREEN )
			return FALSE;
		ClientApplyScreen( msg );
		return TRUE;
	}

	void StrategicSyncLoaded()
	{
		// The load ends on the host's screen of the save; SCREENs newer than the save are queued again.
		// A client that was away (map screen, laptop) goes back to the map screen once the load is in tactical
		// (the laptop can not be reopened where it was).
		if ( IsClient() && gubHostModeSeen == SCREEN_TACTICAL && gubClientMode == SCREEN_STRATEGIC )
		{
			gfBackToMap = TRUE;
			Log( "client: sync loaded while away: back to the map screen once in tactical" );
		}
		gubWanted = SCREEN_NONE;
		gfArrived = TRUE;
		gfOwnMapEntry = FALSE;
	}

	// Client: a screen of its own (its shop): it left tactical on its own, as by the map button.
	void StrategicOwnAway( const char *pWhy )
	{
		if ( !IsClient() )
			return;
		Log( "client: away on its own: %s", pWhy );
		gfOwnAway = TRUE;
	}

	// The game took this player to strategic (a battle's pre-battle panel, the campaign's start): not away by its own
	// choice, so it follows the host back to tactical (these pull everyone in).
	void StrategicPulledIn( const char *pWhy )
	{
		if ( !IsClient() )
			return;
		if ( gfOwnAway )
			Log( "client: %s: this game follows the host again (it was away on its own)", pWhy );
		gfOwnAway = FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Engine hooks

	BOOLEAN MapEntryRefused()
	{
		if ( !ClientSkipsHostLogic() || gfOwnMapEntry || !gfWorldLoaded )
			return FALSE;
		if ( ShopKeepsInTactical() )
		{
			ShowStatus( "Close the shop first." );
			return TRUE;
		}
		if ( TalkKeepsInTactical() )
		{
			// the talking player stays in tactical.
			Log( "client: own map screen entry refused: my talk is open" );
			ShowStatus( "Finish the talk first." );
			return TRUE;
		}
		if ( gubHostModeSeen == SCREEN_TACTICAL && !SyncClientBusy() )
		{
			// the host plays on; this game takes the state while away.
			Log( "client: own map screen entry (the host plays tactical on)" );
			gfOwnAway = TRUE;
			return FALSE;
		}
		Log( "client: own map screen entry refused (screen %u)", guiCurrentScreen );
		ShowStatus( "The host switches screens; ask in the chat." );
		return TRUE;
	}

	// A client's own exit goes into the loaded sector: the engine refuses a client's exit to another selected sector without
	// a word (AllowedToExitFromMapscreenTo, is_client check), so select the loaded one first.
	static BOOLEAN OwnMercsInSector( INT16 sX, INT16 sY, INT8 bZ )
	{
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[ i ];
			if ( pSoldier != NULL && pSoldier->bActive && ControlOwnerOf( pSoldier ) == LocalPlayerID() && !pSoldier->flags.fBetweenSectors &&
				pSoldier->sSectorX == sX && pSoldier->sSectorY == sY && pSoldier->bSectorZ == bZ )
				return TRUE;
		}
		return FALSE;
	}

	static void OwnExitSelectsLoaded()
	{
		if ( sSelMapX != gWorldSectorX || sSelMapY != gWorldSectorY || iCurrentMapSectorZ != gbWorldSectorZ )
		{
			Log( "client: own exit: the loaded %s selected (was %s)", SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str(),
				SectorText( sSelMapX, sSelMapY, (INT8)iCurrentMapSectorZ ).c_str() );
			ChangeSelectedMapSector( gWorldSectorX, gWorldSectorY, gbWorldSectorZ );
		}
	}

	BOOLEAN MapExitRefused( INT8 bExitToWhere )
	{
		if ( IsHost() && bExitToWhere == MAP_EXIT_TO_TACTICAL && BandageKeepsHostAway() )
			return TRUE;
		// another sector loads from the map screen only when nobody is in
		// tactical (the players there would lose theirs). Into the loaded sector the host goes as before.
		if ( IsHost() && IsActive() && bExitToWhere == MAP_EXIT_TO_TACTICAL && gfWorldLoaded && TimeOthersInTactical() &&
			( sSelMapX != gWorldSectorX || sSelMapY != gWorldSectorY || iCurrentMapSectorZ != gbWorldSectorZ ) )
		{
			Log( "host: own map screen exit to %s refused: others are in tactical in %s", SectorText( sSelMapX, sSelMapY, (INT8)iCurrentMapSectorZ ).c_str(),
				SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str() );
			ShowStatus( "Others play in %s: another sector loads only when nobody is in tactical. Select %s to join them.",
				SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str(), SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str() );
			return TRUE;
		}
		if ( !ClientSkipsHostLogic() || gfOwnExitRequest )
			return FALSE;
		if ( bExitToWhere == MAP_EXIT_TO_LOAD )
		{
			Log( "client: own map screen exit to the load screen refused" );
			ShowStatus( "In co-op only the host loads a game." );
			return TRUE;
		}
		// A client goes only into the loaded sector (the host loads sectors). Another sector selected where the player has
		// mercs is refused with a line, not swapped for the loaded one (the client's mercs in A9, A9
		// selected, the client landed in A10). A sector without the player's mercs (browsing the map) still means "back
		// into the loaded sector" (OwnExitSelectsLoaded).
		if ( bExitToWhere == MAP_EXIT_TO_TACTICAL && gfArrived && gfWorldLoaded &&
			( sSelMapX != gWorldSectorX || sSelMapY != gWorldSectorY || iCurrentMapSectorZ != gbWorldSectorZ ) &&
			OwnMercsInSector( sSelMapX, sSelMapY, (INT8)iCurrentMapSectorZ ) )
		{
			Log( "client: own map screen exit to %s refused: %s is the loaded sector", SectorText( sSelMapX, sSelMapY, (INT8)iCurrentMapSectorZ ).c_str(),
				SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str() );
			ShowStatus( "Only the host loads a sector; %s is loaded. Select %s to go there, or ask the host to load %s.",
				SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str(), SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str(),
				SectorText( sSelMapX, sSelMapY, (INT8)iCurrentMapSectorZ ).c_str() );
			return TRUE;
		}
		if ( bExitToWhere == MAP_EXIT_TO_TACTICAL && gubHostModeSeen == SCREEN_TACTICAL && gfArrived && gfWorldLoaded && !SyncClientBusy() )
		{
			Log( "client: own map screen exit to tactical (the host plays tactical)" );
			OwnExitSelectsLoaded();
			return FALSE;		// into the loaded sector (MapExitToTactical)
		}
		if ( bExitToWhere == MAP_EXIT_TO_TACTICAL && gubHostModeSeen == SCREEN_STRATEGIC && gfArrived && gfWorldLoaded && !SyncClientBusy() &&
			!IsPreBattleInterfaceActive() )
		{
			// the frozen sector runs again once a player is in tactical (the host's
			// map screen runs it).
			Log( "client: own map screen exit to tactical (the host is on strategic: the sector runs again)" );
			OwnExitSelectsLoaded();
			gfOwnAway = FALSE;
			return FALSE;
		}
#ifdef JA2UB
		if ( bExitToWhere == MAP_EXIT_TO_TACTICAL || bExitToWhere == MAP_EXIT_TO_INTRO_SCREEN )
#else
		if ( bExitToWhere == MAP_EXIT_TO_TACTICAL )
#endif
		{
			Log( "client: own map screen exit %d refused", (int)bExitToWhere );
			ShowStatus( "The host switches screens; ask in the chat." );
			return TRUE;
		}
		return FALSE;
	}

	void MapExitToTactical()
	{
		if ( !ClientSkipsHostLogic() || !gfWorldLoaded )
			return;
		if ( sSelMapX == gWorldSectorX && sSelMapY == gWorldSectorY && iCurrentMapSectorZ == gbWorldSectorZ )
			return;
		Log( "client: map exit to tactical in the loaded %s, not the selected %s (a client never loads a sector itself)",
			SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str(), SectorText( sSelMapX, sSelMapY, (INT8)iCurrentMapSectorZ ).c_str() );
		sSelMapX = gWorldSectorX;
		sSelMapY = gWorldSectorY;
		iCurrentMapSectorZ = gbWorldSectorZ;
	}

	BOOLEAN ClientCannotLoad()
	{
		return ClientSkipsHostLogic();
	}

	BOOLEAN ClientRefusesLoad()
	{
		if ( !ClientCannotLoad() )
			return FALSE;
		Log( "client: own load refused (screen %u)", guiCurrentScreen );
		ShowStatus( "In co-op only the host loads a game." );
		return TRUE;
	}

	std::string StrategicOpenProblem()
	{
		// The new-game laptop's first exit runs InitNewGame: the campaign
		// exists before that exit (InitNewGame's second call only sets gubScreenCount, Strategic/Game Init.cpp), a
		// client skips InitNewGame at the exit (laptop.cpp) and cannot leave before the host's start
		// (ClientRefusesLaptopExit), and the start reaches it as the laptop kind's "newgame" field (CoopStratGroups.cpp).
		return "";
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids

	static SOLDIERTYPE *TeamMercByName( const char *zMerc )
	{
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && pSoldier->ubProfile != NO_PROFILE &&
				_stricmp( WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ).c_str(), zMerc ) == 0 )
				return pSoldier;
		}
		return NULL;
	}

	static void ChatSectorInfo( const std::string &sArgs )
	{
		int iX = gWorldSectorX, iY = gWorldSectorY;
		if ( !sArgs.empty() && ( sscanf( sArgs.c_str(), "%d %d", &iX, &iY ) != 2 ) )
			return ShowStatus( "Usage: /sectorinfo [x y] (H9: 9 8)" );
		if ( iX < 1 || iX > 16 || iY < 1 || iY > 16 )
			return ShowStatus( "/sectorinfo: no sector %d,%d.", iX, iY );

		SECTORINFO	*pSector = &SectorInfo[ SECTOR( iX, iY ) ];
		char		zText[400];
		_snprintf( zText, sizeof(zText), "%s: %s, garrison troops %u elites %u admins %u creatures %u tanks %u jeeps %u robots %u, "
			"stationary enemies %u, mobile enemies %u, militia %u/%u/%u, player mercs %u, flags 0x%x",
			SectorText( (INT16)iX, (INT16)iY, 0 ).c_str(), StrategicMap[ CALCULATE_STRATEGIC_INDEX( iX, iY ) ].fEnemyControlled ? "enemy" : "player",
			pSector->ubNumTroops, pSector->ubNumElites, pSector->ubNumAdmins, pSector->ubNumCreatures, pSector->ubNumTanks,
			pSector->ubNumJeeps, pSector->ubNumRobots, NumStationaryEnemiesInSector( (INT16)iX, (INT16)iY ),
			NumMobileEnemiesInSector( (INT16)iX, (INT16)iY ), pSector->ubNumberOfCivsAtLevel[ GREEN_MILITIA ],
			pSector->ubNumberOfCivsAtLevel[ REGULAR_MILITIA ], pSector->ubNumberOfCivsAtLevel[ ELITE_MILITIA ],
			PlayerMercsInSector( (UINT8)iX, (UINT8)iY, 0 ), pSector->uiFlags );
		zText[ sizeof(zText) - 1 ] = '\0';
		Log( "%s: /sectorinfo %s", IsHost() ? "host" : "client", zText );
		ShowStatus( "/sectorinfo %s", zText );
	}

	// Test aids (host): squads, routes, a sector's garrison, a stationary enemy group.
	static UINT8		gubAidGroup = 0;		// the last group /group enemy made
	// These aids run from the host's next map screen frame, not inside the chat box (its own screen, 28): the engine
	// calls behind them check the screen, e.g. SetCurrentSquad does its tactical panel work unless on the map screen or
	// laptop (Tactical/Squads.cpp:851-855), RemoveSoldierFromTacticalSector moves the tactical selection only on
	// GAME_SCREEN (Tactical/Overhead.cpp:10091).
	static std::string	gsAidPending;

	static BOOLEAN StrategicChatCommandS2b( const std::string &sText, BOOLEAN fSquad, BOOLEAN fRoute, BOOLEAN fEnemies )
	{
		char	zMerc[64], zWhich[16];
		int		iX = 0, iY = 0, iCount = 0;
		if ( fSquad )
		{
			// The engine call the map screen's squad menu makes (AddCharacterToSquad; "new": AddCharacterToUniqueSquad, the
			// first empty squad, Tactical/Squads.cpp:456).
			if ( sscanf( sText.c_str() + 7, "%63s %15s", zMerc, zWhich ) != 2 )
				return ShowStatus( "Usage: /squad <merc> <n|new>" ), TRUE;
			SOLDIERTYPE *p = TeamMercByName( zMerc );
			if ( p == NULL )
				return ShowStatus( "/squad: no merc called '%s' on the team.", zMerc ), TRUE;
			INT8	bBefore = p->bAssignment;
			UINT8	ubGroupBefore = p->ubGroupID;
			INT32	iSquad = -1;
			if ( _stricmp( zWhich, "new" ) == 0 )
				iSquad = AddCharacterToUniqueSquad( p );
			else
			{
				int n = atoi( zWhich );
				if ( n < 1 || n > NUMBER_OF_SQUADS )
					return ShowStatus( "Usage: /squad <merc> <n|new>" ), TRUE;
				iSquad = AddCharacterToSquad( p, (INT8)( n - 1 ) ) ? n - 1 : -1;
			}
			Log( "host: /squad %s %s: assignment %d -> %d, group %u -> %u (%s)", zMerc, zWhich, bBefore, p->bAssignment, ubGroupBefore,
				p->ubGroupID, iSquad >= 0 ? "done" : "refused" );
			ShowStatus( "/squad: %s is in squad %d.", zMerc, p->bAssignment + 1 );
			return TRUE;
		}
		if ( fRoute )
		{
			// What the map screen's plotting and its confirmation do for one merc: the click on the destination
			// (mapscreen.cpp:6634-6636: PlotPathForCharacter, which copies the path to the merc's squad, Map Screen Interface
			// Map.cpp:1963), the confirming click (mapscreen.cpp:13280: RebuildWayPointsForAllSelectedCharsGroups ->
			// RebuildWayPointsForGroupPath for the merc's group). The UI parts (confirm mode, HandleNewDestConfirmation's
			// quote) are left out. The first waypoint starts the move at once (AddWaypointToPGroup -> InitiateGroupMovementToNextSector,
			// Strategic Movement.cpp:643-647).
			if ( sscanf( sText.c_str() + 7, "%63s %d %d", zMerc, &iX, &iY ) != 3 || iX < 1 || iX > 16 || iY < 1 || iY > 16 )
				return ShowStatus( "Usage: /route <merc> <x> <y>" ), TRUE;
			SOLDIERTYPE *p = TeamMercByName( zMerc );
			if ( p == NULL )
				return ShowStatus( "/route: no merc called '%s' on the team.", zMerc ), TRUE;
			if ( p->flags.fBetweenSectors )
				return ShowStatus( "/route: %s is between sectors.", zMerc ), TRUE;
			PlotPathForCharacter( p, (INT16)iX, (INT16)iY, FALSE );
			INT32 iLength = GetLengthOfMercPath( p );
			if ( iLength <= 0 )
			{
				Log( "host: /route %s to %s: no path", zMerc, SectorText( (INT16)iX, (INT16)iY, 0 ).c_str() );
				return ShowStatus( "/route: no route for %s to %s.", zMerc, SectorText( (INT16)iX, (INT16)iY, 0 ).c_str() ), TRUE;
			}
			UINT8 ubGroup = GetSoldierGroupId( p );
			RebuildWayPointsForGroupPath( GetSoldierMercPathPtr( p ), ubGroup );
			GROUP *pGroup = GetGroup( ubGroup );
			Log( "host: /route %s to %s: path %d, group %u: between %d, next %d,%d, arrival %u (now %u), traverse %u", zMerc,
				SectorText( (INT16)iX, (INT16)iY, 0 ).c_str(), iLength, ubGroup, pGroup ? pGroup->fBetweenSectors : -1,
				pGroup ? pGroup->ubNextX : -1, pGroup ? pGroup->ubNextY : -1, pGroup ? pGroup->uiArrivalTime : 0, GetWorldTotalMin(),
				pGroup ? pGroup->uiTraverseTime : 0 );
			ShowStatus( "/route: %s's squad is on its way to %s.", zMerc, SectorText( (INT16)iX, (INT16)iY, 0 ).c_str() );
			return TRUE;
		}
		if ( fEnemies )
		{
			// A sector's garrison (UB sets it with SetNumberJa25EnemiesInSurfaceSector, Ja25 Strategic Ai.cpp): n troops.
			if ( sscanf( sText.c_str() + 9, "%d %d %d", &iX, &iY, &iCount ) != 3 || iX < 1 || iX > 16 || iY < 1 || iY > 16 ||
				iCount < 0 || iCount > 255 )
				return ShowStatus( "Usage: /enemies <x> <y> <troops>" ), TRUE;
			SECTORINFO &sector = SectorInfo[ SECTOR( iX, iY ) ];
			Log( "host: /enemies %s: troops %u elites %u admins %u tanks %u jeeps %u robots %u -> troops %d only",
				SectorText( (INT16)iX, (INT16)iY, 0 ).c_str(), sector.ubNumTroops, sector.ubNumElites, sector.ubNumAdmins,
				sector.ubNumTanks, sector.ubNumJeeps, sector.ubNumRobots, iCount );
			sector.ubNumTroops = (UINT8)iCount;
			sector.ubNumElites = sector.ubNumAdmins = sector.ubNumTanks = sector.ubNumJeeps = sector.ubNumRobots = 0;
			ShowStatus( "/enemies: %s has %d troops.", SectorText( (INT16)iX, (INT16)iY, 0 ).c_str(), iCount );
			return TRUE;
		}
		// /group
		if ( sscanf( sText.c_str() + 7, "%15s", zWhich ) != 1 )
			return ShowStatus( "Usage: /group enemy <x> <y> <n> | /group remove [<id>]" ), TRUE;
		if ( _stricmp( zWhich, "enemy" ) == 0 )
		{
			// A stationary enemy group (no waypoints, no events: Strategic Movement.cpp:715-800).
			if ( sscanf( sText.c_str() + 13, "%d %d %d", &iX, &iY, &iCount ) != 3 || iX < 1 || iX > 16 || iY < 1 || iY > 16 ||
				iCount < 1 || iCount > 20 )
				return ShowStatus( "Usage: /group enemy <x> <y> <troops>" ), TRUE;
			GROUP *pGroup = CreateNewEnemyGroupDepartingFromSector( SECTOR( iX, iY ), 0, (UINT8)iCount, 0, 0, 0, 0 );
			gubAidGroup = pGroup != NULL ? pGroup->ubGroupID : 0;
			Log( "host: /group enemy %s %d: group %u", SectorText( (INT16)iX, (INT16)iY, 0 ).c_str(), iCount, gubAidGroup );
			ShowStatus( "/group: enemy group %u in %s.", gubAidGroup, SectorText( (INT16)iX, (INT16)iY, 0 ).c_str() );
			return TRUE;
		}
		if ( _stricmp( zWhich, "remove" ) == 0 )
		{
			int iID = gubAidGroup;
			if ( sText.size() > 14 && sscanf( sText.c_str() + 14, "%d", &iID ) != 1 )
				return ShowStatus( "Usage: /group remove [<id>]" ), TRUE;
			GROUP *pGroup = iID > 0 && iID < 256 ? GetGroup( (UINT8)iID ) : NULL;
			if ( pGroup == NULL || pGroup->usGroupTeam == OUR_TEAM )
				return ShowStatus( "/group: no enemy group %d.", iID ), TRUE;
			RemoveGroup( (UINT8)iID );		// the engine's removal (RemovePGroup)
			Log( "host: /group remove %d: removed", iID );
			ShowStatus( "/group: group %d removed.", iID );
			if ( iID == gubAidGroup )
				gubAidGroup = 0;
			return TRUE;
		}
		return ShowStatus( "Usage: /group enemy <x> <y> <n> | /group remove [<id>]" ), TRUE;
	}

	BOOLEAN StrategicChatCommand( const std::string &sText )
	{
		if ( sText == "/sectorinfo" || sText.compare( 0, 12, "/sectorinfo " ) == 0 )
		{
			ChatSectorInfo( sText.size() > 12 ? sText.substr( 12 ) : "" );
			return TRUE;
		}
		BOOLEAN fQuest = sText.compare( 0, 7, "/quest " ) == 0;
		BOOLEAN fMoney = sText.compare( 0, 7, "/money " ) == 0;
		BOOLEAN fContract = sText.compare( 0, 10, "/contract " ) == 0;
		BOOLEAN fMilitia = sText.compare( 0, 9, "/militia " ) == 0;
		BOOLEAN fFact = sText.compare( 0, 6, "/fact " ) == 0;
		BOOLEAN fSquad = sText.compare( 0, 7, "/squad " ) == 0;
		BOOLEAN fRoute = sText.compare( 0, 7, "/route " ) == 0;
		BOOLEAN fEnemies = sText.compare( 0, 9, "/enemies " ) == 0;
		BOOLEAN fGroup = sText.compare( 0, 7, "/group " ) == 0;
		BOOLEAN fLanding = sText.compare( 0, 9, "/landing " ) == 0;
		BOOLEAN fArrive = sText.compare( 0, 8, "/arrive " ) == 0;
		if ( !fQuest && !fMoney && !fContract && !fMilitia && !fFact && !fSquad && !fRoute && !fEnemies && !fGroup && !fLanding && !fArrive )
			return FALSE;
		if ( !IsHost() )
		{
			ShowStatus( "%s: host only (test aid).", sText.substr( 0, sText.find( ' ' ) ).c_str() );
			return TRUE;
		}

		if ( fQuest )
		{
			if ( sText.substr( 7 ) != "laptop" )
				return ShowStatus( "Usage: /quest laptop" ), TRUE;
#ifdef JA2UB
			UINT8 ubBefore = gubQuest[ QUEST_FIX_LAPTOP ];
			EndQuest( QUEST_FIX_LAPTOP, -1, -1 );
			Log( "host: /quest laptop: QUEST_FIX_LAPTOP %u -> %u (laptop quest option %u)", ubBefore, gubQuest[ QUEST_FIX_LAPTOP ],
				gGameUBOptions.LaptopQuestEnabled );
			ShowStatus( "/quest laptop: the laptop quest is done." );
#else
			ShowStatus( "/quest laptop: Unfinished Business only." );
#endif
			return TRUE;
		}
		if ( fArrive )
		{
			char zName[64] = "";
			int iMinutes = 0;
			if ( sscanf( sText.c_str() + 8, "%63s %d", zName, &iMinutes ) != 2 || iMinutes < 1 || iMinutes > 24 * 60 )
				return ShowStatus( "Usage: /arrive <merc> <minutes>" ), TRUE;
			SOLDIERTYPE *p = TeamMercByName( zName );
			if ( p == NULL )
				return ShowStatus( "/arrive: no merc called '%s' on the team.", zName ), TRUE;
			UINT32 uiWhen = GetWorldTotalMin() + (UINT32)iMinutes;
			if ( p->bAssignment == IN_TRANSIT )
			{
				// A hired merc: EVENT_DELAYED_HIRING_OF_MERC with the soldier id (Tactical/Merc Hiring.cpp:327, 460).
				UINT32 uiBefore = p->uiTimeSoldierWillArrive;
				DeleteStrategicEvent( EVENT_DELAYED_HIRING_OF_MERC, p->ubID );
				p->uiTimeSoldierWillArrive = uiWhen;
				AddStrategicEvent( EVENT_DELAYED_HIRING_OF_MERC, uiWhen, p->ubID );
				Log( "host: /arrive %s (in transit): arrival %u -> %u (now %u)", zName, uiBefore, uiWhen, GetWorldTotalMin() );
				ShowStatus( "/arrive: %s arrives in %d minutes.", zName, iMinutes );
				return TRUE;
			}
			GROUP *pGroup = p->flags.fBetweenSectors ? GetGroup( p->ubGroupID ) : NULL;
			if ( pGroup == NULL || !pGroup->fBetweenSectors )
				return ShowStatus( "/arrive: %s is neither between sectors nor in transit.", zName ), TRUE;
			// As PrepareGroupsForSimultaneousArrival moves a group's arrival (Strategic Movement.cpp:2556-2565).
			UINT32 uiBefore = pGroup->uiArrivalTime;
			DeleteStrategicEvent( EVENT_GROUP_ARRIVAL, pGroup->ubGroupID );
			DeleteStrategicEvent( EVENT_GROUP_ABOUT_TO_ARRIVE, pGroup->ubGroupID );
			SetGroupArrivalTime( pGroup, uiWhen );
			AddStrategicEvent( EVENT_GROUP_ARRIVAL, pGroup->uiArrivalTime, pGroup->ubGroupID );
			Log( "host: /arrive %s: group %u to %d,%d, arrival %u -> %u (now %u)", zName, pGroup->ubGroupID, pGroup->ubNextX,
				pGroup->ubNextY, uiBefore, uiWhen, GetWorldTotalMin() );
			ShowStatus( "/arrive: %s's squad arrives in %d minutes.", zName, iMinutes );
			return TRUE;
		}
		if ( fLanding )
		{
			// The engine's hired-merc arrival takes the merc there (MercArrivesCallback, Tactical/Merc Hiring.cpp:510, with
			// fUseLandingZoneForArrival); CheckForValidArrivalSector moves it back if enemy air is active there.
			int iX = 0, iY = 0;
			if ( sscanf( sText.c_str() + 9, "%d %d", &iX, &iY ) != 2 || iX < 1 || iX > 16 || iY < 1 || iY > 16 )
				return ShowStatus( "Usage: /landing <x> <y> (H9: 9 8)" ), TRUE;
			Log( "host: /landing %s -> %s", SectorText( gsMercArriveSectorX, gsMercArriveSectorY, 0 ).c_str(),
				SectorText( (INT16)iX, (INT16)iY, 0 ).c_str() );
			gsMercArriveSectorX = (INT16)iX;
			gsMercArriveSectorY = (INT16)iY;
			ShowStatus( "/landing: hired mercs arrive in %s.", SectorText( (INT16)iX, (INT16)iY, 0 ).c_str() );
			return TRUE;
		}
		if ( fMoney )
		{
			int iAmount = 0;
			// "/money set <balance>" (a race for the last affordable IMP): the difference, also below 0.
			BOOLEAN fSet = sText.compare( 7, 4, "set " ) == 0;
			if ( fSet && sscanf( sText.c_str() + 11, "%d", &iAmount ) == 1 && iAmount >= 0 && iAmount != LaptopSaveInfo.iCurrentBalance )
				iAmount -= LaptopSaveInfo.iCurrentBalance;
			else if ( fSet || sscanf( sText.c_str() + 7, "%d", &iAmount ) != 1 || iAmount <= 0 )
				return ShowStatus( "Usage: /money <amount> | /money set <balance>" ), TRUE;
			INT32 iBefore = LaptopSaveInfo.iCurrentBalance;
			AddTransactionToPlayersBook( ANONYMOUS_DEPOSIT, 0, GetWorldTotalMin(), iAmount );		// as the laptop's cheat key
			Log( "host: /money %d: balance %d -> %d", iAmount, iBefore, LaptopSaveInfo.iCurrentBalance );
			ShowStatus( "/money: balance %d.", LaptopSaveInfo.iCurrentBalance );
			return TRUE;
		}
		if ( fMilitia )
		{
			// Test aid: a sector group change (the green militia count only; nothing else is told).
			int iX = 0, iY = 0, iCount = 0;
			if ( sscanf( sText.c_str() + 9, "%d %d %d", &iX, &iY, &iCount ) != 3 || iX < 1 || iX > 16 || iY < 1 || iY > 16 ||
				iCount < 0 || iCount > 255 )
				return ShowStatus( "Usage: /militia <x> <y> <green count>" ), TRUE;
			UINT16 &usGreen = SectorInfo[ SECTOR( iX, iY ) ].ubNumberOfCivsAtLevel[ GREEN_MILITIA ];
			UINT16 usBefore = usGreen;
			usGreen = (UINT16)iCount;
			Log( "host: /militia %s: green militia %u -> %u", SectorText( (INT16)iX, (INT16)iY, 0 ).c_str(), usBefore, usGreen );
			ShowStatus( "/militia: %s has %u green militia.", SectorText( (INT16)iX, (INT16)iY, 0 ).c_str(), usGreen );
			return TRUE;
		}
		if ( fFact )
		{
			// Test aid: a quests group change.
			int iFact = 0, iValue = 0;
			if ( sscanf( sText.c_str() + 6, "%d %d", &iFact, &iValue ) != 2 || iFact < 0 || iFact >= NUM_FACTS || iValue < 0 || iValue > 255 )
				return ShowStatus( "Usage: /fact <id> <value>" ), TRUE;
			UINT8 ubBefore = gubFact[ iFact ];
			gubFact[ iFact ] = (UINT8)iValue;
			Log( "host: /fact %d: %u -> %u", iFact, ubBefore, gubFact[ iFact ] );
			ShowStatus( "/fact %d: %u.", iFact, gubFact[ iFact ] );
			return TRUE;
		}

		if ( fSquad || fRoute || fEnemies || fGroup )
		{
			if ( !gsAidPending.empty() )
				return ShowStatus( "%s: waiting for the last one (%s).", sText.substr( 0, sText.find( ' ' ) ).c_str(), gsAidPending.c_str() ), TRUE;
			gsAidPending = sText;
			Log( "host: %s: runs on the map screen", sText.c_str() );
			return TRUE;
		}

		char	zMerc[64];
		int		iHours = 0;
		if ( sscanf( sText.c_str() + 10, "%63s %d", zMerc, &iHours ) != 2 || iHours < 0 )
			return ShowStatus( "Usage: /contract <merc> <hours>" ), TRUE;
		SOLDIERTYPE *pSoldier = TeamMercByName( zMerc );
		if ( pSoldier == NULL )
			return ShowStatus( "/contract: no merc called '%s' on the team.", zMerc ), TRUE;
		INT32 iBefore = pSoldier->iEndofContractTime;
		pSoldier->iEndofContractTime = (INT32)GetWorldTotalMin() + iHours * 60;
		Log( "host: /contract %s (%u, kind %u): end of contract %d -> %d (now %u)", zMerc, (UINT16)pSoldier->ubID,
			pSoldier->ubWhatKindOfMercAmI, iBefore, pSoldier->iEndofContractTime, GetWorldTotalMin() );
		ShowStatus( "/contract: %s's contract ends in %d hours.", zMerc, iHours );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	void StrategicUpdate()
	{
		static UINT32 uiLoggedScreen = (UINT32)-1;		// test aid: every screen change in the log
		if ( guiCurrentScreen != uiLoggedScreen )
		{
			Log( "%s: screen %u -> %u", IsHost() ? "host" : "client", uiLoggedScreen, guiCurrentScreen );
			uiLoggedScreen = guiCurrentScreen;
		}
		// Test aid (a merc the host hired for a client was missing from the host's list): the map
		// screen's team list, logged when its mercs change.
		if ( guiCurrentScreen == MAP_SCREEN )
		{
			static std::string sLoggedList;
			std::string sList;
			UINT32 uiCount = 0;
			for ( INT32 i = 0; i < CODE_MAXIMUM_NUMBER_OF_PLAYER_SLOTS; i++ )
			{
				if ( !gCharactersList[ i ].fValid )
					continue;
				SOLDIERTYPE *pSoldier = gCharactersList[ i ].usSolID;
				sList += ( uiCount++ ? ", " : "" ) + WideToUtf8( pSoldier->GetName() );
			}
			if ( sList != sLoggedList )
			{
				Log( "%s: map team list: %u mercs: %s", IsHost() ? "host" : "client", uiCount, sList.c_str() );
				sLoggedList = sList;
			}
		}

		if ( IsHost() )
		{
			if ( !gsAidPending.empty() && guiCurrentScreen == MAP_SCREEN )
			{
				std::string sAid = gsAidPending;
				gsAidPending.clear();
				StrategicChatCommandS2b( sAid, sAid.compare( 0, 7, "/squad " ) == 0, sAid.compare( 0, 7, "/route " ) == 0,
					sAid.compare( 0, 9, "/enemies " ) == 0 );
			}
			HostUpdate();
		}
		else if ( IsClient() )
		{
			ClientFollow();
			ClientAwayUpdate();
		}
	}

	void StrategicStop()
	{
		LogGateCounts();
		gGateSkips.clear();
		gubHostMode = SCREEN_NONE;
		gubHostPlayer = SCREEN_NONE;
		gfHostBackground = FALSE;
		gfHostResend = FALSE;
		gubWanted = SCREEN_NONE;
		gfArrived = TRUE;
		gfOwnMapEntry = FALSE;
		gfOwnExitRequest = FALSE;
		gsAidPending.clear();
		gsWaitLogged.clear();
		gubClientMode = SCREEN_NONE;
		gubHostModeSeen = SCREEN_NONE;
		gfOwnAway = FALSE;
		gfWasAway = FALSE;
		gfBackToMap = FALSE;
		gfAlertCombat = gfAlertTurn = FALSE;
		gsAlert.clear();
		gfAlertDrawn = FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The laptop's alert strip: the chat log is not drawn on the laptop.

	#define ALERT_SHOW_MS		15000

	void LaptopAlertDraw()
	{
		if ( !IsActive() || guiCurrentScreen != LAPTOP_SCREEN )
			return;
		// The laptop draws its balance only with the whole screen: a change by the other side stayed unseen.
		static INT32 iShownBalance = 0;
		if ( iShownBalance != LaptopSaveInfo.iCurrentBalance )
		{
			Log( "%s: laptop: balance %d -> %d, drawn again", IsHost() ? "host" : "client", iShownBalance, LaptopSaveInfo.iCurrentBalance );
			iShownBalance = LaptopSaveInfo.iCurrentBalance;
			fPausedReDrawScreenFlag = TRUE;
		}
		BOOLEAN fShow = !gsAlert.empty() && GetTickCount() - guiAlertSince < ALERT_SHOW_MS;
		if ( !fShow )
		{
			if ( gfAlertDrawn )
			{
				gfAlertDrawn = FALSE;
				fPausedReDrawScreenFlag = TRUE;		// the page under the strip (at the next frame: this one's flag is cleared right after us)
			}
			return;
		}
		INT16 sLeft = LAPTOP_SCREEN_UL_X, sRight = LAPTOP_SCREEN_LR_X, sBottom = LAPTOP_SCREEN_LR_Y, sTop = sBottom - 16;
		ColorFillVideoSurfaceArea( FRAME_BUFFER, sLeft, sTop, sRight, sBottom, Get16BPPColor( FROMRGB( 0, 0, 0 ) ) );
		std::wstring sWide = Utf8ToWide( gsAlert );
		SetFont( FONT12ARIAL );
		SetFontForeground( ( ( GetTickCount() - guiAlertSince ) / 500 ) % 2 ? FONT_YELLOW : FONT_WHITE );
		SetFontBackground( FONT_BLACK );
		SetFontShadow( NO_SHADOW );
		mprintf( sLeft + 4, sTop + 3, L"%s", sWide.c_str() );
		SetFontShadow( DEFAULT_SHADOW );
		InvalidateRegion( sLeft, sTop, sRight, sBottom );
		gfAlertDrawn = TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Away from tactical (client)

	static BOOLEAN OwnMercInSector()
	{
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && pSoldier->bInSector && pSoldier->stats.bLife > 0 && ControlOwnerOf( pSoldier ) == LocalPlayerID() )
				return TRUE;
		}
		return FALSE;
	}

	static void ClientAwayUpdate()
	{
		BOOLEAN fAway = StrategicClientAway();
		if ( fAway && !gfWasAway )
		{
			gfWasAway = TRUE;
			guiAwaySince = GetTickCount();
			gfAlertCombat = ( gTacticalStatus.uiFlags & INCOMBAT ) ? TRUE : FALSE;
			gfAlertTurn = gfAlertCombat && gTacticalStatus.ubCurrentTeam == OUR_TEAM;
			Log( "client: away from tactical (screen %u, the host plays tactical): the host's state is applied, what is only shown is dropped",
				guiCurrentScreen );
		}
		else if ( !fAway && gfWasAway )
		{
			gfWasAway = FALSE;
			Log( "client: away ended after %u ms (screen %u, host's mode %s)", GetTickCount() - guiAwaySince, guiCurrentScreen,
				ModeText( gubHostModeSeen ) );
			if ( ClientMode() == SCREEN_TACTICAL )
			{
				gfOwnAway = FALSE;		// back by its own choice (not while the host's strategic visit ended the away state)
				ControlClientBackInTactical();
			}
		}
		if ( fAway )
		{
			// Alerts (own pace with alerts). The world's flags are the host's, applied on arrival.
			BOOLEAN fCombat = ( gTacticalStatus.uiFlags & INCOMBAT ) ? TRUE : FALSE;
			BOOLEAN fTurn = fCombat && ( gTacticalStatus.uiFlags & TURNBASED ) && gTacticalStatus.ubCurrentTeam == OUR_TEAM;
			if ( fCombat && !gfAlertCombat )
				StrategicAlert( "Combat in %s! Your mercs are there: come back to tactical.", SectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str() );
			else if ( fTurn && !gfAlertTurn && OwnMercInSector() )
				StrategicAlert( "Your mercs can act now (the players' turn or an interrupt): come back to tactical." );
			gfAlertCombat = fCombat;
			gfAlertTurn = fTurn;
		}
		if ( gfBackToMap && guiCurrentScreen == GAME_SCREEN && gfWorldLoaded && !SyncClientBusy() && guiPendingScreen == NO_PENDING_SCREEN )
		{
			gfBackToMap = FALSE;
			if ( gubHostModeSeen == SCREEN_TACTICAL && !gfEnteringMapScreen )
			{
				gfEnteringMapScreen = TRUE;		// as GoToMapScreenFromTactical; MapEntryRefused allows it
				Log( "client: back to the map screen after the sync load" );
			}
		}
	}
}
