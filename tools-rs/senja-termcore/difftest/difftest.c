/* difftest.c - uji banding inti terminal: program yang sama ditautkan sekali dengan
 * desktop/src/termcore.c (C) dan sekali dengan libsenja_sde.a (Rust). Keduanya diberi
 * aliran byte acak yang sama (urutan escape, UTF-8 rusak, ukuran berubah, dst.) dan
 * mencetak ringkasan keadaan tiap langkah; keluaran keduanya harus identik.
 *
 *   difftest SEED LANGKAH      (lihat run.sh)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "termcore.h"

static unsigned long long rs;
static unsigned rnd(void)
{
    rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17;
    return (unsigned)(rs >> 16);
}
static int pick(int n) { return (int)(rnd() % (unsigned)n); }

static unsigned char buf[1 << 16];
static int bn;
static void put(int c) { if (bn < (int)sizeof buf) buf[bn++] = (unsigned char)c; }
static void puts_(const char *s) { while (*s) put(*s++); }
static void putnum(int v) { char b[16]; snprintf(b, sizeof b, "%d", v); puts_(b); }

static void utf8(unsigned cp)
{
    if (cp < 0x80) put(cp);
    else if (cp < 0x800) { put(0xC0 | cp >> 6); put(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { put(0xE0 | cp >> 12); put(0x80 | ((cp >> 6) & 63)); put(0x80 | (cp & 63)); }
    else { put(0xF0 | cp >> 18); put(0x80 | ((cp >> 12) & 63)); put(0x80 | ((cp >> 6) & 63)); put(0x80 | (cp & 63)); }
}

static int param(void)
{
    static const int common[] = { 0, 1, 2, 3, 4, 5, 6, 7, 22, 25, 27, 38, 47, 48, 1047, 1048, 1049, 2004 };
    switch (pick(4)) {
    case 0: return common[pick(sizeof common / sizeof *common)];
    case 1: return pick(300);
    case 2: return pick(40);
    default: return pick(4) ? pick(120) : pick(2000000);
    }
}

static void gen_csi(void)
{
    static const char fin[] = "@ABCDEFGHJKLMPSTXabcdefghlmnrsu`qtpyz~";
    puts_("\033[");
    if (!pick(4)) put("?>=!"[pick(4)]);
    int np = pick(8) ? pick(5) : pick(24);
    for (int i = 0; i < np; i++) {
        if (i) put(pick(10) ? ';' : ':');
        if (pick(8)) putnum(param());
    }
    if (!pick(20)) put(0x20 + pick(16));          /* intermediate */
    if (!pick(30)) put(pick(32));                 /* kontrol di tengah CSI */
    put(pick(12) ? fin[pick(sizeof fin - 1)] : 0x40 + pick(0x3F));
}

static void gen(int len)
{
    bn = 0;
    while (bn < len) {
        switch (pick(14)) {
        case 0: case 1: case 2: {
            int n = 1 + pick(60);
            for (int i = 0; i < n; i++) put(32 + pick(95));
            break;
        }
        case 3: {
            static const unsigned base[] = { 0xA0, 0x2500, 0x4E00, 0x1F600, 0xE000, 0xD800, 0x10FFF0, 0x0 };
            int n = 1 + pick(8);
            for (int i = 0; i < n; i++) utf8(base[pick(8)] + pick(200));
            break;
        }
        case 4: { int n = 1 + pick(8); for (int i = 0; i < n; i++) put(pick(256)); break; }
        case 5: case 6: case 7: gen_csi(); break;
        case 8: put(27); put("c78DEM=>()#% P]Z["[pick(17)]); if (pick(2)) put(32 + pick(95)); break;
        case 9: {
            puts_("\033]");
            put("0120a;"[pick(6)]);
            if (pick(4)) put(';');
            int n = pick(8) ? pick(40) : pick(400);
            for (int i = 0; i < n; i++) put(pick(6) ? 32 + pick(95) : pick(256));
            int e = pick(4);
            if (e == 0) put(7); else if (e == 1) puts_("\033\\"); else if (e == 2) put(27);
            break;
        }
        case 10: { static const char cc[] = "\r\n\b\t\016\017\030\032\007\177\013\014"; put(cc[pick(sizeof cc - 1)]); break; }
        case 11: { puts_("\033P"); int n = pick(30); for (int i = 0; i < n; i++) put(pick(256)); if (pick(2)) puts_("\033\\"); break; }
        case 12: puts_("\033["); putnum(pick(2) ? 38 : 48);
            if (pick(2)) { puts_(";5;"); putnum(pick(300)); }
            else { puts_(";2;"); putnum(pick(300)); put(';'); putnum(pick(300)); put(';'); putnum(pick(300)); }
            put('m'); break;
        case 13: put(27); put("()"[pick(2)]); put("0BA"[pick(3)]); break;
        }
    }
}

static unsigned long long H;
static void mix(unsigned long long v) { H = (H ^ v) * 0x100000001B3ULL; }
static void mix_cells(const TCell *c, int n)
{
    for (int i = 0; i < n; i++) { mix(c[i].ch); mix(c[i].fg); mix(c[i].bg); mix(c[i].attr); }
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "pakai: difftest SEED LANGKAH\n"); return 2; }
    rs = strtoull(argv[1], 0, 10) * 2654435761ULL + 88172645463325252ULL;
    int steps = atoi(argv[2]);
    TermCore *t = tc_new(1 + pick(100), 1 + pick(40));
    if (!t) return 1;
    for (int s = 0; s < steps; s++) {
        int op = pick(100);
        if (op < 3) {
            int c = pick(10) ? 1 + pick(120) : pick(3000) - 500, r = pick(10) ? 1 + pick(50) : pick(3000) - 500;
            printf("%d resize %d %d -> %d\n", s, c, r, tc_resize(t, c, r));
        } else if (op < 6) {
            tc_set_view(t, pick(4000) - 100);
        } else if (op < 7) {
            tc_clear_scrollback(t);
        } else {
            gen(1 + (pick(10) ? pick(300) : pick(20000)));
            for (int i = 0; i < bn;) {                 /* potongan acak: urutan terbelah antar-baca */
                int n = 1 + pick(pick(4) ? 64 : bn);
                if (n > bn - i) n = bn - i;
                tc_feed(t, buf + i, n);
                i += n;
            }
        }
        TState st;
        tc_state(t, &st);
        char rep[256];
        int rn = tc_reply(t, rep, 1 + pick(255));
        H = 0xCBF29CE484222325ULL;
        for (int y = 0; y < st.rows; y++) mix_cells(tc_row(t, y), st.cols);
        printf("%d c%d r%d x%d y%d a%d sb%d v%d cv%d ac%d br%d sel%d scr%016llx title[%s] rep[",
               s, st.cols, st.rows, st.cx, st.cy, st.alt, st.sb_n, st.view, st.cursor_vis, st.appcursor,
               st.bracket, tc_take_sel_reset(t), H, tc_title(t));
        for (int i = 0; i < rn; i++) printf("%02x", (unsigned char)rep[i]);
        printf("]\n");
        if (s % 50 == 49 || s == steps - 1) {
            H = 0xCBF29CE484222325ULL;
            for (int i = 0; i < st.sb_n; i++) { int w; const TCell *l = tc_sb_line(t, i, &w); mix(w); mix_cells(l, w); }
            int w = 5;
            printf("%d sbhash %016llx oob %d %d %d\n", s, H, tc_row(t, -1) != NULL, tc_row(t, st.rows) != NULL,
                   tc_sb_line(t, st.sb_n, &w) != NULL || w != 0);
        }
    }
    tc_free(t);
    return 0;
}
