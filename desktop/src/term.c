/* term.c - emulator terminal (subset xterm-256color) */
#include "sde.h"
#include "termcore.h"
#include <pty.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <poll.h>

typedef TCell Cell;

typedef struct {
    int fd;
    pid_t pid;
    TermCore *c;                    /* layar + parser (termcore.c / senja-termcore) */
    /* seleksi (koordinat absolut: baris sb_n + y) */
    int sel_on, sel_ax, sel_ay, sel_bx, sel_by, selecting;
    int fs, cw, chh, asc, pad;
} Term;

static const u32 PAL16[16] = {
    0x2A2A36, 0xFF6B6B, 0x8BD49C, 0xF7C873, 0x6CB6FF, 0xD38CFF, 0x5FD7D7, 0xD8D8E0,
    0x5C5C70, 0xFF8787, 0xA6E3A1, 0xFFD98A, 0x8CC8FF, 0xE2A8FF, 0x87EEEE, 0xFFFFFF,
};
#define T_FG 0xE6E6EE
#define T_BG 0x1A1A22
#define T_CURSOR 0xF59E5B
#define T_SEL 0x3B4C70

static u32 color_rgb(u32 c)
{
    if (c == TC_DEF_FG) return T_FG;
    if (c == TC_DEF_BG) return T_BG;
    if (c & TC_TRUEC) return c & 0xFFFFFF;
    if (c < 16) return PAL16[c];
    if (c < 232) {
        static const int lv[6] = { 0, 95, 135, 175, 215, 255 };
        int i = c - 16;
        return (lv[i / 36] << 16) | (lv[(i / 6) % 6] << 8) | lv[i % 6];
    }
    if (c < 256) { int g = 8 + (c - 232) * 10; return (g << 16) | (g << 8) | g; }
    return T_FG;
}

static TState ts(Term *t) { TState s; tc_state(t->c, &s); return s; }

/* baris absolut ay (0 = baris scrollback tertua, sb_n = baris layar teratas); NULL bila di luar */
static const Cell *line_at(Term *t, int ay, int *lw)
{
    TState s = ts(t);
    if (ay < s.sb_n) return tc_sb_line(t->c, ay, lw);
    *lw = s.cols;
    return tc_row(t->c, ay - s.sb_n);
}

static void tty_write(Term *t, const char *s, int n)
{
    int wait = 0;
    while (n > 0) {
        ssize_t w = write(t->fd, s, n);
        if (w > 0) { wait = 0; s += w; n -= w; continue; }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno != EAGAIN) return;
        if (++wait > 100) return;
        struct pollfd p = { t->fd, POLLOUT, 0 };
        if (poll(&p, 1, 5) < 0 && errno == EINTR) wait--;
    }
}
static void tty_puts(Term *t, const char *s) { tty_write(t, s, (int)strlen(s)); }

/* byte keluaran program -> inti terminal; balasan (DSR/DA) dikirim balik ke PTY */
static void feed(Term *t, const u8 *buf, int len)
{
    tc_feed(t->c, buf, len);
    char rep[1024];
    int n;
    while ((n = tc_reply(t->c, rep, sizeof rep)) > 0) tty_write(t, rep, n);
    if (tc_take_sel_reset(t->c)) t->sel_on = 0;
}

/* --------------------------------------------------------------- ukuran */
static void metrics(Term *t)
{
    t->cw = glyph_advance(FONT_MONO, t->fs, 'M');
    t->chh = (t->fs * 138 + 50) / 100;
    int a = font_ascent(FONT_MONO, t->fs), d = font_descent(FONT_MONO, t->fs);
    t->asc = (t->chh - (a + d)) / 2 + a;
    t->pad = SC(8);
}

static void grid_size(Window *w, Term *t, int *cols, int *rows)
{
    *cols = MAX((w->surf.w - 2 * t->pad) / t->cw, 10);
    *rows = MAX((w->surf.h - 2 * t->pad) / t->chh, 3);
}

static void term_resize(Window *w)
{
    Term *t = w->data;
    if (!t->c) return;
    int cols, rows;
    grid_size(w, t, &cols, &rows);
    TState s = ts(t);
    if (cols == s.cols && rows == s.rows) return;
    if (tc_resize(t->c, cols, rows)) return;
    t->sel_on = 0;
    if (t->fd >= 0) {
        s = ts(t);
        struct winsize ws = { s.rows, s.cols, (unsigned short)w->surf.w, (unsigned short)w->surf.h };
        ioctl(t->fd, TIOCSWINSZ, &ws);
    }
}

static void update_title(Window *w)
{
    Term *t = w->data;
    TState st = ts(t);
    const char *title = tc_title(t->c);
    char buf[200];
    if (title[0]) snprintf(buf, sizeof buf, "%s \xE2\x80\x94 %d\xC3\x97%d", title, st.cols, st.rows);
    else snprintf(buf, sizeof buf, "root \xE2\x80\x94 sh \xE2\x80\x94 %d\xC3\x97%d", st.cols, st.rows);
    wm_set_title(w, buf);
}

/* --------------------------------------------------------------- gambar */
static int in_sel(Term *t, int x, int ay)
{
    if (!t->sel_on) return 0;
    int ax0 = t->sel_ax, ay0 = t->sel_ay, ax1 = t->sel_bx, ay1 = t->sel_by;
    if (ay1 < ay0 || (ay1 == ay0 && ax1 < ax0)) { int tx = ax0, ty = ay0; ax0 = ax1; ay0 = ay1; ax1 = tx; ay1 = ty; }
    if (ay < ay0 || ay > ay1) return 0;
    if (ay == ay0 && x < ax0) return 0;
    if (ay == ay1 && x > ax1) return 0;
    return 1;
}

static void term_draw(Window *w)
{
    Term *t = w->data;
    Surface *s = &w->surf;
    fill_rect(s, 0, 0, s->w, s->h, HEX(T_BG));
    int focused = wm_focused() == w;
    TState st = ts(t);
    for (int y = 0; y < st.rows; y++) {
        int lw;
        int abs_y = st.sb_n - st.view + y;
        const Cell *line = line_at(t, abs_y, &lw);
        if (!line) continue;
        int py = t->pad + y * t->chh;
        for (int x = 0; x < st.cols && x < lw; x++) {
            Cell c = line[x];
            u32 fg = color_rgb(c.fg), bg = color_rgb(c.bg);
            if ((c.attr & TC_BOLD) && c.fg < 8) fg = PAL16[c.fg + 8];
            if (c.attr & TC_REV) { u32 tmp = fg; fg = bg; bg = tmp; }
            if (in_sel(t, x, abs_y)) bg = T_SEL;
            if (c.attr & TC_DIM) fg = mix(HEX(fg), HEX(bg), .4f) & 0xFFFFFF;
            int px = t->pad + x * t->cw;
            if (bg != T_BG) fill_rect(s, px, py, t->cw, t->chh, HEX(bg));
            int cur = st.view == 0 && st.cursor_vis && y == st.cy && x == st.cx;
            if (cur && focused) { fill_rect(s, px, py, t->cw, t->chh, HEX(T_CURSOR)); fg = T_BG; }
            if (c.ch > 32 && c.ch != 0xA0) {
                if (c.ch >= 0x2500 && c.ch <= 0x257F && (c.ch == 0x2500 || c.ch == 0x2502)) {
                    /* garis kotak digambar agar menyambung sempurna */
                    if (c.ch == 0x2500) fill_rect(s, px, py + t->chh / 2, t->cw, MAX(S, 1), HEX(fg));
                    else fill_rect(s, px + t->cw / 2, py, MAX(S, 1), t->chh, HEX(fg));
                } else if (c.ch == 0x2588) fill_rect(s, px, py, t->cw, t->chh, HEX(fg));
                else glyph_draw(s, (c.attr & TC_BOLD) ? FONT_MONO_BOLD : FONT_MONO, t->fs, px, py + t->asc, c.ch, HEX(fg));
            }
            if (c.attr & TC_UNDER) fill_rect(s, px, py + t->asc + SC(2), t->cw, MAX(S, 1), HEX(fg));
            if (cur && !focused) stroke_rrect(s, px, py, t->cw, t->chh, 0, HEX(T_CURSOR));
        }
    }
    if (st.view) {
        char b[64];
        snprintf(b, sizeof b, "\xE2\x86\x91 %d baris", st.view);
        int tw = text_width(FONT_UI, SC(12), b) + SC(16);
        fill_rrect(s, s->w - tw - SC(10), SC(8), tw, SC(22), SC(11), ARGB(200, 60, 60, 80));
        text_draw_center(s, FONT_UI, SC(12), (Rect){ s->w - tw - SC(10), SC(8), tw, SC(22) }, b, HEX(0xFFFFFF));
    }
}

/* --------------------------------------------------------------- input */
static void copy_sel(Term *t)
{
    if (!t->sel_on) return;
    int ax0 = t->sel_ax, ay0 = t->sel_ay, ax1 = t->sel_bx, ay1 = t->sel_by;
    if (ay1 < ay0 || (ay1 == ay0 && ax1 < ax0)) { int tx = ax0, ty = ay0; ax0 = ax1; ay0 = ay1; ax1 = tx; ay1 = ty; }
    size_t cap = 4096, n = 0;
    char *out = malloc(cap);
    if (!out) return;
    for (int ay = ay0; ay <= ay1; ay++) {
        int lw;
        const Cell *line = line_at(t, ay, &lw);
        if (!line) break;
        int x0 = ay == ay0 ? ax0 : 0, x1 = ay == ay1 ? ax1 : lw - 1;
        int end = MIN(x1, lw - 1);
        while (end >= x0 && line[end].ch == ' ') end--;      /* buang spasi di ujung */
        for (int x = x0; x <= end; x++) {
            if (n + 8 >= cap) { cap *= 2; char *nn = realloc(out, cap); if (!nn) { free(out); return; } out = nn; }
            n += utf8_encode(line[x].ch ? line[x].ch : ' ', out + n);
        }
        if (ay != ay1) { if (n + 2 >= cap) { cap *= 2; char *nn = realloc(out, cap); if (!nn) { free(out); return; } out = nn; } out[n++] = '\n'; }
    }
    clipboard_set(out, (int)n);
    free(out);
}

static void paste(Term *t)
{
    if (!g_clipboard) return;
    int bracket = ts(t).bracket;
    size_t len = strlen(g_clipboard);
    char *buf = malloc(len + 1);
    if (!buf) return;
    int n = 0;
    if (bracket) {
        memcpy(buf, g_clipboard, len);   /* verbatim, termasuk newline */
        n = (int)len;
    } else {
        /* newline dan karakter kontrol (selain tab) dibuang: tempel tak bisa
         * menjalankan baris sendiri atau menyuntikkan escape; Enter ditekan sadar */
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)g_clipboard[i];
            if (c == '\t' || (c >= 0x20 && c != 0x7f)) buf[n++] = (char)c;
        }
    }
    if (bracket) tty_puts(t, "\033[200~");
    tty_write(t, buf, n);
    if (bracket) tty_puts(t, "\033[201~");
    free(buf);
    tc_set_view(t->c, 0);
}

static void set_font(Window *w, int fs)
{
    Term *t = w->data;
    t->fs = CLAMP(fs, SC(9), SC(28));
    metrics(t);
    term_resize(w);
    update_title(w);
    wm_window_dirty(w);
}

static void term_action(Window *w, int act)
{
    Term *t = w->data;
    TState st = ts(t);
    switch (act) {
    case 1001: terminal_open(getenv("HOME"), NULL); break;
    case 1002: copy_sel(t); break;
    case 1003: paste(t); break;
    case 1004:
        t->sel_on = 1; t->sel_ax = 0; t->sel_ay = 0; t->sel_bx = st.cols - 1; t->sel_by = st.sb_n + st.rows - 1;
        break;
    case 1005:
        tc_clear_scrollback(t->c);
        t->sel_on = 0;
        tty_puts(t, "\014");
        break;
    case 1006: set_font(w, t->fs + S); break;
    case 1007: set_font(w, t->fs - S); break;
    case 1008: set_font(w, SC(13)); break;
    }
    wm_window_dirty(w);
}

static void term_key(Window *w, Event *e)
{
    Term *t = w->data;
    TState st = ts(t);
    int m = e->mods, k = e->key;
    int cs = (m & MOD_CTRL) && (m & MOD_SHIFT);
    if ((cs || (m & MOD_SUPER)) && k == KEY_C) { term_action(w, 1002); return; }
    if ((cs || (m & MOD_SUPER)) && k == KEY_V) { term_action(w, 1003); return; }
    if ((m & MOD_SUPER) && k == KEY_K) { term_action(w, 1005); return; }
    if ((m & MOD_SUPER) && k == KEY_A) { term_action(w, 1004); return; }
    if ((cs || (m & MOD_SUPER)) && (k == KEY_EQUAL || k == KEY_KPPLUS)) { term_action(w, 1006); return; }
    if ((cs || (m & MOD_SUPER)) && (k == KEY_MINUS || k == KEY_KPMINUS)) { term_action(w, 1007); return; }
    if ((cs || (m & MOD_SUPER)) && k == KEY_0) { term_action(w, 1008); return; }
    if ((cs || (m & MOD_SUPER)) && k == KEY_N) { term_action(w, 1001); return; }
    if ((m & MOD_SHIFT) && (k == KEY_PAGEUP || k == KEY_PAGEDOWN)) {
        int d = st.rows - 1;
        tc_set_view(t->c, st.view + (k == KEY_PAGEUP ? d : -d));
        wm_window_dirty(w);
        return;
    }
    if (m & MOD_SUPER) return;
    const char *seq = NULL;
    char buf[16];
    int mod = 1 + ((m & MOD_SHIFT) ? 1 : 0) + ((m & MOD_ALT) ? 2 : 0) + ((m & MOD_CTRL) ? 4 : 0);
    const char *arrows = "ABCD";
    int ai = k == KEY_UP ? 0 : k == KEY_DOWN ? 1 : k == KEY_RIGHT ? 2 : k == KEY_LEFT ? 3 : -1;
    if (ai >= 0) {
        if (mod > 1) snprintf(buf, sizeof buf, "\033[1;%d%c", mod, arrows[ai]);
        else snprintf(buf, sizeof buf, st.appcursor ? "\033O%c" : "\033[%c", arrows[ai]);
        seq = buf;
    } else switch (k) {
    case KEY_ENTER: case KEY_KPENTER: seq = "\r"; break;
    case KEY_BACKSPACE: seq = (m & MOD_CTRL) ? "\027" : (m & MOD_ALT) ? "\033\177" : "\177"; break;
    case KEY_TAB: seq = (m & MOD_SHIFT) ? "\033[Z" : "\t"; break;
    case KEY_ESC: seq = "\033"; break;
    case KEY_HOME: seq = st.appcursor ? "\033OH" : "\033[H"; break;
    case KEY_END: seq = st.appcursor ? "\033OF" : "\033[F"; break;
    case KEY_PAGEUP: seq = "\033[5~"; break;
    case KEY_PAGEDOWN: seq = "\033[6~"; break;
    case KEY_INSERT: seq = "\033[2~"; break;
    case KEY_DELETE: seq = "\033[3~"; break;
    case KEY_F1: seq = "\033OP"; break;
    case KEY_F2: seq = "\033OQ"; break;
    case KEY_F3: seq = "\033OR"; break;
    case KEY_F4: seq = "\033OS"; break;
    case KEY_F5: seq = "\033[15~"; break;
    case KEY_F6: seq = "\033[17~"; break;
    case KEY_F7: seq = "\033[18~"; break;
    case KEY_F8: seq = "\033[19~"; break;
    case KEY_F9: seq = "\033[20~"; break;
    case KEY_F10: seq = "\033[21~"; break;
    case KEY_F11: seq = "\033[23~"; break;
    case KEY_F12: seq = "\033[24~"; break;
    }
    if (!seq && e->ch) {
        int c = e->ch;
        int n = 0;
        if (m & MOD_ALT) buf[n++] = 27;
        if (m & MOD_CTRL) {
            if (c >= 'a' && c <= 'z') c -= 96;
            else if (c >= 'A' && c <= 'Z') c -= 64;
            else if (c == ' ' || c == '@' || c == '2') c = 0;
            else if (c == '[' || c == '3') c = 27;
            else if (c == '\\' || c == '4') c = 28;
            else if (c == ']' || c == '5') c = 29;
            else if (c == '^' || c == '6') c = 30;
            else if (c == '_' || c == '-' || c == '7') c = 31;
            else if (c == '/') c = 31;
        }
        buf[n++] = (char)c;
        tty_write(t, buf, n);
    } else if (seq) tty_puts(t, seq);
    else return;
    if (st.view || t->sel_on) { tc_set_view(t->c, 0); t->sel_on = 0; wm_window_dirty(w); }
}

static void cell_at(Term *t, int x, int y, int *cx, int *ay)
{
    TState st = ts(t);
    *cx = CLAMP((x - t->pad) / t->cw, 0, st.cols - 1);
    int ry = CLAMP((y - t->pad) / t->chh, 0, st.rows - 1);
    *ay = st.sb_n - st.view + ry;
}

static int cell_ch(Term *t, int x, int ay)
{
    int lw;
    const Cell *line = line_at(t, ay, &lw);
    return line && x < lw ? (int)line[x].ch : ' ';
}

static int wordch(int c) { return c > 32 && !strchr("\"'`()[]{}<>|;,", c); }

static void term_mouse(Window *w, Event *e, int x, int y)
{
    Term *t = w->data;
    TState st = ts(t);
    if (e->type == E_SCROLL) {
        if (st.alt) {
            for (int i = 0; i < 3; i++) tty_puts(t, e->dy > 0 ? (st.appcursor ? "\033OA" : "\033[A") : (st.appcursor ? "\033OB" : "\033[B"));
        } else {
            tc_set_view(t->c, st.view + e->dy * 3);
            wm_window_dirty(w);
        }
        return;
    }
    if (e->type == E_DOWN && e->button == 1) {
        int cx, ay;
        cell_at(t, x, y, &cx, &ay);
        t->sel_ax = t->sel_bx = cx;
        t->sel_ay = t->sel_by = ay;
        t->sel_on = 0;
        t->selecting = 1;
        if (e->clicks == 2) {
            int a = cx, b = cx;
            while (a > 0 && wordch(cell_ch(t, a - 1, ay))) a--;
            while (b < st.cols - 1 && wordch(cell_ch(t, b + 1, ay))) b++;
            t->sel_ax = a; t->sel_bx = b; t->sel_on = 1;
        } else if (e->clicks >= 3) {
            t->sel_ax = 0; t->sel_bx = st.cols - 1; t->sel_on = 1;
        }
        wm_window_dirty(w);
    } else if (e->type == E_DOWN && e->button == 3) {
        paste(t);
    } else if (e->type == E_DOWN && e->button == 2) {
        paste(t);
    } else if (e->type == E_MOTION && t->selecting) {
        int cx, ay;
        cell_at(t, x, y, &cx, &ay);
        if (cx != t->sel_bx || ay != t->sel_by) {
            t->sel_bx = cx; t->sel_by = ay; t->sel_on = 1;
            wm_window_dirty(w);
        }
    } else if (e->type == E_UP && e->button == 1) {
        t->selecting = 0;
    }
}

static int term_cursor(Window *w, int x, int y) { (void)w; (void)x; (void)y; return CUR_TEXT; }

static int term_pollfd(Window *w) { return ((Term *)w->data)->fd; }

static void term_readable(Window *w)
{
    Term *t = w->data;
    u8 buf[16384];
    int total = 0;
    while (total < 256 * 1024) {
        ssize_t n = read(t->fd, buf, sizeof buf);
        if (n > 0) { feed(t, buf, (int)n); total += n; continue; }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) break;
        /* EOF / EIO: shell selesai */
        wm_close(w, 1);
        return;
    }
    if (total) {
        update_title(w);
        wm_window_dirty(w);
    }
}

static void term_destroy(Window *w)
{
    Term *t = w->data;
    if (t->pid > 0) { kill(-t->pid, SIGHUP); kill(t->pid, SIGHUP); waitpid(t->pid, NULL, WNOHANG); }
    if (t->fd >= 0) close(t->fd);
    tc_free(t->c);
    free(t);
}

static int term_menus(Window *w, Menu *m, int max)
{
    (void)w;
    if (max < 3) return 0;
    m[0] = (Menu){ "Shell", { { "Jendela Baru", "Super+N", 1001, 0 }, { "Tutup Jendela", "Super+W", 0, MI_DISABLED } }, 1 };
    m[1] = (Menu){ "Edit", { { "Salin", "Ctrl+Shift+C", 1002, 0 }, { "Tempel", "Ctrl+Shift+V", 1003, 0 },
                             { "Pilih Semua", "Super+A", 1004, 0 }, { NULL, NULL, 0, MI_SEP }, { "Bersihkan Layar", "Super+K", 1005, 0 } }, 5 };
    m[2] = (Menu){ "Tampilan", { { "Perbesar Teks", "Ctrl+Shift+=", 1006, 0 }, { "Perkecil Teks", "Ctrl+Shift+-", 1007, 0 },
                                 { "Ukuran Normal", "Ctrl+Shift+0", 1008, 0 } }, 3 };
    return 3;
}

const AppClass APP_TERMINAL = {
    .name = "Terminal", .icon = IC_TERMINAL,
    .draw = term_draw, .key = term_key, .mouse = term_mouse, .resize = term_resize,
    .destroy = term_destroy, .pollfd = term_pollfd, .readable = term_readable,
    .menus = term_menus, .action = term_action, .cursor = term_cursor,
};

Window *terminal_open(const char *cwd, const char *cmd)
{
    Term *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->fd = -1;
    t->fs = SC(13);
    metrics(t);
    int cw = 84 * t->cw + 2 * t->pad, ch = 26 * t->chh + 2 * t->pad;
    Window *w = wm_open(&APP_TERMINAL, cw, ch);
    if (!w) { free(t); return NULL; }
    w->data = t;
    w->tb_color = HEX(0x2B2A33);
    w->tb_dark = 1;
    int cols, rows;
    grid_size(w, t, &cols, &rows);
    t->c = tc_new(cols, rows);
    if (!t->c) { wm_close(w, 1); return NULL; }
    TState st = ts(t);

    struct winsize ws = { st.rows, st.cols, 0, 0 };
    int fd;
    pid_t pid = forkpty(&fd, NULL, NULL, &ws);
    if (pid < 0) { wm_close(w, 1); return NULL; }
    if (pid == 0) {
        signal(SIGPIPE, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        unsetenv("SDE_DEMO");
        if (cwd && chdir(cwd)) { if (chdir(getenv("HOME") ? getenv("HOME") : "/")) {} }
        if (cmd) {
            char *full = malloc(strlen(cmd) + 256);
            sprintf(full, "%s\ns=$?\nprintf '\\n\\033[2m[selesai, kode keluar %%d \xE2\x80\x94 tekan Enter untuk menutup]\\033[0m' $s\nread _\n", cmd);
            execl("/bin/sh", "sh", "-c", full, (char *)NULL);
        } else {
            execl("/bin/sh", "-sh", (char *)NULL);
        }
        _exit(127);
    }
    t->fd = fd;
    t->pid = pid;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    update_title(w);
    wm_focus(w);
    return w;
}
