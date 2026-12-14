//! spk-verify - periksa tanda tangan ed25519 sebuah berkas.
//!
//!   spk-verify KUNCI_PUBLIK_HEX BERKAS BERKAS.sig
//!
//! Keluar 0 bila tanda tangan (64 byte, ed25519 murni / RFC 8032) cocok, 1 bila tidak,
//! 2 bila pemakaian, kunci atau berkas salah. Dipakai spk (INDEX) dan senja-update (manifest).
use ed25519_compact::{PublicKey, Signature};
use std::process::ExitCode;

#[derive(Debug, PartialEq)]
enum Fail {
    BadKey,
    SigLen,
    Invalid,
}

/// 64 digit hex pertama -> 32 byte kunci publik (sisa string diabaikan, seperti versi C)
fn parse_key(hex: &str) -> Result<[u8; 32], Fail> {
    let h = hex.as_bytes();
    if h.len() < 64 {
        return Err(Fail::BadKey);
    }
    let mut k = [0u8; 32];
    for (i, b) in k.iter_mut().enumerate() {
        let s = std::str::from_utf8(&h[2 * i..2 * i + 2]).map_err(|_| Fail::BadKey)?;
        *b = u8::from_str_radix(s, 16).map_err(|_| Fail::BadKey)?;
    }
    Ok(k)
}

fn verify(key: &[u8; 32], msg: &[u8], sig: &[u8]) -> Result<(), Fail> {
    let sig: [u8; 64] = sig.try_into().map_err(|_| Fail::SigLen)?;
    let pk = PublicKey::new(*key);
    pk.verify(msg, &Signature::new(sig)).map_err(|_| Fail::Invalid)
}

fn main() -> ExitCode {
    let a: Vec<String> = std::env::args().collect();
    if a.len() != 4 {
        eprintln!("pakai: spk-verify KUNCI_HEX BERKAS BERKAS.sig");
        return ExitCode::from(2);
    }
    let Ok(key) = parse_key(&a[1]) else {
        eprintln!("spk-verify: kunci publik tidak valid");
        return ExitCode::from(2);
    };
    // batas ukuran dari stat sebelum membaca: pesan <= 64 MiB, tanda tangan tepat 64 byte
    const MAKS_PESAN: u64 = 64 * 1024 * 1024;
    let ukuran = |p: &str| match std::fs::metadata(p) {
        Ok(m) => Ok(m.len()),
        Err(e) => {
            eprintln!("{p}: {e}");
            Err(ExitCode::from(2))
        }
    };
    let msg_len = match ukuran(&a[2]) {
        Ok(l) => l,
        Err(c) => return c,
    };
    if msg_len > MAKS_PESAN {
        eprintln!("spk-verify: berkas pesan {} terlalu besar ({msg_len} byte, maks {MAKS_PESAN} byte)", a[2]);
        return ExitCode::from(2);
    }
    let sig_len = match ukuran(&a[3]) {
        Ok(l) => l,
        Err(c) => return c,
    };
    if sig_len != 64 {
        eprintln!("spk-verify: tanda tangan {} harus tepat 64 byte (sekarang {sig_len} byte)", a[3]);
        return ExitCode::from(2);
    }
    let read = |p: &str| {
        std::fs::read(p).map_err(|e| {
            eprintln!("{p}: {e}");
            ExitCode::from(2)
        })
    };
    let (msg, sig) = match (read(&a[2]), read(&a[3])) {
        (Ok(m), Ok(s)) => (m, s),
        (Err(c), _) | (_, Err(c)) => return c,
    };
    match verify(&key, &msg, &sig) {
        Ok(()) => ExitCode::SUCCESS,
        Err(Fail::SigLen) => {
            eprintln!("spk-verify: tanda tangan harus 64 byte");
            ExitCode::from(1)
        }
        Err(_) => {
            eprintln!("spk-verify: TANDA TANGAN TIDAK VALID: {}", a[2]);
            ExitCode::from(1)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn unhex(s: &str) -> Vec<u8> {
        (0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap()).collect()
    }

    // RFC 8032 bagian 7.1, TEST 1 (pesan kosong)
    const PK: &str = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
    const SIG: &str = "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b";

    #[test]
    fn rfc8032_vector() {
        let k = parse_key(PK).unwrap();
        assert_eq!(verify(&k, b"", &unhex(SIG)), Ok(()));
    }

    #[test]
    fn tampering_is_rejected() {
        let k = parse_key(PK).unwrap();
        let sig = unhex(SIG);
        assert_eq!(verify(&k, b"x", &sig), Err(Fail::Invalid));
        for i in [0, 31, 32, 63] {
            let mut s = sig.clone();
            s[i] ^= 1;
            assert_eq!(verify(&k, b"", &s), Err(Fail::Invalid));
        }
        let mut k2 = k;
        k2[0] ^= 1;
        assert_eq!(verify(&k2, b"", &sig), Err(Fail::Invalid));
        assert_eq!(verify(&k, b"", &sig[..63]), Err(Fail::SigLen));
    }

    #[test]
    fn key_parsing() {
        assert_eq!(parse_key(&PK[..63]), Err(Fail::BadKey));
        assert_eq!(parse_key(&format!("zz{}", &PK[2..])), Err(Fail::BadKey));
        assert!(parse_key(&format!("{PK}\n")).is_ok()); // baris baru dari $(cat ...) tidak masalah
    }
}
