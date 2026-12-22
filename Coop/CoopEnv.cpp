#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string>

#include "types.h"
#include "Campaign Types.h"
#include "environment.h"
#include "lighting.h"
#include "Map Information.h"
#include "strategicmap.h"
#include "worlddef.h"

// The environment of the host's sector.
//
// The light level, the temperature and the weather change by strategic events (EVENT_CHANGELIGHTVAL at dawn and
// dusk, EVENT_TEMPERATURE_UPDATE, the weather events that call ChangeWeather) and the lamps by
// EVENT_TURN_ON/OFF_NIGHT_LIGHTS and ..._PRIME_LIGHTS (Strategic/Game Event Hook.cpp). Strategic events run from
// UpdateClock, which returns at once on a client, so a client kept the light of the save it loaded.
//
// ENV (host -> clients): the values those events set, sent when their hash changes (checked every ENV_INTERVAL,
// before a desync check and again after a sync was taken: the save does not hold them all). A result in the playback
// queue at the host's time, kept for re-queueing after a sync load. The client sets the same values as the event
// handlers do (and gfDoLighting); its own EnvironmentController then sets the light level, the rain sound and the
// lightning as in single player. The desync check compares the hash (GLOBAL_ENV); a difference makes the host send
// ENV again.
//
// Lamps: the state sent is "some lamp of the kind is on". The client switches its lamps of that kind with the
// engine's function only when its own state differs (a lamp switched for another reason stays as it is).
// Lightning flashes use Random on the client: visual only.

#define ENV_INTERVAL		250		// ms

// Engine state without a header (TileEngine/environment.cpp).
extern UINT8 gubDesertTemperature;
extern UINT8 gubGlobalTemperature;

namespace coop
{
	struct ENV
	{
		UINT8	ubLight;
		UINT8	ubDesert;
		UINT8	ubGlobal;
		UINT8	ubWeather;		// the sector's weather (surface only, else 0)
		UINT8	ubNight;		// 1: a night lamp is on
		UINT8	ubPrime;		// 1: a prime-time lamp is on
	};

	// Host.
	static BOOLEAN	gfSentValid = FALSE;
	static UINT32	guiSentHash = 0;
	static UINT32	guiLastEnvScan = 0;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	static UINT8 LampsOn( UINT32 uiKind )
	{
		for ( INT32 i = 0; i < MAX_LIGHT_SPRITES; i++ )
		{
			UINT32 uiFlags = LightSprites[i].uiFlags;
			if ( ( uiFlags & LIGHT_SPR_ACTIVE ) && ( uiFlags & uiKind ) && ( uiFlags & LIGHT_SPR_ON ) && !( uiFlags & MERC_LIGHT ) )
				return 1;
		}
		return 0;
	}

	static void Current( ENV &env )
	{
		env.ubLight = gubEnvLightValue;
		env.ubDesert = gubDesertTemperature;
		env.ubGlobal = gubGlobalTemperature;
		env.ubWeather = gbWorldSectorZ == 0 ? (UINT8)SectorInfo[ SECTOR( gWorldSectorX, gWorldSectorY ) ].usWeather : 0;
		env.ubNight = LampsOn( LIGHT_NIGHTTIME );
		env.ubPrime = LampsOn( LIGHT_PRIMETIME );
	}

	static UINT32 Hash( const ENV &env )
	{
		UINT32 uiHash = 2166136261u;		// FNV-1a over the values in order
		const UINT8 values[] = { env.ubLight, env.ubDesert, env.ubGlobal, env.ubWeather, env.ubNight, env.ubPrime };
		for ( size_t i = 0; i < sizeof(values); i++ )
		{
			uiHash ^= values[i];
			uiHash *= 16777619u;
		}
		return uiHash;
	}

	static std::string Text( const ENV &env )
	{
		char zText[96];
		_snprintf( zText, sizeof(zText), "light %u, desert %u, global %u, weather %u, night lamps %u, prime lamps %u",
			env.ubLight, env.ubDesert, env.ubGlobal, env.ubWeather, env.ubNight, env.ubPrime );
		zText[ sizeof(zText) - 1 ] = '\0';
		return zText;
	}

	static void HostSend( BOOLEAN fNow )
	{
		UINT32 uiNow = GetTickCount();

		if ( !HostSends() || !gfWorldLoaded )
		{
			gfSentValid = FALSE;
			return;
		}
		if ( !fNow && uiNow - guiLastEnvScan < ENV_INTERVAL )
			return;
		guiLastEnvScan = uiNow;

		ENV env;
		Current( env );
		UINT32 uiHash = Hash( env );
		if ( gfSentValid && uiHash == guiSentHash )
			return;

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_ENV, uiSeq );

		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		msg.U8( env.ubLight );
		msg.U8( env.ubDesert );
		msg.U8( env.ubGlobal );
		msg.U8( env.ubWeather );
		msg.U8( env.ubNight );
		msg.U8( env.ubPrime );
		SendToClients( msg );
		gfSentValid = TRUE;
		guiSentHash = uiHash;
		Log( "host: seq %u ENV %s", uiSeq, Text( env ).c_str() );
	}

	void EnvUpdate()
	{
		if ( IsHost() )
			HostSend( FALSE );
	}

	void EnvFlush()
	{
		if ( IsHost() )
			HostSend( TRUE );
	}

	void EnvResend( const char *pWhy )
	{
		if ( !IsHost() )
			return;
		gfSentValid = FALSE;
		Log( "host: ENV sent again (%s)", pWhy );
	}

	UINT32 EnvHash()
	{
		ENV env;
		Current( env );
		return Hash( env );
	}

	std::string EnvText()
	{
		ENV env;
		Current( env );
		return Text( env );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientApplyEnv( CoopReader &msg )
	{
		INT16	sSectorX = (INT16)msg.U16();
		INT16	sSectorY = (INT16)msg.U16();
		INT8	bSectorZ = (INT8)msg.U8();
		ENV		env;

		env.ubLight = msg.U8();
		env.ubDesert = msg.U8();
		env.ubGlobal = msg.U8();
		env.ubWeather = msg.U8();
		env.ubNight = msg.U8();
		env.ubPrime = msg.U8();
		if ( !msg.OK() || env.ubWeather >= WEATHER_FORECAST_MAX )
		{
			Log( "client: bad ENV from the host" );
			return;
		}
		if ( !gfWorldLoaded || sSectorX != gWorldSectorX || sSectorY != gWorldSectorY || bSectorZ != gbWorldSectorZ )
		{
			Log( "client: seq %u ENV for another sector, skipped", msg.Seq() );
			return;
		}

		ENV was;
		Current( was );

		// What the event handlers do (Strategic/Game Event Hook.cpp: EVENT_CHANGELIGHTVAL, UpdateTemperature).
		gubEnvLightValue = env.ubLight;
		gubDesertTemperature = env.ubDesert;
		gubGlobalTemperature = env.ubGlobal;
		if ( !gfBasement && !gfCaves )
			gfDoLighting = TRUE;
		// The engine's own function (message, Lua reaction, gfDoLighting); quotes it queues come from the host.
		if ( bSectorZ == 0 && env.ubWeather != was.ubWeather )
			ChangeWeather( (UINT8)SECTOR( gWorldSectorX, gWorldSectorY ), env.ubWeather );
		if ( env.ubNight != was.ubNight )
		{
			if ( env.ubNight )
				TurnOnNightLights();
			else
				TurnOffNightLights();
		}
		if ( env.ubPrime != was.ubPrime )
		{
			if ( env.ubPrime )
				TurnOnPrimeLights();
			else
				TurnOffPrimeLights();
		}
		Log( "client: seq %u ENV %s (was %s)", msg.Seq(), Text( env ).c_str(), Text( was ).c_str() );
	}

	BOOLEAN EnvClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_ENV )
			return FALSE;
		ClientApplyEnv( msg );
		return TRUE;
	}
}
