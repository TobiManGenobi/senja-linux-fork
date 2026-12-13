//! Teks Senja Desktop: memuat font, tata letak (kerning lewat shaping swash untuk font UI),
//! rasterisasi glyph ber-hinting dengan posisi subpiksel 1/4 piksel, cache, dan menggambar
//! ke piksel 0xAARRGGBB. Tanpa FFI; lib.rs menyambungkannya ke API C sde.h.

use std::collections::HashMap;
use std::hash::{BuildHasherDefault, Hasher};
use swash::scale::{Render, ScaleContext, Source};
use swash::shape::ShapeContext;
use swash::zeno::{Format, Vector};
use swash::FontRef;

pub const FONT_UI: usize = 0;
pub const FONT_UI_BOLD: usize = 1;
pub const FONT_MONO: usize = 2;
pub const FONT_MONO_BOLD: usize = 3;
pub const FONT_COUNT: usize = 4;
pub const FILES: [&str; FONT_COUNT] =
    ["Inter-Regular.ttf", "Inter-SemiBold.ttf", "JetBrainsMono-Regular.ttf", "JetBrainsMono-Bold.ttf"];

/// Posisi subpiksel: x dibulatkan ke 1/SUBPX piksel (font UI saja; font mono tetap di piksel bulat
/// agar sel terminal dan editor tajam dan sejajar).
const SUBPX: f32 = 4.0;
const CACHE_MAX: usize = 8192;

fn is_mono(font: usize) -> bool {
    font == FONT_MONO || font == FONT_MONO_BOLD
}

pub struct Face {
    font: FontRef<'static>,
    ascent: f32, // hhea, satuan font (sama dengan stb_truetype sebelumnya)
    descent: f32,
    upem: f32,
}

impl Face {
    pub fn load(data: &'static [u8]) -> Option<Face> {
        let font = FontRef::from_index(data, 0)?;
        let hhea = font.table(u32::from_be_bytes(*b"hhea"))?;
        let head = font.table(u32::from_be_bytes(*b"head"))?;
        if hhea.len() < 8 || head.len() < 20 {
            return None;
        }
        let i16_at = |t: &[u8], o: usize| i16::from_be_bytes([t[o], t[o + 1]]) as f32;
        let upem = u16::from_be_bytes([head[18], head[19]]) as f32;
        if upem <= 0.0 {
            return None;
        }
        Some(Face { font, ascent: i16_at(hhea, 4), descent: i16_at(hhea, 6), upem })
    }
}

/// Hash cepat (gaya FxHash) untuk cache glyph: kuncinya dari program sendiri, tidak perlu
/// tahan serangan seperti SipHash bawaan.
#[derive(Default)]
struct Fx(u64);
impl Hasher for Fx {
    fn finish(&self) -> u64 {
        self.0
    }
    fn write(&mut self, b: &[u8]) {
        for &x in b {
            self.write_u64(x as u64);
        }
    }
    fn write_u8(&mut self, x: u8) {
        self.write_u64(x as u64)
    }
    fn write_u16(&mut self, x: u16) {
        self.write_u64(x as u64)
    }
    fn write_u32(&mut self, x: u32) {
        self.write_u64(x as u64)
    }
    fn write_usize(&mut self, x: usize) {
        self.write_u64(x as u64)
    }
    fn write_u64(&mut self, x: u64) {
        self.0 = (self.0.rotate_left(5) ^ x).wrapping_mul(0x51_7c_c1_b7_27_22_0a_95);
    }
}
type FxMap<K, V> = HashMap<K, V, BuildHasherDefault<Fx>>;

#[derive(Hash, PartialEq, Eq, Clone, Copy)]
struct Key {
    face: u8,
    size: u16,
    gid: u16,
    bin: u8,
}

pub struct Glyph {
    pub left: i32,
    pub top: i32,
    pub w: u32,
    pub h: u32,
    pub data: Vec<u8>,
}

/// Satu glyph hasil tata letak: x adalah posisi pena (piksel, pecahan) relatif awal teks.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Placed {
    pub face: u8,
    pub gid: u16,
    pub x: f32,
    pub y: f32,
    /// indeks karakter sumber (untuk memotong teks)
    pub ch: u32,
}

/// Target gambar: piksel 0xAARRGGBB dengan klip.
pub struct Target<'a> {
    pub px: &'a mut [u32],
    pub w: i32,
    pub h: i32,
    pub stride: i32,
    /// klip (x, y, w, h) yang sudah dipotong ke ukuran target
    pub clip: (i32, i32, i32, i32),
}

pub struct Fonts {
    faces: Vec<Face>,
    /// font sde (FONT_*) -> indeks faces; None bila tidak ada font sama sekali
    map: [Option<u8>; FONT_COUNT],
    scale: ScaleContext,
    shape: ShapeContext,
    glyphs: FxMap<Key, Glyph>,
    advances: FxMap<(u8, u16, u16), f32>,
    /// tata letak teks UI yang sudah dibentuk (menu, judul, label dock digambar ulang tiap frame)
    layouts: FxMap<(u8, u16, Vec<u32>), (Vec<Placed>, f32)>,
}

/// Campur warna s ke d dengan alfa a (0..255); sama persis dengan blend() di gfx.c.
#[inline]
pub fn blend(d: u32, s: u32, a: i32) -> u32 {
    if a >= 255 {
        return s | 0xFF00_0000;
    }
    if a <= 0 {
        return d;
    }
    let a = a as u32;
    let ia = 256 - (a + (a >> 7));
    let sa = a + (a >> 7);
    let rb = (((s & 0xFF00FF) * sa + (d & 0xFF00FF) * ia) >> 8) & 0xFF00FF;
    let g = (((s & 0x00FF00) * sa + (d & 0x00FF00) * ia) >> 8) & 0x00FF00;
    0xFF00_0000 | rb | g
}

/// Kurva cakupan -> alfa: sedikit menebalkan tepi agar teks kecil tidak tampak tipis.
#[inline]
pub fn coverage(a: u8) -> i32 {
    let a = a as i32;
    a + (((255 - a) * a) >> 9)
}

impl Fonts {
    /// faces[i] untuk FONT_i; yang None diganti font lain yang ada (seperti font.c).
    pub fn new(loaded: Vec<Option<Face>>) -> Fonts {
        let mut faces = Vec::new();
        let mut map = [None; FONT_COUNT];
        for (i, f) in loaded.into_iter().enumerate().take(FONT_COUNT) {
            if let Some(f) = f {
                map[i] = Some(faces.len() as u8);
                faces.push(f);
            }
        }
        let first = map.iter().flatten().next().copied();
        for m in map.iter_mut() {
            if m.is_none() {
                *m = first;
            }
        }
        Fonts {
            faces,
            map,
            scale: ScaleContext::new(),
            shape: ShapeContext::new(),
            glyphs: FxMap::default(),
            advances: FxMap::default(),
            layouts: FxMap::default(),
        }
    }

    pub fn any(&self) -> bool {
        !self.faces.is_empty()
    }

    fn face(&self, font: usize) -> Option<u8> {
        self.map.get(font).copied().flatten()
    }

    pub fn ascent(&self, font: usize, size: i32) -> i32 {
        match self.face(font) {
            Some(f) => {
                let f = &self.faces[f as usize];
                (f.ascent * size as f32 / f.upem).ceil() as i32
            }
            None => size,
        }
    }

    pub fn descent(&self, font: usize, size: i32) -> i32 {
        match self.face(font) {
            Some(f) => {
                let f = &self.faces[f as usize];
                (-f.descent * size as f32 / f.upem).ceil() as i32
            }
            None => size / 4,
        }
    }

    fn gid(&self, face: u8, cp: u32) -> u16 {
        self.faces[face as usize].font.charmap().map(cp)
    }

    fn find(&self, font: usize, cp: u32) -> Option<(u8, u16)> {
        let f = self.face(font)?;
        let g = self.gid(f, cp);
        if g != 0 {
            return Some((f, g));
        }
        let alt = if is_mono(font) { FONT_UI } else { FONT_MONO };
        let a = self.face(alt)?;
        let g = self.gid(a, cp);
        (g != 0).then_some((a, g))
    }

    /// glyph untuk cp: font ini, font cadangan, lalu U+FFFD, lalu '?'
    fn resolve(&self, font: usize, cp: u32) -> Option<(u8, u16)> {
        if let Some(r) = self.find(font, cp) {
            return Some(r);
        }
        if cp > 32 && cp != '?' as u32 {
            if cp != 0xFFFD {
                if let Some(r) = self.find(font, 0xFFFD) {
                    return Some(r);
                }
            }
            return self.find(font, '?' as u32);
        }
        self.face(font).map(|f| (f, 0)) // kontrol/spasi tanpa glyph: .notdef
    }

    fn advance(&mut self, face: u8, size: i32, gid: u16) -> f32 {
        let key = (face, size.clamp(0, 65535) as u16, gid);
        if let Some(&a) = self.advances.get(&key) {
            return a;
        }
        let a = self.faces[face as usize].font.glyph_metrics(&[]).scale(size as f32).advance_width(gid);
        if self.advances.len() > CACHE_MAX {
            self.advances.clear();
        }
        self.advances.insert(key, a);
        a
    }

    /// Lebar glyph cp (piksel, pecahan); size/2 bila tidak ada font.
    pub fn glyph_advance(&mut self, font: usize, size: i32, cp: u32) -> f32 {
        match self.resolve(font, cp) {
            Some((f, g)) => self.advance(f, size, g),
            None => size as f32 / 2.0,
        }
    }

    /// Tata letak teks. Font UI dibentuk (shaping) dengan kerning; font mono satu glyph per
    /// karakter. Mengembalikan glyph dan lebar total (pecahan).
    pub fn layout(&mut self, font: usize, size: i32, text: &[u32]) -> (Vec<Placed>, f32) {
        let mut out = Vec::with_capacity(text.len());
        let mut pen = 0f32;
        let Some(face) = self.face(font) else {
            return (out, size as f32 / 2.0 * text.len() as f32);
        };
        if is_mono(font) || size <= 0 {
            for (i, &cp) in text.iter().enumerate() {
                if let Some((f, g)) = self.resolve(font, cp) {
                    out.push(Placed { face: f, gid: g, x: pen, y: 0.0, ch: i as u32 });
                    pen += self.advance(f, size, g);
                }
            }
            return (out, pen);
        }
        let key = (font as u8, size.clamp(0, 65535) as u16, text.to_vec());
        if let Some((g, w)) = self.layouts.get(&key) {
            return (g.clone(), *w);
        }
        let r = self.shape_ui(font, face, size, text);
        if self.layouts.len() >= 1024 {
            self.layouts.clear();
        }
        if text.len() <= 256 {
            self.layouts.insert(key, r.clone());
        }
        r
    }

    fn shape_ui(&mut self, font: usize, face: u8, size: i32, text: &[u32]) -> (Vec<Placed>, f32) {
        let mut out = Vec::with_capacity(text.len());
        let mut pen = 0f32;
        // shaping: karakter -> string; offset byte tiap karakter untuk memetakan balik cluster
        let mut s = String::with_capacity(text.len());
        let mut starts = Vec::with_capacity(text.len());
        for &cp in text {
            starts.push(s.len() as u32);
            s.push(char::from_u32(cp).unwrap_or('\u{FFFD}'));
        }
        let mut clusters: Vec<(u32, Vec<(u16, f32, f32, f32)>)> = Vec::with_capacity(text.len());
        {
            let fr = self.faces[face as usize].font;
            let mut shaper = self.shape.builder(fr).size(size as f32).features(&[("kern", 1)]).build();
            shaper.add_str(&s);
            shaper.shape_with(|c| {
                clusters.push((c.source.start, c.glyphs.iter().map(|g| (g.id, g.x, g.y, g.advance)).collect()));
            });
        }
        for (start, glyphs) in clusters {
            let ci = starts.partition_point(|&o| o < start) as u32;
            let missing = glyphs.is_empty() || glyphs.iter().any(|g| g.0 == 0);
            if missing {
                // tidak ada di font ini: per karakter lewat cadangan (tanpa kerning)
                let cp = text.get(ci as usize).copied().unwrap_or(0xFFFD);
                if let Some((f, g)) = self.resolve(font, cp) {
                    out.push(Placed { face: f, gid: g, x: pen, y: 0.0, ch: ci });
                    pen += self.advance(f, size, g);
                }
                continue;
            }
            for (gid, gx, gy, adv) in glyphs {
                out.push(Placed { face, gid, x: pen + gx, y: -gy, ch: ci });
                pen += adv;
            }
        }
        (out, pen)
    }

    fn glyph(&mut self, face: u8, size: i32, gid: u16, bin: u8) -> Option<&Glyph> {
        let key = Key { face, size: size.clamp(0, 65535) as u16, gid, bin };
        if !self.glyphs.contains_key(&key) {
            if self.glyphs.len() >= CACHE_MAX {
                self.glyphs.clear(); // penuh: kosongkan semua (seperti font.c)
            }
            let fr = self.faces[face as usize].font;
            let mut scaler = self.scale.builder(fr).size(size as f32).hint(true).build();
            let img = Render::new(&[Source::Outline])
                .format(Format::Alpha)
                .offset(Vector::new(bin as f32 / SUBPX, 0.0))
                .render(&mut scaler, gid);
            let g = match img {
                Some(i) => Glyph {
                    left: i.placement.left,
                    top: i.placement.top,
                    w: i.placement.width,
                    h: i.placement.height,
                    data: i.data,
                },
                None => Glyph { left: 0, top: 0, w: 0, h: 0, data: Vec::new() },
            };
            self.glyphs.insert(key, g);
        }
        self.glyphs.get(&key)
    }

    /// Gambar glyph yang sudah ditata pada (x, baseline) + posisi pena.
    pub fn draw(&mut self, t: &mut Target, font: usize, size: i32, x: i32, baseline: i32, glyphs: &[Placed], color: u32) {
        let ca = (color >> 24) as i32;
        let mono = is_mono(font);
        for p in glyphs {
            let fx = x as f32 + p.x;
            let (ix, bin) = if mono {
                (fx.round() as i32, 0u8)
            } else {
                let q = (fx * SUBPX).round() as i32;
                (q.div_euclid(SUBPX as i32), q.rem_euclid(SUBPX as i32) as u8)
            };
            let by = baseline + p.y.round() as i32;
            let Some(g) = self.glyph(p.face, size, p.gid, bin) else { continue };
            blit(t, g, ix + g.left, by - g.top, color, ca);
        }
    }
}

fn blit(t: &mut Target, g: &Glyph, x0: i32, y0: i32, color: u32, ca: i32) {
    if g.w == 0 || g.h == 0 {
        return;
    }
    let (cx, cy, cw, ch) = t.clip;
    let bx0 = x0.max(cx).max(0);
    let by0 = y0.max(cy).max(0);
    let bx1 = (x0 + g.w as i32).min(cx + cw).min(t.w);
    let by1 = (y0 + g.h as i32).min(cy + ch).min(t.h);
    if bx0 >= bx1 || by0 >= by1 {
        return;
    }
    for yy in by0..by1 {
        let src = &g.data[((yy - y0) as usize * g.w as usize)..][..g.w as usize];
        let row = &mut t.px[(yy * t.stride) as usize..];
        for xx in bx0..bx1 {
            let a = src[(xx - x0) as usize];
            if a == 0 {
                continue;
            }
            let d = &mut row[xx as usize];
            *d = blend(*d, color, coverage(a) * ca / 255);
        }
    }
}

/// Dekode satu karakter UTF-8 dari s; sama persis dengan utf8_decode di font.c.
/// Mengembalikan (codepoint, panjang); panjang 0 bila s kosong.
pub fn utf8_decode(s: &[u8]) -> (u32, usize) {
    let Some(&b0) = s.first() else { return (0, 0) };
    if b0 < 0x80 {
        return (b0 as u32, 1);
    }
    let len = if b0 & 0xE0 == 0xC0 {
        2
    } else if b0 & 0xF0 == 0xE0 {
        3
    } else if b0 & 0xF8 == 0xF0 {
        4
    } else {
        0
    };
    if len == 0 || len > s.len() {
        return (0xFFFD, 1);
    }
    let mut c = (b0 & (0x7F >> len)) as u32;
    for &b in &s[1..len] {
        if b & 0xC0 != 0x80 {
            return (0xFFFD, 1);
        }
        c = (c << 6) | (b & 0x3F) as u32;
    }
    (c, len)
}

pub fn utf8_encode(cp: u32, o: &mut [u8; 4]) -> usize {
    if cp < 0x80 {
        o[0] = cp as u8;
        1
    } else if cp < 0x800 {
        o[0] = 0xC0 | (cp >> 6) as u8;
        o[1] = 0x80 | (cp & 63) as u8;
        2
    } else if cp < 0x10000 {
        o[0] = 0xE0 | (cp >> 12) as u8;
        o[1] = 0x80 | ((cp >> 6) & 63) as u8;
        o[2] = 0x80 | (cp & 63) as u8;
        3
    } else {
        o[0] = 0xF0 | (cp >> 18) as u8;
        o[1] = 0x80 | ((cp >> 12) & 63) as u8;
        o[2] = 0x80 | ((cp >> 6) & 63) as u8;
        o[3] = 0x80 | (cp & 63) as u8;
        4
    }
}

/// Karakter dari byte UTF-8 (berhenti di NUL, seperti text_draw_n di font.c), beserta offset byte
/// awal tiap karakter.
pub fn decode_all(s: &[u8]) -> (Vec<u32>, Vec<usize>) {
    let mut cps = Vec::with_capacity(s.len());
    let mut offs = Vec::with_capacity(s.len());
    let mut i = 0;
    while i < s.len() && s[i] != 0 {
        let (cp, l) = utf8_decode(&s[i..]);
        if l == 0 {
            break;
        }
        cps.push(cp);
        offs.push(i);
        i += l;
    }
    (cps, offs)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn utf8_matches_c() {
        assert_eq!(utf8_decode(b""), (0, 0));
        assert_eq!(utf8_decode(b"A"), ('A' as u32, 1));
        assert_eq!(utf8_decode("é".as_bytes()), (0xE9, 2));
        assert_eq!(utf8_decode("€x".as_bytes()), (0x20AC, 3));
        assert_eq!(utf8_decode("😀".as_bytes()), (0x1F600, 4));
        assert_eq!(utf8_decode(b"\xC3"), (0xFFFD, 1));
        assert_eq!(utf8_decode(b"\xC3A"), (0xFFFD, 1));
        assert_eq!(utf8_decode(b"\xFF"), (0xFFFD, 1));
        for cp in [0x41, 0xE9, 0x20AC, 0x1F600, 0x10FFFF] {
            let mut b = [0u8; 4];
            let n = utf8_encode(cp, &mut b);
            assert_eq!(utf8_decode(&b[..n]), (cp, n));
        }
    }

    #[test]
    fn decode_stops_at_nul() {
        let (c, o) = decode_all(b"ab\0cd");
        assert_eq!(c, vec!['a' as u32, 'b' as u32]);
        assert_eq!(o, vec![0, 1]);
    }

    #[test]
    fn blend_matches_c() {
        assert_eq!(blend(0xFF000000, 0xFFFFFFFF, 255), 0xFFFFFFFF);
        assert_eq!(blend(0xFF123456, 0xFFFFFFFF, 0), 0xFF123456);
        assert_eq!(blend(0xFF000000, 0xFFFFFFFF, 128), 0xFF808080);
    }

    #[test]
    fn no_fonts_is_safe() {
        let mut f = Fonts::new(vec![None, None, None, None]);
        assert!(!f.any());
        assert_eq!(f.ascent(FONT_UI, 13), 13);
        assert_eq!(f.descent(FONT_UI, 13), 3);
        let (g, w) = f.layout(FONT_UI, 12, &['a' as u32, 'b' as u32]);
        assert!(g.is_empty());
        assert_eq!(w, 12.0);
        assert_eq!(f.glyph_advance(FONT_MONO, 10, 'x' as u32), 5.0);
    }

    /// Dengan font sungguhan (SENJA_FONTDIR, mis. /work/fonts di kontainer build).
    fn real() -> Option<Fonts> {
        let dir = std::env::var("SENJA_FONTDIR").ok()?;
        let faces = FILES
            .iter()
            .map(|n| std::fs::read(format!("{dir}/{n}")).ok().and_then(|d| Face::load(Box::leak(d.into_boxed_slice()))))
            .collect();
        Some(Fonts::new(faces))
    }

    #[test]
    fn real_fonts_layout_and_draw() {
        let Some(mut f) = real() else { return };
        assert!(f.any());
        // mono: lebar sel tetap, bulat
        let (g, w) = f.layout(FONT_MONO, 14, &"iiWW".chars().map(|c| c as u32).collect::<Vec<_>>());
        assert_eq!(g.len(), 4);
        let cell = f.glyph_advance(FONT_MONO, 14, 'M' as u32);
        assert!((w - 4.0 * cell).abs() < 0.01);
        // UI: kerning membuat "AV" lebih sempit dari A + V
        let a = f.glyph_advance(FONT_UI, 40, 'A' as u32);
        let v = f.glyph_advance(FONT_UI, 40, 'V' as u32);
        let (_, av) = f.layout(FONT_UI, 40, &['A' as u32, 'V' as u32]);
        assert!(av < a + v - 0.5, "kerning: {av} vs {}", a + v);
        // karakter yang tidak ada di subset font: cadangan U+FFFD / '?'
        let (g, _) = f.layout(FONT_UI, 13, &[0x4E2D]);
        assert_eq!(g.len(), 1);
        assert_ne!(g[0].gid, 0);
        // gambar: ada piksel yang berubah, dan klip dihormati
        let mut px = vec![0xFF000000u32; 64 * 32];
        let (g, _) = f.layout(FONT_UI, 20, &"Hg".chars().map(|c| c as u32).collect::<Vec<_>>());
        let mut t = Target { px: &mut px, w: 64, h: 32, stride: 64, clip: (0, 0, 10, 32) };
        f.draw(&mut t, FONT_UI, 20, 2, 22, &g, 0xFFFFFFFF);
        assert!(px.iter().enumerate().any(|(i, &p)| p != 0xFF000000 && i % 64 < 10));
        assert!(px.iter().enumerate().all(|(i, &p)| p == 0xFF000000 || i % 64 < 10));
        // gambar di luar target: aman
        let mut t = Target { px: &mut px, w: 64, h: 32, stride: 64, clip: (0, 0, 64, 32) };
        f.draw(&mut t, FONT_UI, 20, -500, 9000, &g, 0xFFFFFFFF);
        f.draw(&mut t, FONT_UI, 20, 60, -3, &g, 0xFFFFFFFF);
    }
}
