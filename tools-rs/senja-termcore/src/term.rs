//! Inti emulator terminal (subset xterm-256color): layar, layar alternatif,
//! scrollback, dan parser escape sequence. Perilakunya sama byte demi byte
//! dengan desktop/src/termcore.c (diuji berdampingan dengan masukan acak).
//!
//! Semua masukan dari program di terminal dianggap tak tepercaya: parameter
//! dibatasi (16 buah, nilai <= 99999), OSC <= 255 byte, judul <= 127 byte,
//! balasan PTY <= REPLY_MAX, dan kursor selalu di dalam layar.

use std::collections::VecDeque;

pub const SB_MAX: usize = 3000;
pub const DIM_MAX: i32 = 1000;
pub const REPLY_MAX: usize = 8192;

pub const DEF_FG: u32 = 0xFFFF_FFFF;
pub const DEF_BG: u32 = 0xFFFF_FFFE;
pub const TRUEC: u32 = 0x0100_0000;
pub const BOLD: u8 = 1;
pub const UNDER: u8 = 2;
pub const REV: u8 = 4;
pub const ITALIC: u8 = 8;
pub const DIM: u8 = 16;

/// Sel layar; tata letaknya sama dengan TCell di termcore.h.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Cell {
    pub ch: u32,
    pub fg: u32,
    pub bg: u32,
    pub attr: u8,
}

impl Cell {
    const fn new(ch: u32, fg: u32, bg: u32, attr: u8) -> Cell {
        Cell { ch, fg, bg, attr }
    }
}

const PEN0: Cell = Cell::new(b' ' as u32, DEF_FG, DEF_BG, 0);

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum St {
    Normal,
    Esc,
    Csi,
    Osc,
    OscEsc,
    G0,
    G1,
    Dcs,
    DcsEsc,
    Skip,
}

pub struct Term {
    pub cols: i32,
    pub rows: i32,
    scr: Vec<Cell>,
    alt_scr: Vec<Cell>,
    pub alt: bool,
    sb: VecDeque<Vec<Cell>>,
    pub view: i32,
    pub cx: i32,
    pub cy: i32,
    scx: i32,
    scy: i32,
    pen: Cell,
    spen: Cell,
    top: i32,
    bot: i32,
    wrapnext: bool,
    autowrap: bool,
    pub appcursor: bool,
    pub cursor_vis: bool,
    pub bracket: bool,
    insert: bool,
    origin: bool,
    g0_line: bool,
    g1_line: bool,
    shift_out: bool,
    st: St,
    par: [i32; 16],
    np: usize,
    has_par: bool,
    privc: u8,
    osc: Vec<u8>,
    utf: [u8; 4],
    utfn: usize,
    utfneed: usize,
    last_ch: u32,
    sel_reset: bool,
    title: [u8; 128],
    reply: Vec<u8>,
}

fn clamp(v: i32, lo: i32, hi: i32) -> i32 {
    if v < lo {
        lo
    } else if v > hi {
        hi
    } else {
        v
    }
}

fn dec_graphics(c: u32) -> u32 {
    const MAP: [u32; 31] = [
        0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1, 0x2424, 0x240B, 0x2518, 0x2510,
        0x250C, 0x2514, 0x253C, 0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C,
        0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
    ];
    if (0x60..=0x7E).contains(&c) {
        MAP[(c - 0x60) as usize]
    } else {
        c
    }
}

/// Urutan UTF-8 lengkap (byte lanjutan sudah diperiksa); awalan tak sah -> U+FFFD.
fn utf8_cp(u: &[u8]) -> u32 {
    let len = if u[0] & 0xE0 == 0xC0 {
        2
    } else if u[0] & 0xF0 == 0xE0 {
        3
    } else if u[0] & 0xF8 == 0xF0 {
        4
    } else {
        0
    };
    if len == 0 || len > u.len() {
        return 0xFFFD;
    }
    let mut c = (u[0] & (0x7F >> len)) as u32;
    for &b in &u[1..len] {
        c = (c << 6) | (b & 0x3F) as u32;
    }
    c
}

/// Layar terisi PEN0; None bila alokasi gagal (kontrak tc_new/tc_resize: tanpa abort).
fn try_screen(n: usize) -> Option<Vec<Cell>> {
    let mut v: Vec<Cell> = Vec::new();
    v.try_reserve_exact(n).ok()?;
    v.resize(n, PEN0);
    Some(v)
}

/// Salinan satu baris layar untuk scrollback; None bila alokasi gagal.
fn try_row(src: &[Cell]) -> Option<Vec<Cell>> {
    let mut v: Vec<Cell> = Vec::new();
    v.try_reserve_exact(src.len()).ok()?;
    v.extend_from_slice(src);
    Some(v)
}

impl Term {
    pub fn new(cols: i32, rows: i32) -> Option<Term> {
        let cols = clamp(cols, 1, DIM_MAX);
        let rows = clamp(rows, 1, DIM_MAX);
        let n = (cols * rows) as usize;
        let scr = try_screen(n)?;
        let alt_scr = try_screen(n)?;
        let mut osc: Vec<u8> = Vec::new();
        osc.try_reserve_exact(255).ok()?;
        let mut t = Term {
            cols,
            rows,
            scr,
            alt_scr,
            alt: false,
            sb: VecDeque::new(),
            view: 0,
            cx: 0,
            cy: 0,
            scx: 0,
            scy: 0,
            pen: PEN0,
            spen: Cell::new(0, 0, 0, 0),
            top: 0,
            bot: 0,
            wrapnext: false,
            autowrap: false,
            appcursor: false,
            cursor_vis: false,
            bracket: false,
            insert: false,
            origin: false,
            g0_line: false,
            g1_line: false,
            shift_out: false,
            st: St::Normal,
            par: [0; 16],
            np: 0,
            has_par: false,
            privc: 0,
            osc,
            utf: [0; 4],
            utfn: 0,
            utfneed: 0,
            last_ch: 0,
            sel_reset: false,
            title: [0; 128],
            reply: Vec::new(),
        };
        t.reset();
        Some(t)
    }

    // ------------------------------------------------------------ baris & sel
    fn row_mut(&mut self, y: i32) -> &mut [Cell] {
        let c = self.cols as usize;
        let y = y as usize;
        let s = if self.alt { &mut self.alt_scr } else { &mut self.scr };
        &mut s[y * c..(y + 1) * c]
    }

    /// Baris layar aktif y.
    pub fn row(&self, y: i32) -> Option<&[Cell]> {
        if y < 0 || y >= self.rows {
            return None;
        }
        let c = self.cols as usize;
        let y = y as usize;
        let s = if self.alt { &self.alt_scr } else { &self.scr };
        Some(&s[y * c..(y + 1) * c])
    }

    pub fn sb_len(&self) -> usize {
        self.sb.len()
    }

    /// Baris scrollback i (0 = tertua).
    pub fn sb_line(&self, i: i32) -> Option<&[Cell]> {
        if i < 0 {
            return None;
        }
        self.sb.get(i as usize).map(|v| v.as_slice())
    }

    /// Judul dari OSC 0/2, berakhir NUL.
    pub fn title(&self) -> &[u8; 128] {
        &self.title
    }

    pub fn title_str(&self) -> &[u8] {
        let n = self.title.iter().position(|&b| b == 0).unwrap_or(0);
        &self.title[..n]
    }

    fn clear_cells(&mut self, y: i32, x0: i32, x1: i32) {
        let b = Cell::new(b' ' as u32, DEF_FG, self.pen.bg, 0);
        let (a, e) = (x0.max(0), x1.min(self.cols));
        if a < e {
            self.row_mut(y)[a as usize..e as usize].fill(b);
        }
    }

    fn sb_push(&mut self, line: Vec<Cell>) {
        if self.sb.len() == SB_MAX {
            self.sb.pop_front();
        }
        self.sb.push_back(line);
        if self.view != 0 {
            self.view = (self.view + 1).min(self.sb.len() as i32);
        }
    }

    fn scroll_up(&mut self, top: i32, bot: i32, n: i32) {
        let n = n.min(bot - top + 1);
        let c = self.cols as usize;
        for _ in 0..n {
            if top == 0 && !self.alt {
                let l = self.row_mut(top).to_vec();
                self.sb_push(l);
            }
            let s = if self.alt { &mut self.alt_scr } else { &mut self.scr };
            s.copy_within((top as usize + 1) * c..(bot as usize + 1) * c, top as usize * c);
            self.clear_cells(bot, 0, self.cols);
        }
        self.sel_reset = true;
    }

    fn scroll_down(&mut self, top: i32, bot: i32, n: i32) {
        let n = n.min(bot - top + 1);
        let c = self.cols as usize;
        for _ in 0..n {
            let s = if self.alt { &mut self.alt_scr } else { &mut self.scr };
            s.copy_within(top as usize * c..bot as usize * c, (top as usize + 1) * c);
            self.clear_cells(top, 0, self.cols);
        }
    }

    fn linefeed(&mut self) {
        if self.cy == self.bot {
            self.scroll_up(self.top, self.bot, 1);
        } else if self.cy < self.rows - 1 {
            self.cy += 1;
        }
    }

    /// Balasan untuk PTY; yang tidak muat dibuang utuh.
    fn send(&mut self, s: &[u8]) {
        if self.reply.len() + s.len() <= REPLY_MAX {
            self.reply.extend_from_slice(s);
        }
    }

    /// Ambil paling banyak `cap` byte balasan yang menunggu.
    pub fn take_reply(&mut self, cap: usize) -> Vec<u8> {
        let n = cap.min(self.reply.len());
        self.reply.drain(..n).collect()
    }

    pub fn take_sel_reset(&mut self) -> bool {
        std::mem::take(&mut self.sel_reset)
    }

    pub fn set_view(&mut self, v: i32) {
        self.view = clamp(v, 0, self.sb.len() as i32);
    }

    pub fn clear_scrollback(&mut self) {
        self.sb.clear();
        self.view = 0;
    }

    fn put_char(&mut self, mut c: u32) {
        if if self.shift_out { self.g1_line } else { self.g0_line } {
            c = dec_graphics(c);
        }
        if self.wrapnext && self.autowrap {
            self.cx = 0;
            self.linefeed();
            self.wrapnext = false;
        }
        let (cx, cols, insert) = (self.cx as usize, self.cols as usize, self.insert);
        let pen = self.pen;
        let cy = self.cy;
        let r = self.row_mut(cy);
        if insert && cx < cols - 1 {
            r.copy_within(cx..cols - 1, cx + 1);
        }
        r[cx] = Cell::new(c, pen.fg, pen.bg, pen.attr);
        self.last_ch = c;
        if self.cx < self.cols - 1 {
            self.cx += 1;
        } else {
            self.wrapnext = true;
        }
    }

    fn reset(&mut self) {
        self.pen = PEN0;
        self.top = 0;
        self.bot = self.rows - 1;
        self.autowrap = true;
        self.cursor_vis = true;
        self.appcursor = false;
        self.bracket = false;
        self.insert = false;
        self.origin = false;
        self.g0_line = false;
        self.g1_line = false;
        self.shift_out = false;
        self.cx = 0;
        self.cy = 0;
        self.wrapnext = false;
        for y in 0..self.rows {
            self.clear_cells(y, 0, self.cols);
        }
    }

    fn p(&self, i: usize, def: i32) -> i32 {
        if i < self.np && self.par[i] > 0 {
            self.par[i]
        } else {
            def
        }
    }

    fn restore_cursor(&mut self) {
        self.cx = clamp(self.scx, 0, self.cols - 1);
        self.cy = clamp(self.scy, 0, self.rows - 1);
    }

    fn set_alt(&mut self, on: bool, save: bool) {
        if on == self.alt {
            return;
        }
        if on && save {
            self.scx = self.cx;
            self.scy = self.cy;
            self.spen = self.pen;
        }
        self.alt = on;
        if on {
            for y in 0..self.rows {
                self.clear_cells(y, 0, self.cols);
            }
        }
        if !on && save {
            self.restore_cursor();
            self.pen = self.spen;
        }
        self.view = 0;
        self.sel_reset = true;
    }

    fn sgr(&mut self) {
        if self.np == 0 {
            self.np = 1;
            self.par[0] = 0;
        }
        let mut i = 0;
        while i < self.np {
            let p = self.par[i];
            let pen = &mut self.pen;
            match p {
                0 => *pen = PEN0,
                1 => pen.attr |= BOLD,
                2 => pen.attr |= DIM,
                3 => pen.attr |= ITALIC,
                4 => pen.attr |= UNDER,
                7 => pen.attr |= REV,
                22 => pen.attr &= !(BOLD | DIM),
                23 => pen.attr &= !ITALIC,
                24 => pen.attr &= !UNDER,
                27 => pen.attr &= !REV,
                30..=37 => pen.fg = (p - 30) as u32,
                39 => pen.fg = DEF_FG,
                40..=47 => pen.bg = (p - 40) as u32,
                49 => pen.bg = DEF_BG,
                90..=97 => pen.fg = (p - 90 + 8) as u32,
                100..=107 => pen.bg = (p - 100 + 8) as u32,
                38 | 48 => {
                    let par = &self.par;
                    let col;
                    if i + 2 < self.np && par[i + 1] == 5 {
                        col = (par[i + 2] & 255) as u32;
                        i += 2;
                    } else if i + 4 < self.np && par[i + 1] == 2 {
                        col = TRUEC
                            | (((par[i + 2] & 255) as u32) << 16)
                            | (((par[i + 3] & 255) as u32) << 8)
                            | (par[i + 4] & 255) as u32;
                        i += 4;
                    } else {
                        break;
                    }
                    if p == 38 {
                        self.pen.fg = col;
                    } else {
                        self.pen.bg = col;
                    }
                }
                _ => {}
            }
            i += 1;
        }
    }

    fn csi(&mut self, f: u8) {
        let mut n = self.p(0, 1);
        let (cols, rows) = (self.cols, self.rows);
        match f {
            b'@' => {
                n = n.min(cols - self.cx);
                let (cx, cy) = (self.cx as usize, self.cy);
                let nn = n as usize;
                self.row_mut(cy).copy_within(cx..cols as usize - nn, cx + nn);
                self.clear_cells(cy, self.cx, self.cx + n);
            }
            b'A' => self.cy = (self.cy - n).max(if self.cy >= self.top { self.top } else { 0 }),
            b'B' | b'e' => self.cy = (self.cy + n).min(if self.cy <= self.bot { self.bot } else { rows - 1 }),
            b'C' | b'a' => self.cx = (self.cx + n).min(cols - 1),
            b'D' => self.cx = (self.cx - n).max(0),
            b'E' => {
                self.cx = 0;
                self.cy = (self.cy + n).min(rows - 1);
            }
            b'F' => {
                self.cx = 0;
                self.cy = (self.cy - n).max(0);
            }
            b'G' | b'`' => self.cx = clamp(n - 1, 0, cols - 1),
            b'H' | b'f' => {
                let org = if self.origin { self.top } else { 0 };
                self.cy = clamp(self.p(0, 1) - 1 + org, 0, rows - 1);
                self.cx = clamp(self.p(1, 1) - 1, 0, cols - 1);
            }
            b'd' => self.cy = clamp(n - 1, 0, rows - 1),
            b'J' => {
                let m = if self.np > 0 { self.par[0] } else { 0 };
                let cy = self.cy;
                if m == 0 {
                    self.clear_cells(cy, self.cx, cols);
                    for y in cy + 1..rows {
                        self.clear_cells(y, 0, cols);
                    }
                } else if m == 1 {
                    self.clear_cells(cy, 0, self.cx + 1);
                    for y in 0..cy {
                        self.clear_cells(y, 0, cols);
                    }
                } else if m == 2 || m == 3 {
                    for y in 0..rows {
                        self.clear_cells(y, 0, cols);
                    }
                    if m == 3 {
                        self.clear_scrollback();
                    }
                }
            }
            b'K' => {
                let m = if self.np > 0 { self.par[0] } else { 0 };
                let cy = self.cy;
                match m {
                    0 => self.clear_cells(cy, self.cx, cols),
                    1 => self.clear_cells(cy, 0, self.cx + 1),
                    _ => self.clear_cells(cy, 0, cols),
                }
            }
            b'L' => {
                if self.cy >= self.top && self.cy <= self.bot {
                    self.scroll_down(self.cy, self.bot, n)
                }
            }
            b'M' => {
                if self.cy >= self.top && self.cy <= self.bot {
                    self.scroll_up(self.cy, self.bot, n)
                }
            }
            b'P' => {
                n = n.min(cols - self.cx);
                let (cx, cy) = (self.cx as usize, self.cy);
                let nn = n as usize;
                self.row_mut(cy).copy_within(cx + nn..cols as usize, cx);
                self.clear_cells(cy, cols - n, cols);
            }
            b'S' => self.scroll_up(self.top, self.bot, n),
            b'T' => self.scroll_down(self.top, self.bot, n),
            b'X' => self.clear_cells(self.cy, self.cx, self.cx + n),
            b'b' => {
                for _ in 0..n.min(1000) {
                    self.put_char(self.last_ch);
                }
            }
            // SGR, laporan, dan identitas tidak memindah kursor: wrap tertunda tetap
            b'm' => {
                if self.privc == 0 {
                    self.sgr(); // CSI > 4;2 m (modifyOtherKeys) bukan SGR
                }
                return;
            }
            b'n' => {
                if self.p(0, 0) == 6 {
                    let s = format!("\x1b[{};{}R", self.cy + 1, self.cx + 1);
                    self.send(s.as_bytes());
                } else if self.p(0, 0) == 5 {
                    self.send(b"\x1b[0n");
                }
                return;
            }
            b'c' => {
                if self.privc == b'>' {
                    self.send(b"\x1b[>0;10;0c");
                } else {
                    self.send(b"\x1b[?62;22c");
                }
                return;
            }
            b'r' => {
                self.top = clamp(self.p(0, 1) - 1, 0, rows - 1);
                self.bot = clamp(self.p(1, rows) - 1, 0, rows - 1);
                if self.top >= self.bot {
                    self.top = 0;
                    self.bot = rows - 1;
                }
                self.cx = 0;
                self.cy = if self.origin { self.top } else { 0 };
            }
            b's' => {
                self.scx = self.cx;
                self.scy = self.cy;
            }
            b'u' => self.restore_cursor(),
            b'h' | b'l' => {
                let on = f == b'h';
                for i in 0..self.np {
                    let m = self.par[i];
                    if self.privc == b'?' {
                        match m {
                            1 => self.appcursor = on,
                            6 => {
                                self.origin = on;
                                self.cx = 0;
                                self.cy = if on { self.top } else { 0 };
                            }
                            7 => self.autowrap = on,
                            25 => self.cursor_vis = on,
                            47 | 1047 => self.set_alt(on, false),
                            1049 => self.set_alt(on, true),
                            1048 => {
                                if on {
                                    self.scx = self.cx;
                                    self.scy = self.cy;
                                } else {
                                    self.restore_cursor();
                                }
                            }
                            2004 => self.bracket = on,
                            _ => {}
                        }
                    } else if m == 4 {
                        self.insert = on;
                    }
                }
            }
            _ => {}
        }
        self.wrapnext = false;
    }

    fn esc(&mut self, c: u8) {
        match c {
            b'c' => self.reset(),
            b'7' => {
                self.scx = self.cx;
                self.scy = self.cy;
                self.spen = self.pen;
            }
            b'8' => {
                self.restore_cursor();
                self.pen = self.spen;
            }
            b'D' => self.linefeed(),
            b'E' => {
                self.cx = 0;
                self.linefeed();
            }
            b'M' => {
                if self.cy == self.top {
                    self.scroll_down(self.top, self.bot, 1);
                } else if self.cy > 0 {
                    self.cy -= 1;
                }
            }
            _ => {}
        }
        self.wrapnext = false;
    }

    fn osc_end(&mut self) {
        let o = &self.osc;
        if o.len() >= 2 && (o[0] == b'0' || o[0] == b'2') && o[1] == b';' {
            let body = &o[2..];
            let n = body.iter().position(|&b| b == 0).unwrap_or(body.len()).min(self.title.len() - 1);
            self.title[..n].copy_from_slice(&body[..n]);
            self.title[n] = 0;
        }
        self.st = St::Normal;
    }

    /// Byte keluaran program di terminal.
    pub fn feed(&mut self, buf: &[u8]) {
        for &c in buf {
            if self.st == St::Osc || self.st == St::OscEsc {
                if c == 7 || (self.st == St::OscEsc && c == b'\\') {
                    self.osc_end();
                } else if c == 27 {
                    self.st = St::OscEsc;
                } else {
                    if self.osc.len() < 255 {
                        self.osc.push(c);
                    }
                    self.st = St::Osc;
                }
                continue;
            }
            if self.st == St::Dcs {
                if c == 27 {
                    self.st = St::DcsEsc;
                } else if c == 7 {
                    self.st = St::Normal;
                }
                continue;
            }
            if self.st == St::DcsEsc {
                self.st = if c == b'\\' { St::Normal } else { St::Dcs };
                continue;
            }
            if c < 32 || c == 127 {
                match c {
                    8 => {
                        if self.cx > 0 {
                            self.cx -= 1;
                        }
                        self.wrapnext = false;
                    }
                    9 => self.cx = ((self.cx / 8 + 1) * 8).min(self.cols - 1),
                    10..=12 => self.linefeed(),
                    13 => {
                        self.cx = 0;
                        self.wrapnext = false;
                    }
                    14 => self.shift_out = true,
                    15 => self.shift_out = false,
                    24 | 26 => self.st = St::Normal,
                    27 => {
                        self.st = St::Esc;
                        self.np = 0;
                        self.privc = 0;
                        self.has_par = false;
                        self.par = [0; 16];
                    }
                    _ => {}
                }
                continue;
            }
            match self.st {
                St::Esc => {
                    match c {
                        b'[' => self.st = St::Csi,
                        b']' => {
                            self.st = St::Osc;
                            self.osc.clear();
                        }
                        b'(' => self.st = St::G0,
                        b')' => self.st = St::G1,
                        b'P' => self.st = St::Dcs,
                        b'#' | b'%' | b' ' => self.st = St::Skip,
                        _ => {
                            self.esc(c);
                            self.st = St::Normal;
                        }
                    }
                    continue;
                }
                St::Skip => {
                    self.st = St::Normal;
                    continue;
                }
                St::G0 | St::G1 => {
                    let line = c == b'0';
                    if self.st == St::G0 {
                        self.g0_line = line;
                    } else {
                        self.g1_line = line;
                    }
                    self.st = St::Normal;
                    continue;
                }
                St::Csi => {
                    match c {
                        b'0'..=b'9' => {
                            if !self.has_par {
                                self.has_par = true;
                                if self.np == 0 {
                                    self.np = 1;
                                }
                            }
                            let p = &mut self.par[self.np - 1];
                            *p = (*p * 10 + (c - b'0') as i32).min(99999);
                        }
                        b';' | b':' => {
                            if !self.has_par {
                                self.np = self.np.max(1);
                            }
                            if self.np < 16 {
                                self.np += 1;
                            }
                            self.has_par = true;
                        }
                        b'?' | b'>' | b'=' | b'!' => self.privc = c,
                        0x40..=0x7E => {
                            self.csi(c);
                            self.st = St::Normal;
                        }
                        _ => {}
                    }
                    continue;
                }
                _ => {}
            }
            // UTF-8
            if self.utfneed != 0 {
                if c & 0xC0 == 0x80 {
                    self.utf[self.utfn] = c;
                    self.utfn += 1;
                    if self.utfn == self.utfneed {
                        self.utfneed = 0;
                        let cp = utf8_cp(&self.utf[..self.utfn]);
                        self.put_char(cp);
                    }
                    continue;
                }
                self.utfneed = 0;
                self.put_char(0xFFFD);
            }
            if c >= 0xC0 {
                self.utfneed = if c >= 0xF0 {
                    4
                } else if c >= 0xE0 {
                    3
                } else {
                    2
                };
                self.utf[0] = c;
                self.utfn = 1;
                continue;
            }
            if c >= 0x80 {
                self.put_char(0xFFFD);
                continue;
            }
            self.put_char(c as u32);
        }
    }

    /// Ubah ukuran; baris di atas kursor yang terpotong masuk scrollback.
    /// false = alokasi gagal, keadaan TIDAK berubah (kontrak tc_resize: -1).
    /// Semua layar/baris baru dialokasi lebih dulu; commit hanya di akhir.
    pub fn resize(&mut self, cols: i32, rows: i32) -> bool {
        let cols = clamp(cols, 1, DIM_MAX);
        let rows = clamp(rows, 1, DIM_MAX);
        if cols == self.cols && rows == self.rows {
            return true;
        }
        let (oc, or) = (self.cols as usize, self.rows);
        let nn = (cols * rows) as usize;
        let (Some(mut ns), Some(mut na)) = (try_screen(nn), try_screen(nn)) else {
            return false;
        };
        let off = (self.cy - (rows - 1)).max(0);
        // baris scrollback yang akan masuk: dialokasi sekarang, bukan saat commit
        let mut lines: Vec<Vec<Cell>> = Vec::new();
        if !self.alt && off > 0 {
            if lines.try_reserve_exact(off as usize).is_err() {
                return false;
            }
            for y in 0..off as usize {
                match try_row(&self.scr[y * oc..(y + 1) * oc]) {
                    Some(l) => lines.push(l),
                    None => return false,
                }
            }
            // sb_push membuang yang tertua bila penuh: pertumbuhan bersih <= ini,
            // dan kapasitas deque dicadangkan fallibel sebelum keadaan diubah
            let grow = lines.len().min(SB_MAX.saturating_sub(self.sb.len()));
            if self.sb.try_reserve(grow).is_err() {
                return false;
            }
        }
        let (c, w) = (cols as usize, (cols as usize).min(oc));
        let mut y = 0;
        while y < rows && y + off < or {
            let (d, s) = (y as usize * c, (y + off) as usize * oc);
            ns[d..d + w].copy_from_slice(&self.scr[s..s + w]);
            na[d..d + w].copy_from_slice(&self.alt_scr[s..s + w]);
            y += 1;
        }
        for l in lines {
            self.sb_push(l);
        }
        self.scr = ns;
        self.alt_scr = na;
        self.cols = cols;
        self.rows = rows;
        self.cy = clamp(self.cy - off, 0, rows - 1);
        self.cx = clamp(self.cx, 0, cols - 1);
        self.top = 0;
        self.bot = rows - 1;
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn text(t: &Term, y: i32) -> String {
        t.row(y)
            .unwrap()
            .iter()
            .map(|c| char::from_u32(c.ch).unwrap_or('?'))
            .collect::<String>()
            .trim_end()
            .to_string()
    }

    #[test]
    fn plain_text_and_wrap() {
        let mut t = Term::new(5, 3).unwrap();
        t.feed(b"helloXY");
        assert_eq!(text(&t, 0), "hello");
        assert_eq!(text(&t, 1), "XY");
        assert_eq!((t.cx, t.cy), (2, 1));
    }

    #[test]
    fn pending_wrap_survives_sgr() {
        let mut t = Term::new(5, 3).unwrap();
        t.feed(b"abcde\x1b[31mf");
        assert_eq!(text(&t, 0), "abcde");
        assert_eq!(text(&t, 1), "f");
        assert_eq!(t.row(1).unwrap()[0].fg, 1);
    }

    #[test]
    fn private_m_is_not_sgr() {
        let mut t = Term::new(10, 2).unwrap();
        t.feed(b"\x1b[>4;2mA");
        assert_eq!(t.row(0).unwrap()[0].attr, 0);
    }

    #[test]
    fn sgr_256_and_truecolor() {
        let mut t = Term::new(10, 2).unwrap();
        t.feed(b"\x1b[38;5;196;48;2;1;2;3;1mA\x1b[0mB");
        let r = t.row(0).unwrap();
        assert_eq!(r[0].fg, 196);
        assert_eq!(r[0].bg, TRUEC | 0x010203);
        assert_eq!(r[0].attr, BOLD);
        assert_eq!((r[1].fg, r[1].bg, r[1].attr), (DEF_FG, DEF_BG, 0));
    }

    #[test]
    fn cup_clamped_and_huge_params() {
        let mut t = Term::new(10, 5).unwrap();
        t.feed(b"\x1b[999999999;999999999H");
        assert_eq!((t.cx, t.cy), (9, 4));
        t.feed(b"\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20H");
        assert_eq!((t.cx, t.cy), (1, 0));
    }

    #[test]
    fn scroll_region_and_scrollback() {
        let mut t = Term::new(4, 3).unwrap();
        t.feed(b"1\r\n2\r\n3\r\n4");
        assert_eq!(t.sb_len(), 1);
        assert_eq!(t.sb_line(0).unwrap()[0].ch, '1' as u32);
        t.feed(b"\x1b[2;3r\x1b[3;1H\n");
        assert_eq!(t.sb_len(), 1); // wilayah tidak mulai di baris 0: tidak masuk scrollback
        assert_eq!(text(&t, 0), "2");
        assert_eq!(text(&t, 1), "4");
        assert_eq!(text(&t, 2), "");
    }

    #[test]
    fn alt_screen_1049() {
        let mut t = Term::new(6, 2).unwrap();
        t.feed(b"main\x1b[?1049h\x1b[HALT");
        assert!(t.alt);
        assert_eq!(text(&t, 0), "ALT");
        t.feed(b"\x1b[?1049l");
        assert!(!t.alt);
        assert_eq!(text(&t, 0), "main");
        assert_eq!((t.cx, t.cy), (4, 0));
        assert!(t.take_sel_reset());
    }

    #[test]
    fn insert_delete_chars() {
        let mut t = Term::new(6, 1).unwrap();
        t.feed(b"abcdef\r\x1b[2@");
        assert_eq!(text(&t, 0), "  abcd");
        t.feed(b"\x1b[3P");
        assert_eq!(text(&t, 0), "bcd");
        t.feed(b"\x1b[999@\x1b[999P");
        assert_eq!(text(&t, 0), "");
    }

    #[test]
    fn utf8_and_errors() {
        let mut t = Term::new(8, 1).unwrap();
        t.feed("é€😀".as_bytes());
        t.feed(b"\xC3A\x80\xFF\x80\x80\x80");
        let r: Vec<u32> = t.row(0).unwrap().iter().map(|c| c.ch).collect();
        assert_eq!(&r[..7], &[0xE9, 0x20AC, 0x1F600, 0xFFFD, 'A' as u32, 0xFFFD, 0xFFFD]);
    }

    #[test]
    fn utf8_split_across_feeds() {
        let mut t = Term::new(4, 1).unwrap();
        let e = "€".as_bytes();
        t.feed(&e[..1]);
        t.feed(&e[1..]);
        assert_eq!(t.row(0).unwrap()[0].ch, 0x20AC);
    }

    #[test]
    fn osc_title_truncated() {
        let mut t = Term::new(4, 1).unwrap();
        t.feed(b"\x1b]2;hello\x07");
        assert_eq!(t.title_str(), b"hello");
        let mut long = b"\x1b]0;".to_vec();
        long.extend(std::iter::repeat(b'x').take(1000));
        long.extend(b"\x1b\\");
        t.feed(&long);
        assert_eq!(t.title_str().len(), 127);
        t.feed(b"\x1b]1;ignored\x07");
        assert_eq!(t.title_str().len(), 127);
    }

    #[test]
    fn replies_bounded() {
        let mut t = Term::new(10, 3).unwrap();
        t.feed(b"\x1b[2;5H\x1b[6n\x1b[5n\x1b[>c");
        assert_eq!(t.take_reply(4096), b"\x1b[2;5R\x1b[0n\x1b[>0;10;0c");
        for _ in 0..10000 {
            t.feed(b"\x1b[c");
        }
        let r = t.take_reply(usize::MAX);
        assert!(r.len() <= REPLY_MAX && r.len() % 10 == 0);
    }

    #[test]
    fn private_modes() {
        let mut t = Term::new(4, 4).unwrap();
        t.feed(b"\x1b[?1;2004h\x1b[?25l\x1b[4h");
        assert!(t.appcursor && t.bracket && !t.cursor_vis && t.insert);
        t.feed(b"\x1b[?1l\x1b[?2004l\x1b[?25h\x1b[4l");
        assert!(!t.appcursor && !t.bracket && t.cursor_vis && !t.insert);
        t.feed(b"\x1b[?1h\x1bc");
        assert!(!t.appcursor);
    }

    #[test]
    fn dec_line_drawing() {
        let mut t = Term::new(4, 1).unwrap();
        t.feed(b"\x1b(0qx\x1b(Bq");
        let r: Vec<u32> = t.row(0).unwrap().iter().map(|c| c.ch).collect();
        assert_eq!(&r[..3], &[0x2500, 0x2502, 'q' as u32]);
    }

    #[test]
    fn resize_pushes_rows_above_cursor() {
        let mut t = Term::new(4, 4).unwrap();
        t.feed(b"a\r\nb\r\nc\r\nd");
        t.resize(2, 2);
        assert_eq!(t.sb_len(), 2);
        assert_eq!(text(&t, 0), "c");
        assert_eq!(text(&t, 1), "d");
        assert_eq!((t.cx, t.cy), (1, 1));
        t.resize(0, -5);
        assert_eq!((t.cols, t.rows), (1, 1));
    }

    #[test]
    fn scrollback_limit_and_view() {
        let mut t = Term::new(2, 1).unwrap();
        for _ in 0..SB_MAX + 10 {
            t.feed(b"x\n");
        }
        assert_eq!(t.sb_len(), SB_MAX);
        t.set_view(5);
        t.feed(b"\n");
        assert_eq!(t.view, 6);
        t.set_view(1 << 30);
        assert_eq!(t.view, SB_MAX as i32);
        t.feed(b"\x1b[3J");
        assert_eq!((t.sb_len(), t.view), (0, 0));
    }
}
