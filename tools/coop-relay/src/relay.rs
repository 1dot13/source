//! Relay state: rooms, peers, limits. No sockets here: `handle` takes one datagram and returns the datagrams to
//! send, so the tests drive it directly.

use std::collections::HashMap;
use std::net::{IpAddr, SocketAddr};
use std::time::{Duration, Instant};

use crate::auth::Auth;
use crate::proto::{
    self, CODE_ALPHABET, CODE_LEN, CREATE, Code, FLAG_DIRECT, JOIN, Msg, ParseError, Refuse, TOKEN_LEN,
};

pub struct Config {
    pub max_rooms: usize,
    /// Clients per room (the host not counted). A host may ask for fewer.
    pub max_clients: usize,
    /// Per joined address, forwarded DATA: packets and bytes per second (bursts up to 2 seconds' worth).
    pub peer_packets_per_sec: f64,
    pub peer_bytes_per_sec: f64,
    /// Per IP address, handshake messages (HELLO, CREATE, JOIN) per second, bursts up to `handshake_burst`.
    /// A failed CREATE/JOIN costs `FAIL_COST` messages.
    pub handshake_per_sec: f64,
    pub handshake_burst: f64,
    /// Most IP addresses with a handshake limit kept at once (unverified senders can be spoofed).
    pub max_handshake_ips: usize,
    /// A peer that sends nothing for this long is dropped; a host takes its room with it.
    pub idle_timeout: Duration,
    /// Test aid: code of the first room created.
    pub first_room_code: Option<Code>,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            max_rooms: 32,
            max_clients: 7,
            peer_packets_per_sec: 1000.0,
            peer_bytes_per_sec: 1_000_000.0,
            handshake_per_sec: 2.0,
            handshake_burst: 10.0,
            max_handshake_ips: 4096,
            idle_timeout: Duration::from_secs(30),
            first_room_code: None,
        }
    }
}

const FAIL_COST: f64 = 5.0;

struct Bucket {
    tokens: f64,
    last: Instant,
}

impl Bucket {
    fn new(burst: f64, now: Instant) -> Bucket {
        Bucket { tokens: burst, last: now }
    }

    fn refill(&mut self, now: Instant, rate: f64, burst: f64) {
        let secs = now.saturating_duration_since(self.last).as_secs_f64();
        self.tokens = (self.tokens + secs * rate).min(burst);
        self.last = now;
    }

    fn take(&mut self, now: Instant, rate: f64, burst: f64, cost: f64) -> bool {
        self.refill(now, rate, burst);
        if self.tokens >= cost {
            self.tokens -= cost;
            true
        } else {
            false
        }
    }
}

struct Peer {
    code: Code,
    id: u16, // 0 = host
    last_seen: Instant,
    packets: Bucket,
    bytes: Bucket,
}

struct Room {
    host: SocketAddr,
    host_direct: bool,
    clients: HashMap<u16, Client>,
    max_clients: usize,
    next_id: u16,
}

struct Client {
    addr: SocketAddr,
    /// Agreed to a direct connection (FLAG_DIRECT). Addresses are told only when host and client both agreed.
    direct: bool,
    /// Shared by host and this client; their probes carry it, so nobody else can take over the direct path.
    token: [u8; TOKEN_LEN],
}

/// Counters for the log; reset by `take_stats`.
#[derive(Default, Debug, Clone)]
pub struct Stats {
    pub forwarded: u64,
    pub forwarded_bytes: u64,
    pub dropped_junk: u64,
    pub dropped_rate: u64,
    pub dropped_unknown: u64,
    pub refused: u64,
}

pub struct Relay {
    cfg: Config,
    auth: Auth,
    random: RandomFn,
    peers: HashMap<SocketAddr, Peer>,
    rooms: HashMap<Code, Room>,
    handshake: HashMap<IpAddr, Bucket>,
    stats: Stats,
    /// Lines for the operator's log (room and peer changes only, never payloads).
    pub events: Vec<String>,
}

pub type Out = Vec<(SocketAddr, Vec<u8>)>;
/// Fills a buffer with random bytes (the system's in the relay, a fixed sequence in tests).
pub type RandomFn = Box<dyn FnMut(&mut [u8])>;

impl Relay {
    pub fn new(cfg: Config, auth: Auth, random: RandomFn) -> Relay {
        Relay {
            cfg,
            auth,
            random,
            peers: HashMap::new(),
            rooms: HashMap::new(),
            handshake: HashMap::new(),
            stats: Stats::default(),
            events: Vec::new(),
        }
    }

    pub fn rooms(&self) -> usize {
        self.rooms.len()
    }

    pub fn peers(&self) -> usize {
        self.peers.len()
    }

    pub fn take_stats(&mut self) -> Stats {
        std::mem::take(&mut self.stats)
    }

    /// One datagram from `from`. `unix_secs` is wall-clock time (for cookies), `now` monotonic time.
    pub fn handle(&mut self, from: SocketAddr, pkt: &[u8], now: Instant, unix_secs: u64, out: &mut Out) {
        let msg = match proto::parse(pkt) {
            Ok(m) => m,
            Err(ParseError::Version) => {
                // Only answer when the answer is not larger than the request.
                if pkt.len() >= proto::refused(Refuse::Version).len() && self.handshake_ok(from.ip(), now, 1.0) {
                    out.push((from, proto::refused(Refuse::Version)));
                }
                self.stats.dropped_junk += 1;
                return;
            }
            Err(ParseError::Junk) => {
                self.stats.dropped_junk += 1;
                return;
            }
        };

        match msg {
            Msg::Data { peer, payload } => self.forward(from, peer, payload, now, out),
            Msg::AddrRequest { peer } => self.addr_request(from, peer, now, out),
            Msg::Keepalive => {
                if let Some(p) = self.peers.get_mut(&from) {
                    p.last_seen = now;
                } else {
                    self.stats.dropped_unknown += 1;
                }
            }
            Msg::Leave => {
                if self.peers.contains_key(&from) {
                    self.remove_peer(from, "left", out);
                } else {
                    self.stats.dropped_unknown += 1;
                }
            }
            Msg::Hello => {
                if self.handshake_ok(from.ip(), now, 1.0) {
                    let cookie = self.auth.cookie(&from, unix_secs);
                    out.push((from, proto::challenge(self.auth.key_needed(), &cookie)));
                }
            }
            Msg::Create { cookie, proof, max_clients, flags } => {
                if !self.handshake_ok(from.ip(), now, 1.0) {
                    return;
                }
                if let Err(r) = self.create(from, cookie, proof, max_clients, flags, now, unix_secs, out) {
                    self.refuse(from, r, now, out);
                }
            }
            Msg::Join { cookie, proof, code, flags } => {
                if !self.handshake_ok(from.ip(), now, 1.0) {
                    return;
                }
                if let Err(r) = self.join(from, cookie, proof, code, flags, now, unix_secs, out) {
                    self.refuse(from, r, now, out);
                }
            }
        }
    }

    /// Drops idle peers and forgets handshake limits that are full again. Call about once a second.
    pub fn tick(&mut self, now: Instant, out: &mut Out) {
        let idle: Vec<SocketAddr> = self
            .peers
            .iter()
            .filter(|(_, p)| now.saturating_duration_since(p.last_seen) >= self.cfg.idle_timeout)
            .map(|(a, _)| *a)
            .collect();
        for addr in idle {
            // A host's removal may already have taken this client along.
            if self.peers.contains_key(&addr) {
                self.remove_peer(addr, "timed out", out);
            }
        }

        let (rate, burst) = (self.cfg.handshake_per_sec, self.cfg.handshake_burst);
        self.handshake.retain(|_, b| {
            b.refill(now, rate, burst);
            b.tokens < burst
        });
    }

    fn handshake_ok(&mut self, ip: IpAddr, now: Instant, cost: f64) -> bool {
        let (rate, burst) = (self.cfg.handshake_per_sec, self.cfg.handshake_burst);
        if !self.handshake.contains_key(&ip) && self.handshake.len() >= self.cfg.max_handshake_ips {
            // Table full (likely a flood from spoofed addresses): refuse new addresses until `tick` frees room.
            self.stats.dropped_rate += 1;
            return false;
        }
        let ok = self.handshake.entry(ip).or_insert_with(|| Bucket::new(burst, now)).take(now, rate, burst, cost);
        if !ok {
            self.stats.dropped_rate += 1;
        }
        ok
    }

    fn refuse(&mut self, to: SocketAddr, reason: Refuse, now: Instant, out: &mut Out) {
        self.stats.refused += 1;
        if reason != Refuse::Cookie {
            // Charge failed attempts extra (into debt), so room codes and keys can't be guessed quickly.
            let (rate, burst) = (self.cfg.handshake_per_sec, self.cfg.handshake_burst);
            if let Some(b) = self.handshake.get_mut(&to.ip()) {
                b.refill(now, rate, burst);
                b.tokens = (b.tokens - (FAIL_COST - 1.0)).max(-burst);
            }
        }
        out.push((to, proto::refused(reason)));
    }

    #[allow(clippy::too_many_arguments)]
    fn create(
        &mut self,
        from: SocketAddr,
        cookie: &[u8],
        proof: &[u8],
        max_clients: u8,
        flags: u8,
        now: Instant,
        unix_secs: u64,
        out: &mut Out,
    ) -> Result<(), Refuse> {
        if !self.auth.cookie_ok(&from, unix_secs, cookie) {
            return Err(Refuse::Cookie);
        }
        if !self.auth.proof_ok(CREATE, cookie, None, proof) {
            return Err(Refuse::Key);
        }
        if let Some(p) = self.peers.get(&from) {
            // CREATED was lost and the host asks again: same answer.
            if p.id == 0 {
                out.push((from, proto::created(&p.code)));
                return Ok(());
            }
            return Err(Refuse::Busy);
        }
        if self.rooms.len() >= self.cfg.max_rooms {
            return Err(Refuse::RelayFull);
        }

        let code = self.new_code();
        let max_clients = (max_clients as usize).clamp(1, self.cfg.max_clients);
        self.rooms.insert(
            code,
            Room {
                host: from,
                host_direct: flags & FLAG_DIRECT != 0,
                clients: HashMap::new(),
                max_clients,
                next_id: 1,
            },
        );
        self.add_peer(from, code, 0, now);
        self.events.push(format!("room {} created by {from}, up to {max_clients} clients", code_str(&code)));
        out.push((from, proto::created(&code)));
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn join(
        &mut self,
        from: SocketAddr,
        cookie: &[u8],
        proof: &[u8],
        code: Code,
        flags: u8,
        now: Instant,
        unix_secs: u64,
        out: &mut Out,
    ) -> Result<(), Refuse> {
        if !self.auth.cookie_ok(&from, unix_secs, cookie) {
            return Err(Refuse::Cookie);
        }
        if !self.auth.proof_ok(JOIN, cookie, Some(&code), proof) {
            return Err(Refuse::Key);
        }
        if let Some(p) = self.peers.get(&from) {
            // JOINED was lost and the client asks again: same answer.
            if p.code == code && p.id != 0 {
                let id = p.id;
                out.push((from, proto::joined(id)));
                self.send_addresses(&code, id, out);
                return Ok(());
            }
            return Err(Refuse::Busy);
        }
        let room = self.rooms.get_mut(&code).ok_or(Refuse::NoRoom)?;
        if room.clients.len() >= room.max_clients {
            return Err(Refuse::RoomFull);
        }

        // Ids are not reused while the room lives (a late packet for a left peer can't reach a new one).
        // After 65535 joins the room is full for good; the host makes a new one.
        if room.next_id == 0 {
            return Err(Refuse::RoomFull);
        }
        let id = room.next_id;
        room.next_id = room.next_id.wrapping_add(1);
        let mut token = [0u8; TOKEN_LEN];
        (self.random)(&mut token);
        let direct = flags & FLAG_DIRECT != 0;
        room.clients.insert(id, Client { addr: from, direct, token });
        self.add_peer(from, code, id, now);
        let note = if direct { ", direct allowed" } else { "" };
        self.events.push(format!("room {}: peer {id} joined from {from}{note}", code_str(&code)));
        out.push((from, proto::joined(id)));
        self.send_addresses(&code, id, out);
        Ok(())
    }

    /// Tells host and client each other's address and their shared token, if both agreed to it.
    fn send_addresses(&self, code: &Code, id: u16, out: &mut Out) {
        let Some(room) = self.rooms.get(code) else {
            return;
        };
        let Some(c) = room.clients.get(&id) else {
            return;
        };
        if room.host_direct && c.direct {
            out.push((room.host, proto::peer_addr(id, &c.addr, &c.token)));
            out.push((c.addr, proto::peer_addr(0, &room.host, &c.token)));
        }
    }

    /// A game missed PEER_ADDR (or tries again after a failed direct connection): send it to both sides again.
    fn addr_request(&mut self, from: SocketAddr, peer: u16, now: Instant, out: &mut Out) {
        let pps = self.cfg.peer_packets_per_sec;
        let Some(p) = self.peers.get_mut(&from) else {
            self.stats.dropped_unknown += 1;
            return;
        };
        p.last_seen = now;
        if !p.packets.take(now, pps, pps * 2.0, 1.0) {
            self.stats.dropped_rate += 1;
            return;
        }
        // A host names the client; a client can only ask about itself and the host.
        let (code, id) = (p.code, if p.id == 0 { peer } else { p.id });
        self.send_addresses(&code, id, out);
    }

    fn add_peer(&mut self, addr: SocketAddr, code: Code, id: u16, now: Instant) {
        let peer = Peer {
            code,
            id,
            last_seen: now,
            packets: Bucket::new(self.cfg.peer_packets_per_sec * 2.0, now),
            bytes: Bucket::new(self.cfg.peer_bytes_per_sec * 2.0, now),
        };
        self.peers.insert(addr, peer);
    }

    fn forward(&mut self, from: SocketAddr, to_peer: u16, payload: &[u8], now: Instant, out: &mut Out) {
        let (pps, bps) = (self.cfg.peer_packets_per_sec, self.cfg.peer_bytes_per_sec);
        let Some(p) = self.peers.get_mut(&from) else {
            self.stats.dropped_unknown += 1;
            return;
        };
        p.last_seen = now;
        if !p.packets.take(now, pps, pps * 2.0, 1.0) || !p.bytes.take(now, bps, bps * 2.0, payload.len() as f64) {
            self.stats.dropped_rate += 1;
            return;
        }
        let Some(room) = self.rooms.get(&p.code) else {
            return;
        };

        let target = if p.id == 0 {
            // Host to one client.
            match room.clients.get(&to_peer) {
                Some(c) => (c.addr, proto::data(0, payload)),
                None => {
                    self.stats.dropped_unknown += 1;
                    return;
                }
            }
        } else {
            // Client to the host, tagged with the client's id. Clients can't address each other.
            (room.host, proto::data(p.id, payload))
        };
        self.stats.forwarded += 1;
        self.stats.forwarded_bytes += payload.len() as u64;
        out.push(target);
    }

    fn remove_peer(&mut self, addr: SocketAddr, why: &str, out: &mut Out) {
        let Some(p) = self.peers.remove(&addr) else {
            return;
        };
        let code = code_str(&p.code);
        if p.id == 0 {
            if let Some(room) = self.rooms.remove(&p.code) {
                for (_, c) in room.clients {
                    self.peers.remove(&c.addr);
                    out.push((c.addr, proto::room_closed()));
                }
            }
            self.events.push(format!("room {code} closed: host {addr} {why}"));
        } else {
            if let Some(room) = self.rooms.get_mut(&p.code) {
                room.clients.remove(&p.id);
                out.push((room.host, proto::peer_left(p.id)));
            }
            self.events.push(format!("room {code}: peer {} {why}", p.id));
        }
    }

    fn new_code(&mut self) -> Code {
        if let Some(code) = self.cfg.first_room_code.take()
            && !self.rooms.contains_key(&code)
        {
            return code;
        }
        loop {
            let mut code = [0u8; CODE_LEN];
            (self.random)(&mut code);
            for b in code.iter_mut() {
                *b = CODE_ALPHABET[(*b as usize) % CODE_ALPHABET.len()]; // 256 % 32 == 0: no bias
            }
            if !self.rooms.contains_key(&code) {
                return code;
            }
        }
    }
}

pub fn code_str(code: &Code) -> String {
    String::from_utf8_lossy(code).into_owned()
}

/// Checks a room code given by the operator (test aid).
pub fn parse_code(s: &str) -> Option<Code> {
    let s = s.to_ascii_uppercase();
    let code: Code = s.as_bytes().try_into().ok()?;
    code.iter().all(|c| CODE_ALPHABET.contains(c)).then_some(code)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::auth;
    use crate::proto::client;
    use crate::proto::{CHALLENGE, CREATED, JOINED, PEER_LEFT, REFUSED, ROOM_CLOSED};

    const T0: u64 = 1_800_000_000;

    fn a(s: &str) -> SocketAddr {
        s.parse().unwrap()
    }

    struct T {
        r: Relay,
        now: Instant,
        out: Out,
        key: Option<Vec<u8>>,
        /// CREATE / JOIN flags the helpers send.
        flags: u8,
    }

    impl T {
        fn new(cfg: Config, key: Option<&[u8]>) -> T {
            let mut n = 0u8;
            let random = Box::new(move |buf: &mut [u8]| {
                for b in buf.iter_mut() {
                    n = n.wrapping_add(37);
                    *b = n;
                }
            });
            T {
                r: Relay::new(cfg, Auth::new([9; 32], key.map(|k| k.to_vec())), random),
                now: Instant::now(),
                out: Vec::new(),
                key: key.map(|k| k.to_vec()),
                flags: 0,
            }
        }

        fn send(&mut self, from: &str, pkt: &[u8]) -> Out {
            self.out.clear();
            self.r.handle(a(from), pkt, self.now, T0, &mut self.out);
            std::mem::take(&mut self.out)
        }

        fn cookie(&mut self, from: &str) -> Vec<u8> {
            let o = self.send(from, &client::hello());
            assert_eq!(o.len(), 1);
            assert_eq!(o[0].1[3], CHALLENGE);
            o[0].1[5..21].to_vec()
        }

        fn proof(&self, kind: u8, cookie: &[u8], code: Option<&Code>) -> [u8; 16] {
            match &self.key {
                Some(k) => auth::proof(k, kind, cookie, code),
                None => [0; 16],
            }
        }

        fn create(&mut self, from: &str) -> Code {
            let c = self.cookie(from);
            let p = self.proof(CREATE, &c, None);
            let o = self.send(from, &client::create(&c, &p, 7, self.flags));
            assert_eq!(o.len(), 1, "{o:?}");
            assert_eq!(o[0].1[3], CREATED);
            o[0].1[4..10].try_into().unwrap()
        }

        fn join(&mut self, from: &str, code: &Code) -> Out {
            let c = self.cookie(from);
            let p = self.proof(JOIN, &c, Some(code));
            self.send(from, &client::join(&c, &p, code, self.flags))
        }

        fn tick(&mut self, secs: u64) -> Out {
            self.now += Duration::from_secs(secs);
            let mut out = Vec::new();
            self.r.tick(self.now, &mut out);
            out
        }
    }

    fn refused(o: &Out) -> Option<u8> {
        (o.len() == 1 && o[0].1[3] == REFUSED).then(|| o[0].1[4])
    }

    #[test]
    fn create_join_and_forward() {
        let mut t = T::new(Config::default(), None);
        let code = t.create("10.0.0.1:1000");
        let o = t.join("10.0.0.2:2000", &code);
        assert_eq!(o, vec![(a("10.0.0.2:2000"), proto::joined(1))]);
        let o = t.join("10.0.0.3:3000", &code);
        assert_eq!(o, vec![(a("10.0.0.3:3000"), proto::joined(2))]);

        // Client -> host, tagged with the client's id; the client's own peer field is ignored.
        let o = t.send("10.0.0.2:2000", &proto::data(0, b"enet1"));
        assert_eq!(o, vec![(a("10.0.0.1:1000"), proto::data(1, b"enet1"))]);
        let o = t.send("10.0.0.3:3000", &proto::data(1, b"enet2"));
        assert_eq!(o, vec![(a("10.0.0.1:1000"), proto::data(2, b"enet2"))]);
        // Host -> one client.
        let o = t.send("10.0.0.1:1000", &proto::data(2, b"back"));
        assert_eq!(o, vec![(a("10.0.0.3:3000"), proto::data(0, b"back"))]);
        // Host -> unknown client id: dropped.
        assert!(t.send("10.0.0.1:1000", &proto::data(9, b"x")).is_empty());
        // Stranger: dropped.
        assert!(t.send("10.0.0.9:9", &proto::data(0, b"x")).is_empty());
        assert_eq!(t.r.take_stats().forwarded, 3);
    }

    #[test]
    fn lost_answers_are_repeated() {
        let mut t = T::new(Config::default(), None);
        let code = t.create("10.0.0.1:1000");
        assert_eq!(t.create("10.0.0.1:1000"), code);
        assert_eq!(t.join("10.0.0.2:2000", &code), vec![(a("10.0.0.2:2000"), proto::joined(1))]);
        assert_eq!(t.join("10.0.0.2:2000", &code), vec![(a("10.0.0.2:2000"), proto::joined(1))]);
        assert_eq!(t.r.peers(), 2);
        // A host can't join, a client can't create.
        assert_eq!(refused(&t.join("10.0.0.1:1000", &code)), Some(Refuse::Busy as u8));
    }

    #[test]
    fn refusals() {
        let mut t = T::new(Config { max_clients: 1, max_rooms: 1, ..Config::default() }, None);
        let code = t.create("10.0.0.1:1000");
        assert_eq!(refused(&t.join("10.0.0.2:2000", b"ZZZZZZ")), Some(Refuse::NoRoom as u8));
        t.join("10.0.0.3:3000", &code);
        assert_eq!(refused(&t.join("10.0.0.4:4000", &code)), Some(Refuse::RoomFull as u8));
        let c = t.cookie("10.0.0.5:5000");
        assert_eq!(
            refused(&t.send("10.0.0.5:5000", &client::create(&c, &[0; 16], 7, 0))),
            Some(Refuse::RelayFull as u8)
        );
        // Cookie of another address.
        let c = t.cookie("10.0.0.6:6000");
        assert_eq!(refused(&t.send("10.0.0.7:7000", &client::create(&c, &[0; 16], 7, 0))), Some(Refuse::Cookie as u8));
        // Other protocol version: refused only when the answer is not larger than the request.
        assert_eq!(refused(&t.send("10.0.0.8:8000", b"J2\x09\x01\x00")), Some(Refuse::Version as u8));
        assert!(t.send("10.0.0.8:8000", b"J2\x09\x01").is_empty());
    }

    #[test]
    fn access_key() {
        let mut t = T::new(Config::default(), Some(b"friends only"));
        let o = t.send("10.0.0.1:1000", &client::hello());
        assert_eq!(o[0].1[4], proto::FLAG_KEY_NEEDED);
        let code = t.create("10.0.0.1:1000");
        assert_eq!(t.join("10.0.0.2:2000", &code), vec![(a("10.0.0.2:2000"), proto::joined(1))]);

        // Wrong key, and a right proof replayed from another address.
        let c = t.cookie("10.0.0.3:3000");
        let wrong = auth::proof(b"friends onlY", JOIN, &c, Some(&code));
        assert_eq!(refused(&t.send("10.0.0.3:3000", &client::join(&c, &wrong, &code, 0))), Some(Refuse::Key as u8));
        let right = auth::proof(b"friends only", JOIN, &c, Some(&code));
        assert_eq!(refused(&t.send("10.0.0.4:4000", &client::join(&c, &right, &code, 0))), Some(Refuse::Cookie as u8));
        let c = t.cookie("10.0.0.5:5000");
        assert_eq!(refused(&t.send("10.0.0.5:5000", &client::create(&c, &[0; 16], 7, 0))), Some(Refuse::Key as u8));
    }

    #[test]
    fn leave_and_timeouts() {
        let mut t = T::new(Config::default(), None);
        let code = t.create("10.0.0.1:1000");
        t.join("10.0.0.2:2000", &code);
        t.join("10.0.0.3:3000", &code);

        // A client leaves: the host hears of it.
        let o = t.send("10.0.0.2:2000", &client::simple(proto::LEAVE));
        assert_eq!(o, vec![(a("10.0.0.1:1000"), proto::peer_left(1))]);

        // The other client goes quiet; the host keeps sending keepalives.
        t.tick(20);
        t.send("10.0.0.1:1000", &client::simple(proto::KEEPALIVE));
        let o = t.tick(15);
        assert_eq!(o.len(), 1);
        assert_eq!((o[0].0, o[0].1[3]), (a("10.0.0.1:1000"), PEER_LEFT));
        assert_eq!(t.r.peers(), 1);

        // A new client, then the host leaves: the client is told and removed.
        let o = t.join("10.0.0.4:4000", &code);
        assert_eq!(o, vec![(a("10.0.0.4:4000"), proto::joined(3))]);
        let o = t.send("10.0.0.1:1000", &client::simple(proto::LEAVE));
        assert_eq!(o, vec![(a("10.0.0.4:4000"), vec![b'J', b'2', 1, ROOM_CLOSED])]);
        assert_eq!((t.r.rooms(), t.r.peers()), (0, 0));
        assert!(t.send("10.0.0.4:4000", &proto::data(0, b"x")).is_empty());
    }

    #[test]
    fn host_timeout_closes_room() {
        let mut t = T::new(Config::default(), None);
        let code = t.create("10.0.0.1:1000");
        t.join("10.0.0.2:2000", &code);
        t.tick(20);
        t.send("10.0.0.2:2000", &client::simple(proto::KEEPALIVE));
        let o = t.tick(15);
        assert_eq!(o, vec![(a("10.0.0.2:2000"), proto::room_closed())]);
        assert_eq!((t.r.rooms(), t.r.peers()), (0, 0));
    }

    #[test]
    fn handshake_rate_limit() {
        let mut t = T::new(Config::default(), None);
        // Burst of 10, then nothing until the bucket refills (2 per second).
        for _ in 0..10 {
            assert_eq!(t.send("10.0.0.1:1000", &client::hello()).len(), 1);
        }
        assert!(t.send("10.0.0.1:1000", &client::hello()).is_empty());
        // Same IP, other port: same limit.
        assert!(t.send("10.0.0.1:1001", &client::hello()).is_empty());
        t.tick(1);
        assert_eq!(t.send("10.0.0.1:1000", &client::hello()).len(), 1);

        // Guessing room codes is slow: each failed JOIN costs FAIL_COST.
        let mut t = T::new(Config::default(), None);
        let mut refusals = 0;
        for _ in 0..10 {
            let c = t.send("10.0.0.2:2000", &client::hello());
            if c.is_empty() {
                break;
            }
            let o = t.send("10.0.0.2:2000", &client::join(&c[0].1[5..21], &[0; 16], b"ZZZZZZ", 0));
            if refused(&o).is_some() {
                refusals += 1;
            }
        }
        assert!(refusals <= 2, "{refusals}");
    }

    #[test]
    fn handshake_table_is_bounded() {
        let mut t = T::new(Config { max_handshake_ips: 2, ..Config::default() }, None);
        assert_eq!(t.send("10.0.0.1:1", &client::hello()).len(), 1);
        assert_eq!(t.send("10.0.0.2:1", &client::hello()).len(), 1);
        assert!(t.send("10.0.0.3:1", &client::hello()).is_empty());
        t.tick(10); // both buckets full again: forgotten
        assert_eq!(t.send("10.0.0.3:1", &client::hello()).len(), 1);
    }

    #[test]
    fn data_rate_limit() {
        let mut t = T::new(Config { peer_packets_per_sec: 5.0, ..Config::default() }, None);
        let code = t.create("10.0.0.1:1000");
        t.join("10.0.0.2:2000", &code);
        let sent = (0..20).filter(|_| !t.send("10.0.0.2:2000", &proto::data(0, b"x")).is_empty()).count();
        assert_eq!(sent, 10); // burst = 2 seconds' worth
    }

    #[test]
    fn codes() {
        let mut t = T::new(Config { first_room_code: parse_code("test22"), ..Config::default() }, None);
        assert_eq!(&t.create("10.0.0.1:1000"), b"TEST22");
        let c = t.create("10.0.0.2:1000");
        assert!(c.iter().all(|b| CODE_ALPHABET.contains(b)));
        assert_eq!(parse_code("TEST0O"), None);
        assert_eq!(parse_code("ABC"), None);
        // Lower-case JOIN codes work.
        let o = t.join("10.0.0.3:1000", b"test22");
        assert_eq!(o, vec![(a("10.0.0.3:1000"), proto::joined(1))]);
        assert_eq!(o[0].1[3], JOINED);
    }

    fn addr_of(pkt: &[u8]) -> (u16, SocketAddr, Vec<u8>) {
        assert_eq!(pkt[3], proto::PEER_ADDR);
        let ip: [u8; 16] = pkt[6..22].try_into().unwrap();
        let ip = std::net::Ipv6Addr::from(ip);
        let ip = ip.to_ipv4_mapped().map(IpAddr::V4).unwrap_or(IpAddr::V6(ip));
        let port = u16::from_be_bytes([pkt[22], pkt[23]]);
        (u16::from_be_bytes([pkt[4], pkt[5]]), SocketAddr::new(ip, port), pkt[24..].to_vec())
    }

    #[test]
    fn direct_addresses_only_when_both_agree() {
        let mut t = T::new(Config::default(), None);
        t.flags = FLAG_DIRECT;
        let code = t.create("10.0.0.1:1000");
        let o = t.join("10.0.0.2:2000", &code);
        assert_eq!(o.len(), 3, "{o:?}");
        assert_eq!(o[0], (a("10.0.0.2:2000"), proto::joined(1)));
        // Host learns client 1's address, the client the host's; both get the same token.
        assert_eq!(o[1].0, a("10.0.0.1:1000"));
        let (peer, addr, token_h) = addr_of(&o[1].1);
        assert_eq!((peer, addr), (1, a("10.0.0.2:2000")));
        assert_eq!(o[2].0, a("10.0.0.2:2000"));
        let (peer, addr, token_c) = addr_of(&o[2].1);
        assert_eq!((peer, addr), (0, a("10.0.0.1:1000")));
        assert_eq!(token_h, token_c);

        // A lost PEER_ADDR: either side asks again. A client can't ask about another client.
        let o = t.send("10.0.0.2:2000", &client::addr_request(0));
        assert_eq!(o.len(), 2);
        let o = t.send("10.0.0.1:1000", &client::addr_request(1));
        assert_eq!(o.len(), 2);
        assert!(t.send("10.0.0.1:1000", &client::addr_request(7)).is_empty());
        assert!(t.send("10.0.0.9:9", &client::addr_request(1)).is_empty());
        let o = t.join("10.0.0.3:3000", &code);
        assert_eq!(o.len(), 3);
        let o = t.send("10.0.0.3:3000", &client::addr_request(1));
        assert!(o.iter().all(|(to, _)| *to != a("10.0.0.2:2000")), "{o:?}");
        let (_, _, token_3) = addr_of(&o[0].1);
        assert_ne!(token_3, token_h);

        // Client without the flag: no addresses either way.
        t.flags = 0;
        let o = t.join("10.0.0.4:4000", &code);
        assert_eq!(o.len(), 1);
        assert!(t.send("10.0.0.4:4000", &client::addr_request(0)).is_empty());
    }

    #[test]
    fn no_direct_addresses_without_the_host_agreeing() {
        let mut t = T::new(Config::default(), None);
        let code = t.create("10.0.0.1:1000");
        t.flags = FLAG_DIRECT;
        assert_eq!(t.join("10.0.0.2:2000", &code).len(), 1);
        assert!(t.send("10.0.0.2:2000", &client::addr_request(0)).is_empty());
    }
}
