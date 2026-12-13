//! Font dan teks Senja Desktop dalam Rust: API C yang sama dengan desktop/src/font.c (sde.h),
//! dengan swash sebagai pengganti stb_truetype: hinting, kerning, dan posisi subpiksel.
//! Logika ada di modul `text`; di sini hanya sambungan ke C.

pub mod text;

use std::cell::UnsafeCell;
use std::ffi::{c_char, c_int, CStr};
use text::{decode_all, Face, Fonts, Placed, Target, FILES, FONT_COUNT};

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Rect {
    pub x: c_int,
    pub y: c_int,
    pub w: c_int,
    pub h: c_int,
}

#[repr(C)]
pub struct Surface {
    pub w: c_int,
    pub h: c_int,
    pub stride: c_int,
    pub px: *mut u32,
}

#[cfg(not(test))]
extern "C" {
    fn gfx_get_clip() -> Rect;
}
#[cfg(test)]
unsafe fn gfx_get_clip() -> Rect {
    Rect { x: 0, y: 0, w: 1 << 28, h: 1 << 28 }
}

// sde berjalan di satu thread (seperti font.c dengan variabel global)
struct Global(UnsafeCell<Option<Fonts>>);
unsafe impl Sync for Global {}
static FONTS: Global = Global(UnsafeCell::new(None));

fn fonts() -> &'static mut Fonts {
    // SAFETY: hanya dipakai dari thread utama sde
    let f = unsafe { &mut *FONTS.0.get() };
    f.get_or_insert_with(|| Fonts::new((0..FONT_COUNT).map(|_| None).collect()))
}

fn font_idx(font: c_int) -> usize {
    (font.max(0) as usize).min(FONT_COUNT - 1)
}

#[no_mangle]
pub extern "C" fn font_init() -> c_int {
    let dir = std::env::var("SDE_FONTDIR").unwrap_or_else(|_| "/usr/share/fonts/senja".into());
    let faces = FILES
        .iter()
        .map(|n| {
            let p = format!("{dir}/{n}");
            let f = std::fs::read(&p).ok().and_then(|d| Face::load(Box::leak(d.into_boxed_slice())));
            if f.is_none() {
                eprintln!("sde: font {p} tidak bisa dimuat");
            }
            f
        })
        .collect();
    let f = Fonts::new(faces);
    let ok = f.any();
    // SAFETY: thread utama
    unsafe { *FONTS.0.get() = Some(f) };
    if ok {
        0
    } else {
        -1
    }
}

#[no_mangle]
pub extern "C" fn font_ascent(font: c_int, size: c_int) -> c_int {
    fonts().ascent(font_idx(font), size)
}

#[no_mangle]
pub extern "C" fn font_descent(font: c_int, size: c_int) -> c_int {
    fonts().descent(font_idx(font), size)
}

#[no_mangle]
pub extern "C" fn glyph_advance(font: c_int, size: c_int, cp: u32) -> c_int {
    fonts().glyph_advance(font_idx(font), size, cp).round() as c_int
}

unsafe fn target<'a>(s: *mut Surface) -> Option<Target<'a>> {
    let s = s.as_mut()?;
    if s.px.is_null() || s.w <= 0 || s.h <= 0 || s.stride < s.w {
        return None;
    }
    let c = gfx_get_clip();
    let x0 = c.x.max(0);
    let y0 = c.y.max(0);
    let x1 = c.x.saturating_add(c.w).min(s.w);
    let y1 = c.y.saturating_add(c.h).min(s.h);
    Some(Target {
        px: std::slice::from_raw_parts_mut(s.px, s.stride as usize * s.h as usize),
        w: s.w,
        h: s.h,
        stride: s.stride,
        clip: (x0, y0, (x1 - x0).max(0), (y1 - y0).max(0)),
    })
}

/// # Safety
/// `s` NULL atau Surface sah dengan `px` sebesar stride*h.
#[no_mangle]
pub unsafe extern "C" fn glyph_draw(s: *mut Surface, font: c_int, size: c_int, x: c_int, baseline: c_int, cp: u32, c: u32) -> c_int {
    let f = fonts();
    let font = font_idx(font);
    let (g, w) = f.layout(font, size, &[cp]);
    if let Some(mut t) = target(s) {
        f.draw(&mut t, font, size, x, baseline, &g, c);
    }
    w.round() as c_int
}

unsafe fn bytes<'a>(t: *const c_char, n: c_int) -> &'a [u8] {
    if t.is_null() || n <= 0 {
        return &[];
    }
    std::slice::from_raw_parts(t as *const u8, n as usize)
}

unsafe fn cstr<'a>(t: *const c_char) -> &'a [u8] {
    if t.is_null() {
        &[]
    } else {
        CStr::from_ptr(t).to_bytes()
    }
}

fn lay(font: usize, size: c_int, b: &[u8]) -> (Vec<Placed>, f32) {
    let (cps, _) = decode_all(b);
    fonts().layout(font, size, &cps)
}

unsafe fn draw_bytes(s: *mut Surface, font: c_int, size: c_int, x: c_int, baseline: c_int, b: &[u8], c: u32) -> c_int {
    let font = font_idx(font);
    let (g, w) = lay(font, size, b);
    if let Some(mut t) = target(s) {
        fonts().draw(&mut t, font, size, x, baseline, &g, c);
    }
    (x as f32 + w).round() as c_int - x
}

/// # Safety
/// `t` menunjuk paling sedikit `n` byte (berhenti lebih awal di NUL).
#[no_mangle]
pub unsafe extern "C" fn text_draw_n(s: *mut Surface, font: c_int, size: c_int, x: c_int, baseline: c_int, t: *const c_char, n: c_int, c: u32) -> c_int {
    draw_bytes(s, font, size, x, baseline, bytes(t, n), c)
}

/// # Safety
/// `t` string C.
#[no_mangle]
pub unsafe extern "C" fn text_draw(s: *mut Surface, font: c_int, size: c_int, x: c_int, baseline: c_int, t: *const c_char, c: u32) -> c_int {
    draw_bytes(s, font, size, x, baseline, cstr(t), c)
}

/// # Safety
/// seperti text_draw_n
#[no_mangle]
pub unsafe extern "C" fn text_width_n(font: c_int, size: c_int, t: *const c_char, n: c_int) -> c_int {
    draw_bytes(std::ptr::null_mut(), font, size, 0, 0, bytes(t, n), 0)
}

/// # Safety
/// `t` string C.
#[no_mangle]
pub unsafe extern "C" fn text_width(font: c_int, size: c_int, t: *const c_char) -> c_int {
    draw_bytes(std::ptr::null_mut(), font, size, 0, 0, cstr(t), 0)
}

fn mid_baseline(font: c_int, size: c_int, y: c_int, h: c_int) -> c_int {
    let f = fonts();
    let (asc, des) = (f.ascent(font_idx(font), size), f.descent(font_idx(font), size));
    y + (h - (asc + des)) / 2 + asc
}

/// # Safety
/// `s` seperti glyph_draw, `t` string C.
#[no_mangle]
pub unsafe extern "C" fn text_draw_mid(s: *mut Surface, font: c_int, size: c_int, x: c_int, y: c_int, h: c_int, t: *const c_char, c: u32) -> c_int {
    draw_bytes(s, font, size, x, mid_baseline(font, size, y, h), cstr(t), c)
}

/// # Safety
/// `s` seperti glyph_draw, `t` string C.
#[no_mangle]
pub unsafe extern "C" fn text_draw_center(s: *mut Surface, font: c_int, size: c_int, r: Rect, t: *const c_char, c: u32) -> c_int {
    let w = text_width(font, size, t);
    text_draw_mid(s, font, size, r.x + (r.w - w) / 2, r.y, r.h, t, c)
}

/// Gambar teks; potong dengan "…" bila lebih lebar dari maxw.
///
/// # Safety
/// `s` seperti glyph_draw, `t` string C.
#[no_mangle]
pub unsafe extern "C" fn text_draw_fit(s: *mut Surface, font: c_int, size: c_int, x: c_int, y: c_int, h: c_int, maxw: c_int, t: *const c_char, c: u32) {
    let b = cstr(t);
    let fi = font_idx(font);
    let (cps, _) = decode_all(b);
    let (g, w) = fonts().layout(fi, size, &cps);
    let base = mid_baseline(font, size, y, h);
    if (w.round() as c_int) <= maxw {
        if let Some(mut tg) = target(s) {
            fonts().draw(&mut tg, fi, size, x, base, &g, c);
        }
        return;
    }
    let (eg, ew) = fonts().layout(fi, size, &[0x2026]);
    // karakter terbanyak (dari depan) yang muat bersama "…": batasnya posisi pena glyph pertama
    // dari karakter berikutnya
    let mut keep = 0usize;
    let mut cut = 0f32;
    for k in 1..=cps.len() {
        let end = g.iter().find(|p| p.ch as usize >= k).map_or(w, |p| p.x);
        if (end + ew).round() as c_int > maxw {
            break;
        }
        keep = k;
        cut = end;
    }
    let mut all: Vec<Placed> = g.into_iter().filter(|p| (p.ch as usize) < keep).collect();
    all.extend(eg.into_iter().map(|p| Placed { x: p.x + cut, ..p }));
    if let Some(mut tg) = target(s) {
        fonts().draw(&mut tg, fi, size, x, base, &all, c);
    }
}

/// # Safety
/// `s` menunjuk `n` byte, `cp` sah.
#[no_mangle]
pub unsafe extern "C" fn utf8_decode(s: *const c_char, n: c_int, cp: *mut u32) -> c_int {
    let (c, l) = text::utf8_decode(bytes(s, n));
    if !cp.is_null() {
        *cp = c;
    }
    l as c_int
}

/// # Safety
/// `o` menampung 4 byte.
#[no_mangle]
pub unsafe extern "C" fn utf8_encode(cp: u32, o: *mut c_char) -> c_int {
    let mut b = [0u8; 4];
    let n = text::utf8_encode(cp, &mut b);
    if !o.is_null() {
        std::ptr::copy_nonoverlapping(b.as_ptr(), o as *mut u8, n);
    }
    n as c_int
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::{offset_of, size_of};

    #[test]
    fn c_layout() {
        assert_eq!(size_of::<Rect>(), 16);
        assert_eq!(offset_of!(Surface, px), 16);
        assert_eq!(size_of::<Surface>(), 24);
    }

    #[test]
    fn ffi_without_init_is_safe() {
        unsafe {
            let mut cp = 0;
            assert_eq!(utf8_decode(c"\xE2\x82\xAC".as_ptr(), 3, &mut cp), 3);
            assert_eq!(cp, 0x20AC);
            assert_eq!(utf8_decode(std::ptr::null(), 0, &mut cp), 0);
            let mut px = vec![0u32; 100];
            let mut s = Surface { w: 10, h: 10, stride: 10, px: px.as_mut_ptr() };
            text_draw(&mut s, 0, 12, 0, 8, c"halo".as_ptr(), 0xFFFFFFFF);
            text_draw_fit(&mut s, 7, 12, 0, 0, 10, 5, c"panjang sekali".as_ptr(), 0xFFFFFFFF);
            assert!(text_width(-3, 12, std::ptr::null()) == 0);
        }
    }
}
