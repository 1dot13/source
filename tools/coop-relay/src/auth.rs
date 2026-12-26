//! Cookies (the address really sends from where it says) and the optional access key.
//!
//! Cookie = HMAC-SHA256(relay secret, minute || address)[..16]. The relay keeps no state for an address until it
//! returns a valid cookie; a cookie is valid in its minute and the next one.
//! Proof = HMAC-SHA256(access key, "J2R1 proof" || type || cookie || code)[..16], code = 6 zero bytes for CREATE.
//! The key itself never travels. Without an access key, the proof is ignored (games send zeros).

use std::net::SocketAddr;

use hmac::{Hmac, KeyInit, Mac};
use sha2::Sha256;

use crate::proto::{CODE_LEN, COOKIE_LEN, PROOF_LEN};

type HmacSha256 = Hmac<Sha256>;

const COOKIE_EPOCH_SECS: u64 = 60;
const PROOF_LABEL: &[u8] = b"J2R1 proof";

pub struct Auth {
    secret: [u8; 32],
    key: Option<Vec<u8>>,
}

fn mac(key: &[u8]) -> HmacSha256 {
    <HmacSha256 as KeyInit>::new_from_slice(key).expect("HMAC takes any key length")
}

fn cookie_mac(secret: &[u8], addr: &SocketAddr, epoch: u64) -> HmacSha256 {
    let mut m = mac(secret);
    m.update(&epoch.to_be_bytes());
    match addr {
        SocketAddr::V4(a) => {
            m.update(&[4]);
            m.update(&a.ip().octets());
        }
        SocketAddr::V6(a) => {
            m.update(&[6]);
            m.update(&a.ip().octets());
        }
    }
    m.update(&addr.port().to_be_bytes());
    m
}

impl Auth {
    pub fn new(secret: [u8; 32], key: Option<Vec<u8>>) -> Auth {
        Auth { secret, key }
    }

    pub fn key_needed(&self) -> bool {
        self.key.is_some()
    }

    pub fn cookie(&self, addr: &SocketAddr, unix_secs: u64) -> [u8; COOKIE_LEN] {
        let tag = cookie_mac(&self.secret, addr, unix_secs / COOKIE_EPOCH_SECS).finalize().into_bytes();
        tag[..COOKIE_LEN].try_into().unwrap()
    }

    /// Constant-time check against this minute's and the previous minute's cookie.
    pub fn cookie_ok(&self, addr: &SocketAddr, unix_secs: u64, cookie: &[u8]) -> bool {
        if cookie.len() != COOKIE_LEN {
            return false;
        }
        let epoch = unix_secs / COOKIE_EPOCH_SECS;
        let now_ok = cookie_mac(&self.secret, addr, epoch).verify_truncated_left(cookie).is_ok();
        let before_ok = cookie_mac(&self.secret, addr, epoch.wrapping_sub(1)).verify_truncated_left(cookie).is_ok();
        now_ok | before_ok
    }

    pub fn proof_ok(&self, kind: u8, cookie: &[u8], code: Option<&[u8; CODE_LEN]>, proof: &[u8]) -> bool {
        match &self.key {
            None => true,
            Some(_) if proof.len() != PROOF_LEN => false,
            Some(key) => proof_mac(key, kind, cookie, code).verify_truncated_left(proof).is_ok(),
        }
    }
}

fn proof_mac(key: &[u8], kind: u8, cookie: &[u8], code: Option<&[u8; CODE_LEN]>) -> HmacSha256 {
    let mut m = mac(key);
    m.update(PROOF_LABEL);
    m.update(&[kind]);
    m.update(cookie);
    m.update(code.unwrap_or(&[0; CODE_LEN]));
    m
}

/// What a game computes (tests only; the game's C++ code does the same).
#[cfg(test)]
pub fn proof(key: &[u8], kind: u8, cookie: &[u8], code: Option<&[u8; CODE_LEN]>) -> [u8; 16] {
    proof_mac(key, kind, cookie, code).finalize().into_bytes()[..16].try_into().unwrap()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::proto::{CREATE, JOIN};

    fn a(s: &str) -> SocketAddr {
        s.parse().unwrap()
    }

    #[test]
    fn hmac_sha256_rfc4231_case2() {
        let mut m = mac(b"Jefe");
        m.update(b"what do ya want for nothing?");
        let hex: String = m.finalize().into_bytes().iter().map(|b| format!("{b:02x}")).collect();
        assert_eq!(hex, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    }

    #[test]
    fn cookie_binds_address_and_time() {
        let auth = Auth::new([7; 32], None);
        let c = auth.cookie(&a("1.2.3.4:5000"), 6000);
        assert!(auth.cookie_ok(&a("1.2.3.4:5000"), 6000, &c));
        assert!(auth.cookie_ok(&a("1.2.3.4:5000"), 6059 + 60, &c)); // next minute
        assert!(!auth.cookie_ok(&a("1.2.3.4:5000"), 6000 + 120, &c)); // too old
        assert!(!auth.cookie_ok(&a("1.2.3.4:5001"), 6000, &c));
        assert!(!auth.cookie_ok(&a("1.2.3.5:5000"), 6000, &c));
        assert!(!auth.cookie_ok(&a("1.2.3.4:5000"), 6000, &c[..8]));
        let other = Auth::new([8; 32], None);
        assert!(!other.cookie_ok(&a("1.2.3.4:5000"), 6000, &c));
    }

    #[test]
    fn proof_needs_the_key() {
        let auth = Auth::new([7; 32], Some(b"secret key".to_vec()));
        let cookie = [3u8; 16];
        let p = proof(b"secret key", JOIN, &cookie, Some(b"ABCDEF"));
        assert!(auth.proof_ok(JOIN, &cookie, Some(b"ABCDEF"), &p));
        assert!(!auth.proof_ok(JOIN, &cookie, Some(b"ABCDEG"), &p));
        assert!(!auth.proof_ok(CREATE, &cookie, None, &p));
        assert!(!auth.proof_ok(JOIN, &[4u8; 16], Some(b"ABCDEF"), &p));
        let wrong = proof(b"secret kez", JOIN, &cookie, Some(b"ABCDEF"));
        assert!(!auth.proof_ok(JOIN, &cookie, Some(b"ABCDEF"), &wrong));
        assert!(!auth.proof_ok(JOIN, &cookie, Some(b"ABCDEF"), &[0; 16]));
        assert!(!auth.proof_ok(JOIN, &cookie, Some(b"ABCDEF"), &p[..8]));
        // No key: anything goes.
        assert!(Auth::new([7; 32], None).proof_ok(JOIN, &cookie, Some(b"ABCDEF"), &[0; 16]));
    }
}
