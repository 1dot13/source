# Relay protocol, version 1

UDP, one port on the relay (default 60014). Game side: `Coop/CoopRelay.cpp`; relay side: `src/proto.rs`,
`src/relay.rs`. All integers big-endian.

## Header (every datagram)

| Bytes | Field |
|---|---|
| 0–1 | `J2` |
| 2 | version (1) |
| 3 | type |

## Messages

| Type | Name | Direction | Body after the header |
|---|---|---|---|
| 1 | HELLO | game → relay | zeros, so the datagram is 64 bytes long |
| 2 | CHALLENGE | relay → game | flags u8 (bit 0: access key needed), cookie[16] |
| 3 | CREATE | host → relay | cookie[16], proof[16], max_clients u8, flags u8 |
| 4 | JOIN | client → relay | cookie[16], proof[16], room code[6], flags u8 |
| 5 | CREATED | relay → host | room code[6] |
| 6 | JOINED | relay → client | own peer id u16 |
| 7 | REFUSED | relay → game | reason u8 (below) |
| 8 | DATA | both | peer id u16, payload (an ENet datagram, at most 1400 bytes) |
| 9 | KEEPALIVE | game → relay | — |
| 10 | LEAVE | game → relay | — |
| 11 | PEER_LEFT | relay → host | peer id u16 |
| 12 | ROOM_CLOSED | relay → client | — |
| 13 | PEER_ADDR | relay → game | peer id u16, IP[16] (IPv4 as `::ffff:a.b.c.d`), port u16, token[8] |
| 14 | ADDR_REQUEST | game → relay | peer id u16 (host: which client; client: ignored) |
| 15 | PROBE | game → game | token[8] |
| 16 | PROBE_ACK | game → game | token[8] |
| 17 | LOCAL_ADDR | game → game, as a DATA payload through the relay | token[8], count u8, per address IP[16] and port u16 |

CREATE / JOIN flags: bit 0 = direct connection allowed (the other side may learn my address).

DATA peer id: host → relay = the client it is for; relay → host = the client it came from; client → relay is
ignored (always to the host); relay → client = 0. Clients cannot address each other. The host is peer 0; client
ids count up from 1 and are not reused while the room lives.

REFUSED reasons: 1 other protocol version, 2 cookie wrong or too old (start again with HELLO), 3 access key wrong
or missing, 4 no room with that code, 5 room full, 6 relay full (most rooms), 7 address already in another room.

## Joining

1. Game sends HELLO, relay answers CHALLENGE with a cookie. The relay keeps no state for an address until it sends
   back a valid cookie, so spoofed senders cost it nothing. No answer is larger than the request (no amplification).
2. Host sends CREATE, relay answers CREATED with a fresh room code (6 characters from `A–Z 2–9` without `I`, `O`).
   Client sends JOIN with the code, relay answers JOINED. Lost answers: the game repeats its request, the relay
   repeats its answer.
3. Then ENet's own datagrams travel as DATA. The relay forwards them unread.
4. LEAVE when quitting. Without it, the relay drops a sender that has been quiet for 30 s (the game sends
   KEEPALIVE every 10 s when it has nothing else to send). A host leaving closes the room: clients get ROOM_CLOSED.

## Direct connection (hole punching)

The relay only arranges it; probes and direct data never pass through it.

1. If the host's CREATE and a client's JOIN both have the direct flag, the relay sends PEER_ADDR to both right
   after JOINED: the host gets the client's address (as the relay sees it), the client the host's, and both the
   same random token for that pair. Without both flags nobody learns an address.
2. Both send PROBE (token) every 250 ms to that address, from the same socket they use for the relay, so each
   NAT has a mapping and, after its own outgoing probe, lets the other's probes in. A PROBE with the right token
   is answered with PROBE_ACK to the address it came from (which may differ from the relay's view: NATs that pick
   a port per destination).
3. A PROBE_ACK means my datagrams reach the other side: from then on I send DATA directly (peer id = my own id;
   the host is 0). Each side decides for its own direction. DATA is accepted from the relay and directly at any
   time, so a switch loses nothing; ENet handles order and duplicates.
4. Probes continue every 500 ms while direct. No PROBE_ACK for 1.5 s: back to the relay.
5. No PROBE_ACK within 5 s: ADDR_REQUEST once (the relay sends both PEER_ADDRs again, in case one was lost), 5 s
   more, then stay on the relay. Games keep sending KEEPALIVE to the relay while direct, so it stays the fallback.

Fails when neither NAT keeps a mapping per source port (both sides symmetric) or behind some carrier-grade NATs.
Same NAT (2026-12-22): two players behind one router see the same public address, and most routers do not loop
packets back to their own public address. So after PEER_ADDR each game also sends the other its IPv4 LAN addresses
(LOCAL_ADDR, with the relay socket's port) as the payload of a DATA through the relay; the relay forwards it unread
like any DATA. The receiver knows it by its header and the token and does not pass it to ENet. It is sent again
every second while probing. Probes then go to the public address and to every LAN address; the first PROBE_ACK picks
the path. Once direct on a LAN address the path stays there, and direct DATA is accepted from any of the LAN
addresses (several network cards answer from several addresses).

## Cookie and access key

- cookie = HMAC-SHA256(relay secret, minute ‖ address family ‖ IP ‖ port)[0..16]. Valid in its minute and the
  next. The secret is random at every relay start.
- proof = HMAC-SHA256(access key, `"J2R1 proof"` ‖ type ‖ cookie ‖ code)[0..16], with code = 6 zero bytes for
  CREATE. Without an access key on the relay, the proof is ignored (games send zeros). The key itself never
  travels; a proof only works from the address the cookie was made for and only for about two minutes.

## Limits (relay defaults, see `--help`)

- 32 rooms, 7 clients per room (a host may ask for fewer).
- Per IP address: handshake messages 2 per second, bursts of 10; a failed CREATE/JOIN costs 5. At most 4096
  addresses are tracked; when full, new addresses are ignored until old ones are forgotten.
- Per joined address: 1000 packets and 1 MB per second, bursts of twice that.

## What this does not protect

With the direct connection, players learn each other's internet address (only when both allowed it).
Traffic is not encrypted, so anyone on the path can read it and could inject datagrams with a spoofed sender
address. ENet's own peer and session ids catch most stray datagrams. Encryption (libsodium) is planned for later.
