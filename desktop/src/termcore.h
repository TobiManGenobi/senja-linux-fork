/* termcore.h - inti emulator terminal (subset xterm-256color): layar, layar
 * alternatif, scrollback, dan parser escape sequence. Tanpa UI dan tanpa PTY:
 * term.c memberi byte keluaran program lewat tc_feed() lalu menggambar sel.
 * Dua implementasi dengan API yang sama: src/termcore.c (C) dan
 * tools-rs/senja-termcore (Rust, dipakai bila "senja-termcore" ada di SDE_RS). */
#ifndef TERMCORE_H
#define TERMCORE_H
#include <stdint.h>

#define TC_DEF_FG 0xFFFFFFFFu        /* warna bawaan (bukan indeks palet) */
#define TC_DEF_BG 0xFFFFFFFEu
#define TC_TRUEC  0x01000000u        /* bit penanda warna 24-bit 0x01RRGGBB */
enum { TC_BOLD = 1, TC_UNDER = 2, TC_REV = 4, TC_ITALIC = 8, TC_DIM = 16 };

typedef struct { uint32_t ch, fg, bg; uint8_t attr; } TCell;   /* 16 byte */

typedef struct {
    int cols, rows;
    int cx, cy;
    int alt;                 /* layar alternatif aktif */
    int sb_n;                /* jumlah baris scrollback */
    int view;                /* baris scrollback yang sedang ditampilkan (0 = bawah) */
    int cursor_vis, appcursor, bracket;
} TState;

typedef struct TermCore TermCore;

/* ukuran dibatasi 1..1000 kolom/baris; NULL bila memori habis */
TermCore *tc_new(int cols, int rows);
void tc_free(TermCore *t);
void tc_feed(TermCore *t, const uint8_t *buf, int len);
/* ubah ukuran; baris di atas kursor yang terpotong masuk scrollback. 0 = berhasil */
int  tc_resize(TermCore *t, int cols, int rows);
void tc_state(const TermCore *t, TState *s);
/* baris layar aktif 0..rows-1 (cols sel); NULL bila di luar jangkauan */
const TCell *tc_row(const TermCore *t, int y);
/* baris scrollback 0..sb_n-1 (0 = tertua), lebarnya di *w; NULL bila di luar jangkauan */
const TCell *tc_sb_line(const TermCore *t, int i, int *w);
const char *tc_title(const TermCore *t);   /* dari OSC 0/2, berakhir NUL */
/* ambil balasan untuk PTY (DSR, DA) yang menunggu; mengembalikan jumlah byte */
int  tc_reply(TermCore *t, char *buf, int cap);
/* 1 bila layar bergulir/berganti sejak panggilan terakhir (seleksi harus batal) */
int  tc_take_sel_reset(TermCore *t);
void tc_set_view(TermCore *t, int view);   /* dibatasi 0..sb_n */
void tc_clear_scrollback(TermCore *t);

#endif
