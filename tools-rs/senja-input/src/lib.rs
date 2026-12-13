//! Input Senja Desktop dalam Rust: API C yang sama dengan desktop/src/input.c (sde.h).
//! Perangkat /dev/input/event* dibuka, digolongkan lewat ioctl evdev dan di-grab; event
//! diterjemahkan oleh modul `xlate`. Panggilan sistem lewat libc (open/ioctl/read/readdir)
//! dengan urutan yang sama dengan versi C.

pub mod xlate;

use libc::{c_int, c_long, c_ulong};
use std::cell::UnsafeCell;
use std::ffi::{CStr, CString};
use std::mem::{size_of, zeroed};
use xlate::*;
pub use xlate::Event;

const MAXDEV: usize = 24;

// ukuran bitmask (unsigned long) seperti BITS() di input.c
const EV_MAX: usize = 0x1f;
const REL_MAX: usize = 0x0f;
const ABS_MAX: usize = 0x3f;
const INPUT_PROP_MAX: usize = 0x1f;
const INPUT_PROP_DIRECT: usize = 1;
const fn longs(n: usize) -> usize {
    (n + 63) / 64
}

// ioctl evdev: _IOC(dir, 'E', nr, size)
const fn ioc(dir: c_ulong, nr: c_ulong, size: usize) -> c_ulong {
    dir << 30 | (size as c_ulong) << 16 | (b'E' as c_ulong) << 8 | nr
}
const IOC_READ: c_ulong = 2;
const IOC_WRITE: c_ulong = 1;
const fn eviocgbit(ev: c_ulong, len: usize) -> c_ulong {
    ioc(IOC_READ, 0x20 + ev, len)
}
const fn eviocgprop(len: usize) -> c_ulong {
    ioc(IOC_READ, 0x09, len)
}
const fn eviocgabs(abs: c_ulong) -> c_ulong {
    ioc(IOC_READ, 0x40 + abs, size_of::<libc::input_absinfo>())
}
const EVIOCGRAB: c_ulong = ioc(IOC_WRITE, 0x90, size_of::<c_int>());

fn test(bits: &[c_ulong], b: usize) -> bool {
    (bits[b / 64] >> (b % 64)) & 1 != 0
}

#[cfg(not(test))]
fn ui_scale() -> i32 {
    extern "C" {
        static S: c_int; // skala UI dari wm.c
    }
    unsafe { S }
}
#[cfg(test)]
fn ui_scale() -> i32 {
    1
}

struct Device {
    fd: c_int,
    path: String,
    dev: Dev,
}

struct Input {
    st: State,
    devs: Vec<Device>,
    last_scan: i64,
}

// sde berjalan di satu thread (seperti input.c dengan variabel global)
struct Global(UnsafeCell<Option<Input>>);
unsafe impl Sync for Global {}
static INPUT: Global = Global(UnsafeCell::new(None));

fn input() -> &'static mut Input {
    unsafe {
        (*INPUT.0.get()).get_or_insert_with(|| Input { st: State::default(), devs: Vec::new(), last_scan: 0 })
    }
}

#[no_mangle]
pub extern "C" fn now_ms() -> c_long {
    let mut ts: libc::timespec = unsafe { zeroed() };
    unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts) };
    (ts.tv_sec * 1000 + ts.tv_nsec / 1_000_000) as c_long
}

fn ioctl_bits(fd: c_int, req: c_ulong, bits: &mut [c_ulong]) {
    unsafe { libc::ioctl(fd, req as _, bits.as_mut_ptr()) };
}

impl Input {
    fn open_dev(&mut self, path: &CStr) {
        let p = path.to_string_lossy();
        if self.devs.iter().any(|d| d.path == p) || self.devs.len() >= MAXDEV {
            return;
        }
        let fd = unsafe { libc::open(path.as_ptr(), libc::O_RDONLY | libc::O_NONBLOCK | libc::O_CLOEXEC) };
        if fd < 0 {
            return;
        }
        let mut ev = [0 as c_ulong; longs(EV_MAX + 1)];
        let mut key = [0 as c_ulong; longs(KEY_MAX as usize + 1)];
        let mut rel = [0 as c_ulong; longs(REL_MAX + 1)];
        let mut abs = [0 as c_ulong; longs(ABS_MAX + 1)];
        let mut prop = [0 as c_ulong; longs(INPUT_PROP_MAX + 1)];
        ioctl_bits(fd, eviocgbit(0, size_of_val(&ev)), &mut ev);
        ioctl_bits(fd, eviocgbit(EV_KEY as c_ulong, size_of_val(&key)), &mut key);
        ioctl_bits(fd, eviocgbit(EV_REL as c_ulong, size_of_val(&rel)), &mut rel);
        ioctl_bits(fd, eviocgbit(EV_ABS as c_ulong, size_of_val(&abs)), &mut abs);
        ioctl_bits(fd, eviocgprop(size_of_val(&prop)), &mut prop);
        let mut d = Dev::default();
        let has_ev = |t: u16| test(&ev, t as usize);
        let has_key = |k: i32| test(&key, k as usize);
        if has_ev(EV_KEY) && has_key(KEY_A) && has_key(KEY_ENTER) {
            d.kind |= D_KBD;
        } else if has_ev(EV_KEY) && (has_key(KEY_VOLUMEUP) || has_key(KEY_MUTE) || has_key(KEY_BRIGHTNESSUP)) {
            // tombol volume/kecerahan laptop sering datang dari perangkat terpisah
            d.kind |= D_MEDIA;
        }
        if has_ev(EV_REL) && test(&rel, REL_X as usize) && test(&rel, REL_Y as usize) {
            d.kind |= D_REL;
        }
        if has_ev(EV_ABS) && test(&abs, ABS_X as usize) && test(&abs, ABS_Y as usize) {
            let mut ax: libc::input_absinfo = unsafe { zeroed() };
            let mut ay: libc::input_absinfo = unsafe { zeroed() };
            unsafe {
                libc::ioctl(fd, eviocgabs(ABS_X as c_ulong) as _, &mut ax);
                libc::ioctl(fd, eviocgabs(ABS_Y as c_ulong) as _, &mut ay);
            }
            d.minx = ax.minimum;
            d.maxx = ax.maximum;
            d.miny = ay.minimum;
            d.maxy = ay.maximum;
            if d.maxx > d.minx && d.maxy > d.miny {
                if has_key(BTN_TOOL_FINGER) && !test(&prop, INPUT_PROP_DIRECT) {
                    d.kind |= D_PAD;
                } else {
                    d.kind |= D_ABS;
                }
            }
        }
        if d.kind == 0 {
            unsafe { libc::close(fd) };
            return;
        }
        unsafe { libc::ioctl(fd, EVIOCGRAB as _, 1 as c_int) }; // input hanya untuk desktop, bukan konsol
        let k = d.kind;
        eprintln!(
            "sde: input {} ({}{}{}{}{})",
            p,
            if k & D_KBD != 0 { "kbd " } else { "" },
            if k & D_REL != 0 { "mouse " } else { "" },
            if k & D_ABS != 0 { "tablet " } else { "" },
            if k & D_PAD != 0 { "touchpad" } else { "" },
            if k & D_MEDIA != 0 { "media" } else { "" }
        );
        self.devs.push(Device { fd, path: p.into_owned(), dev: d });
    }

    fn rescan(&mut self) {
        let dir = unsafe { libc::opendir(c"/dev/input".as_ptr()) };
        if dir.is_null() {
            return;
        }
        loop {
            let e = unsafe { libc::readdir(dir) };
            if e.is_null() {
                break;
            }
            let name = unsafe { CStr::from_ptr((*e).d_name.as_ptr()) };
            if name.to_bytes().starts_with(b"event") {
                let mut p = b"/dev/input/".to_vec();
                p.extend_from_slice(name.to_bytes());
                if let Ok(p) = CString::new(p) {
                    self.open_dev(&p);
                }
            }
        }
        unsafe { libc::closedir(dir) };
        self.last_scan = now_ms() as i64;
    }

    fn read(&mut self, out: &mut Out, max: i32) {
        if now_ms() as i64 - self.last_scan > 2000 {
            self.rescan();
        }
        let s = ui_scale();
        let mut i = 0;
        while i < self.devs.len() {
            let mut gone = false;
            loop {
                let mut ev: [libc::input_event; 64] = unsafe { zeroed() };
                let fd = self.devs[i].fd;
                let r = unsafe { libc::read(fd, ev.as_mut_ptr().cast(), size_of_val(&ev)) };
                if r < 0 {
                    let err = std::io::Error::last_os_error().raw_os_error().unwrap_or(0);
                    if err == libc::ENODEV || err == libc::EBADF {
                        // dicabut
                        unsafe { libc::close(fd) };
                        self.devs.swap_remove(i);
                        gone = true;
                    }
                    break;
                }
                if r == 0 {
                    break; // evdev tidak pernah EOF; jaga-jaga agar tidak berputar
                }
                let cnt = r as usize / size_of::<libc::input_event>();
                let raw: Vec<Raw> = ev[..cnt]
                    .iter()
                    .map(|e| Raw {
                        t: e.time.tv_sec as i64 * 1000 + e.time.tv_usec as i64 / 1000,
                        kind: e.type_,
                        code: e.code,
                        value: e.value,
                    })
                    .collect();
                self.st.feed(&mut self.devs[i].dev, &raw, out, s);
                if (out.n as i64) >= max as i64 - 8 {
                    return;
                }
            }
            if !gone {
                i += 1;
            }
        }
    }
}

#[no_mangle]
pub extern "C" fn input_rescan() {
    input().rescan();
}

#[no_mangle]
pub extern "C" fn input_init(w: c_int, h: c_int) {
    let inp = input();
    // modifier dan Caps Lock dipertahankan, seperti variabel statis di input.c
    let (mods, caps) = (inp.st.mods, inp.st.caps);
    inp.st = State { mods, caps, ..State::new(w, h) };
    inp.rescan();
}

#[no_mangle]
pub extern "C" fn input_release() {
    let inp = input();
    for d in inp.devs.drain(..) {
        unsafe {
            libc::ioctl(d.fd, EVIOCGRAB as _, 0 as c_int);
            libc::close(d.fd);
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn input_fds(fds: *mut c_int, max: c_int) -> c_int {
    let mut n = 0;
    for d in &input().devs {
        if n >= max {
            break;
        }
        *fds.add(n as usize) = d.fd;
        n += 1;
    }
    n
}

#[no_mangle]
pub unsafe extern "C" fn input_cursor(x: *mut c_int, y: *mut c_int) {
    let st = &input().st;
    *x = st.mx as c_int;
    *y = st.my as c_int;
}

#[no_mangle]
pub extern "C" fn input_warp(x: c_int, y: c_int) {
    let st = &mut input().st;
    st.mx = x as f32;
    st.my = y as f32;
}

#[no_mangle]
pub unsafe extern "C" fn input_read(ev: *mut Event, max: c_int) -> c_int {
    let buf: &mut [Event] = if max > 0 { std::slice::from_raw_parts_mut(ev, max as usize) } else { &mut [] };
    let mut out = Out { buf, n: 0 };
    input().read(&mut out, max);
    out.n as c_int
}

#[no_mangle]
pub extern "C" fn input_capslock() -> c_int {
    input().st.caps as c_int
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ioctl_numbers_match_linux() {
        // nilai dari <linux/input.h> x86_64
        assert_eq!(eviocgbit(0, 8), 0x8008_4520);
        assert_eq!(eviocgbit(1, 96), 0x8060_4521);
        assert_eq!(eviocgprop(8), 0x8008_4509);
        assert_eq!(eviocgabs(0), 0x8018_4540);
        assert_eq!(EVIOCGRAB, 0x4004_4590);
        assert_eq!(size_of::<Event>(), 44);
        assert_eq!(size_of::<libc::input_event>(), 24);
    }
}
