//! Primitif gambar Senja Desktop dalam Rust: API C yang sama dengan desktop/src/gfx.c (sde.h).
//! Logika ada di modul `draw`; di sini hanya sambungan ke C (Surface, klip global).

pub mod draw;

use draw::{Canvas, Image};
pub use draw::Rect;
use std::ffi::{c_float, c_int};
use std::sync::atomic::{AtomicI32, Ordering::Relaxed};

#[repr(C)]
pub struct Surface {
    pub w: c_int,
    pub h: c_int,
    pub stride: c_int,
    pub px: *mut u32,
}

/// panjang data piksel yang sah: baris terakhir cukup selebar w
fn span(s: &Surface) -> usize {
    if s.px.is_null() || s.w <= 0 || s.h <= 0 {
        0
    } else {
        (s.h as usize - 1) * s.stride as usize + s.w as usize
    }
}

unsafe fn canvas<'a>(s: *mut Surface) -> Canvas<'a> {
    let s = &*s;
    let n = span(s);
    let px: &mut [u32] = if n == 0 { &mut [] } else { std::slice::from_raw_parts_mut(s.px, n) };
    // permukaan tanpa piksel: anggap 0x0 agar semua operasi terpotong habis
    let (w, h) = if n == 0 { (0, 0) } else { (s.w, s.h) };
    Canvas { px, w, h, stride: s.stride }
}

unsafe fn image<'a>(s: *const Surface) -> Image<'a> {
    let s = &*s;
    let n = span(s);
    let px: &[u32] = if n == 0 { &[] } else { std::slice::from_raw_parts(s.px, n) };
    let (w, h) = if n == 0 { (0, 0) } else { (s.w, s.h) };
    Image { px, w, h, stride: s.stride }
}

// klip global untuk semua operasi gambar (sde berjalan di satu thread)
static CL: [AtomicI32; 4] = [AtomicI32::new(0), AtomicI32::new(0), AtomicI32::new(1 << 28), AtomicI32::new(1 << 28)];

fn clip() -> Rect {
    Rect::new(CL[0].load(Relaxed), CL[1].load(Relaxed), CL[2].load(Relaxed), CL[3].load(Relaxed))
}

#[no_mangle]
pub extern "C" fn gfx_clip(r: Rect) {
    CL[0].store(r.x, Relaxed);
    CL[1].store(r.y, Relaxed);
    CL[2].store(r.w, Relaxed);
    CL[3].store(r.h, Relaxed);
}

#[no_mangle]
pub extern "C" fn gfx_get_clip() -> Rect {
    clip()
}

#[no_mangle]
pub unsafe extern "C" fn gfx_noclip(s: *mut Surface) {
    gfx_clip(Rect::new(0, 0, (*s).w, (*s).h));
}

#[no_mangle]
pub extern "C" fn rect_isect(a: Rect, b: Rect) -> Rect {
    a.isect(b)
}
#[no_mangle]
pub extern "C" fn rect_union(a: Rect, b: Rect) -> Rect {
    a.union(b)
}
#[no_mangle]
pub extern "C" fn rect_empty(r: Rect) -> c_int {
    r.empty() as c_int
}
#[no_mangle]
pub extern "C" fn rect_has(r: Rect, x: c_int, y: c_int) -> c_int {
    r.has(x, y) as c_int
}
#[no_mangle]
pub extern "C" fn rect_inflate(r: Rect, d: c_int) -> Rect {
    r.inflate(d)
}

/// piksel dialokasikan dengan calloc agar kode C boleh membebaskannya dengan free()
#[no_mangle]
pub unsafe extern "C" fn surf_alloc(s: *mut Surface, w: c_int, h: c_int) -> c_int {
    let s = &mut *s;
    let (w, h) = (w.max(1), h.max(1));
    if !s.px.is_null() && s.w == w && s.h == h {
        return 0;
    }
    libc::free(s.px.cast());
    s.px = libc::calloc(w as usize * h as usize, 4).cast();
    s.w = w;
    s.h = h;
    s.stride = w;
    if s.px.is_null() { -1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn surf_free(s: *mut Surface) {
    let s = &mut *s;
    libc::free(s.px.cast());
    s.px = std::ptr::null_mut();
    s.w = 0;
    s.h = 0;
}

#[no_mangle]
pub extern "C" fn blend(d: u32, s: u32, a: c_int) -> u32 {
    draw::blend(d, s, a)
}

#[no_mangle]
pub extern "C" fn mix(a: u32, b: u32, t: c_float) -> u32 {
    draw::mix(a, b, t)
}

#[no_mangle]
pub unsafe extern "C" fn fill_rect(s: *mut Surface, x: c_int, y: c_int, w: c_int, h: c_int, c: u32) {
    draw::fill_rect(&mut canvas(s), clip(), x, y, w, h, c)
}

#[no_mangle]
pub unsafe extern "C" fn fill_vgrad(s: *mut Surface, x: c_int, y: c_int, w: c_int, h: c_int, top: u32, bot: u32) {
    draw::fill_vgrad(&mut canvas(s), clip(), x, y, w, h, top, bot)
}

#[no_mangle]
pub unsafe extern "C" fn fill_rrect(s: *mut Surface, x: c_int, y: c_int, w: c_int, h: c_int, r: c_int, c: u32) {
    draw::fill_rrect(&mut canvas(s), clip(), x, y, w, h, r, c)
}

#[no_mangle]
pub unsafe extern "C" fn fill_rrect_vgrad(s: *mut Surface, x: c_int, y: c_int, w: c_int, h: c_int, r: c_int, top: u32, bot: u32) {
    draw::fill_rrect_vgrad(&mut canvas(s), clip(), x, y, w, h, r, top, bot)
}

#[no_mangle]
pub unsafe extern "C" fn stroke_rrect(s: *mut Surface, x: c_int, y: c_int, w: c_int, h: c_int, r: c_int, c: u32) {
    draw::stroke_rrect(&mut canvas(s), clip(), x, y, w, h, r, c)
}

#[no_mangle]
pub unsafe extern "C" fn fill_circle(s: *mut Surface, cx: c_float, cy: c_float, r: c_float, c: u32) {
    draw::fill_circle(&mut canvas(s), clip(), cx, cy, r, c)
}

#[no_mangle]
pub unsafe extern "C" fn stroke_circle(s: *mut Surface, cx: c_float, cy: c_float, r: c_float, wd: c_float, c: u32) {
    draw::stroke_circle(&mut canvas(s), clip(), cx, cy, r, wd, c)
}

#[no_mangle]
pub unsafe extern "C" fn draw_line(s: *mut Surface, x0: c_float, y0: c_float, x1: c_float, y1: c_float, wd: c_float, c: u32) {
    draw::draw_line(&mut canvas(s), clip(), x0, y0, x1, y1, wd, c)
}

#[no_mangle]
pub unsafe extern "C" fn draw_shadow_off(s: *mut Surface, x: c_int, y: c_int, w: c_int, h: c_int, r: c_int, spread: c_int, alpha: c_int, oy: c_int) {
    draw::draw_shadow_off(&mut canvas(s), clip(), x, y, w, h, r, spread, alpha, oy)
}

#[no_mangle]
pub unsafe extern "C" fn draw_shadow(s: *mut Surface, x: c_int, y: c_int, w: c_int, h: c_int, r: c_int, spread: c_int, alpha: c_int) {
    draw::draw_shadow_off(&mut canvas(s), clip(), x, y, w, h, r, spread, alpha, 0)
}

/* Untuk blit, dst dan src boleh permukaan yang sama (C memakai memcpy per baris): salin
 * sumbernya dulu agar Rust tidak memegang dua referensi ke memori yang sama. */
unsafe fn with_src(dst: *mut Surface, src: *const Surface, f: impl FnOnce(&mut Canvas, &Image)) {
    if std::ptr::eq(dst, src) || (!(*src).px.is_null() && (*src).px == (*dst).px) {
        let copy: Vec<u32> = image(src).px.to_vec();
        let im = Image { px: &copy, w: (*src).w, h: (*src).h, stride: (*src).stride };
        let im = if copy.is_empty() { Image { px: &copy, w: 0, h: 0, stride: 0 } } else { im };
        f(&mut canvas(dst), &im)
    } else {
        f(&mut canvas(dst), &image(src))
    }
}

#[no_mangle]
pub unsafe extern "C" fn blit(dst: *mut Surface, dx: c_int, dy: c_int, src: *const Surface, sx: c_int, sy: c_int, w: c_int, h: c_int) {
    with_src(dst, src, |d, s| draw::blit(d, clip(), dx, dy, s, sx, sy, w, h))
}

#[no_mangle]
pub unsafe extern "C" fn blit_rounded(dst: *mut Surface, dx: c_int, dy: c_int, src: *const Surface, rt: c_int, rb: c_int) {
    with_src(dst, src, |d, s| draw::blit_rounded(d, clip(), dx, dy, s, rt, rb))
}

#[no_mangle]
pub unsafe extern "C" fn blit_scaled(dst: *mut Surface, dx: c_int, dy: c_int, dw: c_int, dh: c_int, src: *const Surface, alpha: c_int) {
    with_src(dst, src, |d, s| draw::blit_scaled(d, clip(), dx, dy, dw, dh, s, alpha))
}

#[no_mangle]
pub unsafe extern "C" fn blit_scaled_rr(dst: *mut Surface, dx: c_int, dy: c_int, dw: c_int, dh: c_int, src: *const Surface, r: c_int, alpha: c_int) {
    with_src(dst, src, |d, s| draw::blit_scaled_rr(d, clip(), dx, dy, dw, dh, s, r, alpha))
}

#[cfg(test)]
mod tests {
    use super::draw::*;

    fn canvas(px: &mut [u32], w: i32, h: i32) -> Canvas<'_> {
        Canvas { px, w, h, stride: w }
    }
    const ALL: Rect = Rect::new(0, 0, 1 << 28, 1 << 28);

    #[test]
    fn rect_ops() {
        let a = Rect::new(0, 0, 10, 10);
        assert_eq!(a.isect(Rect::new(5, 5, 10, 10)), Rect::new(5, 5, 5, 5));
        assert_eq!(a.isect(Rect::new(20, 3, 5, 5)), Rect::new(20, 3, 0, 0));
        assert_eq!(a.union(Rect::new(20, 20, 0, 4)), a);
        assert_eq!(a.union(Rect::new(-2, 4, 4, 10)), Rect::new(-2, 0, 12, 14));
        assert!(a.has(9, 9) && !a.has(10, 0));
    }

    #[test]
    fn blend_mix() {
        assert_eq!(blend(0xFF000000, 0x00FFFFFF, 255), 0xFFFFFFFF);
        assert_eq!(blend(0xFF123456, 0xFFFFFFFF, 0), 0xFF123456);
        assert_eq!(blend(0xFF000000, 0xFFFFFFFF, 128), 0xFF808080);
        assert_eq!(mix(0xFF000000, 0xFFFFFFFF, 0.5), 0xFF808080);
        assert_eq!(mix(0, 0xFFFFFFFF, 2.0), 0xFFFFFFFF);
    }

    #[test]
    fn fill_and_clip() {
        let mut px = vec![0u32; 16 * 16];
        let mut c = canvas(&mut px, 16, 16);
        fill_rect(&mut c, Rect::new(4, 4, 4, 4), -5, -5, 100, 100, 0xFFFF0000);
        let n = px.iter().filter(|&&p| p == 0xFFFF0000).count();
        assert_eq!(n, 16);
    }

    #[test]
    fn shapes_stay_inside() {
        // primitif di tepi dan di luar permukaan tidak boleh panik
        let mut px = vec![0u32; 20 * 12];
        let mut c = canvas(&mut px, 20, 12);
        for &(x, y) in &[(-30, -30), (-3, -3), (15, 8), (40, 40)] {
            fill_rrect(&mut c, ALL, x, y, 10, 10, 4, 0x80FF00FF);
            stroke_rrect(&mut c, ALL, x, y, 10, 10, 4, 0xFF00FF00);
            fill_circle(&mut c, ALL, x as f32, y as f32, 6.5, 0xFF0000FF);
            stroke_circle(&mut c, ALL, x as f32, y as f32, 5.0, 1.5, 0xFF0000FF);
            draw_line(&mut c, ALL, x as f32, y as f32, 10.0, 5.0, 2.0, 0xFFFFFFFF);
            draw_shadow_off(&mut c, ALL, x, y, 8, 8, 3, 6, 120, 2);
        }
        let src = vec![0xFF336699u32; 7 * 5];
        let im = Image { px: &src, w: 7, h: 5, stride: 7 };
        blit(&mut c, ALL, 18, -2, &im, -3, 1, 9, 9);
        blit_rounded(&mut c, ALL, -2, 9, &im, 2, 2);
        blit_scaled(&mut c, ALL, -4, -4, 30, 30, &im, 200);
        blit_scaled_rr(&mut c, ALL, 3, 3, 40, 3, &im, 6, 255);
    }

    #[test]
    fn circle_symmetric() {
        let mut px = vec![0u32; 21 * 21];
        let mut c = canvas(&mut px, 21, 21);
        fill_circle(&mut c, ALL, 10.5, 10.5, 7.0, 0xFFFFFFFF);
        for y in 0..21 {
            for x in 0..21 {
                assert_eq!(px[y * 21 + x], px[y * 21 + (20 - x)]);
                assert_eq!(px[y * 21 + x], px[x * 21 + y]);
            }
        }
    }
}
