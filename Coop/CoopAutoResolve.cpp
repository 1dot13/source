#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <string>
#include <vector>

#include "types.h"
#include "Auto Resolve.h"
#include "gamescreen.h"
#include "jascreens.h"
#include "mapscreen.h"
#include "Overhead.h"
#include "screenids.h"

// The host's autoresolve screen on the clients. The host alone fights; AUTORESOLVE carries what the screen shows:
//   OPEN: sector, encounter, every fighter (sent when the host's window is made, before its transition holds the loop);
//   STATE: at most every AR_INTERVAL ms the head and the fighters that changed, and the sounds since the last one;
//   CLOSE: the host left the screen. What the fight changed comes as strategic groups, as before.
// The client opens the engine's own screen over display copies (the end of Strategic/Auto Resolve.cpp), every button greyed. It
// opens where a pre-battle panel would: from tactical by the map screen, not over a box or a laptop; late, it shows the newest state.

#define AR_INTERVAL			100		// ms
#define AR_MAX_SOUNDS		12		// per STATE
#define AR_MAX_CELLS		765

BOOLEAN	AutoResolveGetView( coop::AR_VIEW &view );
void	AutoResolveShowView( const coop::AR_VIEW &view );
void	AutoResolveUpdateView( const coop::AR_VIEW &view, const std::vector<UINT16> &changed );
void	AutoResolveCloseView();
BOOLEAN	AutoResolveViewOpen();
void	AutoResolvePlayViewSound( UINT32 usNum, const std::string &sFile, UINT32 uiRate, UINT32 uiVolume, UINT32 uiLoops, UINT32 uiPan );

namespace coop
{
	enum { AR_OPEN = 0, AR_STATE, AR_CLOSE };

	struct AR_SOUND
	{
		UINT32		usNum, uiRate, uiVolume, uiLoops, uiPan;
		std::string	sFile;
	};

	static BOOLEAN					gfHostOpen = FALSE;
	static AR_VIEW					gHostSent;
	static UINT32					guiHostTime = 0;
	static std::vector<AR_SOUND>	gHostSounds;

	static BOOLEAN					gfHave = FALSE;		// client: the host is on the screen; gView is its newest state
	static AR_VIEW					gView;
	static std::string				gsWaitLogged;

	static std::string Summary( const AR_VIEW &v )
	{
		char zText[160];
		sprintf( zText, "sector %u,%u, mercs %u of %u, militia %u of %u, enemies %u of %u, status %u, time %u", v.ubSectorX, v.ubSectorY, v.usAlive[0], v.usCount[0],
			v.usAlive[1], v.usCount[1], v.usAlive[2], v.usCount[2], v.ubStatus, v.uiElapsed );
		return zText;
	}

	static void WriteHead( CoopWriter &msg, const AR_VIEW &v )
	{
		for ( int i = 0; i < 3; i++ )
			msg.U16( v.usAlive[i] );
		msg.U8( v.ubStatus );
		msg.U8( v.ubSurrender );
		msg.U8( v.ubSpeed );
		msg.U32( v.uiElapsed );
	}

	static void ReadHead( CoopReader &msg, AR_VIEW &v )
	{
		for ( int i = 0; i < 3; i++ )
			v.usAlive[i] = msg.U16();
		v.ubStatus = msg.U8();
		v.ubSurrender = msg.U8();
		v.ubSpeed = msg.U8();
		v.uiElapsed = msg.U32();
	}

	// What changes in a fight.
	static void WriteCell( CoopWriter &msg, const AR_CELL &c )
	{
		msg.U32( c.uiFlags );
		msg.U8( c.ubHit );
		msg.U8( (UINT8)c.bLife );
		msg.U8( (UINT8)c.bLifeMax );
		msg.U8( (UINT8)c.bBleeding );
		msg.U8( (UINT8)c.bBreathMax );
		msg.U8( (UINT8)c.bMorale );
	}

	static void ReadCell( CoopReader &msg, AR_CELL &c )
	{
		c.uiFlags = msg.U32();
		c.ubHit = msg.U8();
		c.bLife = (INT8)msg.U8();
		c.bLifeMax = (INT8)msg.U8();
		c.bBleeding = (INT8)msg.U8();
		c.bBreathMax = (INT8)msg.U8();
		c.bMorale = (INT8)msg.U8();
	}

	static BOOLEAN SameCell( const AR_CELL &a, const AR_CELL &b )
	{
		return a.uiFlags == b.uiFlags && a.ubHit == b.ubHit && a.bLife == b.bLife && a.bLifeMax == b.bLifeMax && a.bBleeding == b.bBleeding &&
			a.bBreathMax == b.bBreathMax && a.bMorale == b.bMorale;
	}

	static BOOLEAN SameHead( const AR_VIEW &a, const AR_VIEW &b )
	{
		return a.usAlive[0] == b.usAlive[0] && a.usAlive[1] == b.usAlive[1] && a.usAlive[2] == b.usAlive[2] && a.ubStatus == b.ubStatus &&
			a.ubSurrender == b.ubSurrender && a.ubSpeed == b.ubSpeed && a.uiElapsed == b.uiElapsed;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	void AutoResolveOpened()
	{
		if ( !IsHost() || !SessionIsConnected() || ClientPlayerIDs().empty() || !AutoResolveGetView( gHostSent ) )
			return;
		gfHostOpen = TRUE;
		gHostSounds.clear();
		guiHostTime = GetTickCount();
		UINT32 uiSeq = NextSeq();
		CoopWriter msg( COOP_MSG_AUTORESOLVE, uiSeq );
		msg.U8( AR_OPEN );
		msg.U8( gHostSent.ubSectorX );
		msg.U8( gHostSent.ubSectorY );
		msg.U8( gHostSent.ubCode );
		for ( int i = 0; i < 3; i++ )
			msg.U16( gHostSent.usCount[i] );
		WriteHead( msg, gHostSent );
		for ( size_t i = 0; i < gHostSent.cells.size(); i++ )
		{
			const AR_CELL &c = gHostSent.cells[i];
			WriteCell( msg, c );
			msg.U16( c.usFace );
			msg.U8( c.ubProfile );
			msg.U8( c.ubTeam );
			msg.Str( WideToUtf8( c.sName.c_str() ), 64 );
		}
		SendToClients( msg );
		Log( "host: seq %u AUTORESOLVE open: %s", uiSeq, Summary( gHostSent ).c_str() );
	}

	void AutoResolveSound( UINT32 usNum, const char *pFile, UINT32 uiRate, UINT32 uiVolume, UINT32 uiLoops, UINT32 uiPan )
	{
		if ( !gfHostOpen || gHostSounds.size() >= AR_MAX_SOUNDS )
			return;
		AR_SOUND sound = { usNum, uiRate, uiVolume, uiLoops, uiPan, pFile };
		gHostSounds.push_back( sound );
	}

	static void HostUpdate()
	{
		if ( !gfHostOpen )
			return;
		AR_VIEW now;
		BOOLEAN fOpen = AutoResolveGetView( now );
		if ( fOpen && GetTickCount() - guiHostTime < AR_INTERVAL )
			return;
		if ( fOpen )
		{
			std::vector<UINT16> changed;
			for ( size_t i = 0; i < now.cells.size() && i < gHostSent.cells.size(); i++ )
				if ( !SameCell( now.cells[i], gHostSent.cells[i] ) )
					changed.push_back( (UINT16)i );
			if ( changed.empty() && gHostSounds.empty() && SameHead( now, gHostSent ) )
				return;
			CoopWriter msg( COOP_MSG_AUTORESOLVE, NextSeq() );
			msg.U8( AR_STATE );
			WriteHead( msg, now );
			msg.U16( (UINT16)changed.size() );
			for ( size_t i = 0; i < changed.size(); i++ )
			{
				msg.U16( changed[i] );
				WriteCell( msg, now.cells[ changed[i] ] );
			}
			msg.U8( (UINT8)gHostSounds.size() );
			for ( size_t i = 0; i < gHostSounds.size(); i++ )
			{
				const AR_SOUND &s = gHostSounds[i];
				msg.U32( s.usNum );
				msg.U32( s.uiRate );
				msg.U32( s.uiVolume );
				msg.U32( s.uiLoops );
				msg.U32( s.uiPan );
				msg.Str( s.sFile, 200 );
			}
			SendToClients( msg );
			if ( now.ubStatus != gHostSent.ubStatus )
				Log( "host: AUTORESOLVE: %s", Summary( now ).c_str() );
			gHostSent = now;
			gHostSounds.clear();
			guiHostTime = GetTickCount();
			return;
		}
		if ( IsAutoResolveActive() )
			return;		// its exit frame
		gfHostOpen = FALSE;
		CoopWriter msg( COOP_MSG_AUTORESOLVE, NextSeq() );
		msg.U8( AR_CLOSE );
		SendToClients( msg );
		Log( "host: AUTORESOLVE closed: %s", Summary( gHostSent ).c_str() );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientClose( const char *pWhy )
	{
		if ( gfHave )
			Log( "client: AUTORESOLVE closed (%s; %s): %s", pWhy, AutoResolveViewOpen() ? "shown here" : "not shown here", Summary( gView ).c_str() );
		gfHave = FALSE;
		AutoResolveCloseView();
	}

	void AutoResolveClientReceived( CoopReader &msg )
	{
		UINT8 ubOp = msg.U8();
		if ( ubOp == AR_CLOSE )
			return ClientClose( "the host left it" );
		if ( ubOp == AR_OPEN )
		{
			AR_VIEW v;
			v.ubSectorX = msg.U8();
			v.ubSectorY = msg.U8();
			v.ubCode = msg.U8();
			UINT32 uiCells = 0;
			for ( int i = 0; i < 3; i++ )
			{
				v.usCount[i] = msg.U16();
				uiCells += v.usCount[i];
				if ( v.usCount[i] > AR_MAX_CELLS / 3 )
					return Log( "client: bad AUTORESOLVE from the host" );
			}
			ReadHead( msg, v );
			for ( UINT32 i = 0; i < uiCells && msg.OK(); i++ )
			{
				AR_CELL c;
				ReadCell( msg, c );
				c.usFace = msg.U16();
				c.ubProfile = msg.U8();
				c.ubTeam = msg.U8();
				c.sName = Utf8ToWide( msg.Str( 64 ) );
				v.cells.push_back( c );
			}
			if ( !msg.OK() || v.ubSectorX < 1 || v.ubSectorX > 16 || v.ubSectorY < 1 || v.ubSectorY > 16 )
				return Log( "client: bad AUTORESOLVE from the host" );
			if ( AutoResolveViewOpen() )
				AutoResolveCloseView();		// the last fight's window: this one opens after it
			gView = v;
			gfHave = TRUE;
			gsWaitLogged.clear();
			return Log( "client: seq %u AUTORESOLVE open: %s", msg.Seq(), Summary( gView ).c_str() );
		}
		if ( ubOp != AR_STATE || !gfHave )
			return;
		AR_VIEW v = gView;
		std::vector<UINT16> changed;
		ReadHead( msg, v );
		UINT16 usChanged = msg.U16();
		for ( UINT16 i = 0; i < usChanged && msg.OK(); i++ )
		{
			UINT16 usCell = msg.U16();
			AR_CELL c;
			ReadCell( msg, c );
			if ( !msg.OK() || usCell >= v.cells.size() )
				return Log( "client: bad AUTORESOLVE from the host" );
			c.usFace = v.cells[ usCell ].usFace;
			c.ubProfile = v.cells[ usCell ].ubProfile;
			c.ubTeam = v.cells[ usCell ].ubTeam;
			c.sName = v.cells[ usCell ].sName;
			v.cells[ usCell ] = c;
			changed.push_back( usCell );
		}
		UINT8 ubSounds = msg.U8();
		for ( UINT8 i = 0; i < ubSounds && msg.OK(); i++ )
		{
			UINT32 usNum = msg.U32(), uiRate = msg.U32(), uiVolume = msg.U32(), uiLoops = msg.U32(), uiPan = msg.U32();
			std::string sFile = msg.Str( 200 );
			if ( msg.OK() )
				AutoResolvePlayViewSound( usNum, sFile, uiRate, uiVolume, uiLoops, uiPan );
		}
		if ( !msg.OK() )
			return Log( "client: bad AUTORESOLVE from the host" );
		if ( v.ubStatus != gView.ubStatus )
			Log( "client: AUTORESOLVE: %s", Summary( v ).c_str() );
		gView = v;
		AutoResolveUpdateView( gView, changed );
	}

	static void ClientUpdate()
	{
		if ( !gfHave )
			return;
		if ( SessionEnded() || SyncClientLoadPending() )
			return ClientClose( SessionEnded() ? "the session ended" : "a sync loads" );
		if ( AutoResolveViewOpen() )
			return;
		StrategicPulledIn( "an autoresolve" );
		std::string sWhy = WorldBoxCannotShow();
		if ( sWhy.empty() && guiCurrentScreen == GAME_SCREEN )
		{
			if ( !gfEnteringMapScreen )
				gfEnteringMapScreen = TRUE;		// as a pre-battle panel in tactical: by the map screen
			return;
		}
		if ( !sWhy.empty() || gfEnteringMapScreen )
		{
			if ( !sWhy.empty() && sWhy != gsWaitLogged )
				Log( "client: AUTORESOLVE waits: %s", sWhy.c_str() );
			gsWaitLogged = sWhy;
			return;
		}
		AutoResolveShowView( gView );
		Log( "client: AUTORESOLVE shown: %s", Summary( gView ).c_str() );
	}

	void AutoResolveUpdate()
	{
		if ( IsHost() )
			HostUpdate();
		else if ( IsClient() )
			ClientUpdate();
	}

	void AutoResolveStop()
	{
		gfHostOpen = FALSE;
		gHostSounds.clear();
		ClientClose( "co-op ends" );
	}
}
