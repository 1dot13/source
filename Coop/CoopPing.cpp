#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>

#include "types.h"
#include "input.h"
#include "Interface.h"
#include "Interface Control.h"
#include "Isometric Utils.h"
#include "Handle UI.h"
#include "jascreens.h"
#include "line.h"
#include "Map Screen Interface.h"
#include "Map Screen Interface Map.h"
#include "Map Screen Interface Map Inventory.h"
#include "Map Information.h"
#include "mapscreen.h"
#include "english.h"
#include "mousesystem.h"
#include "Radar Screen.h"
#include "Render Dirty.h"
#include "renderworld.h"
#include "screenids.h"
#include "Sound Control.h"
#include "strategicmap.h"
#include "Tactical Placement GUI.h"
#include "Timer Control.h"
#include "vsurface.h"
#include "worlddef.h"

// Pings: Ctrl+Alt+left click marks a place for every player, a flash in the clicker's colour.
//
// - Tactical: a click on the map or on the radar marks a tile of the loaded sector: rings on the tile and a blinking
//   square on the radar, for every player who has that sector loaded.
// - Strategic: a click on the map marks a sector: a blinking frame on the strategic map.
// - Only the same kind of view: a tactical ping is not shown on the strategic map, nor the other way.
// - 5 s, a short sound for each player who can see it (with a sound).
// - Colours: a fixed table by player id; the host is 0.
// - Network: PING both ways. A client sends its click to the host; the host sends every ping, its own too, to all
//   clients with the player id. No game state, nothing to sync.
//
// The engine: Ctrl+Alt+left click is used nowhere in the click handling (Tactical, Strategic, TileEngine). The hooks run before the engine's own left-click code and take the whole click (press to release), but
// only a press the engine has not seen yet (its "button down" flag is passed in), so it never misses a release.

extern BOOLEAN GetMouseMapXY( INT16 *psMapWorldX, INT16 *psMapWorldY );		// mapscreen.cpp
extern MOUSE_REGION gMapViewRegion;											// mapscreen.cpp
extern INT16 gsRadarX;														// Radar Screen.cpp
extern INT16 gsRadarY;
extern UILayout_Map UI_MAP;

namespace coop
{
	enum
	{
		PING_TACTICAL = 0,
		PING_STRATEGIC = 1,
	};

	static const UINT32 PING_TIME = 5000;		// ms (~5 s)
	static const UINT32 PING_COOLDOWN = 300;	// ms between two pings of one player (mine: no flood)

	struct Ping
	{
		UINT8	ubPlayer;
		UINT8	ubKind;
		INT16	sSectorX, sSectorY;
		INT8	bSectorZ;
		INT32	sGridNo;
		INT8	bLevel;
		UINT32	uiStart;
		BOOLEAN	fFrameShown;		// strategic: the frame is drawn now (restored when it blinks off or ends)
	};

	static std::vector<Ping>	gPings;
	static UINT32				guiLastPingSent;
	static BOOLEAN				gfTacticalHeld;		// a ping click's press is held: the rest of the click is ours
	static BOOLEAN				gfMapHeld;
	static BOOLEAN				gfRadarHeld;
	// The last view drawn: a box over it (the chat box, a message box) changes guiCurrentScreen, not what is seen.
	static UINT8				gubLastView = 0xFF;	// PING_TACTICAL or PING_STRATEGIC

	// The colour table: bright, not red (enemies) and not the map's yellow cursor first.
	static UINT16 PlayerColour( UINT8 ubPlayer )
	{
		static const UINT8 aRGB[ 8 ][ 3 ] =
		{
			{ 255, 140,   0 },	// orange (the host)
			{   0, 230, 255 },	// cyan
			{ 255,  60, 255 },	// magenta
			{  60, 255,  60 },	// green
			{ 255, 255,  40 },	// yellow
			{ 110, 150, 255 },	// light blue
			{ 255, 150, 200 },	// pink
			{ 255, 255, 255 },	// white
		};
		const UINT8 *p = aRGB[ ubPlayer % 8 ];
		return Get16BPPColor( FROMRGB( p[ 0 ], p[ 1 ], p[ 2 ] ) );
	}

	static BOOLEAN PingKeys()
	{
		return _KeyDown( CTRL ) && _KeyDown( ALT );
	}

	static BOOLEAN TacticalPingInView( const Ping &ping )
	{
		return ping.ubKind == PING_TACTICAL && gfWorldLoaded && gubLastView == PING_TACTICAL &&
			ping.sSectorX == gWorldSectorX && ping.sSectorY == gWorldSectorY && ping.bSectorZ == gbWorldSectorZ &&
			!TileIsOutOfBounds( ping.sGridNo );
	}

	static BOOLEAN StrategicPingInView( const Ping &ping )
	{
		return ping.ubKind == PING_STRATEGIC && gubLastView == PING_STRATEGIC;
	}

	// The strategic frame lies 1-2 px inside the sector's cell: the engine's cursors (RenderMapHighlight, the cell's
	// outer line) stay untouched, and blinking off restores only the inside (as RestoreMapSectorCursor, the whole cell).
	static void RestorePingFrame( INT16 sMapX, INT16 sMapY )
	{
		INT16 sScreenX, sScreenY;
		GetScreenXYFromMapXY( sMapX, sMapY, &sScreenX, &sScreenY );
		RestoreExternBackgroundRect( sScreenX + 1, sScreenY, UI_MAP.GridSize.iX - 1, UI_MAP.GridSize.iY - 1 );
	}

	// Both sides: a ping arrives (or the host's own): keep it, sound it if it can be seen.
	static void PingShow( const Ping &ping )
	{
		// One ping per player: a new one replaces the old (its frame restored first).
		for ( size_t i = 0; i < gPings.size(); ++i )
		{
			if ( gPings[ i ].ubPlayer != ping.ubPlayer )
				continue;
			if ( gPings[ i ].fFrameShown && guiCurrentScreen == MAP_SCREEN )
				RestorePingFrame( gPings[ i ].sSectorX, gPings[ i ].sSectorY );
			gPings.erase( gPings.begin() + i );
			break;
		}
		gPings.push_back( ping );

		BOOLEAN fSeen = TacticalPingInView( ping ) || StrategicPingInView( ping );
		Log( "%s: ping: %s, %s, sector %d,%d,%d, tile %d, level %d%s", IsHost() ? "host" : "client", PlayerName( ping.ubPlayer ).c_str(),
			ping.ubKind == PING_TACTICAL ? "tactical" : "strategic", ping.sSectorX, ping.sSectorY, ping.bSectorZ,
			ping.sGridNo, ping.bLevel, fSeen ? "" : " (not in this view)" );
		if ( fSeen )
			PlayJA2Sample( COMPUTER_BEEP2_IN, RATE_11025, MIDVOLUME, 1, MIDDLEPAN );
	}

	static void PingWrite( CoopWriter &msg, const Ping &ping )
	{
		msg.U8( ping.ubKind );
		msg.U8( (UINT8)ping.sSectorX );
		msg.U8( (UINT8)ping.sSectorY );
		msg.U8( (UINT8)ping.bSectorZ );
		msg.U32( (UINT32)ping.sGridNo );
		msg.U8( (UINT8)ping.bLevel );
	}

	static BOOLEAN PingRead( CoopReader &msg, Ping &ping )
	{
		ping.ubKind = msg.U8();
		ping.sSectorX = msg.U8();
		ping.sSectorY = msg.U8();
		ping.bSectorZ = (INT8)msg.U8();
		ping.sGridNo = (INT32)msg.U32();
		ping.bLevel = (INT8)msg.U8();
		ping.uiStart = GetJA2Clock();
		ping.fFrameShown = FALSE;
		return msg.OK() && ping.ubKind <= PING_STRATEGIC && ping.sSectorX >= 1 && ping.sSectorX <= 16 &&
			ping.sSectorY >= 1 && ping.sSectorY <= 16 && ping.bSectorZ >= 0 && ping.bSectorZ <= 3;
	}

	static void HostBroadcastPing( const Ping &ping )
	{
		CoopWriter msg( COOP_MSG_PING, NextSeq() );
		msg.U8( ping.ubPlayer );
		PingWrite( msg, ping );
		SendToClients( msg );
		PingShow( ping );
	}

	// This player's ping: the host shows and sends it, a client sends it to the host.
	static void PingSend( UINT8 ubKind, INT16 sSectorX, INT16 sSectorY, INT8 bSectorZ, INT32 sGridNo, INT8 bLevel )
	{
		if ( !IsActive() || !SessionIsConnected() )
			return;
		UINT32 uiNow = GetJA2Clock();
		if ( guiLastPingSent != 0 && uiNow - guiLastPingSent < PING_COOLDOWN )
			return;
		guiLastPingSent = uiNow;

		Ping ping;
		ping.ubPlayer = LocalPlayerID();
		ping.ubKind = ubKind;
		ping.sSectorX = sSectorX;
		ping.sSectorY = sSectorY;
		ping.bSectorZ = bSectorZ;
		ping.sGridNo = sGridNo;
		ping.bLevel = bLevel;
		ping.uiStart = uiNow;
		ping.fFrameShown = FALSE;

		if ( IsHost() )
		{
			HostBroadcastPing( ping );
		}
		else
		{
			CoopWriter msg( COOP_MSG_PING, NextSeq() );
			PingWrite( msg, ping );
			SendToHost( msg );
			Log( "client: PING sent (%s, sector %d,%d,%d, tile %d)", ubKind == PING_TACTICAL ? "tactical" : "strategic",
				sSectorX, sSectorY, bSectorZ, sGridNo );
		}
	}

	void PingReceived( UINT8 ubFromPlayer, CoopReader &msg )
	{
		Ping ping;
		if ( !PingRead( msg, ping ) )
		{
			Log( "host: bad PING from %s", PlayerName( ubFromPlayer ).c_str() );
			return;
		}
		ping.ubPlayer = ubFromPlayer;
		HostBroadcastPing( ping );
	}

	void PingReceivedFromHost( CoopReader &msg )
	{
		Ping ping;
		UINT8 ubPlayer = msg.U8();
		if ( !PingRead( msg, ping ) )
		{
			Log( "client: seq %u bad PING", msg.Seq() );
			return;
		}
		ping.ubPlayer = ubPlayer;
		PingShow( ping );
	}

	// A held click: TRUE until its release (and on the release's frame), then FALSE again.
	static BOOLEAN HeldClick( BOOLEAN &fHeld, BOOLEAN fDown )
	{
		if ( !fHeld )
			return FALSE;
		if ( !fDown )
			fHeld = FALSE;
		return TRUE;
	}

	BOOLEAN PingTacticalClick( BOOLEAN fEngineDown )
	{
		BOOLEAN fDown = ( gViewportRegion.ButtonState & MSYS_LEFT_BUTTON ) != 0;
		if ( HeldClick( gfTacticalHeld, fDown ) )
			return TRUE;
		if ( !IsActive() || !SessionIsConnected() || fEngineDown || !fDown || !PingKeys() ||
			!( gViewportRegion.uiFlags & MSYS_MOUSE_IN_AREA ) || gfTacticalPlacementGUIActive || !gfWorldLoaded )
			return FALSE;
		INT32 sGridNo;
		if ( !GetMouseMapPos( &sGridNo ) || TileIsOutOfBounds( sGridNo ) )
			return FALSE;
		gfTacticalHeld = TRUE;
		PingSend( PING_TACTICAL, gWorldSectorX, gWorldSectorY, gbWorldSectorZ, sGridNo, (INT8)gsInterfaceLevel );
		return TRUE;
	}

	BOOLEAN PingMapClick( BOOLEAN fEngineDown )
	{
		BOOLEAN fDown = ( gMapViewRegion.ButtonState & MSYS_LEFT_BUTTON ) != 0;
		if ( HeldClick( gfMapHeld, fDown ) )
			return TRUE;
		if ( !IsActive() || !SessionIsConnected() || fEngineDown || !fDown || !PingKeys() ||
			!( gMapViewRegion.uiFlags & MSYS_MOUSE_IN_AREA ) || fShowMapInventoryPool )
			return FALSE;
		INT16 sMapX, sMapY;
		if ( !GetMouseMapXY( &sMapX, &sMapY ) || sMapX < 1 || sMapX > 16 || sMapY < 1 || sMapY > 16 )
			return FALSE;
		gfMapHeld = TRUE;
		PingSend( PING_STRATEGIC, sMapX, sMapY, (INT8)iCurrentMapSectorZ, NOWHERE, 0 );
		return TRUE;
	}

	BOOLEAN PingRadarClick( MOUSE_REGION *pRegion, INT32 iReason )
	{
		if ( gfRadarHeld )
		{
			if ( ( iReason & MSYS_CALLBACK_REASON_LBUTTON_UP ) || !( pRegion->ButtonState & MSYS_LEFT_BUTTON ) )
				gfRadarHeld = FALSE;
			return TRUE;
		}
		if ( !( iReason & MSYS_CALLBACK_REASON_LBUTTON_DWN ) || !IsActive() || !SessionIsConnected() || !PingKeys() ||
			( guiTacticalInterfaceFlags & INTERFACE_MAPSCREEN ) || !gfWorldLoaded || guiCurrentScreen != GAME_SCREEN )
			return FALSE;

		// The radar's dots: absolute world screen position times the radar scale (RenderRadarScreen); back again.
		INT16 sScreenX = (INT16)( pRegion->RelativeXPos / gdScaleX );
		INT16 sScreenY = (INT16)( pRegion->RelativeYPos / gdScaleY );
		INT32 iWorldX, iWorldY;
		GetFromAbsoluteScreenXYWorldXY( &iWorldX, &iWorldY, sScreenX, sScreenY );
		INT32 sGridNo = MAPROWCOLTOPOS( iWorldY / CELL_Y_SIZE, iWorldX / CELL_X_SIZE );
		gfRadarHeld = TRUE;		// the click is ours, on the map or not
		if ( iWorldX < 0 || iWorldY < 0 || TileIsOutOfBounds( sGridNo ) )
			return TRUE;
		PingSend( PING_TACTICAL, gWorldSectorX, gWorldSectorY, gbWorldSectorZ, sGridNo, 0 );
		return TRUE;
	}

	static void DropOldPings()
	{
		UINT32 uiNow = GetJA2Clock();
		for ( size_t i = 0; i < gPings.size(); )
		{
			if ( uiNow - gPings[ i ].uiStart < PING_TIME )
			{
				++i;
				continue;
			}
			if ( gPings[ i ].fFrameShown && guiCurrentScreen == MAP_SCREEN )
				RestorePingFrame( gPings[ i ].sSectorX, gPings[ i ].sSectorY );
			gPings.erase( gPings.begin() + i );
		}
	}

	// Rings growing out of the tile (as DrawExplosionWarning, Interface Control.cpp: x and 2*y for the iso look).
	void RenderTacticalPings()
	{
		gubLastView = PING_TACTICAL;
		if ( gPings.empty() )
			return;
		DropOldPings();

		UINT32 uiNow = GetJA2Clock();
		for ( size_t p = 0; p < gPings.size(); ++p )
		{
			const Ping &ping = gPings[ p ];
			if ( !TacticalPingInView( ping ) )
				continue;

			INT16 sScreenX, sScreenY;
			GetGridNoScreenXY( ping.sGridNo, &sScreenX, &sScreenY );
			if ( ping.bLevel > 0 )
				sScreenY -= 50;

			UINT16 usColour = PlayerColour( ping.ubPlayer );
			UINT32 uiAge = uiNow - ping.uiStart;
			const INT32 iMaxRadius = 40;

			UINT32 uiPitch;
			UINT8 *pDestBuf = LockVideoSurface( FRAME_BUFFER, &uiPitch );
			SetClippingRegionAndImageWidth( uiPitch, gsVIEWPORT_START_X, gsVIEWPORT_WINDOW_START_Y, gsVIEWPORT_END_X, gsVIEWPORT_WINDOW_END_Y );

			INT32 xl = max( (INT32)gsVIEWPORT_START_X, sScreenX - iMaxRadius - 2 );
			INT32 xr = min( (INT32)gsVIEWPORT_END_X - 1, sScreenX + iMaxRadius + 2 );
			INT32 yl = max( (INT32)gsVIEWPORT_WINDOW_START_Y, sScreenY - iMaxRadius / 2 - 2 );
			INT32 yr = min( (INT32)gsVIEWPORT_WINDOW_END_Y - 1, sScreenY + iMaxRadius / 2 + 2 );
			if ( xl > xr || yl > yr )
			{
				UnLockVideoSurface( FRAME_BUFFER );
				continue;
			}

			// Three rings, each grows from the tile out in 900 ms; 2 px wide.
			INT32 aiRadius[ 3 ];
			for ( int r = 0; r < 3; ++r )
				aiRadius[ r ] = 3 + (INT32)( ( ( uiAge + r * 300 ) % 900 ) * ( iMaxRadius - 3 ) / 900 );

			for ( INT32 x = xl; x <= xr; ++x )
			{
				INT32 dx2 = ( x - sScreenX ) * ( x - sScreenX );
				for ( INT32 y = yl; y <= yr; ++y )
				{
					INT32 d = (INT32)sqrt( (FLOAT)( dx2 + 4 * ( y - sScreenY ) * ( y - sScreenY ) ) );
					BOOLEAN fOn = d <= 2;		// a dot on the tile
					for ( int r = 0; r < 3 && !fOn; ++r )
						fOn = d >= aiRadius[ r ] && d <= aiRadius[ r ] + 1;
					if ( fOn )
						PixelDraw( TRUE, x, y, usColour, pDestBuf );
				}
			}
			UnLockVideoSurface( FRAME_BUFFER );

			// The next frame draws the world there again (as DrawExplosionWarning; not while scrolling).
			if ( !gfScrollPending && !gfScrollInertia )
			{
				INT32 iBack = RegisterBackgroundRect( BGND_FLAG_SINGLE, NULL, (INT16)xl, (INT16)yl, (INT16)( xr + 1 ), (INT16)( yr + 1 ) );
				if ( iBack != -1 )
					SetBackgroundRectFilled( iBack );
			}
		}
	}

	// From RenderRadarScreen, with the radar's clipping and the locked frame buffer: a blinking square.
	void RenderRadarPings( UINT8 *pDestBuf )
	{
		if ( gPings.empty() )
			return;
		UINT32 uiNow = GetJA2Clock();
		for ( size_t p = 0; p < gPings.size(); ++p )
		{
			const Ping &ping = gPings[ p ];
			if ( !TacticalPingInView( ping ) || uiNow - ping.uiStart >= PING_TIME || ( ( uiNow - ping.uiStart ) / 250 ) % 2 )
				continue;
			INT16 sCellX, sCellY, sScreenX, sScreenY;
			ConvertGridNoToXY( ping.sGridNo, &sCellX, &sCellY );
			GetWorldXYAbsoluteScreenXY( sCellX, sCellY, &sScreenX, &sScreenY );
			INT16 sX = (INT16)( sScreenX * gdScaleX ) + gsRadarX;
			INT16 sY = (INT16)( sScreenY * gdScaleY ) + gsRadarY;
			UINT16 usColour = PlayerColour( ping.ubPlayer );
			RectangleDraw( TRUE, sX - 3, sY - 3, sX + 3, sY + 3, usColour, pDestBuf );
			RectangleDraw( TRUE, sX - 2, sY - 2, sX + 2, sY + 2, usColour, pDestBuf );
		}
	}

	// From RenderMapCursorsIndexesAnims (every map screen frame), before the sector cursors: a blinking frame, 2 px.
	void RenderMapPings()
	{
		gubLastView = PING_STRATEGIC;
		if ( gPings.empty() )
			return;
		DropOldPings();

		UINT32 uiNow = GetJA2Clock();
		for ( size_t p = 0; p < gPings.size(); ++p )
		{
			Ping &ping = gPings[ p ];
			if ( ping.ubKind != PING_STRATEGIC )
				continue;
			BOOLEAN fOn = ( ( uiNow - ping.uiStart ) / 300 ) % 2 == 0 && ping.bSectorZ == iCurrentMapSectorZ && !fShowMapInventoryPool;
			if ( !fOn )
			{
				if ( ping.fFrameShown )
					RestorePingFrame( ping.sSectorX, ping.sSectorY );
				ping.fFrameShown = FALSE;
				continue;
			}

			INT16 sScreenX, sScreenY;
			GetScreenXYFromMapXY( ping.sSectorX, ping.sSectorY, &sScreenX, &sScreenY );
			UINT16 usColour = PlayerColour( ping.ubPlayer );
			UINT32 uiPitch;
			UINT8 *pDestBuf = LockVideoSurface( FRAME_BUFFER, &uiPitch );
			ClipBlitsToMapViewRegionForRectangleAndABit( uiPitch );
			// Inside the cell's outer line (RenderMapHighlight's rectangle: x..x+GX, y-1..y+GY-1), 2 px.
			RectangleDraw( TRUE, sScreenX + 1, sScreenY, sScreenX + UI_MAP.GridSize.iX - 1, sScreenY + UI_MAP.GridSize.iY - 2, usColour, pDestBuf );
			RectangleDraw( TRUE, sScreenX + 2, sScreenY + 1, sScreenX + UI_MAP.GridSize.iX - 2, sScreenY + UI_MAP.GridSize.iY - 3, usColour, pDestBuf );
			RestoreClipRegionToFullScreenForRectangle( uiPitch );
			UnLockVideoSurface( FRAME_BUFFER );
			InvalidateRegion( sScreenX, sScreenY - 2, sScreenX + UI_MAP.GridSize.iX + 2, sScreenY + UI_MAP.GridSize.iY );
			ping.fFrameShown = TRUE;
		}
	}

	// Test aids: "/ping <tile> [level]" (tactical, the loaded sector), "/pingmap <x> <y> [z]" (strategic).
	BOOLEAN PingChatCommand( const std::string &sText )
	{
		int a = 0, b = 0, c = 0;
		if ( sText.compare( 0, 6, "/ping " ) == 0 )
		{
			int n = sscanf( sText.c_str() + 6, "%d %d", &a, &b );
			if ( n < 1 || !gfWorldLoaded || TileIsOutOfBounds( a ) )
			{
				ShowStatus( "/ping <tile> [level]: needs a loaded sector and a tile on the map." );
				return TRUE;
			}
			guiLastPingSent = 0;
			PingSend( PING_TACTICAL, gWorldSectorX, gWorldSectorY, gbWorldSectorZ, a, (INT8)( n > 1 ? b : 0 ) );
			return TRUE;
		}
		if ( sText.compare( 0, 9, "/pingmap " ) == 0 )
		{
			int n = sscanf( sText.c_str() + 9, "%d %d %d", &a, &b, &c );
			if ( n < 2 || a < 1 || a > 16 || b < 1 || b > 16 || c < 0 || c > 3 )
			{
				ShowStatus( "/pingmap <x 1-16> <y 1-16> [z 0-3]" );
				return TRUE;
			}
			guiLastPingSent = 0;
			PingSend( PING_STRATEGIC, (INT16)a, (INT16)b, (INT8)( n > 2 ? c : 0 ), NOWHERE, 0 );
			return TRUE;
		}
		return FALSE;
	}
}
