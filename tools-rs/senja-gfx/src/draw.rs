//! Primitif gambar software dengan anti-aliasing, setara piksel demi piksel dengan
//! desktop/src/gfx.c. Urutan operasi float sengaja disamakan dengan C (tanpa FMA,
//! kiri ke kanan) agar hasilnya identik bit demi bit; lihat difftest/.

use std::sync::Mutex;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Rect {
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
}

impl Rect {
    pub const fn new(x: i32, y: i32, w: i32, h: i32) -> Rect {
        Rect { x, y, w, h }
    }
    pub fn empty(self) -> bool {
        self.w <= 0 || self.h <= 0
    }
    pub fn has(self, x: i32, y: i32) -> bool {
        x >= self.x && y >= self.y && x < self.x + self.w && y < self.y + self.h
    }
    pub fn inflate(self, d: i32) -> Rect {
        Rect::new(self.x - d, self.y - d, self.w + 2 * d, self.h + 2 * d)
    }
    pub fn isect(self, b: Rect) -> Rect {
        let x0 = self.x.max(b.x);
        let y0 = self.y.max(b.y);
        let x1 = (self.x + self.w).min(b.x + b.w);
        let y1 = (self.y + self.h).min(b.y + b.h);
        let r = Rect::new(x0, y0, x1 - x0, y1 - y0);
        if r.w <= 0 || r.h <= 0 {
            Rect::new(x0, y0, 0, 0)
        } else {
            r
        }
    }
    pub fn union(self, b: Rect) -> Rect {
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
        Rect::new(x0, y0, x1 - x0, y1 - y0)
    }
}

/// Permukaan gambar 0xAARRGGBB: `px[y * stride + x]`.
pub struct Canvas<'a> {
    pub px: &'a mut [u32],
    pub w: i32,
    pub h: i32,
    pub stride: i32,
}

/// Sumber yang hanya dibaca (blit).
pub struct Image<'a> {
    pub px: &'a [u32],
    pub w: i32,
    pub h: i32,
    pub stride: i32,
}

impl Canvas<'_> {
    fn row(&mut self, y: i32) -> &mut [u32] {
        let o = (y * self.stride) as usize;
        &mut self.px[o..o + self.w as usize]
    }
    /// kotak (x,y,w,h) dipotong klip dan batas permukaan
    fn bounds(&self, clip: Rect, x: i32, y: i32, w: i32, h: i32) -> Rect {
        Rect::new(x, y, w, h).isect(clip).isect(Rect::new(0, 0, self.w, self.h))
    }
}

impl Image<'_> {
    fn row(&self, y: i32) -> &[u32] {
        let o = (y * self.stride) as usize;
        &self.px[o..o + self.w as usize]
    }
}

// MIN/MAX/CLAMP seperti makro C (perbandingan yang sama, juga untuk float)
#[inline]
fn fmin(a: f32, b: f32) -> f32 {
    if a < b { a } else { b }
}
#[inline]
fn fmax(a: f32, b: f32) -> f32 {
    if a > b { a } else { b }
}
#[inline]
fn fclamp(v: f32, lo: f32, hi: f32) -> f32 {
    if v < lo { lo } else if v > hi { hi } else { v }
}
#[inline]
fn iclamp(v: i32, lo: i32, hi: i32) -> i32 {
    if v < lo { lo } else if v > hi { hi } else { v }
}

#[inline]
pub fn blend(d: u32, s: u32, a: i32) -> u32 {
    if a >= 255 {
        return s | 0xFF00_0000;
    }
    if a <= 0 {
        return d;
    }
    let ia = (256 - (a + (a >> 7))) as u32;
    let sa = (a + (a >> 7)) as u32;
    let rb = (((s & 0xFF00FF) * sa + (d & 0xFF00FF) * ia) >> 8) & 0xFF00FF;
    let g = (((s & 0x00FF00) * sa + (d & 0x00FF00) * ia) >> 8) & 0x00FF00;
    0xFF00_0000 | rb | g
}

pub fn mix(a: u32, b: u32, t: f32) -> u32 {
    let t = fclamp(t, 0.0, 1.0);
    let mut out = 0u32;
    for r in (0..32).step_by(8) {
        let ca = ((a >> r) & 255) as f32;
        let cb = ((b >> r) & 255) as f32;
        out |= ((ca + (cb - ca) * t + 0.5) as u32) << r;
    }
    out
}

#[inline]
fn put(p: &mut u32, c: u32, cov: f32) {
    let a = ((c >> 24) as f32 * cov + 0.5) as i32;
    if a <= 0 {
        return;
    }
    *p = blend(*p, c, a);
}

pub fn fill_rect(s: &mut Canvas, clip: Rect, x: i32, y: i32, w: i32, h: i32, c: u32) {
    let b = s.bounds(clip, x, y, w, h);
    let a = (c >> 24) as i32;
    if b.empty() || a == 0 {
        return;
    }
    for yy in b.y..b.y + b.h {
        let p = &mut s.row(yy)[b.x as usize..(b.x + b.w) as usize];
        if a == 255 {
            p.fill(c);
        } else {
            p.iter_mut().for_each(|v| *v = blend(*v, c, a));
        }
    }
}

pub fn fill_vgrad(s: &mut Canvas, clip: Rect, x: i32, y: i32, w: i32, h: i32, top: u32, bot: u32) {
    let b = s.bounds(clip, x, y, w, h);
    if b.empty() {
        return;
    }
    for yy in b.y..b.y + b.h {
        let c = mix(top, bot, if h > 1 { (yy - y) as f32 / (h - 1) as f32 } else { 0.0 });
        let a = (c >> 24) as i32;
        s.row(yy)[b.x as usize..(b.x + b.w) as usize].iter_mut().for_each(|v| *v = blend(*v, c, a));
    }
}

/// cakupan (0..1) titik (fx,fy) di dalam rounded-rect
#[inline]
fn corner_cov(fx: f32, fy: f32, x: f32, y: f32, w: f32, h: f32, r: f32) -> f32 {
    let cx = if fx < x + r {
        x + r
    } else if fx > x + w - r {
        x + w - r
    } else {
        return 1.0;
    };
    let cy = if fy < y + r {
        y + r
    } else if fy > y + h - r {
        y + h - r
    } else {
        return 1.0;
    };
    let dx = fx - cx;
    let dy = fy - cy;
    let d = (dx * dx + dy * dy).sqrt() - r;
    fclamp(0.5 - d, 0.0, 1.0)
}

fn rrect_impl(s: &mut Canvas, clip: Rect, x: i32, y: i32, w: i32, h: i32, r: i32, top: u32, bot: u32, grad: bool) {
    if w <= 0 || h <= 0 {
        return;
    }
    let r = r.min(w.min(h) / 2);
    let b = s.bounds(clip, x, y, w, h);
    if b.empty() {
        return;
    }
    for yy in b.y..b.y + b.h {
        let c = if grad { mix(top, bot, if h > 1 { (yy - y) as f32 / (h - 1) as f32 } else { 0.0 }) } else { top };
        let a = (c >> 24) as i32;
        if a == 0 {
            continue;
        }
        let row = s.row(yy);
        let corner = yy < y + r || yy >= y + h - r;
        if !corner {
            row[b.x as usize..(b.x + b.w) as usize].iter_mut().for_each(|v| *v = blend(*v, c, a));
            continue;
        }
        let fy = yy as f32 + 0.5;
        for xx in b.x..b.x + b.w {
            let cov = if xx >= x + r && xx < x + w - r {
                1.0
            } else {
                corner_cov(xx as f32 + 0.5, fy, x as f32, y as f32, w as f32, h as f32, r as f32)
            };
            let p = &mut row[xx as usize];
            if cov >= 1.0 {
                *p = blend(*p, c, a);
            } else if cov > 0.0 {
                *p = blend(*p, c, (a as f32 * cov + 0.5) as i32);
            }
        }
    }
}

pub fn fill_rrect(s: &mut Canvas, clip: Rect, x: i32, y: i32, w: i32, h: i32, r: i32, c: u32) {
    rrect_impl(s, clip, x, y, w, h, r, c, c, false);
}

pub fn fill_rrect_vgrad(s: &mut Canvas, clip: Rect, x: i32, y: i32, w: i32, h: i32, r: i32, top: u32, bot: u32) {
    rrect_impl(s, clip, x, y, w, h, r, top, bot, true);
}

pub fn stroke_rrect(s: &mut Canvas, clip: Rect, x: i32, y: i32, w: i32, h: i32, r: i32, c: u32) {
    if w <= 2 || h <= 2 {
        return;
    }
    let r = r.min(w.min(h) / 2);
    let b = s.bounds(clip, x, y, w, h);
    if b.empty() {
        return;
    }
    let a = (c >> 24) as i32;
    let (fxo, fyo, fw, fh, fr) = (x as f32, y as f32, w as f32, h as f32, r as f32);
    let (fxi, fyi, fwi, fhi, fri) = ((x + 1) as f32, (y + 1) as f32, (w - 2) as f32, (h - 2) as f32, (r - 1).max(0) as f32);
    for yy in b.y..b.y + b.h {
        let row = s.row(yy);
        let band = yy < y + r + 1 || yy >= y + h - r - 1;
        let fy = yy as f32 + 0.5;
        let mut xx = b.x;
        while xx < b.x + b.w {
            if !band && xx > x && xx < x + w - 1 {
                xx = x + w - 1; // lompat ke sisi kanan (C: xx = x + w - 2; continue)
                continue;
            }
            let fx = xx as f32 + 0.5;
            let co = corner_cov(fx, fy, fxo, fyo, fw, fh, fr);
            let ci = if xx <= x || yy <= y || xx >= x + w - 1 || yy >= y + h - 1 {
                0.0
            } else {
                corner_cov(fx, fy, fxi, fyi, fwi, fhi, fri)
            };
            let cov = co - ci;
            if cov > 0.0 {
                let p = &mut row[xx as usize];
                *p = blend(*p, c, (a as f32 * cov + 0.5) as i32);
            }
            xx += 1;
        }
    }
}

pub fn fill_circle(s: &mut Canvas, clip: Rect, cx: f32, cy: f32, r: f32, c: u32) {
    let b = s.bounds(clip, (cx - r - 1.0).floor() as i32, (cy - r - 1.0).floor() as i32, (2.0 * r + 3.0) as i32, (2.0 * r + 3.0) as i32);
    for y in b.y..b.y + b.h {
        let row = s.row(y);
        for x in b.x..b.x + b.w {
            let dx = x as f32 + 0.5 - cx;
            let dy = y as f32 + 0.5 - cy;
            let cov = r - (dx * dx + dy * dy).sqrt() + 0.5;
            if cov > 0.0 {
                put(&mut row[x as usize], c, fmin(cov, 1.0));
            }
        }
    }
}

pub fn stroke_circle(s: &mut Canvas, clip: Rect, cx: f32, cy: f32, r: f32, wd: f32, c: u32) {
    let rr = r + wd;
    let b = s.bounds(clip, (cx - rr - 1.0).floor() as i32, (cy - rr - 1.0).floor() as i32, (2.0 * rr + 3.0) as i32, (2.0 * rr + 3.0) as i32);
    for y in b.y..b.y + b.h {
        let row = s.row(y);
        for x in b.x..b.x + b.w {
            let dx = x as f32 + 0.5 - cx;
            let dy = y as f32 + 0.5 - cy;
            let cov = wd / 2.0 - ((dx * dx + dy * dy).sqrt() - r).abs() + 0.5;
            if cov > 0.0 {
                put(&mut row[x as usize], c, fmin(cov, 1.0));
            }
        }
    }
}

pub fn draw_line(s: &mut Canvas, clip: Rect, x0: f32, y0: f32, x1: f32, y1: f32, wd: f32, c: u32) {
    let hw = wd / 2.0;
    let bx = (fmin(x0, x1) - hw - 1.0).floor() as i32;
    let by = (fmin(y0, y1) - hw - 1.0).floor() as i32;
    let bw = ((x1 - x0).abs() + wd + 3.0) as i32;
    let bh = ((y1 - y0).abs() + wd + 3.0) as i32;
    let b = s.bounds(clip, bx, by, bw, bh);
    let vx = x1 - x0;
    let vy = y1 - y0;
    let ll = vx * vx + vy * vy;
    for y in b.y..b.y + b.h {
        let row = s.row(y);
        for x in b.x..b.x + b.w {
            let px = x as f32 + 0.5 - x0;
            let py = y as f32 + 0.5 - y0;
            let t = if ll > 0.0 { fclamp((px * vx + py * vy) / ll, 0.0, 1.0) } else { 0.0 };
            let dx = px - vx * t;
            let dy = py - vy * t;
            let cov = hw - (dx * dx + dy * dy).sqrt() + 0.5;
            if cov > 0.0 {
                put(&mut row[x as usize], c, fmin(cov, 1.0));
            }
        }
    }
}

/* Bayangan lembut: alfa hanya bergantung pada jarak bulat piksel ke tepi terdekat (ix, iy),
 * jadi dihitung sekali per (r, spread, alpha) ke tabel; menggambar tinggal mencari di tabel. */
struct ShadowTab {
    r: i32,
    spread: i32,
    alpha: i32,
    lo: i32,
    n: i32,
    a: Vec<u8>,
}

impl ShadowTab {
    fn new(r: i32, spread: i32, alpha: i32) -> ShadowTab {
        // ix <= lo: q <= 0 (di dalam), nilainya sama dengan di lo; ix >= lo + n - 1: di luar spread
        let lo = (0.5 - r as f32).floor() as i32;
        let n = spread + 2 * r + 3;
        let mut a = vec![0u8; (n * n) as usize];
        for j in 0..n {
            for i in 0..n {
                let qx = (lo + i) as f32 - 0.5 + r as f32;
                let qy = (lo + j) as f32 - 0.5 + r as f32;
                let ox = fmax(qx, 0.0);
                let oy = fmax(qy, 0.0);
                let sd = (ox * ox + oy * oy).sqrt() + fmin(fmax(qx, qy), 0.0) - r as f32;
                let tt = if sd <= 0.0 { 1.0 } else { 1.0 - sd / spread as f32 };
                a[(j * n + i) as usize] = if tt <= 0.0 { 0 } else { (alpha as f32 * tt * tt) as i32 as u8 };
            }
        }
        ShadowTab { r, spread, alpha, lo, n, a }
    }
}

struct ShadowCache {
    tabs: Vec<ShadowTab>,
    next: usize,
}

static SHADOWS: Mutex<ShadowCache> = Mutex::new(ShadowCache { tabs: Vec::new(), next: 0 });

pub fn draw_shadow_off(s: &mut Canvas, clip: Rect, x: i32, y: i32, w: i32, h: i32, r: i32, spread: i32, alpha: i32, oy: i32) {
    let sy = y + oy;
    let b = s.bounds(clip, x - spread, sy - spread, w + 2 * spread, h + 2 * spread);
    if b.empty() || spread <= 0 || alpha <= 0 {
        return;
    }
    let alpha = alpha.min(255);
    let mut cache = SHADOWS.lock().unwrap_or_else(|e| e.into_inner());
    let i = match cache.tabs.iter().position(|t| t.r == r && t.spread == spread && t.alpha == alpha) {
        Some(i) => i,
        None => {
            let t = ShadowTab::new(r, spread, alpha);
            let i = cache.next;
            if i < cache.tabs.len() {
                cache.tabs[i] = t;
            } else {
                cache.tabs.push(t);
            }
            cache.next = (i + 1) % 8;
            i
        }
    };
    let t = &cache.tabs[i];
    let cx = x as f32 + w as f32 / 2.0;
    let cy = sy as f32 + h as f32 / 2.0;
    for yy in b.y..b.y + b.h {
        let row = s.row(yy);
        let covered_row = yy >= y + r && yy < y + h - r;
        let iy = if (yy as f32 + 0.5) < cy { sy - yy } else { yy - (sy + h - 1) };
        let to = (iclamp(iy - t.lo, 0, t.n - 1) * t.n) as usize;
        let trow = &t.a[to..to + t.n as usize];
        let mut xx = b.x;
        while xx < b.x + b.w {
            if covered_row && xx >= x + 1 && xx < x + w - 1 {
                xx = x + w - 1; // dilewati: tertutup objek itu sendiri
                continue;
            }
            let ix = if (xx as f32 + 0.5) < cx { x - xx } else { xx - (x + w - 1) };
            let a = trow[iclamp(ix - t.lo, 0, t.n - 1) as usize] as i32;
            if a > 0 {
                let p = &mut row[xx as usize];
                *p = blend(*p, 0, a);
            }
            xx += 1;
        }
    }
}

/// Salin kotak dari src. Piksel yang di luar src (pemanggil keliru) dilewati, bukan dibaca liar.
pub fn blit(dst: &mut Canvas, clip: Rect, dx: i32, dy: i32, src: &Image, sx: i32, sy: i32, w: i32, h: i32) {
    let b = dst.bounds(clip, dx, dy, w, h);
    if b.empty() {
        return;
    }
    let ox = b.x - dx + sx;
    let oy = b.y - dy + sy;
    // kolom yang sah: ox + i di [0, src.w)
    let i0 = (-ox).max(0);
    let i1 = b.w.min(src.w - ox);
    if i0 >= i1 {
        return;
    }
    for y in 0..b.h {
        if oy + y < 0 || oy + y >= src.h {
            continue;
        }
        let sr = &src.row(oy + y)[(ox + i0) as usize..(ox + i1) as usize];
        dst.row(b.y + y)[(b.x + i0) as usize..(b.x + i1) as usize].copy_from_slice(sr);
    }
}

pub fn blit_rounded(dst: &mut Canvas, clip: Rect, dx: i32, dy: i32, src: &Image, rt: i32, rb: i32) {
    let (w, h) = (src.w, src.h);
    let b = dst.bounds(clip, dx, dy, w, h);
    if b.empty() {
        return;
    }
    for y in b.y..b.y + b.h {
        let sy = y - dy;
        let sp = src.row(sy);
        let dp = dst.row(y);
        let r = if sy < rt { rt } else if sy >= h - rb { rb } else { 0 };
        if r == 0 {
            dp[b.x as usize..(b.x + b.w) as usize].copy_from_slice(&sp[(b.x - dx) as usize..(b.x - dx + b.w) as usize]);
            continue;
        }
        for x in b.x..b.x + b.w {
            let sx = x - dx;
            if sx >= r && sx < w - r {
                dp[x as usize] = sp[sx as usize];
                continue;
            }
            // terhadap rounded-rect dengan radius r pada sisi yang relevan
            let fx = sx as f32 + 0.5;
            let fy = sy as f32 + 0.5;
            let cx = if sx < r { r } else { w - r } as f32;
            let cy = if sy < rt { rt } else { h - rb } as f32;
            let ddx = fx - cx;
            let ddy = fy - cy;
            let d = (ddx * ddx + ddy * ddy).sqrt() - r as f32;
            let mut cov = fclamp(0.5 - d, 0.0, 1.0);
            if (sy < rt && fy > cy) || (sy >= h - rb && fy < cy) {
                cov = 1.0;
            }
            if cov >= 1.0 {
                dp[x as usize] = sp[sx as usize];
            } else if cov > 0.0 {
                dp[x as usize] = blend(dp[x as usize], sp[sx as usize], (255.0 * cov) as i32);
            }
        }
    }
}

pub fn blit_scaled(dst: &mut Canvas, clip: Rect, dx: i32, dy: i32, dw: i32, dh: i32, src: &Image, alpha: i32) {
    let b = dst.bounds(clip, dx, dy, dw, dh);
    if b.empty() || dw <= 0 || dh <= 0 || src.w <= 0 || src.h <= 0 {
        return;
    }
    let (sw, sh) = (src.w as f32, src.h as f32);
    for y in b.y..b.y + b.h {
        let fy = ((y - dy) as f32 + 0.25) * sh / dh as f32;
        let fy2 = ((y - dy) as f32 + 0.75) * sh / dh as f32;
        let r0 = src.row(iclamp(fy as i32, 0, src.h - 1));
        let r1 = src.row(iclamp(fy2 as i32, 0, src.h - 1));
        let out = dst.row(y);
        for x in b.x..b.x + b.w {
            let fx = ((x - dx) as f32 + 0.25) * sw / dw as f32;
            let fx2 = ((x - dx) as f32 + 0.75) * sw / dw as f32;
            let sx0 = iclamp(fx as i32, 0, src.w - 1) as usize;
            let sx1 = iclamp(fx2 as i32, 0, src.w - 1) as usize;
            let p = [r0[sx0], r0[sx1], r1[sx0], r1[sx1]];
            let (mut rr, mut gg, mut bb) = (0u32, 0u32, 0u32);
            for q in p {
                rr += (q >> 16) & 255;
                gg += (q >> 8) & 255;
                bb += q & 255;
            }
            let c = 0xFF00_0000 | (rr / 4) << 16 | (gg / 4) << 8 | (bb / 4);
            out[x as usize] = blend(out[x as usize], c, alpha);
        }
    }
}

/// src diskalakan ke (dx,dy,dw,dh) dengan sampel bilinear, sudut membulat r dan alfa 0..255
/// (animasi jendela). Titik tetap 8 bit.
pub fn blit_scaled_rr(dst: &mut Canvas, clip: Rect, dx: i32, dy: i32, dw: i32, dh: i32, src: &Image, r: i32, alpha: i32) {
    let b = dst.bounds(clip, dx, dy, dw, dh);
    if b.empty() || dw <= 0 || dh <= 0 || alpha <= 0 || src.w <= 0 || src.h <= 0 {
        return;
    }
    let r = r.min(dw.min(dh) / 2);
    let stx = (src.w as f32 * 256.0 / dw as f32) as i32;
    let sty = (src.h as f32 * 256.0 / dh as f32) as i32;
    for y in b.y..b.y + b.h {
        let fy = iclamp((y - dy) * sty + sty / 2 - 128, 0, (src.h - 1) * 256);
        let y0 = fy >> 8;
        let y1 = (y0 + 1).min(src.h - 1);
        let wy = (fy & 255) as u32;
        let r0 = src.row(y0);
        let r1 = src.row(y1);
        let out = dst.row(y);
        let corner = y < dy + r || y >= dy + dh - r;
        for x in b.x..b.x + b.w {
            let mut a = alpha;
            if corner && (x < dx + r || x >= dx + dw - r) {
                let cov = corner_cov(x as f32 + 0.5, y as f32 + 0.5, dx as f32, dy as f32, dw as f32, dh as f32, r as f32);
                if cov <= 0.0 {
                    continue;
                }
                a = (a as f32 * cov + 0.5) as i32;
            }
            let fx = iclamp((x - dx) * stx + stx / 2 - 128, 0, (src.w - 1) * 256);
            let x0 = (fx >> 8) as usize;
            let x1 = ((fx >> 8) + 1).min(src.w - 1) as usize;
            let wx = (fx & 255) as u32;
            let (p00, p01, p10, p11) = (r0[x0], r0[x1], r1[x0], r1[x1]);
            let mut c = 0u32;
            for sh in (0..24).step_by(8) {
                let t = (((p00 >> sh) & 255) * (256 - wx) + ((p01 >> sh) & 255) * wx) >> 8;
                let u = (((p10 >> sh) & 255) * (256 - wx) + ((p11 >> sh) & 255) * wx) >> 8;
                c |= ((t * (256 - wy) + u * wy) >> 8) << sh;
            }
            out[x as usize] = blend(out[x as usize], c, a);
        }
    }
}
