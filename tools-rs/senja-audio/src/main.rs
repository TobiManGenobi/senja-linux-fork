//! senja-audio - atur suara tanpa alsa-lib
//!
//!   senja-audio              status (kartu, volume)
//!   senja-audio 60 | +5 | -5 atur volume (persen)
//!   senja-audio mute | unmute | toggle
//!   senja-audio test         bunyikan nada uji
//!   senja-audio click        bunyi klik singkat (umpan balik tombol volume)
//!   senja-audio init [VOL]   saat boot: nyalakan keluaran, volume awal, /etc/asound.conf
use senja_mixer::alsa::{self, ioctl, zeroed};
use std::fs::{File, OpenOptions};
use std::os::fd::{AsRawFd, RawFd};
use std::os::unix::fs::OpenOptionsExt;
use std::process::ExitCode;

// ---- PCM mentah (ioctl SNDRV_PCM_*) ------------------------------------------------
fn set_mask(p: &mut alsa::HwParams, n: usize, bit: u32) {
    let m = &mut p.masks[n - alsa::MASK_FIRST];
    m.bits = [0; 8];
    m.bits[(bit >> 5) as usize] |= 1 << (bit & 31);
}

fn set_int(p: &mut alsa::HwParams, n: usize, v: u32) {
    let i = &mut p.intervals[n - alsa::INTERVAL_FIRST];
    i.min = v;
    i.max = v;
    i.flags |= alsa::INTERVAL_INTEGER;
}

/// buka keluaran kartu: stereo S16_LE 48 kHz (atau 44,1 kHz), periode 1024 bingkai
fn pcm_open(card: i32) -> Option<(File, u32, usize)> {
    let f = OpenOptions::new()
        .read(true)
        .write(true)
        .custom_flags(libc::O_NONBLOCK)
        .open(format!("/dev/snd/pcmC{card}D0p"))
        .ok()?;
    let fd = f.as_raw_fd();
    unsafe { libc::fcntl(fd, libc::F_SETFL, 0) }; // tulis secara blocking
    for rate in [48000u32, 44100] {
        let mut p: alsa::HwParams = zeroed();
        for m in &mut p.masks[..=alsa::MASK_LAST - alsa::MASK_FIRST] {
            m.bits = [!0; 8];
        }
        for i in &mut p.intervals[..=alsa::INTERVAL_LAST - alsa::INTERVAL_FIRST] {
            i.min = 0;
            i.max = !0;
        }
        p.rmask = !0;
        p.cmask = 0;
        p.info = !0;
        set_mask(&mut p, alsa::PARAM_ACCESS, alsa::ACCESS_RW_INTERLEAVED);
        set_mask(&mut p, alsa::PARAM_FORMAT, alsa::FORMAT_S16_LE);
        set_mask(&mut p, alsa::PARAM_SUBFORMAT, alsa::SUBFORMAT_STD);
        set_int(&mut p, alsa::PARAM_SAMPLE_BITS, 16);
        set_int(&mut p, alsa::PARAM_FRAME_BITS, 32);
        set_int(&mut p, alsa::PARAM_CHANNELS, 2);
        set_int(&mut p, alsa::PARAM_RATE, rate);
        set_int(&mut p, alsa::PARAM_PERIOD_SIZE, 1024);
        set_int(&mut p, alsa::PARAM_PERIODS, 4);
        if ioctl(fd, alsa::PCM_HW_PARAMS, &mut p).is_ok() {
            let mut sw: alsa::SwParams = zeroed();
            sw.tstamp_mode = 0;
            sw.period_step = 1;
            sw.avail_min = 1024;
            sw.start_threshold = 1024;
            sw.stop_threshold = 4096;
            sw.boundary = 4096;
            while sw.boundary * 2 <= 0x7fff_ffff - 4096 {
                sw.boundary *= 2;
            }
            let _ = ioctl(fd, alsa::PCM_SW_PARAMS, &mut sw);
            if ioctl(fd, alsa::PCM_PREPARE, std::ptr::null_mut::<u8>()).is_err() {
                return None;
            }
            return Some((f, rate, 1024));
        }
    }
    None
}

/// tulis bingkai stereo (2 sampel per bingkai); pulih dari underrun
fn pcm_write(fd: RawFd, buf: &[i16]) -> bool {
    let mut off = 0;
    while off < buf.len() {
        let mut x = alsa::XferI { result: 0, buf: buf[off..].as_ptr() as *mut _, frames: ((buf.len() - off) / 2) as u64 };
        match ioctl(fd, alsa::PCM_WRITEI_FRAMES, &mut x) {
            Err(libc::EPIPE) => {
                let _ = ioctl(fd, alsa::PCM_PREPARE, std::ptr::null_mut::<u8>());
            }
            Err(libc::EINTR) => {}
            Err(_) => return false,
            Ok(()) => off += x.result.max(0) as usize * 2,
        }
    }
    true
}

/// satu nada sebagai sampel stereo; amplop halus agar tidak "klik"
fn tone(rate: u32, freq: f32, ms: f32, amp: f32) -> Vec<i16> {
    let len = (rate as f32 * ms / 1000.0) as u32;
    let fade = rate / 200;
    let rel = (len / 2).min(fade * 6); // lepas (fade-out)
    let mut b = Vec::with_capacity(len as usize * 2);
    for i in 0..len {
        let mut env = 1.0;
        if i < fade {
            env = i as f32 / fade as f32;
        }
        if i > len - rel {
            env = (len - i) as f32 / rel as f32;
        }
        let s = if freq > 0.0 { (2.0 * std::f32::consts::PI * freq * i as f32 / rate as f32).sin() * amp * env } else { 0.0 };
        let v = (s * 32767.0) as i16;
        b.extend_from_slice(&[v, v]);
    }
    b
}

/// nada: daftar (frekuensi, durasi ms)
fn play(notes: &[(f32, f32)], amp: f32) -> u8 {
    let Some(card) = senja_mixer::open() else {
        eprintln!("senja-audio: tidak ada kartu suara");
        return 1;
    };
    let Some((f, rate, period)) = pcm_open(card) else {
        eprintln!("senja-audio: perangkat suara sibuk atau tidak mendukung format");
        return 1;
    };
    let fd = f.as_raw_fd();
    for &(freq, ms) in notes {
        pcm_write(fd, &tone(rate, freq, ms, amp));
    }
    // sisa periode: isi hening agar nada terakhir tidak terpotong
    pcm_write(fd, &vec![0i16; period * 2]);
    let _ = ioctl(fd, alsa::PCM_DRAIN, std::ptr::null_mut::<u8>());
    0
}

/// atoi/strtol C: spasi di depan, tanda opsional, digit; (nilai, sisa string)
fn c_strtol(s: &str) -> (i64, &str) {
    let t = s.trim_start_matches([' ', '\t', '\n', '\r', '\x0b', '\x0c']);
    let (neg, body) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    let n = body.bytes().take_while(u8::is_ascii_digit).count();
    if n == 0 {
        return (0, s); // tidak ada angka: strtol mengembalikan awal string
    }
    let v = body[..n].bytes().fold(0i64, |a, d| a.saturating_mul(10).saturating_add((d - b'0') as i64));
    (if neg { -v } else { v }, &body[n..])
}

fn run(a: &[String]) -> u8 {
    let arg = a.get(1).map_or("", String::as_str);
    match arg {
        "-h" | "--help" | "help" => {
            println!("pakai: senja-audio [VOLUME|+N|-N|mute|unmute|toggle|test|init]");
            return 0;
        }
        "init" => {
            let vol = a.get(2).map_or(70, |s| c_strtol(s).0 as i32);
            let Some(c) = senja_mixer::init(vol) else { return 1 };
            let _ = std::fs::write(
                "/etc/asound.conf",
                format!("# dibuat senja-audio saat boot: kartu suara utama\ndefaults.pcm.card {c}\ndefaults.ctl.card {c}\n"),
            );
            println!("audio: kartu {c} ({})", senja_mixer::card_name());
            return 0;
        }
        "test" => return play(&[(659.25, 180.0), (0.0, 30.0), (880.0, 380.0)], 0.25),
        "click" => return play(&[(1318.5, 45.0)], 0.12),
        _ => {}
    }
    let Some((vol, muted)) = senja_mixer::get() else {
        eprintln!("senja-audio: tidak ada kartu suara (driver audio ada di ISO lengkap; lihat senja-hw)");
        return 1;
    };
    match arg {
        "" => {
            println!("{}  volume {vol}%{}", senja_mixer::card_name(), if muted { "  (bisu)" } else { "" });
            0
        }
        "mute" => !senja_mixer::set_mute(true) as u8,
        "unmute" => !senja_mixer::set_mute(false) as u8,
        "toggle" => !senja_mixer::set_mute(!muted) as u8,
        _ => {
            let (mut n, rest) = c_strtol(arg);
            if !rest.is_empty() {
                eprintln!("senja-audio: tidak dikenal: {arg}");
                return 1;
            }
            if arg.starts_with(['+', '-']) {
                n += vol as i64;
            }
            if !senja_mixer::set(n.clamp(i32::MIN as i64, i32::MAX as i64) as i32) {
                return 1;
            }
            let (vol, _) = senja_mixer::get().unwrap_or((0, false));
            println!("volume {vol}%");
            0
        }
    }
}

fn main() -> ExitCode {
    let a: Vec<String> = std::env::args().collect();
    ExitCode::from(run(&a))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn strtol_like_c() {
        assert_eq!(c_strtol("60"), (60, ""));
        assert_eq!(c_strtol("+5"), (5, ""));
        assert_eq!(c_strtol("-5"), (-5, ""));
        assert_eq!(c_strtol(" 7"), (7, ""));
        assert_eq!(c_strtol("5x"), (5, "x"));
        assert_eq!(c_strtol("abc"), (0, "abc"));
        assert_eq!(c_strtol("+"), (0, "+"));
    }

    #[test]
    fn tone_envelope() {
        let t = tone(48000, 880.0, 380.0, 0.25);
        assert_eq!(t.len(), 18240 * 2);
        assert_eq!((t[0], t[1]), (0, 0)); // mulai dari hening
        assert!(t.iter().all(|&s| s.abs() <= (0.25 * 32767.0) as i16 + 1));
        assert!(t[t.len() - 2].abs() < 50); // berakhir halus
        assert!(tone(48000, 0.0, 30.0, 0.25).iter().all(|&s| s == 0));
    }
}
