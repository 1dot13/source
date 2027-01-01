#include "CoopInternal.h"
#include "CoopLog.h"
#include "CoopNet.h"

#include <windows.h>
#include <map>
#include <set>
#include <string>

// Connections and players. The host listens; a client connects and sends HELLO; the host checks it and answers
// WELCOME (and tells the others PLAYER_JOINED) or REFUSE. Player ids: host 0, clients from 1, lowest free id.
// With a relay (COOP_RELAY), the host opens a room there and the client first joins the room, then connects as
// usual; CoopRelay.cpp carries ENet's datagrams, so everything below works the same either way.

#define HELLO_TIMEOUT_MS		10000		// host drops a connection that sends no HELLO in this time

namespace coop
{
	enum SessionState
	{
		SESSION_OFF = 0,
		SESSION_HOSTING,
		SESSION_RELAY,			// client: joining the host's room on the relay
		SESSION_CONNECTING,		// client: waiting for the connection
		SESSION_HELLO_SENT,		// client: waiting for WELCOME
		SESSION_JOINED,			// client
		SESSION_ENDED,			// client: refused or disconnected; nothing more happens
	};

	struct COOP_PLAYER
	{
		std::string		sName;
		UINT32			uiPeer;			// host only
	};

	struct PENDING_PEER
	{
		UINT32			uiConnectTime;
	};

	static SessionState						geSessionState = SESSION_OFF;
	static UINT32							guiNextSeq = 1;
	static UINT8							gubLocalPlayer = 0;
	static std::map<UINT8, COOP_PLAYER>		gPlayers;			// all players, host included
	static std::map<UINT32, UINT8>			gPeerPlayers;		// host: peer -> player id
	static std::map<UINT32, PENDING_PEER>	gPendingPeers;		// host: connected, no HELLO yet
	static std::map<UINT32, std::string>	gWaitingPeers;		// host: HELLO checked, waiting for the host's Let in
	static BOOLEAN							gfDebugChatSent = FALSE;
	static std::string						gsEndReason;		// client: why the session ended

	static void SendTo( UINT32 uiPeer, const CoopWriter &msg )
	{
		NetSend( uiPeer, msg.Data(), NET_CHANNEL_RELIABLE );
	}

	static void SendDebugChatOnce()
	{
		if ( gfDebugChatSent || GetSettings().sDebugChat.empty() )
			return;
		gfDebugChatSent = TRUE;
		ChatSend( GetSettings().sDebugChat );
	}

	UINT32 NextSeq()
	{
		return guiNextSeq++;
	}

	void SendToHost( const CoopWriter &msg )
	{
		if ( geSessionState == SESSION_JOINED || geSessionState == SESSION_HELLO_SENT )
			SendTo( 0, msg );
		if ( geSessionState == SESSION_JOINED )
			ControlClientCommandSent( msg.Data() );		// the turn-based UI lock of an order
	}

	void SendToClients( const CoopWriter &msg )
	{
		if ( SyncHostHoldsWorldEvent( msg ) )
			return;		// a sector change is under way (CoopSync.cpp)
		for ( std::map<UINT32, UINT8>::iterator it = gPeerPlayers.begin(); it != gPeerPlayers.end(); ++it )
			SendTo( it->first, msg );
	}

	void SendToPlayer( UINT8 ubPlayer, const CoopWriter &msg )
	{
		std::map<UINT8, COOP_PLAYER>::iterator it = gPlayers.find( ubPlayer );

		if ( IsHost() && ubPlayer != 0 && it != gPlayers.end() )
			SendTo( it->second.uiPeer, msg );
	}

	void SetLoadPatience( UINT8 ubPlayer, BOOLEAN fLong )
	{
		std::map<UINT8, COOP_PLAYER>::iterator it = gPlayers.find( ubPlayer );

		if ( IsClient() )
			NetSetPeerPatience( 0, fLong );
		else if ( IsHost() && ubPlayer != 0 && it != gPlayers.end() )
			NetSetPeerPatience( it->second.uiPeer, fLong );
	}

	std::vector<UINT8> ClientPlayerIDs()
	{
		std::vector<UINT8> players;

		for ( std::map<UINT32, UINT8>::iterator it = gPeerPlayers.begin(); it != gPeerPlayers.end(); ++it )
			players.push_back( it->second );
		return players;
	}

	BOOLEAN SessionIsConnected()
	{
		return geSessionState == SESSION_HOSTING || geSessionState == SESSION_JOINED;
	}

	UINT8 LocalPlayerID()
	{
		return gubLocalPlayer;
	}

	std::string PlayerName( UINT8 ubPlayer )
	{
		std::map<UINT8, COOP_PLAYER>::iterator it = gPlayers.find( ubPlayer );

		return it != gPlayers.end() ? it->second.sName : "Player " + std::to_string( ubPlayer );
	}

	UINT32 HostRoundTrip()
	{
		return geSessionState == SESSION_JOINED ? NetPeerRoundTrip( 0 ) : 0;
	}

	std::string PlayerNameAtPeerPort( UINT16 usPort )
	{
		for ( std::map<UINT8, COOP_PLAYER>::iterator it = gPlayers.begin(); it != gPlayers.end(); ++it )
			if ( it->first != 0 && NetPeerPort( it->second.uiPeer ) == usPort )
				return it->second.sName;
		return "a joining player";
	}

	// "/net" (relay test on a real server): is each connection direct (hole punching) or on the relay?
	void SessionShowNet()
	{
		if ( IsHost() )
		{
			if ( gPlayers.size() <= 1 )
				ShowStatus( "Net: no other player yet%s.", RelayIsUsed() ? " (on the relay)" : "" );
			for ( std::map<UINT8, COOP_PLAYER>::iterator it = gPlayers.begin(); it != gPlayers.end(); ++it )
			{
				if ( it->first == 0 )
					continue;
				UINT32		uiPeer = it->second.uiPeer;
				std::string	sPath = RelayIsUsed() ? RelayPathText( NetPeerPort( uiPeer ) )
											: "direct, no relay (" + NetPeerAddress( uiPeer ) + ")";
				ShowStatus( "Net: %s: %s, ping %u ms.", it->second.sName.c_str(), sPath.c_str(), NetPeerRoundTrip( uiPeer ) );
				Log( "net: %s: %s, ping %u ms", it->second.sName.c_str(), sPath.c_str(), NetPeerRoundTrip( uiPeer ) );
			}
		}
		else
		{
			std::string sPath = RelayIsUsed() ? RelayPathText( 0 ) : "direct, no relay (" + NetPeerAddress( 0 ) + ")";
			ShowStatus( "Net: host %s: %s, ping %u ms.", PlayerName( 0 ).c_str(), sPath.c_str(), HostRoundTrip() );
			Log( "net: host: %s, ping %u ms", sPath.c_str(), HostRoundTrip() );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	static void HostRefuse( UINT32 uiPeer, const std::string &sReason )
	{
		CoopWriter msg( COOP_MSG_REFUSE, NextSeq() );

		msg.Str( sReason, COOP_MAX_TEXT_LENGTH );
		SendTo( uiPeer, msg );
		NetDisconnectLater( uiPeer );
		Log( "host: refused peer %u (%s): %s", uiPeer, NetPeerAddress( uiPeer ).c_str(), sReason.c_str() );
	}

	static UINT8 FreePlayerID()
	{
		for ( UINT32 i = 1; i < 255; i++ )
		{
			if ( gPlayers.find( (UINT8)i ) == gPlayers.end() )
				return (UINT8)i;
		}
		return 0;
	}

	static void HostAdmit( UINT32 uiPeer, std::string sName );

	// Which folders of the client's data (the end of its HELLO) are not the host's.
	static std::string HostDataDifference( CoopReader &msg )
	{
		std::map<std::string, UINT64>	theirs;
		std::set<std::string>			differ;
		UINT8							ubGroups = msg.U8();

		for ( UINT32 i = 0; i < ubGroups && msg.OK(); i++ )
		{
			std::string sName = msg.Str( COOP_MAX_DATA_GROUP_LENGTH );
			theirs[ sName ] = msg.U64();
		}
		if ( !msg.OK() )
			return "unknown files";
		const std::map<std::string, UINT64> &mine = DataGroups();
		for ( std::map<std::string, UINT64>::const_iterator it = mine.begin(); it != mine.end(); ++it )
			if ( theirs.find( it->first ) == theirs.end() || theirs[ it->first ] != it->second )
				differ.insert( it->first );
		for ( std::map<std::string, UINT64>::iterator it = theirs.begin(); it != theirs.end(); ++it )
			if ( mine.find( it->first ) == mine.end() )
				differ.insert( it->first );

		std::string	sShown, sAll;
		UINT32		uiShown = 0;
		for ( std::set<std::string>::iterator it = differ.begin(); it != differ.end(); ++it )
		{
			sAll += ( sAll.empty() ? "" : ", " ) + *it;
			if ( ++uiShown <= 4 )
				sShown += ( sShown.empty() ? "" : ", " ) + *it;
		}
		Log( "host: data that differs from this player's: %s", sAll.c_str() );
		if ( differ.size() > 4 )
			sShown += " and " + std::to_string( differ.size() - 4 ) + " more";
		return sShown.empty() ? "unknown files" : sShown;
	}

	static void HostHandleHello( UINT32 uiPeer, CoopReader &msg )
	{
		UINT16		usVersion = msg.U16();
		UINT64		uiExeHash = msg.U64();
		UINT64		uiDataHash = msg.U64();
		std::string	sName = msg.Str( COOP_MAX_NAME_LENGTH );

		gPendingPeers.erase( uiPeer );

		if ( !msg.OK() )
			return HostRefuse( uiPeer, "Bad HELLO message." );
		if ( usVersion != COOP_PROTOCOL_VERSION )
			return HostRefuse( uiPeer, "Different co-op version (host " + std::to_string( COOP_PROTOCOL_VERSION ) +
				", you " + std::to_string( usVersion ) + "). Use the same game version as the host." );
		if ( uiExeHash != ExeHash() )
			return HostRefuse( uiPeer, "Your game program (exe) is different from the host's. Use the same build." );
		if ( uiDataHash != DataHash() )
			return HostRefuse( uiPeer, "Your game data differs from the host's: " + HostDataDifference( msg ) + ". Use the same game, mods and options." );
		if ( gPlayers.size() >= GetSettings().uiMaxPlayers || FreePlayerID() == 0 )
			return HostRefuse( uiPeer, "The game is full." );
		// COOP_LET_EVERYONE_IN off: the host lets the player in on the Co-op site. The client
		// waits in SESSION_HELLO_SENT ("waiting for the host's answer"), which has no time limit.
		if ( !GetSettings().fLetEveryoneIn )
		{
			gWaitingPeers[ uiPeer ] = sName;
			Log( "host: peer %u (%s) waits to be let in", uiPeer, sName.c_str() );
			ShowStatus( "%s wants to join: open the laptop, Co-op site.", sName.empty() ? "A player" : sName.c_str() );
			return;
		}
		HostAdmit( uiPeer, sName );
	}

	// The HELLO checks passed (and the host let the player in): a player id, the lists, the game.
	static void HostAdmit( UINT32 uiPeer, std::string sName )
	{
		UINT8 ubPlayer;

		if ( gPlayers.size() >= GetSettings().uiMaxPlayers || ( ubPlayer = FreePlayerID() ) == 0 )
			return HostRefuse( uiPeer, "The game is full." );
		if ( sName.empty() )
			sName = "Player " + std::to_string( ubPlayer );

		// Tell the others first, so the new player's own WELCOME list and the others' lists agree.
		CoopWriter joined( COOP_MSG_PLAYER_JOINED, NextSeq() );
		joined.U8( ubPlayer );
		joined.Str( sName, COOP_MAX_NAME_LENGTH );
		SendToClients( joined );

		gPlayers[ ubPlayer ].sName = sName;
		gPlayers[ ubPlayer ].uiPeer = uiPeer;
		gPeerPlayers[ uiPeer ] = ubPlayer;

		CoopWriter welcome( COOP_MSG_WELCOME, NextSeq() );
		welcome.U8( ubPlayer );
		welcome.U8( (UINT8)gPlayers.size() );
		for ( std::map<UINT8, COOP_PLAYER>::iterator it = gPlayers.begin(); it != gPlayers.end(); ++it )
		{
			welcome.U8( it->first );
			welcome.Str( it->second.sName, COOP_MAX_NAME_LENGTH );
		}
		SendTo( uiPeer, welcome );

		if ( RelayIsUsed() )
			ShowStatus( "%s joined.", sName.c_str() );		// the address is the relay link's, on loopback
		else
			ShowStatus( "%s joined (%s).", sName.c_str(), NetPeerAddress( uiPeer ).c_str() );
		ControlPlayerJoined( ubPlayer );
		SendDebugChatOnce();
		SyncPlayerJoined( ubPlayer );
	}

	static void HostHandleDisconnect( UINT32 uiPeer )
	{
		std::map<UINT32, UINT8>::iterator it = gPeerPlayers.find( uiPeer );

		gPendingPeers.erase( uiPeer );
		if ( gWaitingPeers.count( uiPeer ) )
		{
			ShowStatus( "%s no longer waits to join.", gWaitingPeers[ uiPeer ].c_str() );
			Log( "host: waiting peer %u disconnected", uiPeer );
			gWaitingPeers.erase( uiPeer );
			return;
		}
		if ( it == gPeerPlayers.end() )
		{
			Log( "host: peer %u disconnected before joining", uiPeer );
			return;
		}

		UINT8		ubPlayer = it->second;
		std::string	sName = PlayerName( ubPlayer );

		gPeerPlayers.erase( it );
		gPlayers.erase( ubPlayer );
		SyncPlayerLeft( ubPlayer );
		ControlPlayerLeft( ubPlayer, sName );
		WorldBoxPlayerLeft( ubPlayer );
		PlacementPlayerLeft( ubPlayer );
		MilitiaMapPlayerLeft( ubPlayer );
		BandagePlayerLeft( ubPlayer );

		CoopWriter left( COOP_MSG_PLAYER_LEFT, NextSeq() );
		left.U8( ubPlayer );
		SendToClients( left );

		ShowStatus( "%s left.", sName.c_str() );
	}

	static void HostHandleMessage( UINT32 uiPeer, const std::vector<UINT8> &data )
	{
		CoopReader									msg( data );
		std::map<UINT32, UINT8>::iterator			it = gPeerPlayers.find( uiPeer );

		if ( !msg.OK() )
			return;

		if ( it == gPeerPlayers.end() )
		{
			// Not joined yet: only HELLO is allowed.
			if ( msg.Type() == COOP_MSG_HELLO && gPendingPeers.count( uiPeer ) )
				HostHandleHello( uiPeer, msg );
			else
				Log( "host: ignored %s from peer %u, not joined", MsgTypeName( msg.Type() ), uiPeer );
			return;
		}

		switch ( msg.Type() )
		{
			case COOP_MSG_CHAT:
				ChatReceived( it->second, msg );
				break;

			case COOP_MSG_PING:
				PingReceived( it->second, msg );
				break;

			case COOP_MSG_CMD_PLACE:
				PlacementHostReceived( it->second, msg );
				break;

			case COOP_MSG_SYNC_ACK:
			case COOP_MSG_SYNC_LOADED:
			case COOP_MSG_SYNC_REQUEST:
				SyncHostReceived( it->second, msg );
				break;

			case COOP_MSG_CMD_MOVE:
			case COOP_MSG_CMD_STANCE:
			case COOP_MSG_CMD_HAND_ANIM:
			case COOP_MSG_CMD_TURN:
			case COOP_MSG_CMD_ATTACK:
			case COOP_MSG_CMD_MODES:
			case COOP_MSG_CMD_SKILL:
			case COOP_MSG_CMD_MILITIA_ORDER:
			case COOP_MSG_CMD_INV_KEY:
			case COOP_MSG_CMD_PICKUP:
			case COOP_MSG_CMD_PICKUP_CHOICE:
			case COOP_MSG_CMD_STEAL:
			case COOP_MSG_CMD_STEAL_CHOICE:
			case COOP_MSG_CMD_BOX_ANSWER:
			case COOP_MSG_CMD_ITEM_DROP:
			case COOP_MSG_CMD_ITEM_GIVE:
			case COOP_MSG_CMD_THROW:
			case COOP_MSG_CMD_INTERACT:
			case COOP_MSG_CMD_DOOR:
			case COOP_MSG_CMD_CLIMB:
			case COOP_MSG_CMD_SWAP:
			case COOP_MSG_CMD_VEHICLE:
			case COOP_MSG_CMD_TALK:
			case COOP_MSG_CMD_SHOP:
			case COOP_MSG_CMD_ITEM_USE:
			case COOP_MSG_CMD_FORT_PLAN:
			case COOP_MSG_CMD_ITEM_MOVE:
			case COOP_MSG_CMD_ITEM_OP:
			case COOP_MSG_CMD_SECTOR_SORT:
			case COOP_MSG_CMD_SECTOR_FLAGS:
			case COOP_MSG_CMD_SECTOR_TEMPLATE:
				ControlHostReceived( it->second, data );
				break;

			case COOP_MSG_CMD_END_TURN:
				CombatHostReceived( it->second, msg );
				break;

			case COOP_MSG_CMD_BANDAGE_END:		// CoopBandage.cpp
				BandageHostReceived( it->second, msg );
				break;

			case COOP_MSG_CMD_SECTOR_EXIT:
			case COOP_MSG_CMD_EXIT_VOTE:
				ExitHostReceived( it->second, msg );
				break;

			case COOP_MSG_CMD_CONTROL:
				ControlHostGiveReceived( it->second, msg );
				break;

			case COOP_MSG_DESYNC_REPORT:
				DesyncHostReceived( it->second, msg );
				break;

			case COOP_MSG_CMD_SECTOR_VIEW:
				SectorInvHostReceived( it->second, msg );
				break;

			case COOP_MSG_STRAT_REPORT:
				StratGroupsHostReceived( it->second, msg );
				break;

			case COOP_MSG_CMD_TIME:
			case COOP_MSG_CMD_PAUSE:
			case COOP_MSG_PLAYER_STATE:
				TimeHostReceived( it->second, msg );
				break;

			case COOP_MSG_CMD_ROUTE:
			case COOP_MSG_CMD_ROUTE_CANCEL:
			case COOP_MSG_CMD_ASSIGN:
			case COOP_MSG_CMD_SQUAD:
			case COOP_MSG_CMD_CONTRACT:
			case COOP_MSG_CMD_DISMISS:
			case COOP_MSG_CMD_SLEEP:
			case COOP_MSG_CMD_MILITIA_TRAIN:
			case COOP_MSG_CMD_HIRE:
			case COOP_MSG_CMD_EMAIL_OPENED:
			case COOP_MSG_CMD_MERC_ACCOUNT:
			case COOP_MSG_CMD_BOBBYR_ORDER:
			case COOP_MSG_CMD_INSURANCE:
			case COOP_MSG_CMD_FLOWERS:
			case COOP_MSG_CMD_AIM_CALL:
			case COOP_MSG_CMD_WEBSITE:
			case COOP_MSG_CMD_MILITIA_MAP:
			case COOP_MSG_CMD_TRAVEL:
			case COOP_MSG_CMD_IMP:
			case COOP_MSG_CMD_RENEWAL:
				MapCmdsHostReceived( it->second, data );		// run on the host's map screen frame
				break;

			case COOP_MSG_WORLD_BOX_ANSWER:		// applied in the host box's next frame
				WorldBoxHostReceived( it->second, msg );
				break;

			default:
				Log( "host: ignored %s from player %u", MsgTypeName( msg.Type() ), it->second );
				break;
		}
	}

	static void HostDropSilentPeers()
	{
		UINT32 uiNow = GetTickCount();

		for ( std::map<UINT32, PENDING_PEER>::iterator it = gPendingPeers.begin(); it != gPendingPeers.end(); )
		{
			if ( uiNow - it->second.uiConnectTime >= HELLO_TIMEOUT_MS )
			{
				Log( "host: peer %u sent no HELLO, dropped", it->first );
				NetDisconnectLater( it->first );
				it = gPendingPeers.erase( it );
			}
			else
			{
				++it;
			}
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientHandleWelcome( CoopReader &msg )
	{
		UINT8 ubPlayer = msg.U8();
		UINT8 ubCount = msg.U8();
		std::map<UINT8, COOP_PLAYER> players;

		for ( UINT32 i = 0; i < ubCount; i++ )
		{
			UINT8 ubID = msg.U8();
			players[ ubID ].sName = msg.Str( COOP_MAX_NAME_LENGTH );
		}
		if ( !msg.OK() || geSessionState != SESSION_HELLO_SENT )
			return;

		gubLocalPlayer = ubPlayer;
		gPlayers = players;
		geSessionState = SESSION_JOINED;

		ShowStatus( "Joined %s's game as player %u (%u players).", PlayerName( 0 ).c_str(), ubPlayer, ubCount );
		SendDebugChatOnce();
	}

	static void ClientHandleMessage( const std::vector<UINT8> &data )
	{
		CoopReader msg( data );

		if ( !msg.OK() )
			return;
		if ( geSessionState == SESSION_JOINED )
			PlaybackHostSample( msg );

		switch ( msg.Type() )
		{
			case COOP_MSG_WELCOME:
				ClientHandleWelcome( msg );
				break;

			case COOP_MSG_REFUSE:
			{
				std::string sReason = msg.Str( COOP_MAX_TEXT_LENGTH );
				ShowError( "The host refused the connection: %s", sReason.c_str() );
				gsEndReason = "The host refused the connection: " + sReason;
				geSessionState = SESSION_ENDED;
				break;
			}

			case COOP_MSG_SESSION_CLOSED:
			{
				std::string sReason = msg.Str( COOP_MAX_TEXT_LENGTH );
				if ( msg.OK() && geSessionState != SESSION_ENDED )
				{
					gsEndReason = sReason.empty() ? std::string( "The host has closed the game." ) : sReason;
					ShowError( "%s", gsEndReason.c_str() );
					geSessionState = SESSION_ENDED;
				}
				break;
			}

			case COOP_MSG_PLAYER_JOINED:
			{
				UINT8		ubPlayer = msg.U8();
				std::string	sName = msg.Str( COOP_MAX_NAME_LENGTH );
				if ( msg.OK() && geSessionState == SESSION_JOINED )
				{
					gPlayers[ ubPlayer ].sName = sName;
					ShowStatus( "%s joined.", sName.c_str() );
				}
				break;
			}

			case COOP_MSG_PLAYER_LEFT:
			{
				UINT8 ubPlayer = msg.U8();
				if ( msg.OK() && geSessionState == SESSION_JOINED )
				{
					ShowStatus( "%s left.", PlayerName( ubPlayer ).c_str() );
					gPlayers.erase( ubPlayer );
				}
				break;
			}

			case COOP_MSG_CHAT:
				if ( geSessionState == SESSION_JOINED )
					ChatReceivedFromHost( msg );
				break;

			case COOP_MSG_SYNC_BEGIN:
			case COOP_MSG_SYNC_CHUNK:
			case COOP_MSG_SECTOR_LOADING:		// on arrival, not in the playback queue
				if ( geSessionState == SESSION_JOINED )
					SyncClientReceived( msg );
				break;

			case COOP_MSG_SECTOR_LIST:			// on arrival (the stash view is built from it only)
				if ( geSessionState == SESSION_JOINED )
					SectorInvClientApply( msg );
				break;

			case COOP_MSG_END_TURN_VOTES:		// on arrival: only the end-turn button's look
				if ( geSessionState == SESSION_JOINED )
					CombatClientVotes( msg );
				break;

			case COOP_MSG_PING:					// on arrival: only a flash
				if ( geSessionState == SESSION_JOINED )
					PingReceivedFromHost( msg );
				break;

			case COOP_MSG_PLACEMENT:			// on arrival: only the placement screen (a client loading gets all after its load)
				if ( geSessionState == SESSION_JOINED )
					PlacementClientReceived( msg );
				break;

			case COOP_MSG_MINIGAME:				// on arrival: only this player's screen
				if ( geSessionState == SESSION_JOINED )
					WorldCmdsClientMinigame( msg );
				break;

			case COOP_MSG_BANDAGE:				// on arrival: the auto bandage panel (CoopBandage.cpp)
				if ( geSessionState == SESSION_JOINED )
					BandageClientReceived( msg );
				break;

			case COOP_MSG_EXIT_VOTE:			// on arrival: a yes/no box
				if ( geSessionState == SESSION_JOINED )
					ExitClientReceived( msg );
				break;

			case COOP_MSG_FORT_PLAN:			// on arrival: only the plan view's data (a client loading keeps it: its own load skips the file)
				if ( geSessionState == SESSION_JOINED )
					WorldCmdsClientFortPlan( msg );
				break;

			case COOP_MSG_NOTICE:
			case COOP_MSG_CMD_RESULT:
			case COOP_MSG_CONTROL:
			case COOP_MSG_MOVE:
			case COOP_MSG_TILE:
			case COOP_MSG_STOP:
			case COOP_MSG_SIGHT:
			case COOP_MSG_CLOCK:
			case COOP_MSG_SOLDIER_NEW:
			case COOP_MSG_SOLDIER_GONE:
			case COOP_MSG_MERC_PLACED:
			case COOP_MSG_VEHICLE_SEAT:
			case COOP_MSG_NOISE:
			case COOP_MSG_QUOTE:
			case COOP_MSG_BATTLE_SOUND:
			case COOP_MSG_ENV:
			case COOP_MSG_SCREEN:
			case COOP_MSG_STRAT:
			case COOP_MSG_STRAT_CHECK:
			case COOP_MSG_MERC_NEW:
			case COOP_MSG_WORLD_BOX:
			case COOP_MSG_WORLD_BOX_CLOSE:
			case COOP_MSG_MILITIA_PLOT:
			case COOP_MSG_SKYRIDER_LINE:
			case COOP_MSG_AUTORESOLVE:
			case COOP_MSG_MAP_MESSAGE:
			case COOP_MSG_STATE:
			case COOP_MSG_ANIM:
			case COOP_MSG_DIR:
			case COOP_MSG_COMBAT:
			case COOP_MSG_DESYNC_CHECK:
			case COOP_MSG_SLOT:
			case COOP_MSG_ITEM_ADD:
			case COOP_MSG_ITEM_REMOVE:
			case COOP_MSG_ITEM_DATA:
			case COOP_MSG_CORPSE:
			case COOP_MSG_CORPSE_GONE:
			case COOP_MSG_DEATH:
			case COOP_MSG_HIT:
			case COOP_MSG_MAP_MARK:
			case COOP_MSG_BULLET:
			case COOP_MSG_BULLET_END:
			case COOP_MSG_SHOT_SOUND:
			case COOP_MSG_WORLD_SOUND:
			case COOP_MSG_WINDOW_HIT:
			case COOP_MSG_BULLET_STEPS:
			case COOP_MSG_ITEM_VIS:
			case COOP_MSG_DOOR:
			case COOP_MSG_MAP_CHANGE:
			case COOP_MSG_THROW:
			case COOP_MSG_THROW_END:
			case COOP_MSG_EXPLOSION:
			case COOP_MSG_SMOKE:
			case COOP_MSG_LIGHTS:
			case COOP_MSG_STRUCT_STATE:
			case COOP_MSG_PICKUP_MENU:
			case COOP_MSG_STEAL_MENU:
			case COOP_MSG_PLAYER_BOX:
			case COOP_MSG_DOOR_MENU:
			case COOP_MSG_HOLDER:
			case COOP_MSG_ITEMS_REPAIR:
			case COOP_MSG_MAP_FIX:
			case COOP_MSG_REVEAL:
			case COOP_MSG_MINE_FLAGS:
			case COOP_MSG_UI_FREE:
			case COOP_MSG_ITEM_LOCATOR:
			case COOP_MSG_CAMERA:
			case COOP_MSG_HELI:
			case COOP_MSG_TALK:
			case COOP_MSG_SHOP:
				if ( geSessionState == SESSION_JOINED )
					ControlClientReceived( data );
				break;


			case COOP_MSG_TICK:
				break;		// only its times (PlaybackHostSample)

			default:
				Log( "client: ignored %s from the host", MsgTypeName( msg.Type() ) );
				break;
		}
	}

	static void ClientHandleDisconnect()
	{
		if ( geSessionState == SESSION_CONNECTING && RelayIsUsed() )
			gsEndReason = "Could not connect to the host through the relay.";
		else if ( geSessionState == SESSION_CONNECTING )
			gsEndReason = "Could not connect to the host at " + GetSettings().sAddress + ":" + std::to_string( GetSettings().usPort ) + ".";
		else if ( geSessionState != SESSION_ENDED )
			gsEndReason = "Lost the connection to the host.";
		if ( geSessionState != SESSION_ENDED )
			ShowError( "%s", gsEndReason.c_str() );

		geSessionState = SESSION_ENDED;
		gPlayers.clear();
	}

	static void ClientSendHello()
	{
		CoopWriter hello( COOP_MSG_HELLO, NextSeq() );

		hello.U16( COOP_PROTOCOL_VERSION );
		hello.U64( ExeHash() );
		hello.U64( DataHash() );
		hello.Str( GetSettings().sName, COOP_MAX_NAME_LENGTH );
		const std::map<std::string, UINT64> &groups = DataGroups();
		UINT32 uiGroups = groups.size() < 255 ? (UINT32)groups.size() : 255;
		hello.U8( (UINT8)uiGroups );
		for ( std::map<std::string, UINT64>::const_iterator it = groups.begin(); it != groups.end() && uiGroups > 0; ++it, uiGroups-- )
		{
			hello.Str( it->first, COOP_MAX_DATA_GROUP_LENGTH );
			hello.U64( it->second );
		}
		SendTo( 0, hello );
		geSessionState = SESSION_HELLO_SENT;
		Log( "client: connected to %s, HELLO sent", NetPeerAddress( 0 ).c_str() );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	BOOLEAN SessionStart()
	{
		const COOP_SETTINGS &settings = GetSettings();

		gsEndReason.clear();
		gfDebugChatSent = FALSE;

		// Hash before the first connection: the data hash takes a moment.
		ExeHash();
		DataHash();

		BOOLEAN fRelay = !settings.sRelay.empty();

		if ( IsHost() )
		{
			// Behind a relay, ENet listens on loopback only; the relay link is the way in.
			if ( !NetStartHost( fRelay ? 0 : settings.usPort, settings.uiMaxPlayers - 1, fRelay ) )
			{
				ShowError( "Cannot host a co-op game on port %u.", settings.usPort );
				return FALSE;
			}
			gubLocalPlayer = 0;
			gPlayers[ 0 ].sName = settings.sName;
			geSessionState = SESSION_HOSTING;

			if ( fRelay )
				RelayStart( settings.sRelay, "", settings.sRelayKey, NetLocalPort(),
					(UINT8)( settings.uiMaxPlayers - 1 > 255 ? 255 : settings.uiMaxPlayers - 1 ) );
		}
		else if ( IsClient() && fRelay )
		{
			gPlayers[ 0 ].sName = "host";
			geSessionState = RelayStart( settings.sRelay, settings.sRoom, settings.sRelayKey, 0, 1 ) ? SESSION_RELAY : SESSION_ENDED;
			if ( geSessionState == SESSION_ENDED )
			{
				gsEndReason = LastError();
				return FALSE;
			}
		}
		else if ( IsClient() )
		{
			if ( !NetStartClient( settings.sAddress, settings.usPort ) )
			{
				ShowError( "Cannot connect to %s:%u.", settings.sAddress.c_str(), settings.usPort );
				gsEndReason = LastError();
				geSessionState = SESSION_ENDED;
				return FALSE;
			}
			gPlayers[ 0 ].sName = "host";
			geSessionState = SESSION_CONNECTING;
		}
		return TRUE;
	}

	// Host: tell every client the game closes (they go back to the main menu); SessionStop disconnects them.
	// the host's Co-op site.
	std::vector<std::pair<UINT32, std::string> > SessionWaitingJoins()
	{
		return std::vector<std::pair<UINT32, std::string> >( gWaitingPeers.begin(), gWaitingPeers.end() );
	}

	void SessionLetIn( UINT32 uiPeer, BOOLEAN fLetIn )
	{
		std::map<UINT32, std::string>::iterator it = gWaitingPeers.find( uiPeer );

		if ( !IsHost() || it == gWaitingPeers.end() )
			return;
		std::string sName = it->second;
		gWaitingPeers.erase( it );
		Log( "host: peer %u (%s) %s", uiPeer, sName.c_str(), fLetIn ? "let in" : "refused by the host" );
		if ( fLetIn )
			HostAdmit( uiPeer, sName );
		else
		{
			HostRefuse( uiPeer, "The host did not let you in." );
			ShowStatus( "%s was not let in.", sName.empty() ? "The player" : sName.c_str() );
		}
	}

	void SessionKick( UINT8 ubPlayer )
	{
		std::map<UINT8, COOP_PLAYER>::iterator it = gPlayers.find( ubPlayer );

		if ( !IsHost() || ubPlayer == 0 || it == gPlayers.end() )
			return;
		CoopWriter msg( COOP_MSG_SESSION_CLOSED, NextSeq() );
		msg.Str( "The host removed you from the game.", COOP_MAX_TEXT_LENGTH );
		SendTo( it->second.uiPeer, msg );
		NetDisconnectLater( it->second.uiPeer );	// the disconnect runs HostHandleDisconnect (mercs back to the host)
		Log( "host: player %u (%s) removed by the host", ubPlayer, it->second.sName.c_str() );
		ShowStatus( "%s was removed from the game.", it->second.sName.c_str() );
	}

	void SessionSendClosed( const char *pWhy )
	{
		CoopWriter msg( COOP_MSG_SESSION_CLOSED, NextSeq() );

		msg.Str( pWhy, COOP_MAX_TEXT_LENGTH );
		SendToClients( msg );
	}

	BOOLEAN SessionEnded()
	{
		return geSessionState == SESSION_ENDED;
	}

	const std::string &SessionEndReason()
	{
		return gsEndReason;
	}

	void SessionSetEndReason( const std::string &sReason )
	{
		gsEndReason = sReason;
		if ( IsClient() )
			geSessionState = SESSION_ENDED;
	}

	std::vector<std::string> PlayerNames()
	{
		std::vector<std::string> names;

		for ( std::map<UINT8, COOP_PLAYER>::iterator it = gPlayers.begin(); it != gPlayers.end(); ++it )
			names.push_back( it->second.sName );
		return names;
	}

	// All players' ids, the host's (0) included, in id order (host and client).
	std::vector<UINT8> PlayerIDs()
	{
		std::vector<UINT8> ids;

		for ( std::map<UINT8, COOP_PLAYER>::iterator it = gPlayers.begin(); it != gPlayers.end(); ++it )
			ids.push_back( it->first );
		return ids;
	}

	// One line for the co-op screen and the Co-op site.
	std::string SessionStateText()
	{
		switch ( geSessionState )
		{
			case SESSION_OFF:			return "Not connected.";
			case SESSION_HOSTING:
				if ( RelayIsUsed() && RelayGetState() != RELAY_READY )
					return "Opening the game on the relay...";
				return "Hosting, " + std::to_string( gPlayers.size() ) + " player(s).";
			case SESSION_RELAY:			return "Joining the host's room on the relay...";
			case SESSION_CONNECTING:	return "Connecting to the host...";
			case SESSION_HELLO_SENT:	return "Connected, waiting for the host's answer...";
			case SESSION_JOINED:		return "In " + PlayerName( 0 ) + "'s game.";
			case SESSION_ENDED:			return gsEndReason.empty() ? std::string( "Not connected." ) : gsEndReason;
			default:					return "";
		}
	}

	void SessionStop()
	{
		NetStop();
		RelayStop();
		gPlayers.clear();
		gPeerPlayers.clear();
		gPendingPeers.clear();
		gWaitingPeers.clear();
		geSessionState = SESSION_OFF;
	}

	static void ClientUpdateRelay()
	{
		switch ( RelayGetState() )
		{
			case RELAY_READY:
				if ( geSessionState == SESSION_RELAY )
				{
					if ( NetStartClient( "127.0.0.1", RelayHostStandInPort() ) )
						geSessionState = SESSION_CONNECTING;
					else
					{
						ShowError( "Cannot start the connection to the host." );
						geSessionState = SESSION_ENDED;
					}
				}
				break;

			case RELAY_FAILED:		// the error is shown already
				if ( geSessionState == SESSION_RELAY )
				{
					gsEndReason = LastError();
					geSessionState = SESSION_ENDED;
				}
				break;

			case RELAY_CLOSED:
				if ( geSessionState != SESSION_ENDED )
				{
					gsEndReason = "The host has closed the game.";
					ShowError( "%s", gsEndReason.c_str() );
					geSessionState = SESSION_ENDED;
					gPlayers.clear();
				}
				break;

			default:
				break;
		}
	}

	void SessionUpdate()
	{
		NetEvent event;

		RelayPump();
		if ( IsClient() && RelayIsUsed() )
			ClientUpdateRelay();

		while ( NetPoll( event ) )
		{
			switch ( event.eType )
			{
				case NET_EVENT_CONNECT:
					if ( IsHost() )
					{
						Log( "host: peer %u connected from %s", event.uiPeer, NetPeerAddress( event.uiPeer ).c_str() );
						gPendingPeers[ event.uiPeer ].uiConnectTime = GetTickCount();
					}
					else
					{
						ClientSendHello();
					}
					break;

				case NET_EVENT_DISCONNECT:
					if ( IsHost() )
						HostHandleDisconnect( event.uiPeer );
					else
						ClientHandleDisconnect();
					break;

				case NET_EVENT_RECEIVE:
					if ( IsHost() )
						HostHandleMessage( event.uiPeer, event.data );
					else
						ClientHandleMessage( event.data );
					break;

				default:
					break;
			}
		}

		RelayPump();

		if ( IsHost() )
			HostDropSilentPeers();
	}
}
