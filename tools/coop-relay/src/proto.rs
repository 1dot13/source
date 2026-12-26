//! Relay wire format, version 1. See PROTOCOL.md. All integers big-endian.
//!
//! Every datagram starts with a 4-byte header: "J2", version, type. The relay reads only this header and the
//! fields below; the payload of DATA (an ENet datagram) is forwarded unread.

use std::net::{IpAddr, SocketAddr};

pub const MAGIC: [u8; 2] = *b"J2";
pub const VERSION: u8 = 1;
pub const HEADER_LEN: usize = 4;
pub const COOKIE_LEN: usize = 16;
pub const PROOF_LEN: usize = 16;
pub const CODE_LEN: usize = 6;
pub const TOKEN_LEN: usize = 8;
/// HELLO is padded to this size, so no answer to an unverified address is larger than its request.
pub const HELLO_LEN: usize = 64;
/// Largest DATA payload. ENet's default MTU is 1392.
pub const MAX_PAYLOAD: usize = 1400;
/// Room code characters: no 0/O, 1/I.
pub const CODE_ALPHABET: &[u8; 32] = b"ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

pub type Code = [u8; CODE_LEN];

// Message types.
pub const HELLO: u8 = 1; // c->r  padding to HELLO_LEN
pub const CHALLENGE: u8 = 2; // r->c  flags u8 (bit 0: key needed), cookie[16]
pub const CREATE: u8 = 3; // c->r  cookie[16], proof[16], max_clients u8, flags u8
pub const JOIN: u8 = 4; // c->r  cookie[16], proof[16], code[6], flags u8
pub const CREATED: u8 = 5; // r->c  code[6]
pub const JOINED: u8 = 6; // r->c  peer u16
pub const REFUSED: u8 = 7; // r->c  reason u8
pub const DATA: u8 = 8; // both  peer u16, payload
pub const KEEPALIVE: u8 = 9; // c->r
pub const LEAVE: u8 = 10; // c->r
pub const PEER_LEFT: u8 = 11; // r->host  peer u16
pub const ROOM_CLOSED: u8 = 12; // r->client
pub const PEER_ADDR: u8 = 13; // r->c  peer u16, ip[16] (IPv4 as ::ffff:a.b.c.d), port u16, token[8]
pub const ADDR_REQUEST: u8 = 14; // c->r  peer u16 (host: which client; client: ignored)
// Between games directly, never through the relay: PROBE = 15, PROBE_ACK = 16 (token[8]), and DATA.

pub const FLAG_KEY_NEEDED: u8 = 1; // CHALLENGE
pub const FLAG_DIRECT: u8 = 1; // CREATE, JOIN: the other side may learn my address, for a direct connection

/// Why the relay refused a CREATE or JOIN.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum Refuse {
    Version = 1,   // different relay protocol version
    Cookie = 2,    // cookie wrong or too old: start again with HELLO
    Key = 3,       // access key wrong or missing
    NoRoom = 4,    // no room with this code
    RoomFull = 5,  // the room has its most clients
    RelayFull = 6, // the relay has its most rooms
    Busy = 7,      // this address is already in another room
}

/// A message from a game to the relay.
#[derive(Debug, PartialEq, Eq)]
pub enum Msg<'a> {
    Hello,
    Create { cookie: &'a [u8], proof: &'a [u8], max_clients: u8, flags: u8 },
    Join { cookie: &'a [u8], proof: &'a [u8], code: Code, flags: u8 },
    Data { peer: u16, payload: &'a [u8] },
    AddrRequest { peer: u16 },
    Keepalive,
    Leave,
}

#[derive(Debug, PartialEq, Eq)]
pub enum ParseError {
    /// Not ours (no magic) or cut short: drop without an answer.
    Junk,
    /// Our magic, other version: may be answered with REFUSED(Version).
    Version,
}

fn u16_at(b: &[u8]) -> u16 {
    u16::from_be_bytes([b[0], b[1]])
}

/// Parses a datagram sent by a game. Fixed-size messages must have exactly their size (HELLO: at least).
pub fn parse(pkt: &[u8]) -> Result<Msg<'_>, ParseError> {
    if pkt.len() < HEADER_LEN || pkt[0..2] != MAGIC {
        return Err(ParseError::Junk);
    }
    if pkt[2] != VERSION {
        return Err(ParseError::Version);
    }
    let body = &pkt[HEADER_LEN..];
    let auth = COOKIE_LEN + PROOF_LEN;
    let (cookie, proof) = (body.get(..COOKIE_LEN).unwrap_or(&[]), body.get(COOKIE_LEN..auth).unwrap_or(&[]));
    match pkt[3] {
        HELLO if pkt.len() >= HELLO_LEN => Ok(Msg::Hello),
        CREATE if body.len() == auth + 2 => {
            Ok(Msg::Create { cookie, proof, max_clients: body[auth], flags: body[auth + 1] })
        }
        JOIN if body.len() == auth + CODE_LEN + 1 => {
            let mut code: Code = body[auth..auth + CODE_LEN].try_into().unwrap();
            code.make_ascii_uppercase();
            Ok(Msg::Join { cookie, proof, code, flags: body[auth + CODE_LEN] })
        }
        DATA if body.len() >= 2 && body.len() - 2 <= MAX_PAYLOAD => {
            Ok(Msg::Data { peer: u16_at(body), payload: &body[2..] })
        }
        ADDR_REQUEST if body.len() == 2 => Ok(Msg::AddrRequest { peer: u16_at(body) }),
        KEEPALIVE if body.is_empty() => Ok(Msg::Keepalive),
        LEAVE if body.is_empty() => Ok(Msg::Leave),
        _ => Err(ParseError::Junk),
    }
}

fn header(kind: u8, extra: usize) -> Vec<u8> {
    let mut v = Vec::with_capacity(HEADER_LEN + extra);
    v.extend_from_slice(&MAGIC);
    v.push(VERSION);
    v.push(kind);
    v
}

pub fn challenge(key_needed: bool, cookie: &[u8; COOKIE_LEN]) -> Vec<u8> {
    let mut v = header(CHALLENGE, 1 + COOKIE_LEN);
    v.push(if key_needed { FLAG_KEY_NEEDED } else { 0 });
    v.extend_from_slice(cookie);
    v
}

pub fn created(code: &Code) -> Vec<u8> {
    let mut v = header(CREATED, CODE_LEN);
    v.extend_from_slice(code);
    v
}

pub fn joined(peer: u16) -> Vec<u8> {
    let mut v = header(JOINED, 2);
    v.extend_from_slice(&peer.to_be_bytes());
    v
}

pub fn refused(reason: Refuse) -> Vec<u8> {
    let mut v = header(REFUSED, 1);
    v.push(reason as u8);
    v
}

pub fn data(peer: u16, payload: &[u8]) -> Vec<u8> {
    let mut v = header(DATA, 2 + payload.len());
    v.extend_from_slice(&peer.to_be_bytes());
    v.extend_from_slice(payload);
    v
}

pub fn peer_left(peer: u16) -> Vec<u8> {
    let mut v = header(PEER_LEFT, 2);
    v.extend_from_slice(&peer.to_be_bytes());
    v
}

pub fn room_closed() -> Vec<u8> {
    header(ROOM_CLOSED, 0)
}

/// The address of `peer` as the relay sees it, and the token host and client share.
pub fn peer_addr(peer: u16, addr: &SocketAddr, token: &[u8; TOKEN_LEN]) -> Vec<u8> {
    let ip = match addr.ip() {
        IpAddr::V4(v4) => v4.to_ipv6_mapped(),
        IpAddr::V6(v6) => v6,
    };
    let mut v = header(PEER_ADDR, 2 + 16 + 2 + TOKEN_LEN);
    v.extend_from_slice(&peer.to_be_bytes());
    v.extend_from_slice(&ip.octets());
    v.extend_from_slice(&addr.port().to_be_bytes());
    v.extend_from_slice(token);
    v
}

/// Builds the messages a game sends; used by the tests and kept here so both sides are in one place.
#[cfg(test)]
pub mod client {
    use super::*;

    pub fn hello() -> Vec<u8> {
        let mut v = header(HELLO, HELLO_LEN);
        v.resize(HELLO_LEN, 0);
        v
    }

    pub fn create(cookie: &[u8], proof: &[u8], max_clients: u8, flags: u8) -> Vec<u8> {
        let mut v = header(CREATE, 0);
        v.extend_from_slice(cookie);
        v.extend_from_slice(proof);
        v.push(max_clients);
        v.push(flags);
        v
    }

    pub fn join(cookie: &[u8], proof: &[u8], code: &[u8], flags: u8) -> Vec<u8> {
        let mut v = header(JOIN, 0);
        v.extend_from_slice(cookie);
        v.extend_from_slice(proof);
        v.extend_from_slice(code);
        v.push(flags);
        v
    }

    pub fn addr_request(peer: u16) -> Vec<u8> {
        let mut v = header(ADDR_REQUEST, 2);
        v.extend_from_slice(&peer.to_be_bytes());
        v
    }

    pub fn simple(kind: u8) -> Vec<u8> {
        header(kind, 0)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_rejects_junk_and_short() {
        assert_eq!(parse(b""), Err(ParseError::Junk));
        assert_eq!(parse(b"J2"), Err(ParseError::Junk));
        assert_eq!(parse(b"XX\x01\x01"), Err(ParseError::Junk));
        assert_eq!(parse(b"J2\x02\x01"), Err(ParseError::Version));
        // HELLO without padding
        assert_eq!(parse(b"J2\x01\x01"), Err(ParseError::Junk));
        // JOIN and CREATE one byte short
        let mut j = client::join(&[0; 16], &[0; 16], b"ABCDEF", 0);
        j.pop();
        assert_eq!(parse(&j), Err(ParseError::Junk));
        let mut c = client::create(&[0; 16], &[0; 16], 7, 0);
        c.pop();
        assert_eq!(parse(&c), Err(ParseError::Junk));
        assert_eq!(parse(b"J2\x01\x03"), Err(ParseError::Junk));
        // DATA without peer
        assert_eq!(parse(b"J2\x01\x08\x00"), Err(ParseError::Junk));
        // DATA too large
        assert_eq!(parse(&data(1, &[0; MAX_PAYLOAD + 1])), Err(ParseError::Junk));
        // KEEPALIVE with extra bytes, ADDR_REQUEST short
        assert_eq!(parse(b"J2\x01\x09\x00"), Err(ParseError::Junk));
        assert_eq!(parse(b"J2\x01\x0e\x00"), Err(ParseError::Junk));
        // Game-to-game messages are not for the relay.
        assert_eq!(parse(b"J2\x01\x0f\x00\x00\x00\x00\x00\x00\x00\x00"), Err(ParseError::Junk));
    }

    #[test]
    fn parse_messages() {
        assert_eq!(parse(&client::hello()), Ok(Msg::Hello));
        let j = client::join(&[1; 16], &[2; 16], b"abc234", 1);
        assert_eq!(parse(&j), Ok(Msg::Join { cookie: &[1; 16], proof: &[2; 16], code: *b"ABC234", flags: 1 }));
        let c = client::create(&[1; 16], &[2; 16], 7, 1);
        assert_eq!(parse(&c), Ok(Msg::Create { cookie: &[1; 16], proof: &[2; 16], max_clients: 7, flags: 1 }));
        assert_eq!(parse(&client::addr_request(3)), Ok(Msg::AddrRequest { peer: 3 }));
        let d = data(513, b"xyz");
        assert_eq!(parse(&d), Ok(Msg::Data { peer: 513, payload: b"xyz" }));
        assert!(parse(&data(0, &[7; MAX_PAYLOAD])).is_ok());
    }

    #[test]
    fn peer_addr_layout() {
        let a = peer_addr(2, &"1.2.3.4:5678".parse().unwrap(), &[9; TOKEN_LEN]);
        assert_eq!(&a[4..6], &[0, 2]);
        assert_eq!(&a[6..22], &[0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 1, 2, 3, 4]);
        assert_eq!(&a[22..24], &5678u16.to_be_bytes());
        assert_eq!(&a[24..], &[9; TOKEN_LEN]);
        let b = peer_addr(0, &"[2001:db8::1]:60014".parse().unwrap(), &[1; TOKEN_LEN]);
        assert_eq!(&b[6..8], &[0x20, 0x01]);
        assert_eq!(b.len(), 32);
    }

    #[test]
    fn answers_to_unverified_addresses_are_small() {
        // HELLO -> CHALLENGE, bad CREATE/JOIN -> REFUSED: never larger than the request.
        assert!(challenge(true, &[0; COOKIE_LEN]).len() <= HELLO_LEN);
        assert!(refused(Refuse::Cookie).len() <= HEADER_LEN + COOKIE_LEN + PROOF_LEN + 2);
        assert!(refused(Refuse::Version).len() <= HEADER_LEN + 1);
    }
}
