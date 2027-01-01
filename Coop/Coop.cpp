#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <shellapi.h>
#include <wchar.h>
#include <string>

#include <stdio.h>
#include <vector>

#include "types.h"
#include "jascreens.h"
#include "Timer Control.h"
#include <vfs/Core/vfs_string.h>
#include <vfs/Tools/vfs_property_container.h>

#define COOP_INI_FILE			"Coop.ini"
#define COOP_INI_SECTION		L"Coop"
#define COOP_DEFAULT_PORT		60013		// 1.13 multiplayer uses 60005
#define COOP_ALIVE_INTERVAL		60000		// ms between "still running" log lines
#define COOP_PACE_INTERVAL		10000		// diagnostic: ms between frame rate / game clock lines

namespace coop
{
	static COOP_SETTINGS	gCoopSettings = { MODE_OFF, "", COOP_DEFAULT_PORT, "", "", "", TRUE, 0, "", 8, TRUE, "", 0, 0 };
	static UINT32			guiCoopFrames = 0;

	void DebugKey( UINT32 uiMessage, UINT32 uiWParam, UINT32 uiLParam )
	{
		static FILE *pFile = NULL;

		if ( !gCoopSettings.fDebugKeys )
			return;
		if ( pFile == NULL && ( pFile = fopen( "coop-keys.log", "w" ) ) == NULL )
			return;
		const char *pName = uiMessage == WM_KEYDOWN ? "KEYDOWN" : uiMessage == WM_KEYUP ? "KEYUP" : uiMessage == WM_SYSKEYDOWN ?
			"SYSKEYDOWN" : uiMessage == WM_SYSKEYUP ? "SYSKEYUP" : uiMessage == WM_CHAR ? "CHAR" : "?";
		fprintf( pFile, "%u %s code %u (0x%02X) lParam 0x%08X scan %u ext %u\n", (UINT32)GetTickCount(), pName, uiWParam, uiWParam,
			uiLParam, ( uiLParam >> 16 ) & 0xFF, ( uiLParam >> 24 ) & 1 );
		fflush( pFile );
	}
	static UINT32			guiCoopLastAlive = 0;

	// Diagnostic (the client "looks faster"): frames per second, and how far the game clock (the
	// engine's timer counters: blinking, animation delays) moved against wall time, per side. The engine has no
	// frame limiter; its counters follow the clock thread, which runs faster than wall time in fast forward mode.
	static void LogPace( UINT32 uiNow )
	{
		static UINT32	uiLastWall = 0, uiLastClock = 0, uiLastNoPause = 0, uiLastFrames = 0;
		UINT32			uiClock = GetJA2Clock(), uiNoPause = GetJA2NoPauseClock();

		if ( uiLastWall != 0 && uiNow > uiLastWall )
		{
			UINT32 uiWall = uiNow - uiLastWall;
			Log( "pace: %u frames/s, game clock %u ms (unpaused %u) in %u ms, fast forward %d, screen %u",
				( guiCoopFrames - uiLastFrames ) * 1000 / uiWall, uiClock - uiLastClock, uiNoPause - uiLastNoPause, uiWall,
				IsFastForwardMode() ? 1 : 0, guiCurrentScreen );
			std::string sSteps = PlaybackStepStatus();
			if ( !sSteps.empty() )
				Log( "pace: %s", sSteps.c_str() );
		}
		uiLastWall = uiNow;
		uiLastClock = uiClock;
		uiLastNoPause = uiNoPause;
		uiLastFrames = guiCoopFrames;
	}

	// Keys given as -COOP_KEY=value or /COOP_KEY:value on the command line override Coop.ini.
	static void ReadCommandLine( vfs::PropertyContainer &oProps )
	{
		int		iArgs = 0;
		LPWSTR	*pArgs = CommandLineToArgvW( GetCommandLineW(), &iArgs );

		if ( pArgs == NULL )
			return;

		for ( int i = 1; i < iArgs; i++ )
		{
			wchar_t *pArg = pArgs[i];

			if ( ( pArg[0] != L'-' && pArg[0] != L'/' ) || _wcsnicmp( pArg + 1, L"COOP_", 5 ) != 0 )
				continue;

			wchar_t *pSep = wcspbrk( pArg, L"=:" );
			if ( pSep == NULL )
				continue;

			std::wstring sKey( pArg + 1, pSep - ( pArg + 1 ) );
			oProps.setStringProperty( COOP_INI_SECTION, sKey, pSep + 1 );
		}

		LocalFree( pArgs );
	}

	static Mode ParseMode( vfs::String const &sMode )
	{
		if ( _wcsicmp( sMode.c_wcs().c_str(), L"host" ) == 0 )
			return MODE_HOST;
		if ( _wcsicmp( sMode.c_wcs().c_str(), L"client" ) == 0 )
			return MODE_CLIENT;
		return MODE_OFF;
	}

	static const char *ModeName( Mode eMode )
	{
		switch ( eMode )
		{
			case MODE_HOST:		return "host";
			case MODE_CLIENT:	return "client";
			default:			return "off";
		}
	}

	void Init()
	{
		vfs::PropertyContainer oProps;

		// Coop.ini is optional: without it and without command-line keys co-op stays off.
		oProps.initFromIniFile( COOP_INI_FILE );
		ReadCommandLine( oProps );

		gCoopSettings.eMode		= ParseMode( oProps.getStringProperty( COOP_INI_SECTION, L"COOP_MODE", L"off" ) );
		gCoopSettings.sAddress	= oProps.getStringProperty( COOP_INI_SECTION, L"COOP_ADDRESS", L"127.0.0.1" ).utf8();
		gCoopSettings.usPort	= (UINT16)oProps.getIntProperty( COOP_INI_SECTION, L"COOP_PORT", COOP_DEFAULT_PORT, 1, 65535 );
		gCoopSettings.sRelay	= oProps.getStringProperty( COOP_INI_SECTION, L"COOP_RELAY", L"" ).utf8();
		gCoopSettings.sRoom		= oProps.getStringProperty( COOP_INI_SECTION, L"COOP_ROOM", L"" ).utf8();
		gCoopSettings.sRelayKey	= oProps.getStringProperty( COOP_INI_SECTION, L"COOP_RELAY_KEY", L"" ).utf8();
		gCoopSettings.fDirect	= oProps.getBoolProperty( COOP_INI_SECTION, L"COOP_DIRECT", true );
		gCoopSettings.uiDebugDirectBlock = (UINT32)oProps.getIntProperty( COOP_INI_SECTION, L"COOP_DEBUG_DIRECT_BLOCK", 0, 0, 3600 );
		gCoopSettings.sName		= oProps.getStringProperty( COOP_INI_SECTION, L"COOP_NAME", L"Player" ).utf8();
		gCoopSettings.uiMaxPlayers	= (UINT32)oProps.getIntProperty( COOP_INI_SECTION, L"COOP_MAX_PLAYERS", 8, 2, 255 );
		gCoopSettings.fLetEveryoneIn	= oProps.getBoolProperty( COOP_INI_SECTION, L"COOP_LET_EVERYONE_IN", true );
		gCoopSettings.sDebugChat	= oProps.getStringProperty( COOP_INI_SECTION, L"COOP_DEBUG_CHAT", L"" ).utf8();
		gCoopSettings.uiDebugResync	= (UINT32)oProps.getIntProperty( COOP_INI_SECTION, L"COOP_DEBUG_RESYNC", 0, 0, 3600 );
		gCoopSettings.uiDebugLoadDelay	= (UINT32)oProps.getIntProperty( COOP_INI_SECTION, L"COOP_DEBUG_LOAD_DELAY", 0, 0, 120000 );
		gCoopSettings.fDebugTiles	= oProps.getBoolProperty( COOP_INI_SECTION, L"COOP_DEBUG_TILES", false );
		gCoopSettings.fDebugRandom	= oProps.getBoolProperty( COOP_INI_SECTION, L"COOP_DEBUG_RANDOM", false );
		gCoopSettings.fDebugKeys	= oProps.getBoolProperty( COOP_INI_SECTION, L"COOP_DEBUG_KEYS", false );

		if ( !IsActive() )
			return;

		LogOpen();
		Log( "co-op %s, name '%s', address %s, port %u, relay '%s', room '%s', max players %u, protocol %u",
			ModeName( gCoopSettings.eMode ), gCoopSettings.sName.c_str(), gCoopSettings.sAddress.c_str(),
			gCoopSettings.usPort, gCoopSettings.sRelay.c_str(), gCoopSettings.sRoom.c_str(),
			gCoopSettings.uiMaxPlayers, COOP_PROTOCOL_VERSION );
		SessionStart();
	}

	static void StopModules()
	{
		ExitStop();
		SyncStop();
		PlaybackStop();
		ControlStop();
		WorldStop();
		SoldiersStop();
		HeliStop();
		ShopStop();
		TalkStop();
		SoundsStop();
		GroupsStop();
		ItemsStop();
		MapStateStop();
		EffectsStop();
		ItemCmdsStop();
		WorldCmdsStop();
		AnimStop();
		DesyncStop();
		CombatStop();
		QuotesStop();
		InterruptStop();
		StrategicStop();
		StratGroupsStop();
		TimeStop();
		MapCmdsStop();
		MilitiaMapStop();
		LaptopStop();
		WorldBoxStop();
		AutoResolveStop();
		SessionStop();
	}

	void Shutdown()
	{
		if ( IsActive() )
			StopModules();
		Log( "shutdown after %u frames", guiCoopFrames );
		LogClose();
	}

	// Opening co-op during play: the host from the map screen, a client from the co-op screen.
	BOOLEAN SessionOpen( Mode eMode )
	{
		if ( IsActive() || eMode == MODE_OFF )
			return FALSE;

		gCoopSettings.eMode = eMode;
		LogOpen();
		Log( "co-op %s opened during play, name '%s', address %s, port %u, relay '%s', room '%s', protocol %u",
			ModeName( eMode ), gCoopSettings.sName.c_str(), gCoopSettings.sAddress.c_str(), gCoopSettings.usPort,
			gCoopSettings.sRelay.c_str(), gCoopSettings.sRoom.c_str(), COOP_PROTOCOL_VERSION );
		if ( !SessionStart() )
		{
			StopModules();
			gCoopSettings.eMode = MODE_OFF;
			Log( "co-op could not be opened" );
			return FALSE;
		}
		return TRUE;
	}

	// Host: the clients are told (SESSION_CLOSED) and go back to the main menu; the game goes on single-player.
	// Client: leaves the host's game (CoopUI.cpp sends it back to the main menu).
	void SessionClose( const char *pWhy )
	{
		if ( !IsActive() )
			return;

		Log( "co-op %s closed: %s", ModeName( gCoopSettings.eMode ), pWhy );
		if ( IsHost() )
		{
			ItemCmdsHostPlaceHolders( "co-op closed" );		// the host may go on alone: nothing stays on a cursor that is gone
			SessionSendClosed( pWhy );
		}
		StopModules();
		gCoopSettings.eMode = MODE_OFF;
	}

	COOP_SETTINGS &EditSettings()
	{
		return gCoopSettings;
	}

	// The keys the co-op screen sets, written into Coop.ini as text: its comments stay (vfs would drop them).
	void SaveUserSettings()
	{
		const std::pair<const char *, std::string> keys[] =
		{
			std::make_pair( "COOP_NAME", gCoopSettings.sName ),
			std::make_pair( "COOP_RELAY", gCoopSettings.sRelay ),
			std::make_pair( "COOP_ADDRESS", gCoopSettings.sAddress ),
			std::make_pair( "COOP_PORT", std::to_string( gCoopSettings.usPort ) ),
			std::make_pair( "COOP_LET_EVERYONE_IN", std::string( gCoopSettings.fLetEveryoneIn ? "TRUE" : "FALSE" ) ),
		};
		const size_t				uiKeys = sizeof(keys) / sizeof(keys[0]);
		std::vector<std::string>	lines;
		std::vector<BOOLEAN>		found( uiKeys, FALSE );
		char						zLine[1024];

		FILE *pFile = fopen( COOP_INI_FILE, "rb" );
		if ( pFile != NULL )
		{
			while ( fgets( zLine, sizeof(zLine), pFile ) != NULL )
			{
				std::string sLine = zLine;
				while ( !sLine.empty() && ( sLine.back() == '\n' || sLine.back() == '\r' ) )
					sLine.pop_back();
				lines.push_back( sLine );
			}
			fclose( pFile );
		}
		if ( lines.empty() )
			lines.push_back( "[Coop]" );

		for ( size_t i = 0; i < lines.size(); i++ )
		{
			for ( size_t k = 0; k < uiKeys; k++ )
			{
				size_t uiLength = strlen( keys[k].first );
				if ( lines[i].compare( 0, uiLength, keys[k].first ) == 0 && lines[i].find( '=' ) != std::string::npos &&
					lines[i].find_first_not_of( " \t", uiLength ) == lines[i].find( '=' ) )
				{
					lines[i] = std::string( keys[k].first ) + " = " + keys[k].second;
					found[k] = TRUE;
				}
			}
		}
		for ( size_t k = 0; k < uiKeys; k++ )
			if ( !found[k] )
				lines.push_back( std::string( keys[k].first ) + " = " + keys[k].second );

		pFile = fopen( COOP_INI_FILE, "wb" );
		if ( pFile == NULL )
		{
			Log( "could not write %s", COOP_INI_FILE );
			return;
		}
		for ( size_t i = 0; i < lines.size(); i++ )
			fprintf( pFile, "%s\r\n", lines[i].c_str() );
		fclose( pFile );
	}

	void Update()
	{
		UiUpdate();
		if ( !IsActive() )
			return;

		UINT32 uiNow = GetTickCount();

		ShowPendingLines();
		// The away host: the sector's sounds from here on are not played. Before SessionUpdate and
		// ControlUpdate: they run the clients' commands, whose sounds (a reload, a shot) come at once.
		HostMuteScope	mute;
		PlaybackFrame();
		SessionUpdate();
		SyncUpdate();
		PlaybackUpdate();
		ControlUpdate();
		StrategicUpdate();		// after the playback: a SCREEN applied this frame is followed at once
		TimeUpdate();			// after the screen: votes, busy state, pause
		MilitiaMapUpdate();
		MapCmdsUpdate();		// the clients' map screen commands, on the host's map screen frame
		WorldUpdate();
		SoldiersUpdate();
		HeliUpdate();			// after the presence scan (its MERC_PLACED first)
		TalkUpdate();
		ShopUpdate();
		MeanwhileUpdate();
		QuotesUpdate();
		EnvUpdate();
		GroupsUpdate();
		StratGroupsUpdate();
		WorldBoxUpdate();		// after the strategic groups (a box's text follows their state)
		AutoResolveUpdate();
		AnimUpdate();
		DesyncUpdate();
		CombatUpdate();
		ItemsUpdate();
		MapStateUpdate();		// doors
		EffectsUpdate();		// smoke, lights, structure damage
		AttackUpdate();
		ItemCmdsUpdate();		// the item aids, from tactical's frame
		WorldCmdsUpdate();		// the door, climb and item use aids, the door menu answer
		ExitUpdate();			// the exit vote
		InterruptUpdate();		// last: it may close co-op (options)

		if ( guiCoopFrames++ == 0 || uiNow - guiCoopLastAlive >= COOP_ALIVE_INTERVAL )
		{
			Log( "running, frame %u, host round trip %u ms, %s", guiCoopFrames, HostRoundTrip(), PlaybackStatus().c_str() );
			guiCoopLastAlive = uiNow;
		}
		static UINT32 uiLastPace = 0;
		if ( uiNow - uiLastPace >= COOP_PACE_INTERVAL )
		{
			LogPace( uiNow );
			uiLastPace = uiNow;
		}
	}

	const COOP_SETTINGS &GetSettings()
	{
		return gCoopSettings;
	}

	Mode GetMode()
	{
		return gCoopSettings.eMode;
	}
}
