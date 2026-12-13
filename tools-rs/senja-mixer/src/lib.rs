//! senja-mixer - volume audio lewat antarmuka kontrol ALSA kernel (/dev/snd/controlC*),
//! tanpa alsa-lib. Pengganti desktop/src/mixer.c: API Rust untuk senja-audio, dan fungsi
//! C dengan nama dan perilaku yang sama dengan mixer.h untuk Senja Desktop.
pub mod alsa;
pub mod logic;

use alsa::{cstr, ioctl, zeroed};
use logic::Elem;
use std::cell::UnsafeCell;
use std::ffi::c_char;
use std::fs::{File, OpenOptions};
use std::os::fd::{AsRawFd, RawFd};

struct Card {
    file: File,
    idx: i32,
    ids: Vec<alsa::ElemId>,
    elems: Vec<Elem>,
}

fn open_ctl(c: i32) -> Option<File> {
    OpenOptions::new().read(true).write(true).open(format!("/dev/snd/controlC{c}")).ok()
}

fn card_info(fd: RawFd) -> alsa::CardInfo {
    let mut ci: alsa::CardInfo = zeroed();
    let _ = ioctl(fd, alsa::CTL_CARD_INFO, &mut ci);
    ci
}

/// kontrol mixer BOOLEAN/INTEGER sebuah kartu
fn load_elems(fd: RawFd) -> (Vec<alsa::ElemId>, Vec<Elem>) {
    let mut l: alsa::ElemList = zeroed();
    if ioctl(fd, alsa::CTL_ELEM_LIST, &mut l).is_err() || l.count == 0 {
        return Default::default();
    }
    let mut raw: Vec<alsa::ElemId> = (0..l.count).map(|_| zeroed()).collect();
    l.space = l.count;
    l.pids = raw.as_mut_ptr();
    if ioctl(fd, alsa::CTL_ELEM_LIST, &mut l).is_err() {
        return Default::default();
    }
    let (mut ids, mut elems) = (Vec::new(), Vec::new());
    for id in raw.iter().take(l.used.min(l.count) as usize) {
        let mut inf: alsa::ElemInfo = zeroed();
        inf.id = *id;
        if ioctl(fd, alsa::CTL_ELEM_INFO, &mut inf).is_err() || inf.id.iface != alsa::IFACE_MIXER {
            continue;
        }
        let integer = match inf.kind {
            alsa::TYPE_INTEGER => true,
            alsa::TYPE_BOOLEAN => false,
            _ => continue,
        };
        let count = if (1..=128).contains(&inf.count) { inf.count as usize } else { 1 };
        let (min, max) = if integer { (inf.value[0], inf.value[1]) } else { (0, 1) };
        ids.push(inf.id);
        elems.push(Elem { name: cstr(&inf.id.name), integer, count, min, max });
    }
    (ids, elems)
}

impl Card {
    fn read(&self, i: usize) -> Option<Vec<i64>> {
        let mut x: alsa::ElemValue = zeroed();
        x.id = self.ids[i];
        ioctl(self.file.as_raw_fd(), alsa::CTL_ELEM_READ, &mut x).ok()?;
        Some(x.value[..self.elems[i].count].to_vec())
    }

    fn write_all(&self, i: usize, v: i64) -> bool {
        let mut x: alsa::ElemValue = zeroed();
        x.id = self.ids[i];
        x.value[..self.elems[i].count].fill(v);
        ioctl(self.file.as_raw_fd(), alsa::CTL_ELEM_WRITE, &mut x).is_ok()
    }
}

/// Status global seperti versi C (satu kartu terbuka per proses). Senja Desktop dan
/// senja-audio memanggilnya dari satu thread saja.
struct State {
    card: Option<Card>,
    name: [u8; 80],
}
struct Global(UnsafeCell<State>);
unsafe impl Sync for Global {}
static STATE: Global = Global(UnsafeCell::new(State { card: None, name: [0; 80] }));

#[allow(clippy::mut_from_ref)]
fn st() -> &'static mut State {
    unsafe { &mut *STATE.0.get() }
}

/// pilih kartu suara terbaik (analog dengan "Master", bukan HDMI); nomor kartu
pub fn open() -> Option<i32> {
    let s = st();
    if let Some(c) = &s.card {
        return Some(c.idx);
    }
    let scores: Vec<(i32, i32)> = (0..8)
        .filter_map(|c| {
            let f = open_ctl(c)?;
            let ci = card_info(f.as_raw_fd());
            let (_, e) = load_elems(f.as_raw_fd());
            Some((c, logic::card_score(&e, &cstr(&ci.name), &cstr(&ci.longname))))
        })
        .collect();
    let best = logic::best_card(&scores)?;
    let file = open_ctl(best)?;
    let ci = card_info(file.as_raw_fd());
    let name = if ci.name[0] != 0 { cstr(&ci.name) } else { cstr(&ci.id) };
    s.name = [0; 80];
    let n = name.len().min(79);
    s.name[..n].copy_from_slice(&name.as_bytes()[..n]);
    let (ids, elems) = load_elems(file.as_raw_fd());
    s.card = Some(Card { file, idx: best, ids, elems });
    Some(best)
}

pub fn close() {
    st().card = None;
}

pub fn card() -> i32 {
    st().card.as_ref().map_or(-1, |c| c.idx)
}

pub fn card_name() -> String {
    cstr(&st().name)
}

/// (volume 0..100, bisu)
pub fn get() -> Option<(i32, bool)> {
    open()?;
    let c = st().card.as_ref()?;
    let v = logic::main_vol(&c.elems).map(|m| m.0);
    let s = logic::main_switch(&c.elems);
    let mut vol = 0;
    if let Some(vals) = v.and_then(|i| c.read(i)) {
        vol = logic::volume_of(&c.elems[v.unwrap()], &vals);
    }
    let muted = match s.and_then(|i| c.read(i)) {
        Some(vals) => vals[0] == 0,
        None => v.is_some() && vol == 0,
    };
    v.map(|_| (vol, muted))
}

pub fn set(vol: i32) -> bool {
    if open().is_none() {
        return false;
    }
    let Some(c) = st().card.as_ref() else { return false };
    let Some((v, _)) = logic::main_vol(&c.elems) else { return false };
    let vol = vol.clamp(0, 100);
    c.write_all(v, logic::pct_to_raw(&c.elems[v], vol));
    if let Some(s) = logic::main_switch(&c.elems) {
        c.write_all(s, (vol > 0) as i64);
    }
    true
}

pub fn set_mute(mute: bool) -> bool {
    if open().is_none() {
        return false;
    }
    let Some(c) = st().card.as_ref() else { return false };
    match logic::main_switch(&c.elems) {
        Some(s) => c.write_all(s, (!mute) as i64),
        None => !mute || set(0),
    }
}

/// nyalakan keluaran + volume awal; nomor kartu
pub fn init(vol: i32) -> Option<i32> {
    open()?;
    let c = st().card.as_ref()?;
    for (i, v) in logic::init_plan(&c.elems, vol) {
        c.write_all(i, v);
    }
    Some(c.idx)
}

// ---- API C (mixer.h) untuk Senja Desktop ------------------------------------------
#[no_mangle]
pub extern "C" fn mixer_open() -> i32 {
    open().unwrap_or(-1)
}
#[no_mangle]
pub extern "C" fn mixer_close() {
    close()
}
#[no_mangle]
pub extern "C" fn mixer_card() -> i32 {
    card()
}
/// penunjuk ke buffer statis, berlaku sampai mixer_open berikutnya memilih kartu lain
#[no_mangle]
pub extern "C" fn mixer_card_name() -> *const c_char {
    st().name.as_ptr() as *const c_char
}
/// # Safety
/// `vol` dan `muted` harus penunjuk int yang sah
#[no_mangle]
pub unsafe extern "C" fn mixer_get(vol: *mut i32, muted: *mut i32) -> i32 {
    let r = get();
    let (v, m) = r.unwrap_or((0, false));
    if !vol.is_null() {
        *vol = v;
    }
    if !muted.is_null() {
        *muted = m as i32;
    }
    if r.is_some() { 0 } else { -1 }
}
#[no_mangle]
pub extern "C" fn mixer_set(vol: i32) -> i32 {
    if set(vol) { 0 } else { -1 }
}
#[no_mangle]
pub extern "C" fn mixer_set_mute(mute: i32) -> i32 {
    if set_mute(mute != 0) { 0 } else { -1 }
}
#[no_mangle]
pub extern "C" fn mixer_init(vol: i32) -> i32 {
    init(vol).unwrap_or(-1)
}
