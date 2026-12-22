#ifndef __COOP_NET_H
#define __COOP_NET_H

// Transport for the co-op: a thin wrapper around ENet (ext/enet). No ENet types outside CoopNet.cpp (and
// CoopRelay.cpp, which uses ENet's socket functions).
// Peers are numbered by their slot in the ENet host (0 .. max-1); a client has one peer, the host.

#include <string>
#include <vector>

#include "types.h"

namespace coop
{
	enum NetEventType
	{
		NET_EVENT_NONE = 0,
		NET_EVENT_CONNECT,
		NET_EVENT_DISCONNECT,
		NET_EVENT_RECEIVE,
	};

	struct NetEvent
	{
		NetEventType		eType;
		UINT32				uiPeer;
		std::vector<UINT8>	data;		// NET_EVENT_RECEIVE only
	};

	enum NetChannel
	{
		NET_CHANNEL_RELIABLE = 0,		// in order, resent until acknowledged
		NET_CHANNEL_UNRELIABLE,			// may be lost; for data that is replaced often
		NET_NUM_CHANNELS,
	};

	// fLoopback: listen on 127.0.0.1 only (behind the relay); usPort 0 = any free port, see NetLocalPort.
	// Starts the socket library (once). NetStart* call it; CoopRelay.cpp needs it earlier.
	BOOLEAN	NetInit();
	BOOLEAN	NetStartHost( UINT16 usPort, UINT32 uiMaxPeers, BOOLEAN fLoopback );
	UINT16	NetLocalPort();
	BOOLEAN	NetStartClient( const std::string &sAddress, UINT16 usPort );
	// Disconnects all peers politely (waits a short time), then closes the socket.
	void	NetStop();
	BOOLEAN	NetIsRunning();

	// Returns FALSE when no more events are waiting. Never blocks.
	BOOLEAN	NetPoll( NetEvent &event );

	void	NetSend( UINT32 uiPeer, const std::vector<UINT8> &data, NetChannel eChannel );
	// Sends after everything already queued for this peer, then disconnects.
	void	NetDisconnectLater( UINT32 uiPeer );

	std::string	NetPeerAddress( UINT32 uiPeer );
	UINT32		NetPeerRoundTrip( UINT32 uiPeer );	// ms
	UINT16		NetPeerPort( UINT32 uiPeer );		// with a relay: the port of the host's link socket for that player
	// Long: the peer may be frozen for a while (loading a savegame blocks the game loop), so don't drop it soon.
	void		NetSetPeerPatience( UINT32 uiPeer, BOOLEAN fLong );
}

#endif
