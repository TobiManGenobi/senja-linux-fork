//! Penerjemah event evdev menjadi Event Senja Desktop: modifier, peta keyboard US, mouse dengan
//! akselerasi, tablet absolut, touchpad (gerak, ketuk = klik, gulir dua jari) dan layar sentuh.
//! Tanpa I/O: lib.rs membaca perangkat lalu menyerahkan potongan event ke sini.
//! Aritmetika float mengikuti input.c persis (urutan operasi sama) agar posisi kursor identik.

// kode linux/input-event-codes.h yang dipakai
pub const EV_SYN: u16 = 0;
pub const EV_KEY: u16 = 1;
pub const EV_REL: u16 = 2;
pub const EV_ABS: u16 = 3;
pub const SYN_REPORT: u16 = 0;
pub const SYN_DROPPED: u16 = 3;
pub const REL_X: u16 = 0;
pub const REL_Y: u16 = 1;
pub const REL_HWHEEL: u16 = 6;
pub const REL_WHEEL: u16 = 8;
pub const ABS_X: u16 = 0;
pub const ABS_Y: u16 = 1;
pub const KEY_ENTER: i32 = 28;
pub const KEY_TAB: i32 = 15;
pub const KEY_CAPSLOCK: i32 = 58;
pub const KEY_KPENTER: i32 = 96;
pub const KEY_A: i32 = 30;
pub const KEY_MUTE: i32 = 113;
pub const KEY_VOLUMEUP: i32 = 115;
pub const KEY_BRIGHTNESSUP: i32 = 225;
pub const KEY_OK: i32 = 0x160;
pub const KEY_MAX: i32 = 0x2ff;
pub const BTN_MISC: i32 = 0x100;
pub const BTN_LEFT: i32 = 0x110;
pub const BTN_RIGHT: i32 = 0x111;
pub const BTN_MIDDLE: i32 = 0x112;
pub const BTN_DIGI: i32 = 0x140;
pub const BTN_TOOL_FINGER: i32 = 0x145;
pub const BTN_TOUCH: i32 = 0x14a;
pub const BTN_TOOL_DOUBLETAP: i32 = 0x14d;
pub const BTN_TOOL_TRIPLETAP: i32 = 0x14e;
pub const BTN_WHEEL: i32 = 0x150;

pub const MOD_SHIFT: i32 = 1;
pub const MOD_CTRL: i32 = 2;
pub const MOD_ALT: i32 = 4;
pub const MOD_SUPER: i32 = 8;

pub const E_KEY: i32 = 1;
pub const E_KEYUP: i32 = 2;
pub const E_MOTION: i32 = 3;
pub const E_DOWN: i32 = 4;
pub const E_UP: i32 = 5;
pub const E_SCROLL: i32 = 6;

// jenis perangkat (gabungan bit)
pub const D_KBD: i32 = 1;
pub const D_REL: i32 = 2;
pub const D_ABS: i32 = 4;
pub const D_PAD: i32 = 8;
pub const D_MEDIA: i32 = 16;

/// Sama dengan Event di sde.h.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Event {
    pub kind: i32,
    pub key: i32,
    pub ch: i32,
    pub mods: i32,
    pub x: i32,
    pub y: i32,
    pub button: i32,
    pub dy: i32,
    pub dx: i32,
    pub clicks: i32,
    pub repeat: i32,
}

/// Satu event evdev yang sudah diurai (waktu dalam ms).
#[derive(Clone, Copy, Debug)]
pub struct Raw {
    pub t: i64,
    pub kind: u16,
    pub code: u16,
    pub value: i32,
}

/// karakter tanpa / dengan Shift (peta keyboard US)
fn key_lo(code: i32) -> Option<u8> {
    const NUM: &[u8; 10] = b"1234567890";
    Some(match code {
        2..=11 => NUM[(code - 2) as usize],
        12 => b'-',
        13 => b'=',
        16..=25 => b"qwertyuiop"[(code - 16) as usize],
        26 => b'[',
        27 => b']',
        30..=38 => b"asdfghjkl"[(code - 30) as usize],
        39 => b';',
        40 => b'\'',
        41 => b'`',
        43 => b'\\',
        44..=50 => b"zxcvbnm"[(code - 44) as usize],
        51 => b',',
        52 => b'.',
        53 => b'/',
        55 => b'*',
        57 => b' ',
        71 => b'7',
        72 => b'8',
        73 => b'9',
        74 => b'-',
        75 => b'4',
        76 => b'5',
        77 => b'6',
        78 => b'+',
        79 => b'1',
        80 => b'2',
        81 => b'3',
        82 => b'0',
        83 => b'.',
        86 => b'<',
        98 => b'/',
        _ => return None,
    })
}

fn key_hi(code: i32) -> Option<u8> {
    Some(match code {
        2..=11 => b"!@#$%^&*()"[(code - 2) as usize],
        12 => b'_',
        13 => b'+',
        26 => b'{',
        27 => b'}',
        39 => b':',
        40 => b'"',
        41 => b'~',
        43 => b'|',
        51 => b'<',
        52 => b'>',
        53 => b'?',
        86 => b'>',
        _ => return None,
    })
}

fn modifier_bit(code: i32) -> i32 {
    match code {
        42 | 54 => MOD_SHIFT,   // KEY_LEFTSHIFT, KEY_RIGHTSHIFT
        29 | 97 => MOD_CTRL,    // KEY_LEFTCTRL, KEY_RIGHTCTRL
        56 | 100 => MOD_ALT,    // KEY_LEFTALT, KEY_RIGHTALT
        125 | 126 => MOD_SUPER, // KEY_LEFTMETA, KEY_RIGHTMETA
        _ => 0,
    }
}

/// CLAMP(v, 0, hi) dari sde.h untuk float
#[inline]
fn clampf(v: f32, hi: i32) -> f32 {
    if v < 0.0 {
        0.0
    } else if v > hi as f32 {
        hi as f32
    } else {
        v
    }
}

/// Status perangkat (rentang sumbu dan status touchpad).
#[derive(Clone, Debug, Default)]
pub struct Dev {
    pub kind: i32,
    pub minx: i32,
    pub maxx: i32,
    pub miny: i32,
    pub maxy: i32,
    ax: i32,
    ay: i32,
    lastx: i32,
    lasty: i32,
    has_last: bool,
    touching: bool,
    fingers: i32,
    touch_t0: i64,
    moved: f32,
    clicked: bool,
    scroll_acc: f32,
    got_x: bool,
    got_y: bool,
    discard_until_syn: bool,
}

/// Tempat event keluaran: event di luar kapasitas dibuang (seperti push() di input.c).
pub struct Out<'a> {
    pub buf: &'a mut [Event],
    pub n: usize,
}

/// Status bersama: ukuran layar, posisi kursor, modifier, Caps Lock.
#[derive(Clone, Debug, Default)]
pub struct State {
    pub w: i32,
    pub h: i32,
    pub mx: f32,
    pub my: f32,
    pub mods: i32,
    pub caps: bool,
}

impl State {
    pub fn new(w: i32, h: i32) -> State {
        State { w, h, mx: w as f32 / 2.0, my: h as f32 / 2.0, mods: 0, caps: false }
    }

    fn push(&self, out: &mut Out, mut e: Event) {
        if out.n >= out.buf.len() {
            return;
        }
        e.x = self.mx as i32;
        e.y = self.my as i32;
        if e.mods == 0 {
            e.mods = self.mods;
        }
        out.buf[out.n] = e;
        out.n += 1;
    }

    pub fn key_event(&mut self, out: &mut Out, code: i32, value: i32) {
        let kind = if value != 0 { E_KEY } else { E_KEYUP };
        let bit = modifier_bit(code);
        if bit != 0 {
            if value != 0 {
                self.mods |= bit;
            } else {
                self.mods &= !bit;
            }
            self.push(out, Event { kind, key: code, mods: self.mods, repeat: (value == 2) as i32, ..Default::default() });
            return;
        }
        if code == BTN_LEFT || code == BTN_RIGHT || code == BTN_MIDDLE {
            if value == 2 {
                return;
            }
            let button = if code == BTN_LEFT { 1 } else if code == BTN_RIGHT { 3 } else { 2 };
            self.push(out, Event { kind: if value != 0 { E_DOWN } else { E_UP }, button, ..Default::default() });
            return;
        }
        if code == KEY_CAPSLOCK && value == 1 {
            self.caps = !self.caps; // tetap diteruskan (untuk aplikasi Wayland)
        }
        if (BTN_MISC..KEY_OK).contains(&code) {
            return; // tombol mouse/joystick lain
        }
        let mut e = Event { kind, key: code, mods: self.mods, repeat: (value == 2) as i32, ..Default::default() };
        if value != 0 && code <= KEY_MAX {
            if let Some(mut c) = key_lo(code) {
                let shift = self.mods & MOD_SHIFT != 0;
                if c.is_ascii_lowercase() {
                    if shift ^ self.caps {
                        c -= 32;
                    }
                } else if shift {
                    if let Some(h) = key_hi(code) {
                        c = h;
                    }
                }
                e.ch = c as i32;
            } else if code == KEY_ENTER || code == KEY_KPENTER {
                e.ch = b'\n' as i32;
            } else if code == KEY_TAB {
                e.ch = b'\t' as i32;
            }
        }
        self.push(out, e);
    }

    /// akhir laporan touchpad: gerakkan kursor (satu jari) atau gulir (dua jari)
    fn pad_syn(&mut self, d: &mut Dev, out: &mut Out, s: i32) {
        let scale = 1.7 * self.w as f32 / (d.maxx - d.minx) as f32;
        if !(d.got_x || d.got_y) {
            return;
        }
        if d.touching && d.has_last {
            let dx = (d.ax - d.lastx) as f32 * scale;
            let dy = (d.ay - d.lasty) as f32 * scale;
            d.moved += dx.abs() + dy.abs();
            if d.fingers >= 2 {
                d.scroll_acc += dy;
                let step = (24 * s) as f32;
                while d.scroll_acc.abs() >= step {
                    let dir = if d.scroll_acc > 0.0 { -1 } else { 1 };
                    d.scroll_acc += (dir * 24 * s) as f32;
                    self.push(out, Event { kind: E_SCROLL, dy: dir, ..Default::default() });
                }
            } else if d.fingers == 1 {
                let sp = (dx * dx + dy * dy).sqrt();
                let acc = if sp > 6.0 { 1.6 } else if sp > 2.0 { 1.2 } else { 1.0 };
                self.mx = clampf(self.mx + dx * acc, self.w - 1);
                self.my = clampf(self.my + dy * acc, self.h - 1);
                self.push(out, Event { kind: E_MOTION, ..Default::default() });
            }
        }
        d.lastx = d.ax;
        d.lasty = d.ay;
        d.has_last = d.touching;
        d.got_x = false;
        d.got_y = false;
    }

    /// Satu potongan event hasil satu read() dari perangkat d. s = skala UI (S di sde).
    pub fn feed(&mut self, d: &mut Dev, evs: &[Raw], out: &mut Out, s: i32) {
        let (mut rx, mut ry, mut moved) = (0i32, 0i32, 0);
        for e in evs {
            // sesudah SYN_DROPPED: buang sisa laporan parsial sampai SYN_REPORT berikutnya
            if d.discard_until_syn {
                if e.kind == EV_SYN && e.code == SYN_REPORT {
                    d.discard_until_syn = false;
                }
                continue;
            }
            let code = e.code as i32;
            if e.kind == EV_KEY {
                if d.kind & D_PAD != 0 {
                    match code {
                        BTN_TOUCH => {
                            if e.value != 0 {
                                d.touching = true;
                                d.has_last = false;
                                d.touch_t0 = e.t;
                                d.moved = 0.0;
                                d.clicked = false;
                                d.scroll_acc = 0.0;
                                if d.fingers == 0 {
                                    d.fingers = 1;
                                }
                            } else {
                                d.touching = false;
                                let dt = e.t - d.touch_t0;
                                if dt < 180 && d.moved < (8 * s) as f32 && !d.clicked {
                                    // ketuk = klik
                                    let button = if d.fingers >= 2 { 3 } else { 1 };
                                    self.push(out, Event { kind: E_DOWN, button, ..Default::default() });
                                    self.push(out, Event { kind: E_UP, button, ..Default::default() });
                                }
                            }
                            continue;
                        }
                        BTN_TOOL_FINGER => {
                            if e.value != 0 {
                                d.fingers = 1;
                            }
                            continue;
                        }
                        BTN_TOOL_DOUBLETAP => {
                            if e.value != 0 {
                                d.fingers = 2;
                            } else if d.fingers == 2 {
                                d.fingers = 1;
                            }
                            continue;
                        }
                        BTN_TOOL_TRIPLETAP => {
                            if e.value != 0 {
                                d.fingers = 3;
                            }
                            continue;
                        }
                        BTN_LEFT | BTN_RIGHT | BTN_MIDDLE => d.clicked = true,
                        _ => {}
                    }
                }
                if (BTN_DIGI..BTN_WHEEL).contains(&code) && code != BTN_TOUCH {
                    continue;
                }
                if code == BTN_TOUCH && d.kind & D_ABS != 0 {
                    // layar sentuh: sentuhan = tombol kiri
                    self.key_event(out, BTN_LEFT, e.value);
                    continue;
                }
                self.key_event(out, code, e.value);
            } else if e.kind == EV_REL {
                match e.code {
                    REL_X => {
                        rx = rx.wrapping_add(e.value);
                        moved = 1;
                    }
                    REL_Y => {
                        ry = ry.wrapping_add(e.value);
                        moved = 1;
                    }
                    REL_WHEEL => self.push(out, Event { kind: E_SCROLL, dy: e.value, ..Default::default() }),
                    REL_HWHEEL => self.push(out, Event { kind: E_SCROLL, dx: e.value, ..Default::default() }),
                    _ => {}
                }
            } else if e.kind == EV_ABS {
                if d.kind & D_PAD != 0 {
                    if e.code == ABS_X {
                        d.ax = e.value;
                        d.got_x = true;
                    } else if e.code == ABS_Y {
                        d.ay = e.value;
                        d.got_y = true;
                    }
                } else if d.kind & D_ABS != 0 {
                    if e.code == ABS_X {
                        self.mx = (e.value - d.minx) as f32 * (self.w - 1) as f32 / (d.maxx - d.minx) as f32;
                        moved = 2;
                    } else if e.code == ABS_Y {
                        self.my = (e.value - d.miny) as f32 * (self.h - 1) as f32 / (d.maxy - d.miny) as f32;
                        moved = 2;
                    }
                }
            } else if e.kind == EV_SYN && e.code == SYN_DROPPED {
                // kernel membuang event di tengah laporan: status parsial tidak bisa dipercaya,
                // nulikan dan buang sampai SYN_REPORT. Status tombol tidak ditanyakan ulang
                // (EVIOCGKEY) — pekerjaan masa depan bila perlu.
                rx = 0;
                ry = 0;
                moved = 0;
                d.touching = false;
                d.fingers = 0;
                d.has_last = false;
                d.got_x = false;
                d.got_y = false;
                d.scroll_acc = 0.0;
                d.discard_until_syn = true;
            } else if e.kind == EV_SYN && e.code == SYN_REPORT {
                if d.kind & D_PAD != 0 {
                    self.pad_syn(d, out, s);
                }
                if moved != 0 {
                    if moved == 1 {
                        let sq = rx.wrapping_mul(rx).wrapping_add(ry.wrapping_mul(ry));
                        let sp = (sq as f32).sqrt();
                        let acc = if sp > 12.0 { 2.0 } else if sp > 5.0 { 1.5 } else { 1.0 };
                        self.mx = clampf(self.mx + rx as f32 * acc * s as f32, self.w - 1);
                        self.my = clampf(self.my + ry as f32 * acc * s as f32, self.h - 1);
                    }
                    self.push(out, Event { kind: E_MOTION, ..Default::default() });
                    rx = 0;
                    ry = 0;
                    moved = 0;
                }
            }
        }
        // potongan berakhir tanpa SYN_REPORT
        if moved != 0 {
            self.mx = clampf(self.mx + rx.wrapping_mul(s) as f32, self.w - 1);
            self.my = clampf(self.my + ry.wrapping_mul(s) as f32, self.h - 1);
            self.push(out, Event { kind: E_MOTION, ..Default::default() });
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn raw(kind: u16, code: i32, value: i32) -> Raw {
        Raw { t: 0, kind, code: code as u16, value }
    }
    fn run(st: &mut State, d: &mut Dev, evs: &[Raw]) -> Vec<Event> {
        let mut buf = [Event::default(); 32];
        let mut out = Out { buf: &mut buf, n: 0 };
        st.feed(d, evs, &mut out, 1);
        let n = out.n;
        buf[..n].to_vec()
    }

    #[test]
    fn keyboard_chars() {
        let mut st = State::new(100, 100);
        let mut d = Dev { kind: D_KBD, ..Default::default() };
        let ev = run(&mut st, &mut d, &[raw(EV_KEY, 30, 1), raw(EV_KEY, 42, 1), raw(EV_KEY, 3, 1), raw(EV_KEY, 30, 2)]);
        let chars: Vec<i32> = ev.iter().map(|e| e.ch).collect();
        assert_eq!(chars, vec!['a' as i32, 0, '@' as i32, 'A' as i32]);
        assert_eq!(ev[3].mods, MOD_SHIFT);
        assert_eq!(ev[3].repeat, 1);
        // Caps Lock membalik huruf, tidak simbol
        let ev = run(&mut st, &mut d, &[raw(EV_KEY, 42, 0), raw(EV_KEY, KEY_CAPSLOCK, 1), raw(EV_KEY, 16, 1), raw(EV_KEY, 2, 1), raw(EV_KEY, KEY_ENTER, 1)]);
        assert_eq!(ev[2].ch, 'Q' as i32);
        assert_eq!(ev[3].ch, '1' as i32);
        assert_eq!(ev[4].ch, '\n' as i32);
    }

    #[test]
    fn mouse_motion_and_clamp() {
        let mut st = State::new(200, 100);
        let mut d = Dev { kind: D_REL, ..Default::default() };
        let ev = run(&mut st, &mut d, &[raw(EV_REL, 0, 3), raw(EV_REL, 1, -2), raw(EV_SYN, 0, 0)]);
        assert_eq!((ev[0].kind, ev[0].x, ev[0].y), (E_MOTION, 103, 48));
        run(&mut st, &mut d, &[raw(EV_REL, 0, 5000), raw(EV_SYN, 0, 0)]);
        assert_eq!(st.mx, 199.0);
        let ev = run(&mut st, &mut d, &[raw(EV_KEY, BTN_RIGHT, 1), raw(EV_REL, 8, -1)]);
        assert_eq!((ev[0].kind, ev[0].button), (E_DOWN, 3));
        assert_eq!((ev[1].kind, ev[1].dy), (E_SCROLL, -1));
    }

    #[test]
    fn touchpad_tap_is_click() {
        let mut st = State::new(1000, 800);
        let mut d = Dev { kind: D_PAD, minx: 0, maxx: 1000, miny: 0, maxy: 1000, ..Default::default() };
        let t = |ms, k, c, v| Raw { t: ms, kind: k, code: c as u16, value: v };
        let ev = run(&mut st, &mut d, &[
            t(1000, EV_KEY, BTN_TOUCH, 1), t(1000, EV_KEY, BTN_TOOL_FINGER, 1), t(1000, EV_ABS, 0, 10), t(1000, EV_ABS, 1, 10),
            t(1000, EV_SYN, 0, 0), t(1080, EV_KEY, BTN_TOUCH, 0), t(1080, EV_SYN, 0, 0),
        ]);
        let kinds: Vec<i32> = ev.iter().map(|e| e.kind).collect();
        assert_eq!(kinds, vec![E_DOWN, E_UP]);
    }

    #[test]
    fn output_full_drops() {
        let mut st = State::new(100, 100);
        let mut d = Dev { kind: D_KBD, ..Default::default() };
        let mut buf = [Event::default(); 2];
        let mut out = Out { buf: &mut buf, n: 0 };
        st.feed(&mut d, &[raw(EV_KEY, 30, 1), raw(EV_KEY, 30, 0), raw(EV_KEY, 42, 1)], &mut out, 1);
        assert_eq!(out.n, 2);
        assert_eq!(st.mods, MOD_SHIFT); // status tetap berubah walau event-nya terbuang
    }
}
