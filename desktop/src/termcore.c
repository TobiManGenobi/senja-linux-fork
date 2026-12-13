/* termcore.c - inti emulator terminal (lihat termcore.h). Berdiri sendiri
 * (tanpa sde.h) agar bisa diuji berdampingan dengan versi Rust. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "termcore.h"

typedef uint32_t u32;
typedef uint8_t  u8;
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))

#define SB_MAX    3000
#define DIM_MAX   1000
#define REPLY_MAX 8192

struct TermCore {
    int cols, rows;
    TCell *scr, *alt_scr;
    int alt;
    TCell **sb;
    int *sbw, sb_start, sb_n, view;
    int cx, cy, scx, scy;
    TCell pen, spen;
    int top, bot;
    int wrapnext, autowrap, appcursor, cursor_vis, bracket, insert, origin;
    int g0_line, g1_line, shift_out;
    /* parser */
    int st, par[16], np, has_par;
    char priv;
    char osc[256];
    int oscn;
    u8 utf[4];
    int utfn, utfneed;
    u32 last_ch;
    int sel_reset;
    char title[128];
    char rep[REPLY_MAX];
    int repn;
};

static TCell *row(TermCore *t, int y) { return &(t->alt ? t->alt_scr : t->scr)[y * t->cols]; }

static void clear_cells(TermCore *t, int y, int x0, int x1)
{
    TCell b = { ' ', TC_DEF_FG, t->pen.bg, 0 };
    TCell *r = row(t, y);
    for (int x = MAX(x0, 0); x < MIN(x1, t->cols); x++) r[x] = b;
}

static void sb_push(TermCore *t, const TCell *line, int w)
{
    TCell *copy = malloc(sizeof(TCell) * w);
    if (!copy) return;
    memcpy(copy, line, sizeof(TCell) * w);
    int idx;
    if (t->sb_n < SB_MAX) idx = (t->sb_start + t->sb_n++) % SB_MAX;
    else { idx = t->sb_start; free(t->sb[idx]); t->sb_start = (t->sb_start + 1) % SB_MAX; }
    t->sb[idx] = copy;
    t->sbw[idx] = w;
    if (t->view) t->view = MIN(t->view + 1, t->sb_n);
}

static void scroll_up(TermCore *t, int top, int bot, int n)
{
    n = MIN(n, bot - top + 1);
    for (int i = 0; i < n; i++) {
        if (top == 0 && !t->alt) sb_push(t, row(t, top), t->cols);
        memmove(row(t, top), row(t, top + 1), sizeof(TCell) * t->cols * (bot - top));
        clear_cells(t, bot, 0, t->cols);
    }
    t->sel_reset = 1;
}

static void scroll_down(TermCore *t, int top, int bot, int n)
{
    n = MIN(n, bot - top + 1);
    for (int i = 0; i < n; i++) {
        memmove(row(t, top + 1), row(t, top), sizeof(TCell) * t->cols * (bot - top));
        clear_cells(t, top, 0, t->cols);
    }
}

static void linefeed(TermCore *t)
{
    if (t->cy == t->bot) scroll_up(t, t->top, t->bot, 1);
    else if (t->cy < t->rows - 1) t->cy++;
}

/* balasan untuk PTY; yang tidak muat dibuang utuh */
static void reply(TermCore *t, const char *s)
{
    int n = (int)strlen(s);
    if (t->repn + n > REPLY_MAX) return;
    memcpy(t->rep + t->repn, s, n);
    t->repn += n;
}

static u32 dec_graphics(u32 c)
{
    static const u32 map[] = {
        0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1, 0x2424, 0x240B, 0x2518, 0x2510,
        0x250C, 0x2514, 0x253C, 0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C,
        0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
    };
    if (c >= 0x60 && c <= 0x7E) return map[c - 0x60];
    return c;
}

/* urutan UTF-8 lengkap (byte lanjutan sudah diperiksa); awalan tak sah -> U+FFFD */
static u32 utf8_cp(const u8 *u, int n)
{
    int len = (u[0] & 0xE0) == 0xC0 ? 2 : (u[0] & 0xF0) == 0xE0 ? 3 : (u[0] & 0xF8) == 0xF0 ? 4 : 0;
    if (!len || len > n) return 0xFFFD;
    u32 c = u[0] & (0x7F >> len);
    for (int i = 1; i < len; i++) c = (c << 6) | (u[i] & 0x3F);
    return c;
}

static void put_char(TermCore *t, u32 c)
{
    if ((t->shift_out ? t->g1_line : t->g0_line)) c = dec_graphics(c);
    if (t->wrapnext && t->autowrap) {
        t->cx = 0;
        linefeed(t);
        t->wrapnext = 0;
    }
    TCell *r = row(t, t->cy);
    if (t->insert && t->cx < t->cols - 1)
        memmove(&r[t->cx + 1], &r[t->cx], sizeof(TCell) * (t->cols - t->cx - 1));
    r[t->cx] = (TCell){ c, t->pen.fg, t->pen.bg, t->pen.attr };
    t->last_ch = c;
    if (t->cx < t->cols - 1) t->cx++;
    else t->wrapnext = 1;
}

static void reset(TermCore *t)
{
    t->pen = (TCell){ ' ', TC_DEF_FG, TC_DEF_BG, 0 };
    t->top = 0; t->bot = t->rows - 1;
    t->autowrap = 1; t->cursor_vis = 1;
    t->appcursor = t->bracket = t->insert = t->origin = 0;
    t->g0_line = t->g1_line = t->shift_out = 0;
    t->cx = t->cy = 0;
    t->wrapnext = 0;
    for (int y = 0; y < t->rows; y++) clear_cells(t, y, 0, t->cols);
}

static int P(TermCore *t, int i, int def) { return (i < t->np && t->par[i] > 0) ? t->par[i] : def; }

static void set_alt(TermCore *t, int on, int save)
{
    if (on == t->alt) return;
    if (on && save) { t->scx = t->cx; t->scy = t->cy; t->spen = t->pen; }
    t->alt = on;
    if (on) for (int y = 0; y < t->rows; y++) clear_cells(t, y, 0, t->cols);
    if (!on && save) { t->cx = CLAMP(t->scx, 0, t->cols - 1); t->cy = CLAMP(t->scy, 0, t->rows - 1); t->pen = t->spen; }
    t->view = 0;
    t->sel_reset = 1;
}

static void sgr(TermCore *t)
{
    if (!t->np) { t->np = 1; t->par[0] = 0; }
    for (int i = 0; i < t->np; i++) {
        int p = t->par[i];
        if (p == 0) t->pen = (TCell){ ' ', TC_DEF_FG, TC_DEF_BG, 0 };
        else if (p == 1) t->pen.attr |= TC_BOLD;
        else if (p == 2) t->pen.attr |= TC_DIM;
        else if (p == 3) t->pen.attr |= TC_ITALIC;
        else if (p == 4) t->pen.attr |= TC_UNDER;
        else if (p == 7) t->pen.attr |= TC_REV;
        else if (p == 22) t->pen.attr &= ~(TC_BOLD | TC_DIM);
        else if (p == 23) t->pen.attr &= ~TC_ITALIC;
        else if (p == 24) t->pen.attr &= ~TC_UNDER;
        else if (p == 27) t->pen.attr &= ~TC_REV;
        else if (p >= 30 && p <= 37) t->pen.fg = p - 30;
        else if (p == 39) t->pen.fg = TC_DEF_FG;
        else if (p >= 40 && p <= 47) t->pen.bg = p - 40;
        else if (p == 49) t->pen.bg = TC_DEF_BG;
        else if (p >= 90 && p <= 97) t->pen.fg = p - 90 + 8;
        else if (p >= 100 && p <= 107) t->pen.bg = p - 100 + 8;
        else if (p == 38 || p == 48) {
            u32 col;
            if (i + 2 < t->np && t->par[i + 1] == 5) { col = t->par[i + 2] & 255; i += 2; }
            else if (i + 4 < t->np && t->par[i + 1] == 2) {
                col = TC_TRUEC | ((t->par[i + 2] & 255) << 16) | ((t->par[i + 3] & 255) << 8) | (t->par[i + 4] & 255);
                i += 4;
            } else break;
            if (p == 38) t->pen.fg = col; else t->pen.bg = col;
        }
    }
}

static void csi(TermCore *t, char f)
{
    int n = P(t, 0, 1);
    TCell *r;
    switch (f) {
    case '@': r = row(t, t->cy); n = MIN(n, t->cols - t->cx);
        memmove(&r[t->cx + n], &r[t->cx], sizeof(TCell) * (t->cols - t->cx - n));
        clear_cells(t, t->cy, t->cx, t->cx + n); break;
    case 'A': t->cy = MAX(t->cy - n, t->cy >= t->top ? t->top : 0); break;
    case 'B': case 'e': t->cy = MIN(t->cy + n, t->cy <= t->bot ? t->bot : t->rows - 1); break;
    case 'C': case 'a': t->cx = MIN(t->cx + n, t->cols - 1); break;
    case 'D': t->cx = MAX(t->cx - n, 0); break;
    case 'E': t->cx = 0; t->cy = MIN(t->cy + n, t->rows - 1); break;
    case 'F': t->cx = 0; t->cy = MAX(t->cy - n, 0); break;
    case 'G': case '`': t->cx = CLAMP(n - 1, 0, t->cols - 1); break;
    case 'H': case 'f':
        t->cy = CLAMP(P(t, 0, 1) - 1 + (t->origin ? t->top : 0), 0, t->rows - 1);
        t->cx = CLAMP(P(t, 1, 1) - 1, 0, t->cols - 1);
        break;
    case 'd': t->cy = CLAMP(n - 1, 0, t->rows - 1); break;
    case 'J': {
        int m = t->np ? t->par[0] : 0;
        if (m == 0) { clear_cells(t, t->cy, t->cx, t->cols); for (int y = t->cy + 1; y < t->rows; y++) clear_cells(t, y, 0, t->cols); }
        else if (m == 1) { clear_cells(t, t->cy, 0, t->cx + 1); for (int y = 0; y < t->cy; y++) clear_cells(t, y, 0, t->cols); }
        else if (m == 2 || m == 3) {
            for (int y = 0; y < t->rows; y++) clear_cells(t, y, 0, t->cols);
            if (m == 3) tc_clear_scrollback(t);
        }
        break;
    }
    case 'K': {
        int m = t->np ? t->par[0] : 0;
        if (m == 0) clear_cells(t, t->cy, t->cx, t->cols);
        else if (m == 1) clear_cells(t, t->cy, 0, t->cx + 1);
        else clear_cells(t, t->cy, 0, t->cols);
        break;
    }
    case 'L': if (t->cy >= t->top && t->cy <= t->bot) scroll_down(t, t->cy, t->bot, n); break;
    case 'M': if (t->cy >= t->top && t->cy <= t->bot) scroll_up(t, t->cy, t->bot, n); break;
    case 'P': r = row(t, t->cy); n = MIN(n, t->cols - t->cx);
        memmove(&r[t->cx], &r[t->cx + n], sizeof(TCell) * (t->cols - t->cx - n));
        clear_cells(t, t->cy, t->cols - n, t->cols); break;
    case 'S': scroll_up(t, t->top, t->bot, n); break;
    case 'T': scroll_down(t, t->top, t->bot, n); break;
    case 'X': clear_cells(t, t->cy, t->cx, t->cx + n); break;
    case 'b': for (int i = 0; i < n && i < 1000; i++) put_char(t, t->last_ch); break;
    /* SGR, laporan, dan identitas tidak memindah kursor: wrap tertunda tetap */
    case 'm': if (!t->priv) sgr(t); return;          /* CSI > 4;2 m (modifyOtherKeys) bukan SGR */
    case 'n':
        if (P(t, 0, 0) == 6) { char b[32]; snprintf(b, sizeof b, "\033[%d;%dR", t->cy + 1, t->cx + 1); reply(t, b); }
        else if (P(t, 0, 0) == 5) reply(t, "\033[0n");
        return;
    case 'c':
        if (t->priv == '>') reply(t, "\033[>0;10;0c");
        else reply(t, "\033[?62;22c");
        return;
    case 'r':
        t->top = CLAMP(P(t, 0, 1) - 1, 0, t->rows - 1);
        t->bot = CLAMP(P(t, 1, t->rows) - 1, 0, t->rows - 1);
        if (t->top >= t->bot) { t->top = 0; t->bot = t->rows - 1; }
        t->cx = 0; t->cy = t->origin ? t->top : 0;
        break;
    case 's': t->scx = t->cx; t->scy = t->cy; break;
    case 'u': t->cx = CLAMP(t->scx, 0, t->cols - 1); t->cy = CLAMP(t->scy, 0, t->rows - 1); break;
    case 'h': case 'l': {
        int on = f == 'h';
        for (int i = 0; i < t->np; i++) {
            int m = t->par[i];
            if (t->priv == '?') {
                if (m == 1) t->appcursor = on;
                else if (m == 6) { t->origin = on; t->cx = 0; t->cy = on ? t->top : 0; }
                else if (m == 7) t->autowrap = on;
                else if (m == 25) t->cursor_vis = on;
                else if (m == 47 || m == 1047) set_alt(t, on, 0);
                else if (m == 1049) set_alt(t, on, 1);
                else if (m == 1048) { if (on) { t->scx = t->cx; t->scy = t->cy; } else { t->cx = CLAMP(t->scx, 0, t->cols - 1); t->cy = CLAMP(t->scy, 0, t->rows - 1); } }
                else if (m == 2004) t->bracket = on;
            } else if (m == 4) t->insert = on;
        }
        break;
    }
    }
    t->wrapnext = 0;
}

static void esc(TermCore *t, u8 c)
{
    switch (c) {
    case 'c': reset(t); break;
    case '7': t->scx = t->cx; t->scy = t->cy; t->spen = t->pen; break;
    case '8': t->cx = CLAMP(t->scx, 0, t->cols - 1); t->cy = CLAMP(t->scy, 0, t->rows - 1); t->pen = t->spen; break;
    case 'D': linefeed(t); break;
    case 'E': t->cx = 0; linefeed(t); break;
    case 'M': if (t->cy == t->top) scroll_down(t, t->top, t->bot, 1); else if (t->cy > 0) t->cy--; break;
    }
    t->wrapnext = 0;
}

void tc_feed(TermCore *t, const uint8_t *buf, int len)
{
    for (int i = 0; i < len; i++) {
        u8 c = buf[i];
        /* status parser: 0 normal, 1 ESC, 2 CSI, 3 OSC, 4 OSC-ESC, 5 charset G0, 6 charset G1,
         * 7 DCS, 8 DCS-ESC, 9 lewati satu byte */
        if (t->st == 3 || t->st == 4) {
            if (c == 7 || (t->st == 4 && c == '\\')) {
                t->osc[t->oscn] = 0;
                if ((t->osc[0] == '0' || t->osc[0] == '2') && t->osc[1] == ';')
                    snprintf(t->title, sizeof t->title, "%s", t->osc + 2);
                t->st = 0;
            } else if (c == 27) t->st = 4;
            else { if (t->oscn < (int)sizeof t->osc - 1) t->osc[t->oscn++] = c; t->st = 3; }
            continue;
        }
        if (t->st == 7) { if (c == 27) t->st = 8; else if (c == 7) t->st = 0; continue; }
        if (t->st == 8) { t->st = c == '\\' ? 0 : 7; continue; }
        if (c < 32 || c == 127) {
            switch (c) {
            case 7: break;
            case 8: if (t->cx > 0) t->cx--; t->wrapnext = 0; break;
            case 9: t->cx = MIN((t->cx / 8 + 1) * 8, t->cols - 1); break;
            case 10: case 11: case 12: linefeed(t); break;
            case 13: t->cx = 0; t->wrapnext = 0; break;
            case 14: t->shift_out = 1; break;
            case 15: t->shift_out = 0; break;
            case 24: case 26: t->st = 0; break;
            case 27: t->st = 1; t->np = 0; t->priv = 0; t->has_par = 0; memset(t->par, 0, sizeof t->par); break;
            }
            continue;
        }
        if (t->st == 1) {
            if (c == '[') t->st = 2;
            else if (c == ']') { t->st = 3; t->oscn = 0; }
            else if (c == '(') t->st = 5;
            else if (c == ')') t->st = 6;
            else if (c == 'P') t->st = 7;
            else if (c == '#' || c == '%' || c == ' ') t->st = 9;
            else { esc(t, c); t->st = 0; }
            continue;
        }
        if (t->st == 9) { t->st = 0; continue; }
        if (t->st == 5 || t->st == 6) {
            int line = c == '0';
            if (t->st == 5) t->g0_line = line; else t->g1_line = line;
            t->st = 0;
            continue;
        }
        if (t->st == 2) {
            if (c >= '0' && c <= '9') {
                if (!t->has_par) { t->has_par = 1; if (t->np == 0) t->np = 1; }
                t->par[t->np - 1] = MIN(t->par[t->np - 1] * 10 + (c - '0'), 99999);
            } else if (c == ';' || c == ':') {
                if (!t->has_par) { t->np = MAX(t->np, 1); }
                if (t->np < 16) t->np++;
                t->has_par = 1;
            } else if (c == '?' || c == '>' || c == '=' || c == '!') t->priv = c;
            else if (c >= 0x40 && c <= 0x7E) { csi(t, c); t->st = 0; }
            continue;
        }
        /* UTF-8 */
        if (t->utfneed) {
            if ((c & 0xC0) == 0x80) {
                t->utf[t->utfn++] = c;
                if (t->utfn == t->utfneed) {
                    t->utfneed = 0;
                    put_char(t, utf8_cp(t->utf, t->utfn));
                }
                continue;
            }
            t->utfneed = 0;
            put_char(t, 0xFFFD);
        }
        if (c >= 0xC0) {
            t->utfneed = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
            t->utf[0] = c;
            t->utfn = 1;
            continue;
        }
        if (c >= 0x80) { put_char(t, 0xFFFD); continue; }
        put_char(t, c);
    }
}

/* ------------------------------------------------------------------ API */
static TCell *blank_screen(int cols, int rows)
{
    TCell *s = malloc(sizeof(TCell) * cols * rows);
    if (!s) return NULL;
    TCell b = { ' ', TC_DEF_FG, TC_DEF_BG, 0 };
    for (int i = 0; i < cols * rows; i++) s[i] = b;
    return s;
}

TermCore *tc_new(int cols, int rows)
{
    TermCore *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->cols = CLAMP(cols, 1, DIM_MAX);
    t->rows = CLAMP(rows, 1, DIM_MAX);
    t->sb = calloc(SB_MAX, sizeof *t->sb);
    t->sbw = calloc(SB_MAX, sizeof *t->sbw);
    t->scr = blank_screen(t->cols, t->rows);
    t->alt_scr = blank_screen(t->cols, t->rows);
    if (!t->sb || !t->sbw || !t->scr || !t->alt_scr) { tc_free(t); return NULL; }
    reset(t);
    return t;
}

void tc_free(TermCore *t)
{
    if (!t) return;
    if (t->sb) tc_clear_scrollback(t);
    free(t->sb); free(t->sbw);
    free(t->scr); free(t->alt_scr);
    free(t);
}

int tc_resize(TermCore *t, int cols, int rows)
{
    cols = CLAMP(cols, 1, DIM_MAX);
    rows = CLAMP(rows, 1, DIM_MAX);
    if (cols == t->cols && rows == t->rows) return 0;
    TCell *ns = blank_screen(cols, rows), *na = blank_screen(cols, rows);
    if (!ns || !na) { free(ns); free(na); return -1; }
    int off = MAX(0, t->cy - (rows - 1));
    if (!t->alt) for (int y = 0; y < off; y++) sb_push(t, &t->scr[y * t->cols], t->cols);
    for (int y = 0; y < rows && y + off < t->rows; y++) {
        memcpy(&ns[y * cols], &t->scr[(y + off) * t->cols], sizeof(TCell) * MIN(cols, t->cols));
        memcpy(&na[y * cols], &t->alt_scr[(y + off) * t->cols], sizeof(TCell) * MIN(cols, t->cols));
    }
    free(t->scr);
    free(t->alt_scr);
    t->scr = ns; t->alt_scr = na;
    t->cols = cols; t->rows = rows;
    t->cy = CLAMP(t->cy - off, 0, rows - 1);
    t->cx = CLAMP(t->cx, 0, cols - 1);
    t->top = 0; t->bot = rows - 1;
    return 0;
}

void tc_state(const TermCore *t, TState *s)
{
    *s = (TState){ t->cols, t->rows, t->cx, t->cy, t->alt, t->sb_n, t->view,
                   t->cursor_vis, t->appcursor, t->bracket };
}

const TCell *tc_row(const TermCore *t, int y)
{
    if (y < 0 || y >= t->rows) return NULL;
    return &(t->alt ? t->alt_scr : t->scr)[y * t->cols];
}

const TCell *tc_sb_line(const TermCore *t, int i, int *w)
{
    if (i < 0 || i >= t->sb_n) { *w = 0; return NULL; }
    int idx = (t->sb_start + i) % SB_MAX;
    *w = t->sbw[idx];
    return t->sb[idx];
}

const char *tc_title(const TermCore *t) { return t->title; }

int tc_reply(TermCore *t, char *buf, int cap)
{
    int n = MIN(MAX(cap, 0), t->repn);
    memcpy(buf, t->rep, n);
    memmove(t->rep, t->rep + n, t->repn - n);
    t->repn -= n;
    return n;
}

int tc_take_sel_reset(TermCore *t)
{
    int r = t->sel_reset;
    t->sel_reset = 0;
    return r;
}

void tc_set_view(TermCore *t, int view) { t->view = CLAMP(view, 0, t->sb_n); }

void tc_clear_scrollback(TermCore *t)
{
    for (int i = 0; i < t->sb_n; i++) free(t->sb[(t->sb_start + i) % SB_MAX]);
    t->sb_n = 0; t->sb_start = 0; t->view = 0;
}
