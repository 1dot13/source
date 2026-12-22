// enet.h must come before anything that includes windows.h (winsock2.h vs winsock.h).
#include "../ext/enet/enet.h"

#include "CoopInternal.h"
#include "CoopLog.h"
#include "CoopNet.h"

#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <map>
#include <string.h>
#include <vector>

#pragma comment( lib, "bcrypt.lib" )
#pragma comment( lib, "iphlpapi.lib" )

// Relay client. Host and clients meet through a relay server (tools/coop-relay) instead of connecting directly,
// so nobody has to forward a port. ENet never sees the relay: for every remote player there is a "link", a
// loopback socket that stands in for that player. ENet sends to the link; this file wraps the datagram in a relay
// header and sends it to the relay, and unwraps what comes back. Wire format: tools/coop-relay/PROTOCOL.md.
//
// Host: ENet listens on loopback; one link per client, made when the relay first forwards data from it.
// Client: one link (the host's stand-in); ENet connects to it once the relay has let the client into the room.
//
// Direct path (COOP_DIRECT): if host and client both allow it, the relay tells each the other's public address
// and a shared token (PEER_ADDR). Both send PROBEs with the token from the relay socket to that address, which
// opens their NATs for each other (UDP hole punching). Once a PROBE_ACK comes back, the link sends ENet's data
// directly instead of through the relay. Probes go on every 500 ms; without an answer for 1.5 s the link goes
// back to the relay. Data is accepted from both paths at any time, so a switch loses nothing (ENet sorts out
// order and duplicates). Behind some NATs (symmetric on both sides, carrier-grade) probes never get through:
// then the relay just stays in use.
//
// Same network: two players behind one router both get the router's public address, and most routers do not
// send a datagram to their own public address back inside (no hairpin), so those probes fail. Each side therefore
// also sends the other its own LAN addresses (LOCAL_ADDR, game to game inside a DATA through the relay, marked
// with the token so it is never handed to ENet) and probes those too. The first PROBE_ACK picks the path.

// ENet's plain address functions (enet_address_set_host_ip etc.) are IPv4-era versions that break IPv4
// addresses in its dual-stack mode on Windows; the _new versions map them to ::ffff:a.b.c.d correctly.

#define RELAY_DEFAULT_PORT		60014
#define RELAY_VERSION			1
#define RELAY_HEADER_LEN		4
#define RELAY_HELLO_LEN			64
#define RELAY_COOKIE_LEN		16
#define RELAY_PROOF_LEN			16
#define RELAY_CODE_LEN			6
#define RELAY_MAX_PAYLOAD		1400
#define RELAY_TOKEN_LEN			8
#define RELAY_FLAG_KEY_NEEDED	1
#define RELAY_FLAG_DIRECT		1

#define RELAY_RETRY_MS			1000		// handshake message resent after this long without an answer
#define RELAY_GIVE_UP_MS		10000		// handshake given up after this long
#define RELAY_COOKIE_RETRIES	3			// a refused cookie starts the handshake again this often
#define RELAY_KEEPALIVE_MS		10000		// the relay drops a player that sends nothing for 30 s
#define RELAY_LINK_IDLE_MS		60000		// host: a link unused this long is closed (ENet gave up on it long ago)

#define DIRECT_PROBE_MS			250			// probe interval while trying to open the direct path
#define DIRECT_CHECK_MS			500			// probe interval while the direct path is in use
#define DIRECT_TRY_MS			5000		// trying this long (then once more after asking the relay again)
#define DIRECT_LOST_MS			1500		// no PROBE_ACK for this long: the direct path is down
#define DIRECT_LOCAL_MS			1000		// LOCAL_ADDR resent this often while probing (one may get lost)
#define DIRECT_MAX_LOCAL		8			// LAN addresses sent at most

namespace coop
{
	enum
	{
		RMSG_HELLO = 1,
		RMSG_CHALLENGE,
		RMSG_CREATE,
		RMSG_JOIN,
		RMSG_CREATED,
		RMSG_JOINED,
		RMSG_REFUSED,
		RMSG_DATA,
		RMSG_KEEPALIVE,
		RMSG_LEAVE,
		RMSG_PEER_LEFT,
		RMSG_ROOM_CLOSED,
		RMSG_PEER_ADDR,
		RMSG_ADDR_REQUEST,
		RMSG_PROBE,				// game to game
		RMSG_PROBE_ACK,			// game to game
		RMSG_LOCAL_ADDR,		// game to game, inside a DATA through the relay
	};

	enum DirectState
	{
		DIRECT_NONE,			// no address from the relay (direct not allowed on one side, or not yet)
		DIRECT_PROBING,
		DIRECT_UP,				// ENet's data goes directly
		DIRECT_GAVE_UP,			// stays on the relay
	};

	enum RelayStep
	{
		STEP_HELLO,				// HELLO sent, waiting for CHALLENGE
		STEP_REQUEST,			// CREATE or JOIN sent, waiting for CREATED / JOINED
		STEP_DONE,
	};

	struct RELAY_LINK
	{
		ENetSocket		socket;
		ENetAddress		enetAddress;		// where ENet is
		BOOLEAN			fEnetKnown;			// client: learned from ENet's first packet
		UINT32			uiLastUsed;

		BOOLEAN			fHasDirect;			// PEER_ADDR received
		ENetAddress		directAddress;		// the other side's public address
		UINT8			token[ RELAY_TOKEN_LEN ];
		DirectState		eDirect;
		UINT32			uiProbeStart;
		UINT32			uiLastProbe;
		UINT32			uiLastAck;
		BOOLEAN			fAddrRequested;		// asked the relay for the addresses again (once)
		std::vector<ENetAddress>	localAddresses;	// the other side's LAN addresses (LOCAL_ADDR)
		UINT32			uiLastLocalSent;
	};

	static RelayState					geRelayState = RELAY_OFF;
	static RelayStep					geRelayStep = STEP_HELLO;
	static BOOLEAN						gfRelayHost = FALSE;
	static ENetSocket					gRelaySocket = ENET_SOCKET_NULL;
	static ENetAddress					gRelayAddress;
	static std::string					gsRelayName;			// as the player wrote it, for messages
	static std::string					gsRoomCode;
	static std::string					gsRelayKey;
	static UINT8						gubMaxClients = 1;
	static UINT8						gubCookie[ RELAY_COOKIE_LEN ];
	static UINT32						guiCookieRetries = 0;
	static UINT32						guiHandshakeStart = 0;
	static UINT32						guiLastRetry = 0;
	static UINT32						guiLastSent = 0;
	static UINT16						gusOwnPeer = 0;
	static ENetAddress					gHostEnetAddress;		// host: where the local ENet host listens
	static std::map<UINT16, RELAY_LINK>	gLinks;					// remote peer id -> link (client: 0 = host)
	static UINT32						guiOversized = 0;
	static UINT32						guiRelayStartTime = 0;

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Helpers

	static BOOLEAN SameAddress( const ENetAddress &a, const ENetAddress &b )
	{
		return enet_host_equal( a.host, b.host ) && a.port == b.port;
	}

	static ENetSocket OpenSocket( BOOLEAN fLoopback )
	{
		ENetSocket	socket = enet_socket_create( ENET_SOCKET_TYPE_DATAGRAM );
		ENetAddress	address = {};

		if ( socket == ENET_SOCKET_NULL )
			return ENET_SOCKET_NULL;

		// Dual stack: IPv4 addresses are used as IPv4-mapped IPv6 addresses.
		enet_socket_set_option( socket, ENET_SOCKOPT_IPV6_V6ONLY, 0 );
		if ( fLoopback )
			enet_address_set_host_ip_new( &address, "127.0.0.1" );
		else
			address.host = ENET_HOST_ANY;
		address.port = 0;

		if ( enet_socket_bind( socket, &address ) < 0 )
		{
			enet_socket_destroy( socket );
			return ENET_SOCKET_NULL;
		}
		enet_socket_set_option( socket, ENET_SOCKOPT_NONBLOCK, 1 );
		return socket;
	}

	static void PutHeader( UINT8 *pBuf, UINT8 ubType )
	{
		pBuf[0] = 'J';
		pBuf[1] = '2';
		pBuf[2] = RELAY_VERSION;
		pBuf[3] = ubType;
	}

	// Everything leaves through the relay socket: to the relay, and on the direct path to the other players
	// (the same socket, so the NAT mapping the relay saw is the one the others punch through).
	static void SendTo( const ENetAddress &to, const UINT8 *pData, UINT32 uiLen, const UINT8 *pPayload = NULL,
		UINT32 uiPayloadLen = 0 )
	{
		ENetBuffer buffers[2];

		buffers[0].data = (void *)pData;
		buffers[0].dataLength = uiLen;
		buffers[1].data = (void *)pPayload;
		buffers[1].dataLength = uiPayloadLen;
		enet_socket_send( gRelaySocket, &to, buffers, pPayload != NULL ? 2 : 1 );
	}

	static void SendToRelay( const UINT8 *pData, UINT32 uiLen, const UINT8 *pPayload = NULL, UINT32 uiPayloadLen = 0 )
	{
		SendTo( gRelayAddress, pData, uiLen, pPayload, uiPayloadLen );
		guiLastSent = GetTickCount();
	}

	static void SendSimple( UINT8 ubType )
	{
		UINT8 buf[ RELAY_HEADER_LEN ];

		PutHeader( buf, ubType );
		SendToRelay( buf, sizeof(buf) );
	}

	static BOOLEAN HmacSha256( const std::string &sKey, const UINT8 *pData, UINT32 uiLen, UINT8 *pOut )
	{
		BCRYPT_ALG_HANDLE	hAlg = NULL;
		BCRYPT_HASH_HANDLE	hHash = NULL;
		BOOLEAN				fOK = FALSE;

		if ( BCryptOpenAlgorithmProvider( &hAlg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG ) != 0 )
			return FALSE;

		if ( BCryptCreateHash( hAlg, &hHash, NULL, 0, (PUCHAR)sKey.data(), (ULONG)sKey.size(), 0 ) == 0 &&
			BCryptHashData( hHash, (PUCHAR)pData, uiLen, 0 ) == 0 &&
			BCryptFinishHash( hHash, pOut, 32, 0 ) == 0 )
		{
			fOK = TRUE;
		}

		if ( hHash != NULL )
			BCryptDestroyHash( hHash );
		BCryptCloseAlgorithmProvider( hAlg, 0 );
		return fOK;
	}

	// RFC 4231 test case 2, so a broken HMAC shows up as such and not as "wrong key".
	static BOOLEAN HmacSelfTest()
	{
		static const UINT8	expected[4] = { 0x5b, 0xdc, 0xc1, 0x46 };
		const char			*pText = "what do ya want for nothing?";
		UINT8				out[32];

		return HmacSha256( "Jefe", (const UINT8 *)pText, (UINT32)strlen( pText ), out ) &&
			memcmp( out, expected, sizeof(expected) ) == 0;
	}

	static void Fail( const char *pReason )
	{
		ShowError( "Relay %s: %s", gsRelayName.c_str(), pReason );
		geRelayState = RELAY_FAILED;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Handshake

	static void SendHello()
	{
		UINT8 buf[ RELAY_HELLO_LEN ] = {};

		PutHeader( buf, RMSG_HELLO );
		SendToRelay( buf, sizeof(buf) );
		geRelayStep = STEP_HELLO;
		guiLastRetry = GetTickCount();
	}

	// CREATE (host) or JOIN (client), with the proof of the access key if there is one.
	static void SendRequest()
	{
		UINT8	buf[ RELAY_HEADER_LEN + RELAY_COOKIE_LEN + RELAY_PROOF_LEN + RELAY_CODE_LEN + 1 ] = {};
		UINT8	ubType = gfRelayHost ? RMSG_CREATE : RMSG_JOIN;
		UINT8	code[ RELAY_CODE_LEN ] = {};
		UINT32	uiLen = RELAY_HEADER_LEN + RELAY_COOKIE_LEN + RELAY_PROOF_LEN;

		if ( !gfRelayHost )
			memcpy( code, gsRoomCode.data(), RELAY_CODE_LEN );

		PutHeader( buf, ubType );
		memcpy( buf + RELAY_HEADER_LEN, gubCookie, RELAY_COOKIE_LEN );

		if ( !gsRelayKey.empty() )
		{
			// proof = HMAC-SHA256(key, "J2R1 proof" || type || cookie || code)[..16]
			const char	*pLabel = "J2R1 proof";
			UINT8		data[ 10 + 1 + RELAY_COOKIE_LEN + RELAY_CODE_LEN ];
			UINT8		mac[32];

			memcpy( data, pLabel, 10 );
			data[10] = ubType;
			memcpy( data + 11, gubCookie, RELAY_COOKIE_LEN );
			memcpy( data + 11 + RELAY_COOKIE_LEN, code, RELAY_CODE_LEN );
			if ( !HmacSha256( gsRelayKey, data, sizeof(data), mac ) )
				return Fail( "cannot compute the access key proof (no HMAC-SHA256 in this system)." );
			memcpy( buf + RELAY_HEADER_LEN + RELAY_COOKIE_LEN, mac, RELAY_PROOF_LEN );
		}

		if ( gfRelayHost )
			buf[ uiLen++ ] = gubMaxClients;
		else
		{
			memcpy( buf + uiLen, code, RELAY_CODE_LEN );
			uiLen += RELAY_CODE_LEN;
		}
		buf[ uiLen++ ] = GetSettings().fDirect ? RELAY_FLAG_DIRECT : 0;

		SendToRelay( buf, uiLen );
		geRelayStep = STEP_REQUEST;
		guiLastRetry = GetTickCount();
	}

	static void HandleRefused( UINT8 ubReason )
	{
		Log( "relay: refused, reason %u", ubReason );
		switch ( ubReason )
		{
			case 1:	return Fail( "it runs another version of the relay protocol. Update the game or the relay." );
			case 2:
				// Cookie too old (or lost answers): start again.
				if ( guiCookieRetries++ < RELAY_COOKIE_RETRIES )
				{
					SendHello();
					return;
				}
				return Fail( "it keeps refusing the handshake." );
			case 3:	return Fail( "wrong or missing access key (COOP_RELAY_KEY)." );
			case 4:	return Fail( ( "no game with room code " + gsRoomCode + ". Check the code with the host." ).c_str() );
			case 5:	return Fail( "the game is full." );
			case 6:	return Fail( "the relay is full. Try again later." );
			case 7:	return Fail( "this address is already in another game on the relay." );
			default: return Fail( "refused for an unknown reason." );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Links

	static RELAY_LINK *OpenLink( UINT16 usPeer )
	{
		RELAY_LINK link;

		link.socket = OpenSocket( TRUE );
		if ( link.socket == ENET_SOCKET_NULL )
		{
			Log( "relay: cannot open a loopback socket for peer %u", usPeer );
			return NULL;
		}
		link.enetAddress = gHostEnetAddress;
		link.fEnetKnown = gfRelayHost;
		link.uiLastUsed = GetTickCount();
		link.fHasDirect = FALSE;
		link.directAddress = ENetAddress();
		memset( link.token, 0, sizeof(link.token) );
		link.eDirect = DIRECT_NONE;
		link.uiProbeStart = link.uiLastProbe = link.uiLastAck = 0;
		link.fAddrRequested = FALSE;
		link.uiLastLocalSent = 0;

		gLinks[ usPeer ] = link;
		Log( "relay: link for peer %u opened", usPeer );
		return &gLinks[ usPeer ];
	}

	static void CloseLink( UINT16 usPeer )
	{
		std::map<UINT16, RELAY_LINK>::iterator it = gLinks.find( usPeer );

		if ( it == gLinks.end() )
			return;
		enet_socket_destroy( it->second.socket );
		gLinks.erase( it );
		Log( "relay: link for peer %u closed", usPeer );
	}

	// The link for a remote peer; the host makes one for a new client (up to the room's size).
	static RELAY_LINK *FindLink( UINT16 usPeer, BOOLEAN fMake )
	{
		std::map<UINT16, RELAY_LINK>::iterator it = gLinks.find( usPeer );

		if ( it != gLinks.end() )
			return &it->second;
		if ( fMake && gfRelayHost && gLinks.size() < gubMaxClients )
			return OpenLink( usPeer );
		return NULL;
	}

	// Data from the other side (through the relay or directly): hand it to ENet through the sender's link.
	static void PassToEnet( RELAY_LINK *pLink, const UINT8 *pPayload, UINT32 uiLen )
	{
		ENetBuffer buffer;

		if ( pLink == NULL || !pLink->fEnetKnown )
			return;

		buffer.data = (void *)pPayload;
		buffer.dataLength = uiLen;
		enet_socket_send( pLink->socket, &pLink->enetAddress, &buffer, 1 );
		pLink->uiLastUsed = GetTickCount();
	}

	// Data from ENet on a link: wrap it and send it to the relay.
	static void ReadLink( UINT16 usPeer, RELAY_LINK &link )
	{
		UINT8		buf[ 2048 ];
		UINT8		header[ RELAY_HEADER_LEN + 2 ];
		ENetAddress	from;
		ENetBuffer	buffer;
		int			iLen;

		for ( ;; )
		{
			buffer.data = buf;
			buffer.dataLength = sizeof(buf);
			iLen = enet_socket_receive( link.socket, &from, &buffer, 1 );
			if ( iLen == -2 )
				continue;		// cut short: too large
			if ( iLen <= 0 )
				return;

			if ( !link.fEnetKnown )
			{
				link.enetAddress = from;
				link.fEnetKnown = TRUE;
			}
			else if ( !SameAddress( from, link.enetAddress ) )
			{
				continue;		// not our ENet
			}

			if ( iLen > RELAY_MAX_PAYLOAD )
			{
				if ( guiOversized++ == 0 )
					Log( "relay: dropped a %d-byte datagram from ENet (relay limit %u)", iLen, RELAY_MAX_PAYLOAD );
				continue;
			}
			if ( geRelayState != RELAY_READY )
				continue;

			// Relay: the peer id says who it is for. Direct: who it is from (the receiver checks it).
			UINT16 usTag = link.eDirect == DIRECT_UP ? ( gfRelayHost ? 0 : gusOwnPeer ) : usPeer;
			PutHeader( header, RMSG_DATA );
			header[4] = (UINT8)( usTag >> 8 );
			header[5] = (UINT8)( usTag & 0xFF );
			if ( link.eDirect == DIRECT_UP )
				SendTo( link.directAddress, header, sizeof(header), buf, (UINT32)iLen );
			else
				SendToRelay( header, sizeof(header), buf, (UINT32)iLen );
			link.uiLastUsed = GetTickCount();
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Direct path

	static std::string AddressText( const ENetAddress &address )
	{
		char zIP[64] = "?";

		enet_address_get_host_ip_new( &address, zIP, sizeof(zIP) );
		return std::string( zIP ) + ":" + std::to_string( address.port );
	}

	// Test aid COOP_DEBUG_DIRECT_BLOCK: drop everything that arrives on the direct path (a NAT that lets nothing
	// through). 1 = always, N > 1 = from N seconds after the start.
	static BOOLEAN DirectBlocked()
	{
		UINT32 uiBlock = GetSettings().uiDebugDirectBlock;

		return uiBlock == 1 || ( uiBlock > 1 && GetTickCount() - guiRelayStartTime >= uiBlock * 1000 );
	}

	static BOOLEAN IsLocalAddressOf( const RELAY_LINK &link, const ENetAddress &address )
	{
		for ( size_t i = 0; i < link.localAddresses.size(); ++i )
		{
			if ( SameAddress( link.localAddresses[i], address ) )
				return TRUE;
		}
		return FALSE;
	}

	static void SendProbe( RELAY_LINK &link, UINT8 ubType )
	{
		UINT8 buf[ RELAY_HEADER_LEN + RELAY_TOKEN_LEN ];

		PutHeader( buf, ubType );
		memcpy( buf + RELAY_HEADER_LEN, link.token, RELAY_TOKEN_LEN );
		SendTo( link.directAddress, buf, sizeof(buf) );

		// While looking for a path: the other side's LAN addresses too.
		if ( ubType == RMSG_PROBE && link.eDirect == DIRECT_PROBING )
		{
			for ( size_t i = 0; i < link.localAddresses.size(); ++i )
			{
				if ( !SameAddress( link.localAddresses[i], link.directAddress ) )
					SendTo( link.localAddresses[i], buf, sizeof(buf) );
			}
		}
	}

	// This computer's IPv4 LAN addresses (no loopback, no link-local), with the relay socket's port.
	static std::vector<ENetAddress> OwnLanAddresses()
	{
		std::vector<ENetAddress>	result;
		ENetAddress					own = {};
		ULONG						ulSize = 16384;
		std::vector<UINT8>			buf( ulSize );
		const ULONG					ulFlags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
		ULONG						ulRet;

		if ( enet_socket_get_address( gRelaySocket, &own ) < 0 )
			return result;
		ulRet = GetAdaptersAddresses( AF_INET, ulFlags, NULL, (IP_ADAPTER_ADDRESSES *)&buf[0], &ulSize );
		if ( ulRet == ERROR_BUFFER_OVERFLOW )
		{
			buf.resize( ulSize );
			ulRet = GetAdaptersAddresses( AF_INET, ulFlags, NULL, (IP_ADAPTER_ADDRESSES *)&buf[0], &ulSize );
		}
		if ( ulRet != NO_ERROR )
			return result;

		for ( IP_ADAPTER_ADDRESSES *pAdapter = (IP_ADAPTER_ADDRESSES *)&buf[0]; pAdapter != NULL; pAdapter = pAdapter->Next )
		{
			if ( pAdapter->OperStatus != IfOperStatusUp || pAdapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK )
				continue;
			for ( IP_ADAPTER_UNICAST_ADDRESS *pUni = pAdapter->FirstUnicastAddress; pUni != NULL; pUni = pUni->Next )
			{
				const sockaddr_in *pIn = (const sockaddr_in *)pUni->Address.lpSockaddr;
				if ( pIn == NULL || pIn->sin_family != AF_INET )
					continue;

				const UINT32 uiIP = ntohl( pIn->sin_addr.s_addr );
				if ( ( uiIP >> 24 ) == 127 || ( uiIP >> 16 ) == 0xA9FE )
					continue;

				char		zIP[20];
				ENetAddress	address = {};
				_snprintf( zIP, sizeof(zIP), "%u.%u.%u.%u", uiIP >> 24, ( uiIP >> 16 ) & 0xFF, ( uiIP >> 8 ) & 0xFF, uiIP & 0xFF );
				if ( enet_address_set_host_ip_new( &address, zIP ) < 0 )
					continue;
				address.port = own.port;
				result.push_back( address );
				if ( result.size() >= DIRECT_MAX_LOCAL )
					return result;
			}
		}
		return result;
	}

	// LOCAL_ADDR: header, token, count, then per address IP[16] and port (big endian). Sent through the relay.
	static void SendLocalAddr( UINT16 usPeer, RELAY_LINK &link )
	{
		const std::vector<ENetAddress>	own = OwnLanAddresses();
		UINT8							header[ RELAY_HEADER_LEN + 2 ];
		UINT8							body[ RELAY_HEADER_LEN + RELAY_TOKEN_LEN + 1 + DIRECT_MAX_LOCAL * 18 ];
		UINT32							uiLen;
		std::string						sList;

		if ( link.uiLastLocalSent == 0 )
		{
			for ( size_t i = 0; i < own.size(); ++i )
				sList += " " + AddressText( own[i] );
			Log( "relay: our LAN addresses for peer %u:%s", usPeer, own.empty() ? " none" : sList.c_str() );
		}
		link.uiLastLocalSent = GetTickCount();
		if ( own.empty() )
			return;

		PutHeader( body, RMSG_LOCAL_ADDR );
		memcpy( body + RELAY_HEADER_LEN, link.token, RELAY_TOKEN_LEN );
		uiLen = RELAY_HEADER_LEN + RELAY_TOKEN_LEN;
		body[ uiLen++ ] = (UINT8)own.size();
		for ( size_t i = 0; i < own.size(); ++i )
		{
			memcpy( body + uiLen, &own[i].host, 16 );
			uiLen += 16;
			body[ uiLen++ ] = (UINT8)( own[i].port >> 8 );
			body[ uiLen++ ] = (UINT8)( own[i].port & 0xFF );
		}

		PutHeader( header, RMSG_DATA );
		header[4] = (UINT8)( usPeer >> 8 );
		header[5] = (UINT8)( usPeer & 0xFF );
		SendToRelay( header, sizeof(header), body, uiLen );
	}

	// A DATA payload from the relay that is a LOCAL_ADDR, not ENet's: TRUE (it is used up here).
	static BOOLEAN HandleLocalAddr( UINT16 usPeer, RELAY_LINK *pLink, const UINT8 *p, UINT32 uiLen )
	{
		const UINT32 uiFixed = RELAY_HEADER_LEN + RELAY_TOKEN_LEN + 1;

		if ( uiLen < uiFixed || p[0] != 'J' || p[1] != '2' || p[2] != RELAY_VERSION || p[3] != RMSG_LOCAL_ADDR ||
			uiLen != uiFixed + p[ uiFixed - 1 ] * 18 )
			return FALSE;
		if ( pLink == NULL || !pLink->fHasDirect || memcmp( pLink->token, p + RELAY_HEADER_LEN, RELAY_TOKEN_LEN ) != 0 )
			return TRUE;		// no PEER_ADDR yet (it is sent again) or not for us

		std::vector<ENetAddress>	addresses;
		std::string					sList;
		for ( UINT32 i = 0, uiAt = uiFixed; i < p[ uiFixed - 1 ]; ++i, uiAt += 18 )
		{
			ENetAddress address = {};
			memcpy( &address.host, p + uiAt, 16 );
			address.port = (UINT16)( ( p[ uiAt + 16 ] << 8 ) | p[ uiAt + 17 ] );
			addresses.push_back( address );
			sList += " " + AddressText( address );
		}

		BOOLEAN fSame = addresses.size() == pLink->localAddresses.size();
		for ( size_t i = 0; fSame && i < addresses.size(); ++i )
			fSame = SameAddress( addresses[i], pLink->localAddresses[i] );
		if ( fSame )
			return TRUE;

		pLink->localAddresses = addresses;
		Log( "relay: peer %u's LAN addresses:%s", usPeer, sList.c_str() );
		if ( pLink->eDirect == DIRECT_GAVE_UP && !addresses.empty() )
		{
			pLink->eDirect = DIRECT_PROBING;		// came late: one more try with them
			pLink->uiProbeStart = GetTickCount();
			pLink->uiLastProbe = 0;
			pLink->fAddrRequested = TRUE;
		}
		return TRUE;
	}

	static void HandlePeerAddr( const UINT8 *pBody, UINT32 uiBody )
	{
		if ( uiBody != 2 + 16 + 2 + RELAY_TOKEN_LEN || !GetSettings().fDirect )
			return;

		UINT16		usPeer = (UINT16)( ( pBody[0] << 8 ) | pBody[1] );
		RELAY_LINK	*pLink;

		if ( gfRelayHost ? usPeer == 0 : usPeer != 0 )
			return;
		pLink = FindLink( usPeer, TRUE );
		if ( pLink == NULL )
			return;

		memcpy( &pLink->directAddress.host, pBody + 2, 16 );
		pLink->directAddress.port = (UINT16)( ( pBody[18] << 8 ) | pBody[19] );
		pLink->directAddress.sin6_scope_id = 0;
		memcpy( pLink->token, pBody + 20, RELAY_TOKEN_LEN );
		pLink->fHasDirect = TRUE;
		if ( pLink->eDirect != DIRECT_UP )
		{
			pLink->eDirect = DIRECT_PROBING;
			pLink->uiProbeStart = GetTickCount();
			pLink->uiLastProbe = 0;
		}
		Log( "relay: peer %u is at %s, trying a direct connection", usPeer, AddressText( pLink->directAddress ).c_str() );
		SendLocalAddr( usPeer, *pLink );
	}

	// A datagram on the relay socket that did not come from the relay.
	// For the player's messages: client: "the host"; host: the player ENet sees behind this link's socket.
	static std::string LinkName( const RELAY_LINK &link )
	{
		ENetAddress address = {};

		if ( !gfRelayHost )
			return "the host";
		if ( enet_socket_get_address( link.socket, &address ) < 0 )
			return "a player";
		return PlayerNameAtPeerPort( address.port );
	}

	static void HandleDirectDatagram( const ENetAddress &from, const UINT8 *p, UINT32 uiLen )
	{
		if ( DirectBlocked() )
			return;
		if ( uiLen < RELAY_HEADER_LEN || p[0] != 'J' || p[1] != '2' || p[2] != RELAY_VERSION )
			return;

		const UINT8		*pBody = p + RELAY_HEADER_LEN;
		const UINT32	uiBody = uiLen - RELAY_HEADER_LEN;
		const UINT32	uiNow = GetTickCount();

		if ( p[3] == RMSG_PROBE || p[3] == RMSG_PROBE_ACK )
		{
			if ( uiBody != RELAY_TOKEN_LEN )
				return;
			for ( std::map<UINT16, RELAY_LINK>::iterator it = gLinks.begin(); it != gLinks.end(); ++it )
			{
				RELAY_LINK &link = it->second;
				if ( !link.fHasDirect || memcmp( link.token, pBody, RELAY_TOKEN_LEN ) != 0 )
					continue;

				// The token proves who it is. A NAT that picks a new port per destination makes the other side
				// appear from another port than the relay saw: answer there.
				// Once direct on a LAN address, stay there (several network cards answer from several addresses).
				if ( !SameAddress( from, link.directAddress ) &&
					!( link.eDirect == DIRECT_UP && IsLocalAddressOf( link, link.directAddress ) ) )
				{
					Log( "relay: peer %u answers from %s, not %s; using that", it->first, AddressText( from ).c_str(),
						AddressText( link.directAddress ).c_str() );
					link.directAddress = from;
				}

				if ( p[3] == RMSG_PROBE )
				{
					SendProbe( link, RMSG_PROBE_ACK );
				}
				else
				{
					link.uiLastAck = uiNow;
					if ( link.eDirect == DIRECT_PROBING || link.eDirect == DIRECT_GAVE_UP )
					{
						link.eDirect = DIRECT_UP;
						Log( "relay: direct connection to peer %u (%s)", it->first, AddressText( from ).c_str() );
						ShowStatus( "Direct connection to %s (the relay is only the fallback now).", LinkName( link ).c_str() );
					}
				}
				return;
			}
		}
		else if ( p[3] == RMSG_DATA && uiBody >= 2 )
		{
			UINT16 usFrom = (UINT16)( ( pBody[0] << 8 ) | pBody[1] );

			for ( std::map<UINT16, RELAY_LINK>::iterator it = gLinks.begin(); it != gLinks.end(); ++it )
			{
				if ( it->second.fHasDirect &&
					( SameAddress( from, it->second.directAddress ) || IsLocalAddressOf( it->second, from ) ) )
				{
					if ( usFrom == it->first )
						PassToEnet( &it->second, pBody + 2, uiBody - 2 );
					return;
				}
			}
		}
	}

	static void UpdateDirect( UINT16 usPeer, RELAY_LINK &link, UINT32 uiNow )
	{
		if ( !link.fHasDirect || link.eDirect == DIRECT_GAVE_UP )
			return;

		if ( link.eDirect == DIRECT_UP && uiNow - link.uiLastAck >= DIRECT_LOST_MS )
		{
			Log( "relay: direct connection to peer %u lost, back to the relay", usPeer );
			ShowStatus( "The direct connection to %s stopped working; using the relay again.", LinkName( link ).c_str() );
			link.eDirect = DIRECT_PROBING;
			link.uiProbeStart = uiNow;
			link.fAddrRequested = TRUE;		// try a while longer, then stay on the relay
		}

		if ( link.eDirect == DIRECT_PROBING && uiNow - link.uiProbeStart >= DIRECT_TRY_MS )
		{
			if ( !link.fAddrRequested )
			{
				// One more try: maybe a PEER_ADDR got lost. The relay sends both sides theirs again.
				UINT8 buf[ RELAY_HEADER_LEN + 2 ];
				PutHeader( buf, RMSG_ADDR_REQUEST );
				buf[4] = (UINT8)( usPeer >> 8 );
				buf[5] = (UINT8)( usPeer & 0xFF );
				SendToRelay( buf, sizeof(buf) );
				link.fAddrRequested = TRUE;
				link.uiProbeStart = uiNow;
				Log( "relay: no answer from peer %u directly yet, asked the relay for the addresses again", usPeer );
			}
			else
			{
				link.eDirect = DIRECT_GAVE_UP;
				Log( "relay: no direct connection to peer %u, staying on the relay", usPeer );
				ShowStatus( "No direct connection to %s (hole punching failed); the game goes through the relay.",
					LinkName( link ).c_str() );
				return;
			}
		}

		if ( link.eDirect == DIRECT_PROBING && uiNow - link.uiLastLocalSent >= DIRECT_LOCAL_MS )
			SendLocalAddr( usPeer, link );

		if ( uiNow - link.uiLastProbe >= ( link.eDirect == DIRECT_UP ? DIRECT_CHECK_MS : DIRECT_PROBE_MS ) )
		{
			SendProbe( link, RMSG_PROBE );
			link.uiLastProbe = uiNow;
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Relay socket

	static void HandleRelayDatagram( const UINT8 *p, UINT32 uiLen )
	{
		if ( uiLen < RELAY_HEADER_LEN || p[0] != 'J' || p[1] != '2' || p[2] != RELAY_VERSION )
			return;

		const UINT8		*pBody = p + RELAY_HEADER_LEN;
		const UINT32	uiBody = uiLen - RELAY_HEADER_LEN;

		switch ( p[3] )
		{
			case RMSG_CHALLENGE:
				if ( geRelayState != RELAY_HANDSHAKE || geRelayStep != STEP_HELLO || uiBody != 1 + RELAY_COOKIE_LEN )
					return;
				if ( ( pBody[0] & RELAY_FLAG_KEY_NEEDED ) && gsRelayKey.empty() )
					return Fail( "it needs an access key. Ask its owner and set COOP_RELAY_KEY." );
				memcpy( gubCookie, pBody + 1, RELAY_COOKIE_LEN );
				SendRequest();
				break;

			case RMSG_CREATED:
				if ( !gfRelayHost || geRelayState != RELAY_HANDSHAKE || uiBody != RELAY_CODE_LEN )
					return;
				gsRoomCode.assign( (const char *)pBody, RELAY_CODE_LEN );
				geRelayState = RELAY_READY;
				geRelayStep = STEP_DONE;
				ShowStatus( "Co-op game open on relay %s. Room code: %s", gsRelayName.c_str(), gsRoomCode.c_str() );
				break;

			case RMSG_JOINED:
				if ( gfRelayHost || geRelayState != RELAY_HANDSHAKE || uiBody != 2 )
					return;
				gusOwnPeer = (UINT16)( ( pBody[0] << 8 ) | pBody[1] );
				geRelayState = RELAY_READY;
				geRelayStep = STEP_DONE;
				Log( "relay: joined room %s as peer %u", gsRoomCode.c_str(), gusOwnPeer );
				ShowStatus( "Found game %s on relay %s, connecting to the host...", gsRoomCode.c_str(), gsRelayName.c_str() );
				break;

			case RMSG_REFUSED:
				if ( geRelayState == RELAY_HANDSHAKE && uiBody == 1 )
					HandleRefused( pBody[0] );
				break;

			case RMSG_DATA:
				if ( geRelayState == RELAY_READY && uiBody >= 2 )
				{
					const UINT16	usPeer = (UINT16)( ( pBody[0] << 8 ) | pBody[1] );
					RELAY_LINK		*pLink = FindLink( usPeer, TRUE );
					if ( !HandleLocalAddr( usPeer, pLink, pBody + 2, uiBody - 2 ) )
						PassToEnet( pLink, pBody + 2, uiBody - 2 );
				}
				break;

			case RMSG_PEER_ADDR:
				if ( geRelayState == RELAY_READY )
					HandlePeerAddr( pBody, uiBody );
				break;

			case RMSG_PEER_LEFT:
				if ( gfRelayHost && uiBody == 2 )
					CloseLink( (UINT16)( ( pBody[0] << 8 ) | pBody[1] ) );
				break;

			case RMSG_ROOM_CLOSED:
				if ( !gfRelayHost && geRelayState == RELAY_READY )
				{
					Log( "relay: the host's room was closed" );
					geRelayState = RELAY_CLOSED;
				}
				break;

			default:
				break;
		}
	}

	static void ReadRelay()
	{
		UINT8		buf[ 2048 ];
		ENetAddress	from;
		ENetBuffer	buffer;
		int			iLen;

		for ( ;; )
		{
			buffer.data = buf;
			buffer.dataLength = sizeof(buf);
			iLen = enet_socket_receive( gRelaySocket, &from, &buffer, 1 );
			if ( iLen == -2 )
				continue;
			if ( iLen <= 0 )
				return;
			if ( SameAddress( from, gRelayAddress ) )
				HandleRelayDatagram( buf, (UINT32)iLen );
			else if ( geRelayState == RELAY_READY )
				HandleDirectDatagram( from, buf, (UINT32)iLen );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	// "host", "host:port", "[v6]:port" or a bare IPv6 address.
	static BOOLEAN ParseRelayAddress( const std::string &sRelay, ENetAddress &address )
	{
		std::string	sHost = sRelay;
		UINT32		uiPort = RELAY_DEFAULT_PORT;
		size_t		pos;

		if ( !sRelay.empty() && sRelay[0] == '[' )
		{
			pos = sRelay.find( ']' );
			if ( pos == std::string::npos )
				return FALSE;
			sHost = sRelay.substr( 1, pos - 1 );
			if ( pos + 1 < sRelay.size() )
			{
				if ( sRelay[ pos + 1 ] != ':' )
					return FALSE;
				uiPort = (UINT32)atoi( sRelay.c_str() + pos + 2 );
			}
		}
		else if ( ( pos = sRelay.find( ':' ) ) != std::string::npos && sRelay.find( ':', pos + 1 ) == std::string::npos )
		{
			sHost = sRelay.substr( 0, pos );
			uiPort = (UINT32)atoi( sRelay.c_str() + pos + 1 );
		}

		if ( sHost.empty() || uiPort == 0 || uiPort > 65535 )
			return FALSE;
		if ( enet_address_set_host_new( &address, sHost.c_str() ) != 0 )
			return FALSE;
		address.port = (UINT16)uiPort;
		return TRUE;
	}

	BOOLEAN RelayStart( const std::string &sRelay, const std::string &sRoom, const std::string &sKey,
		UINT16 usEnetPort, UINT8 ubMaxClients )
	{
		gfRelayHost = IsHost();
		gsRelayName = sRelay;
		gsRelayKey = sKey;
		gubMaxClients = ubMaxClients > 0 ? ubMaxClients : 1;
		guiCookieRetries = 0;
		gusOwnPeer = 0;
		guiOversized = 0;
		gLinks.clear();
		geRelayState = RELAY_FAILED;

		if ( !gfRelayHost )
		{
			gsRoomCode = sRoom;
			for ( size_t i = 0; i < gsRoomCode.size(); i++ )
				gsRoomCode[i] = (char)toupper( (unsigned char)gsRoomCode[i] );
			if ( gsRoomCode.size() != RELAY_CODE_LEN )
			{
				ShowError( "Set COOP_ROOM to the host's 6-character room code to join through relay %s.", sRelay.c_str() );
				return FALSE;
			}
		}

		if ( !gsRelayKey.empty() && !HmacSelfTest() )
		{
			ShowError( "Relay access key: HMAC-SHA256 does not work on this system." );
			return FALSE;
		}

		if ( !NetInit() )
		{
			ShowError( "Cannot start the network." );
			return FALSE;
		}

		if ( !ParseRelayAddress( sRelay, gRelayAddress ) )
		{
			ShowError( "Cannot find relay '%s' (COOP_RELAY: name or address, optionally :port).", sRelay.c_str() );
			return FALSE;
		}

		gRelaySocket = OpenSocket( FALSE );
		if ( gRelaySocket == ENET_SOCKET_NULL )
		{
			ShowError( "Cannot open a network socket for the relay." );
			return FALSE;
		}

		if ( gfRelayHost )
		{
			enet_address_set_host_ip_new( &gHostEnetAddress, "127.0.0.1" );
			gHostEnetAddress.port = usEnetPort;
		}
		else if ( OpenLink( 0 ) == NULL )
		{
			ShowError( "Cannot open a loopback socket for the relay." );
			RelayStop();
			return FALSE;
		}

		geRelayState = RELAY_HANDSHAKE;
		guiHandshakeStart = guiRelayStartTime = GetTickCount();
		SendHello();

		char zIP[64] = "?";
		enet_address_get_host_ip_new( &gRelayAddress, zIP, sizeof(zIP) );
		Log( "relay: %s (%s port %u), %s, access key %s, direct connection %s", sRelay.c_str(), zIP, gRelayAddress.port,
			gfRelayHost ? "creating a room" : ( "joining room " + gsRoomCode ).c_str(), gsRelayKey.empty() ? "off" : "on",
			GetSettings().fDirect ? "allowed" : "off" );
		return TRUE;
	}

	void RelayStop()
	{
		if ( gRelaySocket != ENET_SOCKET_NULL )
		{
			if ( geRelayState == RELAY_READY || geRelayState == RELAY_HANDSHAKE )
				SendSimple( RMSG_LEAVE );
			enet_socket_destroy( gRelaySocket );
			gRelaySocket = ENET_SOCKET_NULL;
			Log( "relay: stopped" );
		}

		while ( !gLinks.empty() )
			CloseLink( gLinks.begin()->first );

		geRelayState = RELAY_OFF;
	}

	void RelayPump()
	{
		UINT32 uiNow;

		if ( gRelaySocket == ENET_SOCKET_NULL )
			return;

		ReadRelay();
		for ( std::map<UINT16, RELAY_LINK>::iterator it = gLinks.begin(); it != gLinks.end(); ++it )
			ReadLink( it->first, it->second );

		uiNow = GetTickCount();
		if ( geRelayState == RELAY_HANDSHAKE )
		{
			if ( uiNow - guiHandshakeStart >= RELAY_GIVE_UP_MS )
				Fail( "no answer. Check the address and that the relay is running." );
			else if ( uiNow - guiLastRetry >= RELAY_RETRY_MS )
			{
				if ( geRelayStep == STEP_HELLO )
					SendHello();
				else
					SendRequest();
			}
		}
		else if ( geRelayState == RELAY_READY )
		{
			// Also while all data goes directly: the relay is the fallback and must keep us.
			if ( uiNow - guiLastSent >= RELAY_KEEPALIVE_MS )
				SendSimple( RMSG_KEEPALIVE );

			for ( std::map<UINT16, RELAY_LINK>::iterator it = gLinks.begin(); it != gLinks.end(); ++it )
				UpdateDirect( it->first, it->second, uiNow );

			if ( gfRelayHost )
			{
				for ( std::map<UINT16, RELAY_LINK>::iterator it = gLinks.begin(); it != gLinks.end(); )
				{
					UINT16 usPeer = it->first;
					BOOLEAN fIdle = uiNow - it->second.uiLastUsed >= RELAY_LINK_IDLE_MS;
					++it;
					if ( fIdle )
						CloseLink( usPeer );
				}
			}
		}
	}

	RelayState RelayGetState()
	{
		return geRelayState;
	}

	BOOLEAN RelayIsUsed()
	{
		return gRelaySocket != ENET_SOCKET_NULL;
	}

	UINT16 RelayHostStandInPort()
	{
		std::map<UINT16, RELAY_LINK>::iterator	it = gLinks.find( 0 );
		ENetAddress								address = {};

		if ( it == gLinks.end() || enet_socket_get_address( it->second.socket, &address ) < 0 )
			return 0;
		return address.port;
	}

	std::string RelayRoomCode()
	{
		return gsRoomCode;
	}

	std::string RelayPathText( UINT16 usEnetPort )
	{
		std::map<UINT16, RELAY_LINK>::iterator it = gLinks.end();

		if ( !gfRelayHost )
			it = gLinks.find( 0 );
		else
		{
			for ( it = gLinks.begin(); it != gLinks.end(); ++it )
			{
				ENetAddress address = {};
				if ( enet_socket_get_address( it->second.socket, &address ) == 0 && address.port == usEnetPort )
					break;
			}
		}
		if ( it == gLinks.end() )
			return "relay " + gsRelayName + " (no link found)";

		const RELAY_LINK &link = it->second;
		switch ( link.eDirect )
		{
			case DIRECT_UP:			return "DIRECT to " + AddressText( link.directAddress ) + " (relay as fallback)";
			case DIRECT_PROBING:	return "relay " + gsRelayName + " (trying direct to " + AddressText( link.directAddress ) + ")";
			case DIRECT_GAVE_UP:	return "relay " + gsRelayName + " (hole punching to " + AddressText( link.directAddress ) +
										" failed)";
			default:				return "relay " + gsRelayName + ( GetSettings().fDirect ? " (direct not allowed by the other side)"
										: " (direct off here: COOP_DIRECT)" );
		}
	}
}
