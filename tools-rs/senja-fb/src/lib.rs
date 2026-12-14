//! Keluaran layar Senja Desktop dalam Rust: API C yang sama dengan desktop/src/fb.c (sde.h).
//!
//! Dua jalur:
//!   1. DRM/KMS (/dev/dri/cardN): resolusi native, dua buffer dan page flip yang menunggu vsync
//!      (tanpa tearing). Driver tanpa vblank memakai satu buffer plus DIRTYFB. Kursor hardware
//!      lewat cursor plane bila ada.
//!   2. fbdev (/dev/fb0): cadangan bila DRM tidak tersedia, juga dipakai layar boot (splash).
//!
//! Urutan panggilan sistem sengaja sama dengan versi C (lihat difftest/).

pub mod sys;

use libc::{c_char, c_int, c_long, c_void};
use std::cell::UnsafeCell;
use std::ffi::{CStr, CString};
use std::io::Write;
use std::mem::size_of;
use std::ptr::{self, null_mut};
use sys::*;

#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Rect {
    pub x: c_int,
    pub y: c_int,
    pub w: c_int,
    pub h: c_int,
}

impl Rect {
    fn empty(self) -> bool {
        self.w <= 0 || self.h <= 0
    }
    fn isect(self, b: Rect) -> Rect {
        let x0 = self.x.max(b.x);
        let y0 = self.y.max(b.y);
        let x1 = (self.x + self.w).min(b.x + b.w);
        let y1 = (self.y + self.h).min(b.y + b.h);
        if x1 - x0 <= 0 || y1 - y0 <= 0 {
            Rect { x: x0, y: y0, w: 0, h: 0 }
        } else {
            Rect { x: x0, y: y0, w: x1 - x0, h: y1 - y0 }
        }
    }
    fn union(self, b: Rect) -> Rect {
        if self.empty() {
            return b;
        }
        if b.empty() {
            return self;
        }
        let x0 = self.x.min(b.x);
        let y0 = self.y.min(b.y);
        let x1 = (self.x + self.w).max(b.x + b.w);
        let y1 = (self.y + self.h).max(b.y + b.h);
        Rect { x: x0, y: y0, w: x1 - x0, h: y1 - y0 }
    }
}

#[repr(C)]
pub struct Surface {
    pub w: c_int,
    pub h: c_int,
    pub stride: c_int,
    pub px: *mut u32,
}

/* ---------------------------------------------------------- variabel global sde.h */
#[no_mangle]
pub static mut fb_allow_drm: c_int = 0; // diset main() untuk mode desktop
#[no_mangle]
pub static mut fb_mm_w: c_int = 0; // lebar fisik layar (mm), 0 = tidak diketahui
#[no_mangle]
pub static mut fb_info: [c_char; 128] = {
    let mut a = [0 as c_char; 128];
    a[0] = b'-' as c_char;
    a
};

fn set_info(s: &[u8]) {
    // seperti snprintf(fb_info, 128, ...): terpotong 127 byte + NUL
    let n = s.len().min(127);
    unsafe {
        let p = ptr::addr_of_mut!(fb_info) as *mut u8;
        ptr::copy_nonoverlapping(s.as_ptr(), p, n);
        *p.add(n) = 0;
    }
}
fn info() -> Vec<u8> {
    unsafe { CStr::from_ptr(ptr::addr_of!(fb_info) as *const c_char).to_bytes().to_vec() }
}

extern "C" {
    fn now_ms() -> c_long; // input (senja-input / input.c)
    fn dprintf(fd: c_int, fmt: *const c_char, ...) -> c_int;
}

fn errno() -> c_int {
    std::io::Error::last_os_error().raw_os_error().unwrap_or(0)
}
fn strerror(e: c_int) -> Vec<u8> {
    unsafe { CStr::from_ptr(libc::strerror(e)).to_bytes().to_vec() }
}
/// teks dari kernel (nama driver/mode, id fbdev): sampai NUL pertama, apa adanya
fn cstr_bytes(b: &[u8]) -> &[u8] {
    &b[..b.iter().position(|&c| c == 0).unwrap_or(b.len())]
}
fn log(parts: &[&[u8]]) {
    let mut v = Vec::new();
    for p in parts {
        v.extend_from_slice(p);
    }
    let _ = std::io::stderr().write_all(&v);
}
fn getenv(name: &CStr) -> Option<CString> {
    let p = unsafe { libc::getenv(name.as_ptr()) };
    (!p.is_null()).then(|| unsafe { CStr::from_ptr(p) }.to_owned())
}

/// ioctl yang diulang bila terputus sinyal
unsafe fn xioctl<T>(fd: c_int, req: libc::c_ulong, arg: *mut T) -> c_int {
    loop {
        let r = libc::ioctl(fd, req as _, arg as *mut c_void);
        if r == -1 && errno() == libc::EINTR {
            continue;
        }
        return r;
    }
}

#[derive(Clone, Copy)]
struct DBuf {
    handle: u32,
    fb: u32,
    pitch: u32,
    size: u64,
    map: *mut u8,
}
const DBUF0: DBuf = DBuf { handle: 0, fb: 0, pitch: 0, size: 0, map: null_mut() };

/* kotak yang berubah: belum tampil (acc) / frame lalu (prev). Buffer belakang tertinggal
 * dua frame, jadi saat flip keduanya disalin dari scene. */
const RL_MAX: usize = 16;
#[derive(Clone, Copy)]
struct RectList {
    r: [Rect; RL_MAX],
    n: usize,
}
const RL0: RectList = RectList { r: [Rect { x: 0, y: 0, w: 0, h: 0 }; RL_MAX], n: 0 };

impl RectList {
    fn add(&mut self, r: Rect) {
        if r.empty() {
            return;
        }
        for i in 0..self.n {
            let u = self.r[i].isect(r);
            if u.w == r.w && u.h == r.h {
                return; // sudah tercakup
            }
        }
        if self.n == RL_MAX {
            self.r[RL_MAX - 1] = self.r[RL_MAX - 1].union(r); // penuh: gabung ke yang terakhir
            return;
        }
        self.r[self.n] = r;
        self.n += 1;
    }
}

/// kursor hardware: buffer sendiri yang ditumpuk kartu grafis di atas layar (cursor plane)
#[derive(Clone, Copy)]
struct HwCursor {
    handle: u32,
    pitch: u32,
    size: u64,
    map: *mut u8,
    w: i32,
    h: i32,
    hx: i32,
    hy: i32,
    on: bool,
    dead: bool,
}
const HC0: HwCursor = HwCursor { handle: 0, pitch: 0, size: 0, map: null_mut(), w: 0, h: 0, hx: 0, hy: 0, on: false, dead: false };

struct Fb {
    tty: c_int,
    // DRM
    dfd: c_int,
    db: [DBuf; 2],
    cur: usize,
    crtc_id: u32,
    conn_id: u32,
    dmode: ModeInfo,
    flipping: bool,
    flip_pending: bool,
    flip_t: i64,
    acc: RectList,
    prev: RectList,
    last_s: *const Surface,
    n_present: i64,
    n_flip: i64,
    hc: HwCursor,
    // fbdev
    fd: c_int,
    mem: *mut u8,
    memlen: usize,
    var: FbVarScreeninfo,
    fix: FbFixScreeninfo,
    bpp: i32,
    line: i32,
    swap_rb: bool,
}

// sde berjalan di satu thread (seperti fb.c dengan variabel global)
struct Global(UnsafeCell<Option<Fb>>);
unsafe impl Sync for Global {}
static FB: Global = Global(UnsafeCell::new(None));

fn fb() -> &'static mut Fb {
    unsafe {
        (*FB.0.get()).get_or_insert_with(|| Fb {
            tty: -1,
            dfd: -1,
            db: [DBUF0; 2],
            cur: 0,
            crtc_id: 0,
            conn_id: 0,
            dmode: ModeInfo::default(),
            flipping: false,
            flip_pending: false,
            flip_t: 0,
            acc: RL0,
            prev: RL0,
            last_s: ptr::null(),
            n_present: 0,
            n_flip: 0,
            hc: HC0,
            fd: -1,
            mem: null_mut(),
            memlen: 0,
            var: FbVarScreeninfo::default(),
            fix: FbFixScreeninfo::default(),
            bpp: 0,
            line: 0,
            swap_rb: false,
        })
    }
}

fn conn_internal(t: u32) -> bool {
    t == DRM_MODE_CONNECTOR_EDP || t == DRM_MODE_CONNECTOR_LVDS || t == DRM_MODE_CONNECTOR_DSI
}

impl Fb {
    /* ------------------------------------------------------------ konsol */
    unsafe fn tty_graphics(&mut self, on: bool) {
        if self.tty < 0 {
            return;
        }
        if on {
            // matikan blanking & kursor konsol, lalu masuk mode grafis
            dprintf(self.tty, c"\x1b[9;0]\x1b[?25l\x1b[?1c".as_ptr());
            libc::ioctl(self.tty, KDSETMODE as _, KD_GRAPHICS);
        } else {
            libc::ioctl(self.tty, KDSETMODE as _, KD_TEXT);
            dprintf(self.tty, c"\x1b[?25h\x1b[?0c\x1bc".as_ptr());
        }
    }

    unsafe fn tty_open(&mut self) {
        self.tty = libc::open(c"/dev/tty0".as_ptr(), libc::O_RDWR | libc::O_CLOEXEC);
        if self.tty < 0 {
            self.tty = libc::open(c"/dev/tty".as_ptr(), libc::O_RDWR | libc::O_CLOEXEC);
        }
        self.tty_graphics(true);
    }

    /* ------------------------------------------------------------ DRM/KMS */
    unsafe fn dbuf_free(&mut self, i: usize) {
        let b = self.db[i];
        if !b.map.is_null() {
            libc::munmap(b.map.cast(), b.size as usize);
        }
        if b.fb != 0 {
            let mut f = b.fb;
            xioctl(self.dfd, DRM_IOCTL_MODE_RMFB, &mut f);
        }
        if b.handle != 0 {
            let mut d = ModeDestroyDumb { handle: b.handle };
            xioctl(self.dfd, DRM_IOCTL_MODE_DESTROY_DUMB, &mut d);
        }
        self.db[i] = DBUF0;
    }

    unsafe fn dbuf_new(&mut self, i: usize, w: i32, h: i32) -> c_int {
        let mut c = ModeCreateDumb { width: w as u32, height: h as u32, bpp: 32, ..Default::default() };
        if xioctl(self.dfd, DRM_IOCTL_MODE_CREATE_DUMB, &mut c) != 0 {
            return -1;
        }
        let b = &mut self.db[i];
        b.handle = c.handle;
        b.pitch = c.pitch;
        b.size = c.size;
        let mut f = ModeFbCmd { width: w as u32, height: h as u32, pitch: c.pitch, bpp: 32, depth: 24, handle: c.handle, ..Default::default() };
        if xioctl(self.dfd, DRM_IOCTL_MODE_ADDFB, &mut f) != 0 {
            return -1;
        }
        self.db[i].fb = f.fb_id;
        let mut m = ModeMapDumb { handle: c.handle, ..Default::default() };
        if xioctl(self.dfd, DRM_IOCTL_MODE_MAP_DUMB, &mut m) != 0 {
            return -1;
        }
        let p = libc::mmap(null_mut(), c.size as usize, libc::PROT_READ | libc::PROT_WRITE, libc::MAP_SHARED, self.dfd, m.offset as libc::off_t);
        if p == libc::MAP_FAILED {
            return -1;
        }
        self.db[i].map = p.cast();
        ptr::write_bytes(self.db[i].map, 0, c.size as usize);
        0
    }

    /// tunggu event page flip, maksimal ms milidetik
    unsafe fn drm_wait_flip(&mut self, ms: c_int) {
        while self.flip_pending {
            let mut p = libc::pollfd { fd: self.dfd, events: libc::POLLIN, revents: 0 };
            if libc::poll(&mut p, 1, ms) <= 0 {
                self.flip_pending = false;
                break;
            }
            self.readable();
        }
    }

    unsafe fn drm_copy(s: *const Surface, b: &DBuf, r: Rect) {
        let s = &*s;
        for y in r.y..r.y + r.h {
            ptr::copy_nonoverlapping(
                s.px.add((y * s.stride + r.x) as usize) as *const u8,
                b.map.add(y as usize * b.pitch as usize + r.x as usize * 4),
                r.w as usize * 4,
            );
        }
    }

    unsafe fn drm_dirty(&self, b: &DBuf, r: Rect) {
        let mut c = DrmClipRect { x1: r.x as u16, y1: r.y as u16, x2: (r.x + r.w) as u16, y2: (r.y + r.h) as u16 };
        let mut d = ModeFbDirtyCmd { fb_id: b.fb, num_clips: 1, clips_ptr: &mut c as *mut _ as u64, ..Default::default() };
        xioctl(self.dfd, DRM_IOCTL_MODE_DIRTYFB, &mut d);
    }

    unsafe fn drm_commit(&mut self) {
        if self.acc.n == 0 || self.last_s.is_null() {
            return;
        }
        let back = self.cur ^ 1;
        // buffer belakang tertinggal dua frame: salin kerusakan kini + sebelumnya
        for i in 0..self.prev.n {
            let r = self.prev.r[i];
            self.acc.add(r);
        }
        for i in 0..self.acc.n {
            Self::drm_copy(self.last_s, &self.db[back], self.acc.r[i]);
        }
        let mut pf = ModeCrtcPageFlip { crtc_id: self.crtc_id, fb_id: self.db[back].fb, flags: DRM_MODE_PAGE_FLIP_EVENT, ..Default::default() };
        if xioctl(self.dfd, DRM_IOCTL_MODE_PAGE_FLIP, &mut pf) != 0 {
            // flip ditolak: lanjut dengan satu buffer
            log(&[b"sde: page flip gagal (", &strerror(errno()), b"), pakai satu buffer\n"]);
            self.flipping = false;
            let ls = &*self.last_s; // jangan membaca di luar scene bila lebih kecil dari layar
            let all = Rect { x: 0, y: 0, w: self.dmode.hdisplay as i32, h: self.dmode.vdisplay as i32 }.isect(Rect { x: 0, y: 0, w: ls.w, h: ls.h });
            let cur = self.db[self.cur];
            Self::drm_copy(self.last_s, &cur, all);
            self.drm_dirty(&cur, all);
            self.acc.n = 0;
            return;
        }
        self.flip_pending = true;
        self.n_flip += 1;
        self.flip_t = now_ms() as i64;
        self.cur = back;
        self.prev = self.acc;
        self.acc.n = 0;
    }

    unsafe fn readable(&mut self) {
        if self.dfd < 0 {
            return;
        }
        let mut buf = [0u8; 512];
        let n = libc::read(self.dfd, buf.as_mut_ptr().cast(), buf.len());
        let mut i: isize = 0;
        while i + size_of::<DrmEvent>() as isize <= n {
            let e: DrmEvent = ptr::read_unaligned(buf.as_ptr().add(i as usize).cast());
            if e.kind == DRM_EVENT_FLIP_COMPLETE {
                self.flip_pending = false;
            }
            if e.length == 0 {
                break;
            }
            i += e.length as isize;
        }
        if !self.flip_pending {
            self.drm_commit();
        }
    }

    unsafe fn drm_try(&mut self, path: &CStr, w: &mut c_int, h: &mut c_int) -> c_int {
        self.dfd = libc::open(path.as_ptr(), libc::O_RDWR | libc::O_CLOEXEC | libc::O_NONBLOCK);
        if self.dfd < 0 {
            return -1;
        }
        if self.drm_setup(path, w, h).is_some() {
            return 0;
        }
        for i in 0..2 {
            self.dbuf_free(i);
        }
        libc::close(self.dfd);
        self.dfd = -1;
        -1
    }

    unsafe fn drm_setup(&mut self, path: &CStr, w: &mut c_int, h: &mut c_int) -> Option<()> {
        let dfd = self.dfd;
        let mut cap = DrmGetCap { capability: DRM_CAP_DUMB_BUFFER, value: 0 };
        if xioctl(dfd, DRM_IOCTL_GET_CAP, &mut cap) != 0 || cap.value == 0 {
            return None;
        }
        xioctl(dfd, DRM_IOCTL_SET_MASTER, null_mut::<c_void>());

        let mut crtcs = [0u32; 16];
        let mut conns = [0u32; 32];
        let mut encs = [0u32; 32];
        let mut res = ModeCardRes::default();
        if xioctl(dfd, DRM_IOCTL_MODE_GETRESOURCES, &mut res) != 0 || res.count_crtcs == 0 || res.count_connectors == 0 {
            return None;
        }
        res.count_crtcs = res.count_crtcs.min(16);
        res.count_connectors = res.count_connectors.min(32);
        res.count_encoders = res.count_encoders.min(32);
        res.count_fbs = 0;
        res.crtc_id_ptr = crtcs.as_mut_ptr() as u64;
        res.connector_id_ptr = conns.as_mut_ptr() as u64;
        res.encoder_id_ptr = encs.as_mut_ptr() as u64;
        if xioctl(dfd, DRM_IOCTL_MODE_GETRESOURCES, &mut res) != 0 {
            return None;
        }
        let ncrtc = (res.count_crtcs as usize).min(16);

        // pilih konektor tersambung; layar internal laptop didahulukan
        let mut modes = [ModeInfo::default(); 64];
        let mut cenc = [0u32; 16];
        let mut best = -1;
        let mut bestscore = 0;
        let mut bc = ModeGetConnector::default();
        let mut bm = ModeInfo::default();
        let mut bencs = [0u32; 16];
        let mut nbencs = 0usize;
        for i in 0..(res.count_connectors as usize).min(32) {
            let mut gc = ModeGetConnector { connector_id: conns[i], ..Default::default() };
            if xioctl(dfd, DRM_IOCTL_MODE_GETCONNECTOR, &mut gc) != 0 {
                continue; // probe
            }
            if gc.connection != 1 || gc.count_modes == 0 {
                continue;
            }
            gc.count_modes = gc.count_modes.min(64);
            gc.count_encoders = gc.count_encoders.min(16);
            gc.count_props = 0;
            gc.modes_ptr = modes.as_mut_ptr() as u64;
            gc.encoders_ptr = cenc.as_mut_ptr() as u64;
            gc.props_ptr = 0;
            gc.prop_values_ptr = 0;
            if xioctl(dfd, DRM_IOCTL_MODE_GETCONNECTOR, &mut gc) != 0 || gc.count_modes == 0 {
                continue;
            }
            let score = if conn_internal(gc.connector_type) { 2 } else { 1 };
            if score <= bestscore {
                continue;
            }
            // mode: dari video= (USERDEF), lalu PREFERRED, lalu yang pertama
            let nm = (gc.count_modes as usize).min(64);
            let pick = (0..nm)
                .find(|&m| modes[m].kind & DRM_MODE_TYPE_USERDEF != 0)
                .or_else(|| (0..nm).find(|&m| modes[m].kind & DRM_MODE_TYPE_PREFERRED != 0))
                .unwrap_or(0);
            best = i as i32;
            bestscore = score;
            bc = gc;
            bm = modes[pick];
            nbencs = (gc.count_encoders as usize).min(16);
            bencs[..nbencs].copy_from_slice(&cenc[..nbencs]);
        }
        if best < 0 {
            return None;
        }

        // CRTC: pakai yang sedang terhubung, atau cari yang cocok dengan encoder
        let mut crtc = 0u32;
        let mut pipe = 0u32;
        if bc.encoder_id != 0 {
            let mut ge = ModeGetEncoder { encoder_id: bc.encoder_id, ..Default::default() };
            if xioctl(dfd, DRM_IOCTL_MODE_GETENCODER, &mut ge) == 0 {
                crtc = ge.crtc_id;
            }
        }
        let mut e = 0;
        while crtc == 0 && e < nbencs {
            let mut ge = ModeGetEncoder { encoder_id: bencs[e], ..Default::default() };
            e += 1;
            if xioctl(dfd, DRM_IOCTL_MODE_GETENCODER, &mut ge) != 0 {
                continue;
            }
            if let Some(j) = (0..ncrtc).find(|&j| ge.possible_crtcs & (1u32 << j) != 0) {
                crtc = crtcs[j];
            }
        }
        if crtc == 0 {
            return None;
        }
        for (j, &c) in crtcs.iter().enumerate().take(ncrtc) {
            if c == crtc {
                pipe = j as u32;
            }
        }

        self.crtc_id = crtc;
        self.conn_id = bc.connector_id;
        self.dmode = bm;
        let (ww, hh) = (self.dmode.hdisplay as i32, self.dmode.vdisplay as i32);
        if self.dbuf_new(0, ww, hh) != 0 {
            return None;
        }
        let mut sc = ModeCrtc {
            crtc_id: self.crtc_id,
            fb_id: self.db[0].fb,
            set_connectors_ptr: &mut self.conn_id as *mut u32 as u64,
            count_connectors: 1,
            mode: self.dmode,
            mode_valid: 1,
            ..Default::default()
        };
        if xioctl(dfd, DRM_IOCTL_MODE_SETCRTC, &mut sc) != 0 {
            return None;
        }
        self.cur = 0;

        // vsync hanya bila driver punya vblank sungguhan; uji satu flip
        let mut vb = DrmWaitVblank {
            kind: DRM_VBLANK_RELATIVE | ((pipe << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK),
            ..Default::default()
        };
        self.flipping = false;
        if getenv(c"SDE_NOVSYNC").is_none() && xioctl(dfd, DRM_IOCTL_WAIT_VBLANK, &mut vb) == 0 && self.dbuf_new(1, ww, hh) == 0 {
            let mut pf = ModeCrtcPageFlip { crtc_id: self.crtc_id, fb_id: self.db[1].fb, flags: DRM_MODE_PAGE_FLIP_EVENT, ..Default::default() };
            if xioctl(dfd, DRM_IOCTL_MODE_PAGE_FLIP, &mut pf) == 0 {
                self.flip_pending = true;
                self.drm_wait_flip(200);
                self.flipping = true;
                self.cur = 1;
            }
        }
        if !self.flipping && self.db[1].fb != 0 {
            self.dbuf_free(1);
        }

        let mut name = [0u8; 32];
        name[..3].copy_from_slice(b"drm");
        let mut v = DrmVersion {
            version_major: 0,
            version_minor: 0,
            version_patchlevel: 0,
            name_len: name.len() - 1,
            name: name.as_mut_ptr(),
            date_len: 0,
            date: null_mut(),
            desc_len: 0,
            desc: null_mut(),
        };
        xioctl(dfd, DRM_IOCTL_VERSION, &mut v);
        name[v.name_len.min(name.len() - 1)] = 0;
        let mut s = cstr_bytes(&name).to_vec();
        s.extend_from_slice(
            format!(" \u{b7} {}\u{d7}{} @ {} Hz \u{b7} {}", ww, hh, self.dmode.vrefresh as i32, if self.flipping { "KMS + vsync" } else { "KMS" })
                .as_bytes(),
        );
        set_info(&s);
        fb_mm_w = bc.mm_width as c_int;
        *w = ww;
        *h = hh;
        log(&[
            b"sde: ",
            path.to_bytes(),
            b": ",
            &info(),
            b" (",
            cstr_bytes(&self.dmode.name),
            format!(", {} mm)\n", bc.mm_width).as_bytes(),
        ]);
        Some(())
    }

    unsafe fn drm_open(&mut self, w: &mut c_int, h: &mut c_int) -> c_int {
        if let Some(want) = getenv(c"SDE_DRM") {
            return self.drm_try(&want, w, h); // mis. SDE_DRM=/dev/dri/card1
        }
        for i in 0..8 {
            let p = CString::new(format!("/dev/dri/card{i}")).unwrap();
            if self.drm_try(&p, w, h) == 0 {
                return 0;
            }
        }
        -1
    }

    /* ------------------------------------------------------------ kursor hardware */
    unsafe fn hc_free(&mut self) {
        if !self.hc.map.is_null() {
            libc::munmap(self.hc.map.cast(), self.hc.size as usize);
        }
        if self.hc.handle != 0 {
            let mut d = ModeDestroyDumb { handle: self.hc.handle };
            xioctl(self.dfd, DRM_IOCTL_MODE_DESTROY_DUMB, &mut d);
        }
        self.hc = HC0;
    }

    unsafe fn hc_alloc(&mut self) -> c_int {
        let mut cw = DrmGetCap { capability: DRM_CAP_CURSOR_WIDTH, value: 0 };
        let mut ch = DrmGetCap { capability: DRM_CAP_CURSOR_HEIGHT, value: 0 };
        self.hc.w = if xioctl(self.dfd, DRM_IOCTL_GET_CAP, &mut cw) != 0 || cw.value == 0 { 64 } else { cw.value.min(256) as i32 };
        self.hc.h = if xioctl(self.dfd, DRM_IOCTL_GET_CAP, &mut ch) != 0 || ch.value == 0 { 64 } else { ch.value.min(256) as i32 };
        let mut c = ModeCreateDumb { width: self.hc.w as u32, height: self.hc.h as u32, bpp: 32, ..Default::default() };
        if xioctl(self.dfd, DRM_IOCTL_MODE_CREATE_DUMB, &mut c) != 0 {
            return -1;
        }
        self.hc.handle = c.handle;
        self.hc.pitch = c.pitch;
        self.hc.size = c.size;
        let mut m = ModeMapDumb { handle: c.handle, ..Default::default() };
        if xioctl(self.dfd, DRM_IOCTL_MODE_MAP_DUMB, &mut m) != 0 {
            return -1;
        }
        let p = libc::mmap(null_mut(), c.size as usize, libc::PROT_READ | libc::PROT_WRITE, libc::MAP_SHARED, self.dfd, m.offset as libc::off_t);
        if p == libc::MAP_FAILED {
            return -1;
        }
        self.hc.map = p.cast();
        0
    }

    unsafe fn cursor_set(&mut self, px: *const u32, w: i32, h: i32, hx: i32, hy: i32, x: i32, y: i32) -> c_int {
        if self.dfd < 0 || self.hc.dead {
            return -1;
        }
        if w <= 0 || h <= 0 {
            return -1;
        }
        if self.hc.map.is_null() && self.hc_alloc() != 0 {
            return self.cursor_dead();
        }
        if w > self.hc.w || h > self.hc.h {
            if self.hc.on {
                self.cursor_hide();
            }
            return -1;
        }
        ptr::write_bytes(self.hc.map, 0, self.hc.size as usize);
        for r in 0..h as usize {
            ptr::copy_nonoverlapping(px.add(r * w as usize) as *const u8, self.hc.map.add(r * self.hc.pitch as usize), w as usize * 4);
        }
        self.hc.hx = hx;
        self.hc.hy = hy;
        let mut c2 = ModeCursor2 {
            flags: DRM_MODE_CURSOR_BO | DRM_MODE_CURSOR_MOVE,
            crtc_id: self.crtc_id,
            x: x - hx,
            y: y - hy,
            width: self.hc.w as u32,
            height: self.hc.h as u32,
            handle: self.hc.handle,
            hot_x: hx,
            hot_y: hy,
        };
        if xioctl(self.dfd, DRM_IOCTL_MODE_CURSOR2, &mut c2) != 0 {
            let mut c = ModeCursor {
                flags: DRM_MODE_CURSOR_BO | DRM_MODE_CURSOR_MOVE,
                crtc_id: self.crtc_id,
                x: x - hx,
                y: y - hy,
                width: self.hc.w as u32,
                height: self.hc.h as u32,
                handle: self.hc.handle,
            };
            if xioctl(self.dfd, DRM_IOCTL_MODE_CURSOR, &mut c) != 0 {
                return self.cursor_dead();
            }
        }
        if !self.hc.on {
            log(&[format!("sde: kursor hardware {}x{}\n", self.hc.w, self.hc.h).as_bytes()]);
        }
        self.hc.on = true;
        0
    }

    unsafe fn cursor_dead(&mut self) -> c_int {
        log(&[b"sde: kursor hardware tidak tersedia (", &strerror(errno()), b"), pakai kursor software\n"]);
        self.hc_free();
        self.hc.dead = true;
        -1
    }

    unsafe fn cursor_move(&mut self, x: i32, y: i32) {
        if !self.hc.on {
            return;
        }
        let mut c = ModeCursor { flags: DRM_MODE_CURSOR_MOVE, crtc_id: self.crtc_id, x: x - self.hc.hx, y: y - self.hc.hy, ..Default::default() };
        xioctl(self.dfd, DRM_IOCTL_MODE_CURSOR, &mut c);
    }

    unsafe fn cursor_hide(&mut self) {
        if !self.hc.on {
            return;
        }
        // handle 0 = sembunyikan
        let mut c = ModeCursor { flags: DRM_MODE_CURSOR_BO, crtc_id: self.crtc_id, ..Default::default() };
        xioctl(self.dfd, DRM_IOCTL_MODE_CURSOR, &mut c);
        self.hc.on = false;
    }

    unsafe fn drm_close(&mut self) {
        log(&[format!("sde: {} frame, {} page flip\n", self.n_present, self.n_flip).as_bytes()]);
        self.cursor_hide();
        self.hc_free();
        self.acc.n = 0;
        self.last_s = ptr::null();
        self.drm_wait_flip(50);
        for i in 0..2 {
            self.dbuf_free(i);
        }
        libc::close(self.dfd); // kernel mengembalikan konsol fbdev saat fd terakhir ditutup
        self.dfd = -1;
    }

    /* ------------------------------------------------------------ fbdev */
    unsafe fn fbdev_open(&mut self, w: &mut c_int, h: &mut c_int) -> c_int {
        let dev = getenv(c"SDE_FB");
        let path = dev.as_deref().unwrap_or(c"/dev/fb0");
        self.fd = libc::open(path.as_ptr(), libc::O_RDWR | libc::O_CLOEXEC);
        if self.fd < 0 {
            libc::perror(c"sde: /dev/fb0".as_ptr());
            return -1;
        }
        if libc::ioctl(self.fd, FBIOGET_VSCREENINFO as _, &mut self.var as *mut _ as *mut c_void) != 0
            || libc::ioctl(self.fd, FBIOGET_FSCREENINFO as _, &mut self.fix as *mut _ as *mut c_void) != 0
        {
            libc::perror(c"sde: ioctl fb".as_ptr());
            return -1;
        }
        self.bpp = self.var.bits_per_pixel as i32;
        self.line = self.fix.line_length as i32;
        if self.bpp != 16 && self.bpp != 24 && self.bpp != 32 {
            // coba minta 32 bpp
            self.var.bits_per_pixel = 32;
            libc::ioctl(self.fd, FBIOPUT_VSCREENINFO as _, &mut self.var as *mut _ as *mut c_void);
            libc::ioctl(self.fd, FBIOGET_VSCREENINFO as _, &mut self.var as *mut _ as *mut c_void);
            libc::ioctl(self.fd, FBIOGET_FSCREENINFO as _, &mut self.fix as *mut _ as *mut c_void);
            self.bpp = self.var.bits_per_pixel as i32;
            self.line = self.fix.line_length as i32;
            if self.bpp != 16 && self.bpp != 24 && self.bpp != 32 {
                log(&[format!("sde: format {} bpp tidak didukung\n", self.bpp).as_bytes()]);
                return -1;
            }
        }
        self.swap_rb = self.bpp >= 24 && self.var.red.offset == 0;
        self.memlen = if self.fix.smem_len != 0 { self.fix.smem_len as usize } else { self.line as usize * self.var.yres as usize };
        let p = libc::mmap(null_mut(), self.memlen, libc::PROT_READ | libc::PROT_WRITE, libc::MAP_SHARED, self.fd, 0);
        if p == libc::MAP_FAILED {
            libc::perror(c"sde: mmap fb".as_ptr());
            return -1;
        }
        self.mem = p.cast();
        *w = self.var.xres as c_int;
        *h = self.var.yres as c_int;
        if self.var.width > 0 && self.var.width < 10000 {
            fb_mm_w = self.var.width as c_int;
        }
        let id = cstr_bytes(&self.fix.id).to_vec();
        let mut s = id.clone();
        s.extend_from_slice(format!(" \u{b7} {}\u{d7}{} \u{b7} fbdev", *w, *h).as_bytes());
        set_info(&s);
        log(&[format!("sde: framebuffer {}x{} {}bpp (", *w, *h, self.bpp).as_bytes(), &id, b")\n"]);
        0
    }

    unsafe fn fbdev_present(&mut self, s: &Surface, r: Rect) {
        if self.mem.is_null() {
            return;
        }
        let r = r.isect(Rect { x: 0, y: 0, w: s.w.min(self.var.xres as i32), h: s.h.min(self.var.yres as i32) });
        if r.empty() {
            return;
        }
        let bytes = match self.bpp {
            32 => 4,
            24 => 3,
            _ => 2,
        };
        for y in r.y..r.y + r.h {
            let src = s.px.add((y * s.stride + r.x) as usize);
            let off = (y as u32).wrapping_add(self.var.yoffset) as usize * self.line as usize + r.x as usize * bytes;
            if off + r.w as usize * bytes > self.memlen {
                continue; // jaga-jaga: di luar memori framebuffer
            }
            let dst = self.mem.add(off);
            if self.bpp == 32 {
                if !self.swap_rb {
                    ptr::copy_nonoverlapping(src as *const u8, dst, r.w as usize * 4);
                } else {
                    for i in 0..r.w as usize {
                        let c = *src.add(i);
                        let v = (c & 0xFF00FF00) | ((c >> 16) & 255) | ((c & 255) << 16);
                        ptr::write_unaligned((dst as *mut u32).add(i), v);
                    }
                }
            } else if self.bpp == 24 {
                for i in 0..r.w as usize {
                    let c = *src.add(i);
                    let (rr, g, b) = ((c >> 16) as u8, (c >> 8) as u8, c as u8);
                    let d = dst.add(i * 3);
                    if self.swap_rb {
                        *d = rr;
                        *d.add(1) = g;
                        *d.add(2) = b;
                    } else {
                        *d = b;
                        *d.add(1) = g;
                        *d.add(2) = rr;
                    }
                }
            } else {
                for i in 0..r.w as usize {
                    let c = *src.add(i);
                    let v = (((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x1F)) as u16;
                    ptr::write_unaligned((dst as *mut u16).add(i), v);
                }
            }
        }
    }
}

/* ================================================================ API C */
#[no_mangle]
pub unsafe extern "C" fn fb_open(w: *mut c_int, h: *mut c_int) -> c_int {
    let f = fb();
    let (w, h) = (&mut *w, &mut *h);
    let mut ok = -1;
    if fb_allow_drm != 0 && getenv(c"SDE_FB").is_none() {
        ok = f.drm_open(w, h);
    }
    if ok != 0 {
        ok = f.fbdev_open(w, h);
    }
    if ok != 0 {
        return -1;
    }
    f.tty_open();
    0
}

#[no_mangle]
pub unsafe extern "C" fn fb_present(s: *const Surface, r: Rect) {
    let f = fb();
    if f.dfd < 0 {
        f.fbdev_present(&*s, r);
        return;
    }
    let sf = &*s;
    let r = r.isect(Rect { x: 0, y: 0, w: sf.w.min(f.dmode.hdisplay as i32), h: sf.h.min(f.dmode.vdisplay as i32) });
    if r.empty() {
        return;
    }
    f.last_s = s;
    f.n_present += 1;
    if f.flipping {
        f.acc.add(r); // dikirim sekaligus oleh fb_frame_end()
    } else {
        let b = f.db[f.cur];
        Fb::drm_copy(s, &b, r);
        f.drm_dirty(&b, r);
    }
}

#[no_mangle]
pub unsafe extern "C" fn fb_readable() {
    fb().readable();
}

#[no_mangle]
pub extern "C" fn fb_pollfd() -> c_int {
    let f = fb();
    if f.dfd >= 0 && f.flipping {
        f.dfd
    } else {
        -1
    }
}

/// akhir satu frame: dengan vsync, flip sekarang bila layar siap (atau saat event flip tiba)
#[no_mangle]
pub unsafe extern "C" fn fb_frame_end() {
    let f = fb();
    if f.dfd < 0 || !f.flipping {
        return;
    }
    // event flip hilang (driver bermasalah)? jangan sampai layar membeku
    if f.flip_pending && now_ms() as i64 - f.flip_t > 100 {
        f.flip_pending = false;
    }
    if !f.flip_pending {
        f.drm_commit();
    }
}

/// 1 bila frame sebelumnya belum tampil: tunda menggambar sampai vsync berikutnya
#[no_mangle]
pub unsafe extern "C" fn fb_busy() -> c_int {
    let f = fb();
    (f.dfd >= 0 && f.flipping && f.flip_pending && now_ms() as i64 - f.flip_t <= 100) as c_int
}

/// jeda minimum antar-frame (ms) tanpa vsync: input yang rapat digabung menjadi satu frame
#[no_mangle]
pub extern "C" fn fb_frame_ms() -> c_int {
    let f = fb();
    if f.dfd >= 0 && f.flipping {
        return 0;
    }
    let hz = if f.dfd >= 0 && f.dmode.vrefresh != 0 { f.dmode.vrefresh as i32 } else { 60 };
    1000 / hz.clamp(30, 240)
}

#[no_mangle]
pub unsafe extern "C" fn fb_cursor_set(px: *const u32, w: c_int, h: c_int, hx: c_int, hy: c_int, x: c_int, y: c_int) -> c_int {
    fb().cursor_set(px, w, h, hx, hy, x, y)
}

#[no_mangle]
pub unsafe extern "C" fn fb_cursor_move(x: c_int, y: c_int) {
    fb().cursor_move(x, y)
}

#[no_mangle]
pub unsafe extern "C" fn fb_cursor_hide() {
    fb().cursor_hide()
}

#[no_mangle]
pub unsafe extern "C" fn fb_close() {
    let f = fb();
    if f.dfd >= 0 {
        f.drm_close();
    }
    if f.fd >= 0 {
        if !f.mem.is_null() {
            ptr::write_bytes(f.mem, 0, f.memlen);
        }
        libc::close(f.fd);
        f.fd = -1;
    }
    f.tty_graphics(false);
    if f.tty >= 0 {
        libc::close(f.tty);
    }
    f.tty = -1;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rectlist_merges() {
        let mut l = RL0;
        l.add(Rect { x: 0, y: 0, w: 10, h: 10 });
        l.add(Rect { x: 2, y: 2, w: 3, h: 3 }); // tercakup
        l.add(Rect { x: 0, y: 0, w: 0, h: 5 }); // kosong
        assert_eq!(l.n, 1);
        for i in 0..20 {
            l.add(Rect { x: 100 + i * 20, y: 0, w: 5, h: 5 });
        }
        assert_eq!(l.n, RL_MAX);
        assert_eq!(l.r[RL_MAX - 1], Rect { x: 380, y: 0, w: 105, h: 5 }); // 5 kotak terakhir (x 380..485) digabung
    }

    #[test]
    fn info_truncates() {
        set_info(&[b'x'; 300]);
        assert_eq!(info().len(), 127);
        set_info(b"virtio_gpu");
        assert_eq!(info(), b"virtio_gpu");
    }
}
