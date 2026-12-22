#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Dialogue Control.h"
#include "Game Clock.h"
#include "gameloop.h"
#include "jascreens.h"
#include "Map Screen Helicopter.h"
#include "Map Screen Interface.h"
#include "Map Screen Interface Bottom.h"
#include "Map Screen Interface Map.h"
#include "Map Screen Interface Map Inventory.h"
#include "Map Screen Interface TownMine Info.h"
#include "mapscreen.h"
#include "Merc Contract.h"
#include "Overhead.h"
#include "PreBattle Interface.h"
#include "screenids.h"
#include "Meanwhile.h"

// Time in co-op 
// (anyone can pause, compression only when every player agrees, any game-changing action stops it).
//
// One time state, on the host. Each player has a wish: off, or a compression rate (5, 30 or 60 min per second; "to the
// next hour" for the right click on "more"). Compression runs only while every connected player wishes it, at the
// lowest rate wished. The map screen's time controls (the three Request...TimeCompression functions, the right click on
// "more") become this player's wish: on the host a call into the vote code, on a client CMD_TIME to the host, which
// works out the new wish from its table (a client's two quick clicks are not lost). The host's vote code (HostEvaluate,
// every frame on its map screen) is the only caller of SetGameTimeCompressionLevel from 5 min up and of
// StopTimeCompression for a withdrawn wish; a start or level outside it is refused and logged.
//
// Any stop clears every wish (a world event, a player withdrawing a wish while it runs, the host leaving the map
// screen): StopTimeCompression and SetGameTimeCompressionLevel( X0 or X1 ) on the host. A new compression needs a new
// vote of all.
//
// Busy players hold it: each client sends PLAYER_STATE when its screen or its busy state changes (busy: on its map
// screen and its own AllowedToTimeCompress() is FALSE: a menu, plotting, the sector inventory, a box; or any screen but
// the map screen: laptop, message box, chat, options). While a client is busy or off the map screen the host's
// AllowedToTimeCompress() is FALSE, so the engine's own per-frame check (UpdatePausedStatesDueToTimeCompression,
// mapscreen.cpp) pauses the compression and resumes it afterwards, as for the host's own menus.
//
// Pause: anyone. On a client HandlePlayerPauseUnPauseOfGame (the clock, the pause key, any key or click while paused)
// sends CMD_PAUSE (pause or end the pause; toggle in tactical, where the client does not see the host's pause state);
// the host runs the engine's toggle. Anyone may end a player pause; the log names who paused and who ended it.
//
// Mirroring: the host's table is the strategic groups' "vote" kind (key: player id; wish, next hour, screen, busy), the
// player who paused is the time kind's "pausedby"; both are sent again after every sync (not in the savegame). A
// client's own time state is never changed by its engine: StopTimeCompression, StartTimeCompression and
// SetGameTimeCompressionLevel return at once on a client (its time comes as the host's time kind).
//
// Status line: when the votes or the time state change, a line on the map screen's message list on every side
// ("Time: Host 30 min, Client 5 min; compressing at 5 min").

extern BOOLEAN	gfGamePaused;
extern BOOLEAN	gfTimeCompressionOn;
extern UINT32	guiGameClock;
extern int		gAssignMenuState;		// Strategic/Assignments.h (ASMENU_NONE = 0)

namespace coop
{
	enum PlayerScreen
	{
		PS_UNKNOWN = 0,		// the client has not told it yet
		PS_MAP,
		PS_LAPTOP,
		PS_TACTICAL,
		PS_OTHER,			// a message box, the chat box, options, the load screen, ...
		PS_SHOP,			// a dealer's shop
	};

	enum
	{
		PAUSE_END = 0,
		PAUSE_START,
		PAUSE_TOGGLE,		// a client in tactical (the time kind is not sent there)
	};

	struct VOTE
	{
		INT32		iWish;			// 0: off; else TIME_COMPRESS_5MINS .. TIME_COMPRESS_60MINS
		BOOLEAN		fNextHour;		// stop at the next hour (stopTimeCompressionNextHour)
		UINT8		ubScreen;		// PlayerScreen
		BOOLEAN		fBusy;
		std::string	sReason;		// host: why busy (log only)
		UINT8		ubMode;			// StrategicLocalMode() of that player (boxes and the chat box keep the last)
	};

	static std::map<UINT8, VOTE>	gVotes;			// host: every connected player (0: the host); client: the host's
	static UINT8					gubPausedBy = TIME_NOBODY;
	static BOOLEAN					gfOwnCall = FALSE;		// host: the vote code calls the engine
	static BOOLEAN					gfOwnPause = FALSE;		// host: a client's pause request runs
	static BOOLEAN					gfEngineOnly = FALSE;	// host: AllowedToTimeCompress without the players' part
	static BOOLEAN					gfDirty = FALSE;		// host: send the vote and time kinds now
	static std::string				gsWaitLogged;			// host: the last "waiting" reason logged
	static std::string				gsStatusShown;			// the last status line
	static UINT32					guiRequests = 0, guiStops = 0, guiStarts = 0, guiRefused = 0;

	// Client.
	static BOOLEAN					gfStateSent = FALSE;
	static UINT8					gubSentScreen = PS_UNKNOWN;
	static BOOLEAN					gfSentBusy = FALSE;
	static UINT8					gubSentMode = 0;
	static std::string				gsSentReason;
	static UINT32					guiStatesSent = 0;

	static const char *RateText( INT32 iWish )
	{
		switch ( iWish )
		{
			case 0:						return "off";
			case TIME_COMPRESS_5MINS:	return "5 min";
			case TIME_COMPRESS_30MINS:	return "30 min";
			case TIME_COMPRESS_60MINS:	return "60 min";
			default:					return "?";
		}
	}

	static const char *ScreenText( UINT8 ubScreen )
	{
		switch ( ubScreen )
		{
			case PS_MAP:		return "the map screen";
			case PS_LAPTOP:		return "the laptop";
			case PS_TACTICAL:	return "tactical";
			case PS_OTHER:		return "another screen";
			case PS_SHOP:		return "a shop";
			default:			return "unknown";
		}
	}

	static const char *RequestText( UINT8 ubRequest )
	{
		switch ( ubRequest )
		{
			case TIME_REQ_TOGGLE:	return "toggle";
			case TIME_REQ_MORE:		return "more";
			case TIME_REQ_LESS:		return "less";
			case TIME_REQ_HOUR:		return "to the next hour";
			default:				return "?";
		}
	}

	static UINT8 ScreenOf( UINT32 uiScreen )
	{
		if ( uiScreen == MAP_SCREEN )
			return PS_MAP;
		if ( uiScreen == LAPTOP_SCREEN )
			return PS_LAPTOP;
		if ( uiScreen == GAME_SCREEN )
			return PS_TACTICAL;
		if ( uiScreen == SHOPKEEPER_SCREEN )
			return PS_SHOP;
		return PS_OTHER;
	}

	// Why AllowedToTimeCompress() says no (Strategic/Map Screen Interface Bottom.cpp:1374-1520, its checks in order; the
	// last ones, about the game's state, are not told apart). Log and status line only.
	static std::string EngineReason()
	{
		if ( fLeavingMapScreen || gbExitingMapScreenToWhere != -1 )
			return "leaving the map screen";
		if ( PauseStateLocked() )
			return "an event has locked the time";
#ifndef JA2UB
		if ( gfMeanwhileTryingToStart )
			return "a meanwhile scene is starting";
#endif
		if ( !DialogueQueueIsEmpty() )
			return "someone is talking";
		if ( GetSelectedDestChar() != -1 || fPlotForHelicopter || fPlotForMilitia || gfInConfirmMapMoveMode || fShowMapScreenMovementList )
			return "plotting a route";
		if ( fShowAssignmentMenu || gAssignMenuState > 0 || fShowAttributeMenu || fShowContractMenu || fShowRemoveMenu ||
			fShowFacilityAssignmentMenu )
			return "a menu is open";
		if ( fShowUpdateBox || fShowTownInfo || sSelectedMilitiaTown != 0 )
			return "a box is open";
		if ( gfContractRenewalSquenceOn )
			return "contract renewals";
		if ( fDisableMapInterfaceDueToBattle || fDisableDueToBattleRoster )
			return "a battle";
		if ( fMapInventoryItem )
			return "an item on the cursor";
		if ( fShowMapInventoryPool )
			return "the sector inventory is open";
		if ( !gfAtLeastOneMercWasHired )
			return "no merc was ever hired";
		return "the game does not allow it (no mercs, enemies or a bomb in the sector, Jerry, ...)";
	}

	static std::string VotesText()
	{
		std::string sText;
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
		{
			const VOTE &v = it->second;
			sText += ( sText.empty() ? "" : ", " ) + PlayerName( it->first ) + " " + RateText( v.iWish );
			if ( v.fNextHour )
				sText += " to the hour";
			if ( v.ubScreen != PS_MAP )		// the host's screen too (before: "Host off" while it played tactical)
				sText += std::string( " (" ) + ScreenText( v.ubScreen ) + ")";
			else if ( v.fBusy )
				sText += " (busy)";
		}
		return sText;
	}

	// The lowest rate every player wishes; 0 unless every player wishes compression.
	static INT32 Target( BOOLEAN &fNextHour )
	{
		INT32 iTarget = 0;
		fNextHour = FALSE;
		if ( gVotes.empty() )
			return 0;
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
		{
			if ( it->second.iWish <= 0 )
				return 0;
			iTarget = iTarget == 0 ? it->second.iWish : min( iTarget, it->second.iWish );
			fNextHour |= it->second.fNextHour;
		}
		return iTarget;
	}

	static std::string StatusText()
	{
		std::string	sState;
		BOOLEAN		fNextHour;
		if ( gfGamePaused && gfPauseDueToPlayerGamePause )
			sState = "paused by " + ( gubPausedBy == TIME_NOBODY ? std::string( "an event" ) : PlayerName( gubPausedBy ) );
		else if ( IsTimeCompressionOn() && gfGamePaused )
			sState = "compression held";
		else if ( IsTimeCompressionOn() )
			sState = std::string( "compressing at " ) + RateText( giTimeCompressMode );
		else if ( Target( fNextHour ) > 0 )
			sState = "every player wishes compression, waiting";
		else
			sState = "not compressing";
		return "Time: " + VotesText() + "; " + sState + ".";
	}

	static void ShowStatusLine()
	{
		if ( guiCurrentScreen != MAP_SCREEN || gVotes.empty() )
			return;
		std::string sText = StatusText();
		if ( sText == gsStatusShown )
			return;
		gsStatusShown = sText;
		ShowStatus( "%s", sText.c_str() );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	static BOOLEAN HostOn()
	{
		return IsHost() && SessionIsConnected();
	}

	// Every connected player has an entry; a player who left takes its wish along.
	static void HostReconcile()
	{
		std::vector<UINT8> ids = ClientPlayerIDs();
		ids.push_back( 0 );
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); )
		{
			if ( std::find( ids.begin(), ids.end(), it->first ) == ids.end() )
			{
				Log( "host: time: player %u left; its wish (%s) dropped", it->first, RateText( it->second.iWish ) );
				gVotes.erase( it++ );
				gfDirty = TRUE;
			}
			else
				++it;
		}
		for ( size_t i = 0; i < ids.size(); i++ )
		{
			if ( gVotes.count( ids[i] ) )
				continue;
			VOTE v;
			v.iWish = 0;
			v.fNextHour = FALSE;
			v.ubScreen = ids[i] == 0 ? ScreenOf( guiCurrentScreen ) : PS_UNKNOWN;
			v.fBusy = FALSE;
			v.ubMode = ids[i] == 0 ? StrategicLocalMode() : 0;
			gVotes[ ids[i] ] = v;
			Log( "host: time: %s (%u) in the vote table", PlayerName( ids[i] ).c_str(), ids[i] );
			gfDirty = TRUE;
		}
		VOTE &host = gVotes[0];
		UINT8 ubScreen = ScreenOf( guiCurrentScreen );
		UINT8 ubMode = StrategicLocalMode();
		if ( host.ubScreen != ubScreen || host.ubMode != ubMode )
		{
			host.ubScreen = ubScreen;
			host.ubMode = ubMode;
			gfDirty = TRUE;
		}
	}

	// Any stop: every wish is cleared.
	static void HostClearWishes( const char *pWhy )
	{
		BOOLEAN fAny = FALSE;
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
			fAny |= it->second.iWish != 0;
		if ( !fAny && !gfTimeCompressionOn )
			return;
		guiStops++;
		Log( "host: time: stop by %s (clock %u, screen %u, compressing %d, mode %d): wishes cleared (%s)", pWhy, guiGameClock,
			guiCurrentScreen, gfTimeCompressionOn, giTimeCompressMode, VotesText().c_str() );
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
		{
			it->second.iWish = 0;
			it->second.fNextHour = FALSE;
		}
		gsWaitLogged.clear();
		gfDirty = TRUE;
	}

	static void HostWish( UINT8 ubPlayer, UINT8 ubRequest, const char *pFrom )
	{
		HostReconcile();
		VOTE	&v = gVotes[ ubPlayer ];
		INT32	iOld = v.iWish;
		guiRequests++;
		switch ( ubRequest )
		{
			case TIME_REQ_TOGGLE:
				// As RequestToggleTimeCompression: off if on; else the remembered rate (StartTimeCompression keeps
				// giTimeCompressMode, raising X0/X1 to 5 min).
				if ( iOld > 0 )
					v.iWish = 0;
				else
					v.iWish = ( giTimeCompressMode >= TIME_COMPRESS_5MINS && giTimeCompressMode <= TIME_COMPRESS_60MINS ) ?
						giTimeCompressMode : TIME_COMPRESS_5MINS;
				v.fNextHour = FALSE;
				break;
			case TIME_REQ_MORE:
				// As RequestIncreaseInTimeCompression: one step up, or start at 5 min.
				v.iWish = iOld > 0 ? min( iOld + 1, (INT32)TIME_COMPRESS_60MINS ) : TIME_COMPRESS_5MINS;
				break;
			case TIME_REQ_LESS:
				// As RequestDecreaseInTimeCompression: one step down; below 5 min is off (the map screen skips X1).
				v.iWish = ( iOld - 1 >= TIME_COMPRESS_5MINS ) ? iOld - 1 : 0;
				break;
			case TIME_REQ_HOUR:
				// As the right click on "more": 60 min, stop at the next hour.
				v.iWish = TIME_COMPRESS_60MINS;
				v.fNextHour = TRUE;
				break;
			default:
				Log( "host: time: unknown request %u from %s", ubRequest, PlayerName( ubPlayer ).c_str() );
				return;
		}
		if ( v.iWish == 0 )
			v.fNextHour = FALSE;
		Log( "host: time: %s asks %s (%s): wish %s -> %s; votes: %s", PlayerName( ubPlayer ).c_str(), RequestText( ubRequest ), pFrom,
			RateText( iOld ), RateText( v.iWish ), VotesText().c_str() );
		gfDirty = TRUE;
	}

	// Every frame: start, change or stop compression by the votes (only here, on the host's map screen).
	static void HostEvaluate()
	{
		if ( guiCurrentScreen != MAP_SCREEN || guiPendingScreen != NO_PENDING_SCREEN || fLeavingMapScreen )
			return;
		BOOLEAN	fNextHour;
		INT32	iTarget = Target( fNextHour );
		if ( iTarget == 0 )
		{
			gsWaitLogged.clear();
			if ( gfTimeCompressionOn )
			{
				Log( "host: time: not every player wishes compression any more: stop (votes: %s)", VotesText().c_str() );
				gfOwnCall = TRUE;
				StopTimeCompression();		// the hook clears every wish
				gfOwnCall = FALSE;
			}
			return;
		}
		if ( gfTimeCompressionOn && giTimeCompressMode == iTarget )
			return;
		if ( !AllowedToTimeCompress() )
		{
			std::string sWhy;
			for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
			{
				if ( it->first != 0 && ( it->second.ubScreen != PS_MAP || it->second.fBusy ) )
					sWhy += ( sWhy.empty() ? "" : ", " ) + PlayerName( it->first ) + " " + ( it->second.ubScreen != PS_MAP ?
						std::string( "on " ) + ScreenText( it->second.ubScreen ) : "busy (" + it->second.sReason + ")" );
			}
			gfEngineOnly = TRUE;
			if ( !AllowedToTimeCompress() )
				sWhy += ( sWhy.empty() ? "" : ", " ) + std::string( "the host: " ) + EngineReason();
			gfEngineOnly = FALSE;
			if ( sWhy != gsWaitLogged )
			{
				gsWaitLogged = sWhy;
				Log( "host: time: every player wishes %s, waiting: %s", RateText( iTarget ), sWhy.c_str() );
			}
			return;
		}
		gsWaitLogged.clear();
		BOOLEAN	fWasOn = gfTimeCompressionOn;
		INT32	iWas = giTimeCompressMode;
		gfOwnCall = TRUE;
		SetGameTimeCompressionLevel( (UINT32)iTarget );
		gfOwnCall = FALSE;
		if ( fNextHour )
			stopTimeCompressionNextHour = true;		// as the right click on "more" (Map Screen Interface Bottom.cpp:733)
		guiStarts++;
		Log( "host: time: compression %s at %s (was %s, mode %d; clock %u; votes: %s)%s", fWasOn ? "changed" : "starts", RateText( iTarget ),
			fWasOn ? "on" : "off", iWas, guiGameClock, VotesText().c_str(), fNextHour ? "; stops at the next hour" : "" );
		if ( !gfTimeCompressionOn || giTimeCompressMode != iTarget )
			Log( "host: time: the engine did not take it (compressing %d, mode %d)", gfTimeCompressionOn, giTimeCompressMode );
		gfDirty = TRUE;
	}

	static void HostPauseChanged( UINT8 ubPlayer, BOOLEAN fEnds )
	{
		if ( fEnds )
		{
			Log( "host: time: player pause ended by %s (paused by %s; clock %u)", PlayerName( ubPlayer ).c_str(),
				gubPausedBy == TIME_NOBODY ? "nobody known" : PlayerName( gubPausedBy ).c_str(), guiGameClock );
			gubPausedBy = TIME_NOBODY;
		}
		else
		{
			Log( "host: time: player pause by %s (clock %u, screen %u)", PlayerName( ubPlayer ).c_str(), guiGameClock, guiCurrentScreen );
			gubPausedBy = ubPlayer;
		}
		gfDirty = TRUE;
	}

	static void HostPause( UINT8 ubPlayer, UINT8 ubWant )
	{
		BOOLEAN fPaused = gfGamePaused && gfPauseDueToPlayerGamePause;
		if ( ubWant == PAUSE_TOGGLE )
			ubWant = fPaused ? PAUSE_END : PAUSE_START;
		if ( ( ubWant == PAUSE_START ) == fPaused )
		{
			Log( "host: time: %s asks to %s: already so", PlayerName( ubPlayer ).c_str(), ubWant == PAUSE_START ? "pause" : "end the pause" );
			return;
		}
		if ( ( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) && ConversationPauses() )
		{
			// HandlePlayerPauseUnPauseOfGame returns at once in a conversation that pauses (a meanwhile; Strategic/Game Clock.cpp).
			Log( "host: time: %s asks to %s: refused, a conversation is on", PlayerName( ubPlayer ).c_str(),
				ubWant == PAUSE_START ? "pause" : "end the pause" );
			SendNotice( ubPlayer, "Pause refused: a conversation is on." );
			return;
		}
		HostPauseChanged( ubPlayer, fPaused );
		gfOwnPause = TRUE;
		HandlePlayerPauseUnPauseOfGame();
		gfOwnPause = FALSE;
	}

	// The players in tactical by name ("Host", "Host and Client"); "nobody" when none.
	static std::string InTacticalText()
	{
		std::vector<UINT8> who;
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
			if ( it->second.ubMode == COOP_MODE_TACTICAL )
				who.push_back( it->first );
		if ( who.empty() )
			return "nobody";
		std::string sText;
		for ( size_t i = 0; i < who.size(); i++ )
			sText += ( i == 0 ? "" : ( i + 1 == who.size() ? " and " : ", " ) ) + PlayerName( who[i] );
		return sText + ( who.size() == 1 ? " is" : " are" );
	}

	void TimeHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		if ( !IsHost() )
			return;
		HostReconcile();
		switch ( msg.Type() )
		{
			case COOP_MSG_CMD_TIME:
			{
				UINT8 ubRequest = msg.U8();
				if ( !msg.OK() )
					return;
				if ( !StrategicHostInStrategic() )
				{
					// refused while anyone is in tactical (the time runs real there).
					guiRefused++;
					std::string sWho = InTacticalText();
					Log( "host: time: %s asks %s: refused, the host is not on the map screen (in tactical: %s)", PlayerName( ubPlayer ).c_str(),
						RequestText( ubRequest ), sWho.c_str() );
					SendNotice( ubPlayer, "Time compression: %s in tactical, the time runs real.", sWho.c_str() );
					return;
				}
				HostWish( ubPlayer, ubRequest, "CMD_TIME" );
				break;
			}
			case COOP_MSG_CMD_PAUSE:
			{
				UINT8 ubWant = msg.U8();
				if ( !msg.OK() )
					return;
				HostPause( ubPlayer, ubWant );
				break;
			}
			case COOP_MSG_PLAYER_STATE:
			{
				UINT8		ubScreen = msg.U8();
				UINT8		ubBusy = msg.U8();
				std::string	sReason = msg.Str( COOP_MAX_TEXT_LENGTH );
				UINT8		ubMode = msg.U8();
				if ( !msg.OK() )
					return;
				VOTE &v = gVotes[ ubPlayer ];
				BOOLEAN fBack = v.ubMode == COOP_MODE_STRATEGIC && ubMode == COOP_MODE_TACTICAL;
				v.ubScreen = ubScreen;
				v.fBusy = ubBusy ? TRUE : FALSE;
				v.sReason = sReason;
				v.ubMode = ubMode;
				Log( "host: time: %s is on %s%s%s%s", PlayerName( ubPlayer ).c_str(), ScreenText( ubScreen ),
					ubScreen != PS_MAP ? " (holds compression)" : v.fBusy ? ", busy: " : ", free", v.fBusy ? sReason.c_str() : "",
					ubMode == COOP_MODE_TACTICAL ? ", mode tactical" : ubMode == COOP_MODE_STRATEGIC ? ", mode strategic" : "" );
				gfDirty = TRUE;
				// Back in tactical while the host plays there: the player's world took the
				// state while away; a check at once repairs what it could not follow (walks, animations).
				if ( fBack && !StrategicHostInStrategic() )
					DesyncCheckNow( "a player is back in tactical" );
				break;
			}
		}
	}

	static void HostUpdate()
	{
		HostReconcile();
		HostEvaluate();
		if ( gfDirty )		// also in tactical since the strategic kinds are scanned there
		{
			gfDirty = FALSE;
			StratGroupsFlush( "time vote" );
		}
		ShowStatusLine();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientUpdate()
	{
		UINT8		ubScreen = ScreenOf( guiCurrentScreen );
		BOOLEAN		fBusy = FALSE;
		std::string	sReason;
		if ( SyncClientSectorLoading() )
			ubScreen = PS_OTHER;		// the host's new sector is on its way (a loading client is off the map screen)
		if ( ubScreen == PS_MAP && !AllowedToTimeCompress() )
		{
			fBusy = TRUE;
			sReason = EngineReason();
		}
		UINT8 ubMode = StrategicLocalMode();
		if ( !gfStateSent || ubScreen != gubSentScreen || fBusy != gfSentBusy || sReason != gsSentReason || ubMode != gubSentMode )
		{
			CoopWriter msg( COOP_MSG_PLAYER_STATE, NextSeq() );
			msg.U8( ubScreen );
			msg.U8( fBusy ? 1 : 0 );
			msg.Str( sReason, COOP_MAX_TEXT_LENGTH );
			msg.U8( ubMode );
			SendToHost( msg );
			gfStateSent = TRUE;
			gubSentScreen = ubScreen;
			gfSentBusy = fBusy;
			gsSentReason = sReason;
			gubSentMode = ubMode;
			guiStatesSent++;
			Log( "client: time: my state: %s%s%s (screen %u, mode %u)", ScreenText( ubScreen ), ubScreen != PS_MAP ? "" : fBusy ? ", busy: " : ", free", sReason.c_str(),
				guiCurrentScreen, ubMode );
		}
		ShowStatusLine();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Engine hooks

	BOOLEAN TimeRequest( UINT8 ubRequest )
	{
		if ( ClientSkipsHostLogic() )
		{
			if ( SyncHoldsCommand( "CMD_TIME" ) )
				return TRUE;
			CoopWriter msg( COOP_MSG_CMD_TIME, NextSeq() );
			msg.U8( ubRequest );
			SendToHost( msg );
			guiRequests++;
			Log( "client: time: request %s sent (screen %u)", RequestText( ubRequest ), guiCurrentScreen );
			return TRUE;
		}
		if ( HostOn() )
		{
			HostWish( 0, ubRequest, "my UI" );
			return TRUE;
		}
		return FALSE;
	}

	BOOLEAN TimeEngineCall( UINT8 ubCall, UINT32 uiRate )
	{
		if ( ClientSkipsHostLogic() )
		{
			// The client's time state is the host's (the time kind); its own map screen entry and exits, the update box
			// and the like would change it locally.
			ClientSkipsHostLogicAt( ubCall == TIME_CALL_STOP ? "StopTimeCompression" : ubCall == TIME_CALL_START ?
				"StartTimeCompression" : "SetGameTimeCompressionLevel" );
			return TRUE;
		}
		if ( !HostOn() )
			return FALSE;
		if ( ubCall == TIME_CALL_STOP || ( ubCall == TIME_CALL_LEVEL && uiRate <= TIME_COMPRESS_X1 ) )
		{
			char zWhy[64];
			_snprintf( zWhy, sizeof(zWhy), "%s%s", gfOwnCall ? "the vote code, " : "",
				ubCall == TIME_CALL_STOP ? "StopTimeCompression" : uiRate == TIME_COMPRESS_X1 ? "level X1" : "level X0" );
			zWhy[ sizeof(zWhy) - 1 ] = '\0';
			HostClearWishes( zWhy );
			return FALSE;
		}
		if ( gfOwnCall )
			return FALSE;
		if ( ubCall == TIME_CALL_START )
		{
			// The update box's "continue" (EndUpdateBox( TRUE ), Map Screen Interface.cpp:5963): the host's wish.
			Log( "host: time: StartTimeCompression outside the vote code: taken as the host's wish" );
			if ( gVotes.count( 0 ) == 0 || gVotes[0].iWish == 0 )
				HostWish( 0, TIME_REQ_TOGGLE, "StartTimeCompression" );
			return TRUE;
		}
		guiRefused++;
		Log( "host: time: SetGameTimeCompressionLevel( %u ) outside the vote code: refused", uiRate );
		return TRUE;
	}

	BOOLEAN TimeHeldByPlayers()
	{
		if ( !IsHost() || gfEngineOnly )
			return FALSE;
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
		{
			if ( it->first != 0 && ( it->second.ubScreen != PS_MAP || it->second.fBusy ) )
				return TRUE;
		}
		return FALSE;
	}

	BOOLEAN PauseRequest()
	{
		if ( ClientSkipsHostLogic() )
		{
			if ( SyncInLoadFadeIn() )
				return FALSE;		// the engine's own toggles after a load (CoopSync.cpp)
			if ( SyncHoldsCommand( "CMD_PAUSE" ) )
				return TRUE;
			UINT8 ubWant = guiCurrentScreen == GAME_SCREEN ? PAUSE_TOGGLE : gfPauseDueToPlayerGamePause ? PAUSE_END : PAUSE_START;
			CoopWriter msg( COOP_MSG_CMD_PAUSE, NextSeq() );
			msg.U8( ubWant );
			SendToHost( msg );
			Log( "client: time: pause request sent (%s; screen %u)", ubWant == PAUSE_START ? "pause" : ubWant == PAUSE_END ?
				"end the pause" : "toggle", guiCurrentScreen );
			return TRUE;
		}
		if ( IsHost() && !gfOwnPause )
			HostPauseChanged( 0, gfGamePaused && gfPauseDueToPlayerGamePause );
		return FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The vote kind (CoopStratGroups.cpp)

	void TimeVoteKeys( std::vector<UINT8> &players )
	{
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
			players.push_back( it->first );
	}

	BOOLEAN TimeVoteGet( UINT8 ubPlayer, INT32 *piValues )
	{
		std::map<UINT8, VOTE>::iterator it = gVotes.find( ubPlayer );
		if ( it == gVotes.end() )
			return FALSE;
		piValues[0] = it->second.iWish;
		piValues[1] = it->second.fNextHour;
		piValues[2] = it->second.ubScreen;
		piValues[3] = it->second.fBusy;
		piValues[4] = it->second.ubMode;
		return TRUE;
	}

	void TimeVoteSet( UINT8 ubPlayer, const INT32 *piValues )
	{
		VOTE &v = gVotes[ ubPlayer ];
		v.iWish = piValues[0];
		v.fNextHour = piValues[1] ? TRUE : FALSE;
		v.ubScreen = (UINT8)piValues[2];
		v.fBusy = piValues[3] ? TRUE : FALSE;
		v.ubMode = (UINT8)piValues[4];
	}

	void TimeVoteRemove( UINT8 ubPlayer )
	{
		gVotes.erase( ubPlayer );
	}

	UINT8 TimePausedBy()
	{
		return gubPausedBy;
	}

	void TimeSetPausedBy( UINT8 ubPlayer )
	{
		gubPausedBy = ubPlayer;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Who is where: each player's mode from the vote table (the host's own; a
	// client's from its PLAYER_STATE; on a client the host's table, mirrored by the vote kind).

	BOOLEAN TimePlayerInTactical( UINT8 ubPlayer )
	{
		if ( ubPlayer == LocalPlayerID() )
			return StrategicLocalMode() == COOP_MODE_TACTICAL;
		if ( IsClient() && ubPlayer == 0 && gVotes.find( 0 ) == gVotes.end() )
			return StrategicHostInTactical();
		std::map<UINT8, VOTE>::iterator it = gVotes.find( ubPlayer );
		return it != gVotes.end() && it->second.ubMode == COOP_MODE_TACTICAL;
	}

	BOOLEAN TimeOthersInTactical()
	{
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
			if ( it->first != LocalPlayerID() && it->second.ubMode == COOP_MODE_TACTICAL )
				return TRUE;
		return FALSE;
	}

	// Host: the lowest player id other than this one in tactical (0: none). The away host's
	// sector boxes go to this player.
	UINT8 TimeFirstOtherInTactical()
	{
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
			if ( it->first != LocalPlayerID() && it->second.ubMode == COOP_MODE_TACTICAL )
				return it->first;
		return 0;
	}

	// " (on the laptop)" and the like for a player off tactical; "" in tactical or unknown.
	std::string TimePlayerAwayText( UINT8 ubPlayer )
	{
		std::map<UINT8, VOTE>::iterator it = gVotes.find( ubPlayer );
		if ( it == gVotes.end() || it->second.ubMode != COOP_MODE_STRATEGIC )
			return "";
		if ( it->second.ubScreen == PS_SHOP )
			return " (in a shop)";
		return std::string( " (on " ) + ( it->second.ubScreen == PS_LAPTOP ? "the laptop" : "the map screen" ) + ")";
	}

	// The map screen's compression label shows "REAL" instead of "Paused" while anyone is in tactical.
	static BOOLEAN RealLabelNow()
	{
		if ( !IsActive() || !SessionIsConnected() )
			return FALSE;
		if ( IsClient() && StrategicHostInTactical() )
			return TRUE;
		for ( std::map<UINT8, VOTE>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
			if ( it->first != LocalPlayerID() && it->second.ubMode == COOP_MODE_TACTICAL )
				return TRUE;
		return FALSE;
	}

	BOOLEAN TimeRealLabel()
	{
		static INT8 bLogged = -1;
		BOOLEAN fReal = RealLabelNow();
		if ( IsActive() && bLogged != (INT8)fReal )
		{
			bLogged = (INT8)fReal;
			Log( "%s: time: the compression label shows %s", IsHost() ? "host" : "client", fReal ? "REAL (someone is in tactical)" : "the engine's text" );
		}
		return fReal;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	void TimeUpdate()
	{
		if ( HostOn() )
			HostUpdate();
		else if ( ClientSkipsHostLogic() )
			ClientUpdate();
	}

	void TimeStop()
	{
		if ( guiRequests || guiStops || guiStarts || guiRefused || guiStatesSent )
			Log( "time: requests %u, starts %u, stops %u, refused %u, states sent %u", guiRequests, guiStarts, guiStops, guiRefused,
				guiStatesSent );
		gVotes.clear();
		gubPausedBy = TIME_NOBODY;
		gfOwnCall = FALSE;
		gfOwnPause = FALSE;
		gfEngineOnly = FALSE;
		gfDirty = FALSE;
		gsWaitLogged.clear();
		gsStatusShown.clear();
		guiRequests = guiStops = guiStarts = guiRefused = 0;
		gfStateSent = FALSE;
		gubSentScreen = PS_UNKNOWN;
		gubSentMode = 0;
		gfSentBusy = FALSE;
		gsSentReason.clear();
		guiStatesSent = 0;
	}
}
