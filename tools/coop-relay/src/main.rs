//! coop-relay: forwards JA2 co-op traffic between a host and its clients, so nobody has to open a port.
//! One UDP socket, one thread. See README.md (running it) and PROTOCOL.md (wire format).

mod auth;
mod proto;
mod relay;

use std::net::{SocketAddr, UdpSocket};
use std::process::ExitCode;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use relay::{Config, Relay};

const DEFAULT_BIND: &str = "0.0.0.0:60014";
const STATS_INTERVAL: Duration = Duration::from_secs(60);

const USAGE: &str = "\
coop-relay: relay server for the JA2 1.13 campaign co-op.

Usage: coop-relay [options]
  --bind ADDR:PORT          address to listen on (default 0.0.0.0:60014; [::]:60014 for IPv6 too)
  --key-file PATH           access key: players need the same key (COOP_RELAY_KEY). File holds the key
                            on its first line, at least 16 characters. Without it, anyone may use the relay.
  --max-rooms N             most games at once (default 32)
  --max-clients N           most clients per game, host not counted (default 7)
  --peer-packets N          packets per second one player may send (default 1000)
  --peer-bytes N            bytes per second one player may send (default 1000000)
  --idle-timeout SECS       drop a player that sends nothing for this long (default 30)
  --first-room-code CODE    test aid: code of the first room (6 characters A-Z, 2-9 without I, O)
  --help, --version";

fn log(line: &str) {
    eprintln!("{} {line}", utc_now());
}

/// "2026-12-11 14:03:07Z" without a date library.
fn utc_now() -> String {
    let secs = SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
    let (days, rem) = (secs / 86400, secs % 86400);
    // Days to civil date (Howard Hinnant's algorithm).
    let z = days as i64 + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + i64::from(m <= 2);
    format!("{y:04}-{m:02}-{d:02} {:02}:{:02}:{:02}Z", rem / 3600, rem / 60 % 60, rem % 60)
}

struct Args {
    bind: SocketAddr,
    key: Option<Vec<u8>>,
    cfg: Config,
}

fn parse_args() -> Result<Option<Args>, String> {
    let mut bind: SocketAddr = DEFAULT_BIND.parse().unwrap();
    let mut key = None;
    let mut cfg = Config::default();
    let mut it = std::env::args().skip(1);

    fn num<T: std::str::FromStr>(opt: &str, v: Option<String>) -> Result<T, String> {
        v.as_deref().and_then(|s| s.parse().ok()).ok_or(format!("{opt} needs a number"))
    }

    while let Some(opt) = it.next() {
        match opt.as_str() {
            "--help" | "-h" => {
                println!("{USAGE}");
                return Ok(None);
            }
            "--version" => {
                println!("coop-relay {} (protocol {})", env!("CARGO_PKG_VERSION"), proto::VERSION);
                return Ok(None);
            }
            "--bind" => {
                bind = it.next().and_then(|s| s.parse().ok()).ok_or("--bind needs ADDR:PORT")?;
            }
            "--key-file" => {
                let path = it.next().ok_or("--key-file needs a path")?;
                let text = std::fs::read_to_string(&path).map_err(|e| format!("{path}: {e}"))?;
                let k = text.lines().next().unwrap_or("").trim().as_bytes().to_vec();
                if k.len() < 16 {
                    return Err(format!("{path}: the key must be at least 16 characters"));
                }
                key = Some(k);
            }
            "--max-rooms" => cfg.max_rooms = num(&opt, it.next())?,
            "--max-clients" => cfg.max_clients = num(&opt, it.next())?,
            "--peer-packets" => cfg.peer_packets_per_sec = num(&opt, it.next())?,
            "--peer-bytes" => cfg.peer_bytes_per_sec = num(&opt, it.next())?,
            "--idle-timeout" => cfg.idle_timeout = Duration::from_secs(num(&opt, it.next())?),
            "--first-room-code" => {
                let s = it.next().unwrap_or_default();
                cfg.first_room_code = Some(relay::parse_code(&s).ok_or(format!("bad room code '{s}'"))?);
            }
            _ => return Err(format!("unknown option '{opt}' (see --help)")),
        }
    }
    if cfg.max_rooms == 0 || cfg.max_clients == 0 || cfg.max_clients > 255 {
        return Err("--max-rooms must be at least 1, --max-clients 1 to 255".into());
    }
    Ok(Some(Args { bind, key, cfg }))
}

fn main() -> ExitCode {
    let args = match parse_args() {
        Ok(Some(a)) => a,
        Ok(None) => return ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("coop-relay: {e}");
            return ExitCode::from(2);
        }
    };

    let mut secret = [0u8; 32];
    if let Err(e) = getrandom::fill(&mut secret) {
        eprintln!("coop-relay: no random numbers from the system: {e}");
        return ExitCode::FAILURE;
    }
    let random = Box::new(|buf: &mut [u8]| getrandom::fill(buf).expect("system random numbers"));

    let socket = match UdpSocket::bind(args.bind) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("coop-relay: cannot listen on {}: {e}", args.bind);
            return ExitCode::FAILURE;
        }
    };
    socket.set_read_timeout(Some(Duration::from_millis(500))).expect("read timeout");

    log(&format!(
        "coop-relay {} listening on {}, protocol {}, access key {}, up to {} rooms of {} clients",
        env!("CARGO_PKG_VERSION"),
        socket.local_addr().map(|a| a.to_string()).unwrap_or_default(),
        proto::VERSION,
        if args.key.is_some() { "on" } else { "off" },
        args.cfg.max_rooms,
        args.cfg.max_clients
    ));

    let mut relay = Relay::new(args.cfg, auth::Auth::new(secret, args.key), random);
    let mut buf = [0u8; 2048];
    let mut out = Vec::new();
    let mut last_tick = Instant::now();
    let mut last_stats = Instant::now();
    let mut recv_errors = 0u64;

    loop {
        match socket.recv_from(&mut buf) {
            Ok((n, from)) => {
                let unix = SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
                // A datagram larger than the buffer arrives cut; parse() refuses it by its size limits.
                relay.handle(from, &buf[..n], Instant::now(), unix, &mut out);
            }
            Err(e) if matches!(e.kind(), std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut) => {}
            // ICMP "port unreachable" from an earlier send shows up here on some systems: not fatal.
            // Logged once per minute at most, so nobody can flood the log.
            Err(e) => {
                if recv_errors == 0 {
                    log(&format!("receive error: {e}"));
                }
                recv_errors += 1;
            }
        }

        let now = Instant::now();
        if now.duration_since(last_tick) >= Duration::from_secs(1) {
            relay.tick(now, &mut out);
            last_tick = now;
        }

        for (to, data) in out.drain(..) {
            // Send errors (unreachable peer, full buffer) only lose this datagram; ENet resends what matters.
            let _ = socket.send_to(&data, to);
        }
        for e in relay.events.drain(..) {
            log(&e);
        }

        if now.duration_since(last_stats) >= STATS_INTERVAL {
            let s = relay.take_stats();
            if s.forwarded + s.dropped_junk + s.dropped_rate + s.dropped_unknown + s.refused > 0 {
                log(&format!(
                    "{} rooms, {} players; last minute: forwarded {} ({} bytes), refused {}, dropped: \
                     rate {}, unknown sender {}, malformed {}",
                    relay.rooms(),
                    relay.peers(),
                    s.forwarded,
                    s.forwarded_bytes,
                    s.refused,
                    s.dropped_rate,
                    s.dropped_unknown,
                    s.dropped_junk
                ));
            }
            if recv_errors > 1 {
                log(&format!("{recv_errors} receive errors in the last minute"));
            }
            recv_errors = 0;
            last_stats = now;
        }
    }
}
