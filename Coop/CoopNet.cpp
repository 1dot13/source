// enet.h must come before anything that includes windows.h (winsock2.h vs winsock.h).
#define ENET_IMPLEMENTATION
#include "../ext/enet/enet.h"

#include "CoopNet.h"
#include "CoopInternal.h"
#include "CoopLog.h"

#include <map>
#include <set>

#define NET_CONNECT_TIMEOUT_MS		5000
// seen over the internet: 3 s / 10 s dropped a working link after one short gap; a home
// connection (Wi-Fi, a busy Windows machine) can stall for a few seconds.
#define NET_PEER_TIMEOUT_MIN_MS		10000		// ENet drops a peer that has not answered for this long ...
#define NET_PEER_TIMEOUT_MAX_MS		30000		// ... and always after this long
#define NET_LOAD_TIMEOUT_MIN_MS		60000		// the same while the other side may be loading a savegame
#define NET_LOAD_TIMEOUT_MAX_MS		120000
#define NET_STOP_WAIT_MS			1000
// Largest ENet datagram. ENet's default 1392, plus the relay's 6-byte DATA header and IP/UDP, did not fit a
// WireGuard VPN (Mullvad, MTU 1360): the full packets of a save sync were dropped without a word, the
// small ones passed, and the join hung. 1200 + 6 + IPv6/UDP 48 = 1254 fits IPv6's minimum link MTU (1280).
// ENet takes the smaller of both sides' values at connect.
#define NET_MTU						1200

namespace coop
{
	static BOOLEAN		gfNetInitialized = FALSE;
	static ENetHost		*gpNetHost = NULL;
	static std::set<UINT32>	gShortPatiencePending;	// peers to put back on the short timeout (NetSetPeerPatience)

	static UINT32 PeerIndex( ENetPeer *pPeer )
	{
		return (UINT32)( pPeer - gpNetHost->peers );
	}

	static ENetPeer *PeerFromIndex( UINT32 uiPeer )
	{
		if ( gpNetHost == NULL || uiPeer >= gpNetHost->peerCount )
			return NULL;
		return &gpNetHost->peers[ uiPeer ];
	}

	BOOLEAN NetInit()
	{
		if ( gfNetInitialized )
			return TRUE;

		if ( enet_initialize() != 0 )
		{
			Log( "net: enet_initialize failed" );
			return FALSE;
		}
		gfNetInitialized = TRUE;
		return TRUE;
	}

	BOOLEAN NetStartHost( UINT16 usPort, UINT32 uiMaxPeers, BOOLEAN fLoopback )
	{
		ENetAddress	address = {};

		if ( !NetInit() || gpNetHost != NULL )
			return FALSE;

		if ( fLoopback )
			enet_address_set_host_ip_new( &address, "127.0.0.1" );		// _new: see CoopRelay.cpp
		else
			address.host = ENET_HOST_ANY;
		address.port = usPort;

		gpNetHost = enet_host_create( &address, uiMaxPeers, NET_NUM_CHANNELS, 0, 0 );
		if ( gpNetHost == NULL )
		{
			Log( "net: cannot listen on port %u", usPort );
			return FALSE;
		}
		gpNetHost->mtu = NET_MTU;

		Log( "net: listening on %sport %u, up to %u peers", fLoopback ? "loopback " : "", NetLocalPort(), uiMaxPeers );
		return TRUE;
	}

	UINT16 NetLocalPort()
	{
		return gpNetHost != NULL ? gpNetHost->address.port : 0;
	}

	BOOLEAN NetStartClient( const std::string &sAddress, UINT16 usPort )
	{
		ENetAddress	address = {};
		ENetPeer	*pPeer;

		if ( !NetInit() || gpNetHost != NULL )
			return FALSE;

		gpNetHost = enet_host_create( NULL, 1, NET_NUM_CHANNELS, 0, 0 );
		if ( gpNetHost == NULL )
		{
			Log( "net: cannot create the client socket" );
			return FALSE;
		}
		gpNetHost->mtu = NET_MTU;

		if ( enet_address_set_host( &address, sAddress.c_str() ) != 0 )
		{
			Log( "net: cannot resolve '%s'", sAddress.c_str() );
			NetStop();
			return FALSE;
		}
		address.port = usPort;

		pPeer = enet_host_connect( gpNetHost, &address, NET_NUM_CHANNELS, 0 );
		if ( pPeer == NULL )
		{
			Log( "net: cannot start connecting to %s:%u", sAddress.c_str(), usPort );
			NetStop();
			return FALSE;
		}
		enet_peer_timeout( pPeer, 0, NET_CONNECT_TIMEOUT_MS, NET_CONNECT_TIMEOUT_MS );

		Log( "net: connecting to %s:%u", sAddress.c_str(), usPort );
		return TRUE;
	}

	void NetStop()
	{
		ENetEvent	event;
		BOOLEAN		fConnected = FALSE;

		if ( gpNetHost == NULL )
			return;

		for ( size_t i = 0; i < gpNetHost->peerCount; i++ )
		{
			if ( gpNetHost->peers[i].state == ENET_PEER_STATE_CONNECTED )
			{
				// _later: queued messages first. enet_peer_disconnect drops them, and the other side drops what it has
				// received but not handed out yet when the disconnect arrives (a host's SESSION_CLOSED got lost so).
				enet_peer_disconnect_later( &gpNetHost->peers[i], 0 );
				fConnected = TRUE;
			}
		}

		// Give the queued messages and the disconnect a moment to leave (two round trips), so the others see the
		// reason rather than a timeout.
		// The relay link must keep moving datagrams meanwhile.
		UINT32 uiStart = GetTickCount();
		while ( fConnected && GetTickCount() - uiStart < NET_STOP_WAIT_MS )
		{
			RelayPump();
			while ( enet_host_service( gpNetHost, &event, 0 ) > 0 )
			{
				if ( event.type == ENET_EVENT_TYPE_RECEIVE )
					enet_packet_destroy( event.packet );
			}
			RelayPump();

			fConnected = FALSE;
			for ( size_t i = 0; i < gpNetHost->peerCount; i++ )
			{
				if ( gpNetHost->peers[i].state != ENET_PEER_STATE_DISCONNECTED )
					fConnected = TRUE;
			}
			if ( fConnected )
				Sleep( 5 );
		}

		enet_host_destroy( gpNetHost );
		gpNetHost = NULL;
		gShortPatiencePending.clear();
		Log( "net: stopped" );
	}

	BOOLEAN NetIsRunning()
	{
		return gpNetHost != NULL;
	}

	// A peer goes back to the short timeout only once nothing sent to it waits for an answer longer than the short
	// minimum. Before, the host set the short timeout when the client's SYNC_LOADED came; that datagram
	// left the client (NetSend's flush) before the client had read the host's messages of its 6.6 s load, so none of
	// them was acknowledged yet; ENet's next timeout check (enet_protocol_check_timeouts: over 32 send attempts and
	// earliestTimeout older than timeoutMinimum) dropped the client 14 ms later. An acknowledgement clears
	// earliestTimeout; the retries of the rest are recent then.
	static void ApplyPendingPatience()
	{
		for ( std::set<UINT32>::iterator it = gShortPatiencePending.begin(); it != gShortPatiencePending.end(); )
		{
			ENetPeer *pPeer = PeerFromIndex( *it );
			if ( pPeer == NULL || pPeer->state != ENET_PEER_STATE_CONNECTED )
			{
				it = gShortPatiencePending.erase( it );
				continue;
			}
			UINT32 uiWaiting = pPeer->earliestTimeout ? ENET_TIME_DIFFERENCE( gpNetHost->serviceTime, pPeer->earliestTimeout ) : 0;
			if ( uiWaiting >= NET_PEER_TIMEOUT_MIN_MS )
			{
				++it;
				continue;
			}
			enet_peer_timeout( pPeer, 0, NET_PEER_TIMEOUT_MIN_MS, NET_PEER_TIMEOUT_MAX_MS );
			Log( "net: peer %u back on the short timeout (oldest unanswered %u ms)", *it, uiWaiting );
			it = gShortPatiencePending.erase( it );
		}
	}

	// A link's numbers, kept every poll: ENet resets a peer before it reports its timeout (why did a working
	// link time out? The log then shows what the link looked like just before).
	struct PEER_SNAPSHOT
	{
		UINT32	uiTime, uiRtt, uiSinceReceive, uiOldestUnanswered, uiSent, uiLost, uiInTransit, uiWaiting, uiMtu;
	};
	static std::map<UINT32, PEER_SNAPSHOT>	gPeerSnapshots;

	static void TakeSnapshots()
	{
		enet_uint32 uiNow = enet_time_get();

		for ( size_t i = 0; i < gpNetHost->peerCount; ++i )
		{
			ENetPeer *pPeer = &gpNetHost->peers[i];
			if ( pPeer->state != ENET_PEER_STATE_CONNECTED )
				continue;
			PEER_SNAPSHOT &s = gPeerSnapshots[ (UINT32)i ];
			s.uiTime = uiNow;
			s.uiRtt = pPeer->roundTripTime;
			s.uiSinceReceive = ENET_TIME_DIFFERENCE( uiNow, pPeer->lastReceiveTime );
			s.uiOldestUnanswered = pPeer->earliestTimeout ? ENET_TIME_DIFFERENCE( uiNow, pPeer->earliestTimeout ) : 0;
			s.uiSent = pPeer->packetsSent;
			s.uiLost = pPeer->packetsLost;
			s.uiInTransit = pPeer->reliableDataInTransit;
			s.uiWaiting = (UINT32)pPeer->totalWaitingData;
			s.uiMtu = pPeer->mtu;
		}
	}

	static void LogDisconnect( UINT32 uiPeer, BOOLEAN fTimeout )
	{
		std::map<UINT32, PEER_SNAPSHOT>::iterator it = gPeerSnapshots.find( uiPeer );

		if ( it == gPeerSnapshots.end() )
		{
			Log( "net: peer %u %s (no numbers kept)", uiPeer, fTimeout ? "timed out" : "disconnected" );
			return;
		}
		const PEER_SNAPSHOT &s = it->second;
		Log( "net: peer %u %s; %u ms before: rtt %u ms, last receive %u ms ago, oldest unanswered %u ms, sent %u, lost %u, "
			"reliable in transit %u bytes, waiting %u bytes, mtu %u", uiPeer, fTimeout ? "TIMED OUT" : "disconnected",
			ENET_TIME_DIFFERENCE( enet_time_get(), s.uiTime ), s.uiRtt, s.uiSinceReceive, s.uiOldestUnanswered, s.uiSent, s.uiLost,
			s.uiInTransit, s.uiWaiting, s.uiMtu );
		gPeerSnapshots.erase( it );
	}

	BOOLEAN NetPoll( NetEvent &event )
	{
		ENetEvent	enetEvent;

		event.eType = NET_EVENT_NONE;
		event.data.clear();

		if ( gpNetHost != NULL && !gShortPatiencePending.empty() )
			ApplyPendingPatience();
		if ( gpNetHost != NULL )
			TakeSnapshots();
		if ( gpNetHost == NULL || enet_host_service( gpNetHost, &enetEvent, 0 ) <= 0 )
			return FALSE;

		event.uiPeer = PeerIndex( enetEvent.peer );

		switch ( enetEvent.type )
		{
			case ENET_EVENT_TYPE_CONNECT:
				event.eType = NET_EVENT_CONNECT;
				enet_peer_timeout( enetEvent.peer, 0, NET_PEER_TIMEOUT_MIN_MS, NET_PEER_TIMEOUT_MAX_MS );
				break;

			case ENET_EVENT_TYPE_DISCONNECT:
			case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT:
				event.eType = NET_EVENT_DISCONNECT;
				LogDisconnect( event.uiPeer, enetEvent.type == ENET_EVENT_TYPE_DISCONNECT_TIMEOUT );
				break;

			case ENET_EVENT_TYPE_RECEIVE:
				event.eType = NET_EVENT_RECEIVE;
				event.data.assign( enetEvent.packet->data, enetEvent.packet->data + enetEvent.packet->dataLength );
				enet_packet_destroy( enetEvent.packet );
				break;

			default:
				break;
		}
		return TRUE;
	}

	void NetSend( UINT32 uiPeer, const std::vector<UINT8> &data, NetChannel eChannel )
	{
		ENetPeer	*pPeer = PeerFromIndex( uiPeer );
		ENetPacket	*pPacket;

		if ( pPeer == NULL || pPeer->state != ENET_PEER_STATE_CONNECTED )
			return;

		pPacket = enet_packet_create( data.data(), data.size(),
			eChannel == NET_CHANNEL_RELIABLE ? ENET_PACKET_FLAG_RELIABLE : 0 );
		if ( enet_peer_send( pPeer, (enet_uint8)eChannel, pPacket ) != 0 )
		{
			enet_packet_destroy( pPacket );
			return;
		}
		// Out now, not at the next service: every message carries its send time (CoopPlayback.cpp), and a frame of
		// the sender's between the two (a save takes seconds) would count as network delay on the other side.
		enet_host_flush( gpNetHost );
	}

	void NetDisconnectLater( UINT32 uiPeer )
	{
		ENetPeer *pPeer = PeerFromIndex( uiPeer );

		if ( pPeer != NULL )
			enet_peer_disconnect_later( pPeer, 0 );
	}

	std::string NetPeerAddress( UINT32 uiPeer )
	{
		ENetPeer	*pPeer = PeerFromIndex( uiPeer );
		char		zIP[64] = "?";

		if ( pPeer != NULL )
			enet_peer_get_ip( pPeer, zIP, sizeof(zIP) );

		return std::string( zIP ) + ":" + std::to_string( pPeer != NULL ? enet_peer_get_port( pPeer ) : 0 );
	}

	void NetSetPeerPatience( UINT32 uiPeer, BOOLEAN fLong )
	{
		ENetPeer *pPeer = PeerFromIndex( uiPeer );

		if ( pPeer == NULL )
			return;
		if ( fLong )
		{
			gShortPatiencePending.erase( uiPeer );
			enet_peer_timeout( pPeer, 0, NET_LOAD_TIMEOUT_MIN_MS, NET_LOAD_TIMEOUT_MAX_MS );
		}
		else
		{
			gShortPatiencePending.insert( uiPeer );		// short once its old messages are answered (ApplyPendingPatience)
			ApplyPendingPatience();
		}
	}

	UINT32 NetPeerRoundTrip( UINT32 uiPeer )
	{
		ENetPeer *pPeer = PeerFromIndex( uiPeer );

		return pPeer != NULL ? enet_peer_get_rtt( pPeer ) : 0;
	}

	UINT16 NetPeerPort( UINT32 uiPeer )
	{
		ENetPeer *pPeer = PeerFromIndex( uiPeer );

		return pPeer != NULL ? enet_peer_get_port( pPeer ) : 0;
	}
}
