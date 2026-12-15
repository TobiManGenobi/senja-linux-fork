/*
 * Senja Desktop (sde) - desktop ringan bergaya modern untuk Senja Linux.
 * Menggambar langsung ke framebuffer Linux (/dev/fb0) dan membaca input
 * dari evdev (/dev/input/event*). Tanpa X11, tanpa toolkit.
 */
#ifndef SDE_H
#define SDE_H

#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/input.h>

typedef uint32_t u32;
typedef uint8_t  u8;

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* ------------------------------------------------------------------ gfx */
typedef struct { int x, y, w, h; } Rect;
typedef struct { int w, h, stride; u32 *px; } Surface;   /* 0xAARRGGBB */

#define ARGB(a, r, g, b) (((u32)(a) << 24) | ((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))
#define RGB(r, g, b) ARGB(255, r, g, b)
#define HEX(h) (0xFF000000u | (u32)(h))
#define ALPHA(c, a) (((c) & 0x00FFFFFFu) | ((u32)(a) << 24))

Rect rect_isect(Rect a, Rect b);
Rect rect_union(Rect a, Rect b);
int  rect_empty(Rect r);
int  rect_has(Rect r, int x, int y);
Rect rect_inflate(Rect r, int d);

int  surf_alloc(Surface *s, int w, int h);
void surf_free(Surface *s);
void gfx_clip(Rect r);              /* klip global untuk semua operasi gambar */
Rect gfx_get_clip(void);
void gfx_noclip(Surface *s);

u32  blend(u32 dst, u32 src, int a);
u32  mix(u32 a, u32 b, float t);
void fill_rect(Surface *s, int x, int y, int w, int h, u32 c);
void fill_rrect(Surface *s, int x, int y, int w, int h, int r, u32 c);
void stroke_rrect(Surface *s, int x, int y, int w, int h, int r, u32 c);
void fill_rrect_vgrad(Surface *s, int x, int y, int w, int h, int r, u32 top, u32 bot);
void fill_vgrad(Surface *s, int x, int y, int w, int h, u32 top, u32 bot);
void fill_circle(Surface *s, float cx, float cy, float r, u32 c);
void stroke_circle(Surface *s, float cx, float cy, float r, float width, u32 c);
void draw_line(Surface *s, float x0, float y0, float x1, float y1, float width, u32 c);
void draw_shadow(Surface *s, int x, int y, int w, int h, int r, int spread, int alpha);
void draw_shadow_off(Surface *s, int x, int y, int w, int h, int r, int spread, int alpha, int oy);
void blit(Surface *dst, int dx, int dy, const Surface *src, int sx, int sy, int w, int h);
void blit_rounded(Surface *dst, int dx, int dy, const Surface *src, int r_top, int r_bot);
void blit_scaled(Surface *dst, int dx, int dy, int dw, int dh, const Surface *src, int alpha);
void blit_scaled_rr(Surface *dst, int dx, int dy, int dw, int dh, const Surface *src, int r, int alpha);

/* ----------------------------------------------------------------- font */
enum { FONT_UI, FONT_UI_BOLD, FONT_MONO, FONT_MONO_BOLD, FONT_COUNT };
int  font_init(void);
int  text_draw(Surface *s, int font, int size, int x, int baseline, const char *t, u32 c);
int  text_draw_n(Surface *s, int font, int size, int x, int baseline, const char *t, int n, u32 c);
int  text_width(int font, int size, const char *t);
int  text_width_n(int font, int size, const char *t, int n);
int  glyph_draw(Surface *s, int font, int size, int x, int baseline, u32 cp, u32 c);
int  glyph_advance(int font, int size, u32 cp);
int  font_ascent(int font, int size);
int  font_descent(int font, int size);
/* teks di tengah kotak (vertikal) */
int  text_draw_mid(Surface *s, int font, int size, int x, int y, int h, const char *t, u32 c);
int  text_draw_center(Surface *s, int font, int size, Rect r, const char *t, u32 c);
void text_draw_fit(Surface *s, int font, int size, int x, int y, int h, int maxw, const char *t, u32 c);
int  utf8_decode(const char *s, int n, u32 *cp);
int  utf8_encode(u32 cp, char *out);

/* --------------------------------------------------------------- input */
enum { MOD_SHIFT = 1, MOD_CTRL = 2, MOD_ALT = 4, MOD_SUPER = 8 };
enum { E_NONE, E_KEY, E_KEYUP, E_MOTION, E_DOWN, E_UP, E_SCROLL };
typedef struct {
    int type;
    int key;       /* KEY_* linux */
    int ch;        /* karakter tercetak (0 bila tidak ada) */
    int mods;
    int x, y;      /* posisi kursor (layar) */
    int button;    /* 1 kiri, 2 tengah, 3 kanan */
    int dy, dx;    /* scroll */
    int clicks;    /* 2 = klik ganda */
    int repeat;    /* tombol ditahan (auto-repeat dari kernel) */
} Event;

void input_init(int w, int h);
int  input_fds(int *fds, int max);
int  input_read(Event *ev, int max);
void input_rescan(void);
void input_release(void);
void input_cursor(int *x, int *y);
void input_warp(int x, int y);
int  input_capslock(void);

/* ------------------------------------------------------------------ fb */
int  fb_open(int *w, int *h);
void fb_present(const Surface *s, Rect r);
void fb_close(void);
int  fb_pollfd(void);           /* fd DRM yang perlu di-poll (event vsync), -1 bila tidak */
void fb_readable(void);
void fb_frame_end(void);        /* semua fb_present() satu frame sudah dikirim */
int  fb_busy(void);             /* frame lalu masih menunggu vsync */
int  fb_frame_ms(void);         /* jeda minimum antar-frame tanpa vsync (ms), 0 = ikut vsync */
int  fb_cursor_set(const u32 *argb, int w, int h, int hx, int hy, int x, int y);   /* 0 = kursor hardware */
void fb_cursor_move(int x, int y);
void fb_cursor_hide(void);
extern int  fb_allow_drm, fb_mm_w;
extern char fb_info[128];

/* ------------------------------------------------------------ wm & apps */
typedef struct Window Window;

typedef struct {
    const char *label;
    const char *shortcut;
    int action;
    int flags;
} MenuItem;
#define MI_SEP      1
#define MI_DISABLED 2
#define MI_CHECKED  4

typedef struct {
    const char *title;
    MenuItem items[20];
    int n;
} Menu;

typedef struct AppClass {
    const char *name;
    int icon;
    void (*draw)(Window *w);
    void (*key)(Window *w, Event *e);
    void (*mouse)(Window *w, Event *e, int x, int y);
    void (*resize)(Window *w);
    int  (*close)(Window *w);           /* 0 = tolak tutup (mis. belum disimpan) */
    void (*destroy)(Window *w);
    void (*tick)(Window *w);            /* tiap ~1 detik */
    int  (*pollfd)(Window *w);
    void (*readable)(Window *w);
    int  (*menus)(Window *w, Menu *out, int max);
    void (*action)(Window *w, int act);
    int  (*cursor)(Window *w, int x, int y);
    /* untuk jendela aplikasi luar (Wayland) */
    void (*paint)(Window *w, Surface *dst);  /* gambar sendiri ke layar (jendela bare: alpha, bayangan klien) */
    void (*raw_key)(Window *w, Event *e);    /* semua tombol: tekan, lepas, modifier */
    void (*leave)(Window *w);                /* pointer keluar dari jendela */
} AppClass;

struct Window {
    int id;
    const AppClass *app;
    void *data;
    char title[160];
    int x, y, w, h;        /* bingkai penuh di layar (termasuk title bar) */
    int min_w, min_h;
    Surface surf;          /* isi jendela (w x (h - TB_H)) */
    int dirty;
    int minimized, maximized;
    Rect saved;
    int col_idx;           /* indeks kolom (pola lajur), -1 bila tidak di lajur */
    Rect lay_saved;        /* geometri bebas saat masuk lajur */
    int lay_saved_ok;
    u32 tb_color;          /* warna title bar (0 = tema) */
    int tb_dark;           /* teks title bar putih */
    int closing;
    int bare;              /* tanpa title bar & bingkai Senja (klien menggambar dekorasinya sendiri) */
    int popup;             /* menu/tooltip: tidak di dock, Alt+Tab, atau menu Jendela */
    int nofocus;           /* tidak pernah menerima fokus keyboard (tooltip) */
    int ext[4];            /* gambar klien di luar bingkai: kiri, atas, kanan, bawah (bayangan) */
    char appname[48];      /* nama di menu bar (kosong = app->name) */
    struct Window *owner;  /* popup: jendela pemiliknya (tetap tampak aktif) */
    int anim_open;         /* animasi membuka dimulai saat isinya pertama kali digambar */
};
#define WTB(w) ((w)->bare ? 0 : TB_H)

/* ------------------------------------------------------------ animasi */
/* Registry animasi sistem: setiap slot adalah satu tampilan yang digerakkan
 * spring mass-spring-damper (RK4, langkah tetap 10ms) menuju target logisnya.
 * Percepatan spring: sc*(anchor-pos) - damp*vel; t0 = cap waktu integrasi
 * terakhir (ms); running = sedang bergerak. Sumbu AM_WINDOW: 0=x 1=y 2=w 3=h
 * 4=alpha; jenis lain: sumbu 0 = fraksi 0..1. Slot selesai bila semua sumbu
 * dalam epsilon target (0,5px / 0,001) dengan kecepatan kecil; gerakan yang
 * belum selesai setelah ~2000ms dipaksa tepat ke target. senja_anim_off()=1
 * (SDE_NOANIM atau headless): tampilan selalu langsung sama dengan target. */
typedef enum {
    AM_NONE = 0,
    AM_WINDOW,      /* whole-window snapshot flight (open/close/min/restore/maximize) */
    AM_DOCK,        /* dock magnification/panel displayed-state */
    AM_OVERLAY,     /* menu/spotlight/launchpad/switcher/open-fraction + osd/alpha + tooltip */
    AM_WIDGET       /* internal widget displayed value (switch knob, pill, bar height, hover) */
} AnimKind;

typedef struct { double pos, vel, anchor; double sc, damp; long t0; int running; } SenjaSpring;

void    senja_anim_init(void);                       /* reset registry; call at startup once */
/* cari slot (kind,owner_id,sub_id) yang ada, atau buat baru; -1 bila registry penuh */
int     senja_anim_reg(AnimKind kind, int owner_id, int sub_id, void *owner_ptr);
void    senja_anim_set_target(int slot, int axis, double logical_target);  /* retarget spring (interruptible) */
void    senja_anim_set_display(int slot, int axis, double display);        /* seed displayed value */
double  senja_anim_get(int slot, int axis);           /* current displayed value, advanced by tick */
int     senja_anim_settled(int slot);                 /* 1 = all axes within eps of target */
void    senja_anim_damage(int slot);                  /* damage slot's old+new region (calls wm_damage) */
void    senja_anim_frame_pending(int *any);           /* sets *any=1 if any slot unsettled */
void    senja_anim_tick(void);                        /* advance all springs; damage; drop settled */
int     senja_anim_axes(AnimKind kind);               /* per-kind axis count: WINDOW=5, DOCK=1, OVERLAY=1, WIDGET=1 */

/* Reduced motion: returns 1 if animations are disabled (SDE_NOANIM set or headless) */
int     senja_anim_off(void);


/* metrik UI (diskalakan untuk layar HiDPI) */
extern int S;
#define SC(v) ((v) * S)
#define MB_H  SC(26)       /* tinggi menu bar */
#define TB_H  SC(30)       /* tinggi title bar */
#define WIN_R SC(10)       /* radius sudut jendela */

typedef struct {
    int dark;
    u32 accent;
    u32 text, text2, bg, bg2, sep, sel_text;
    u32 tb, tb_inactive, menubar, menu_bg, border;
} Theme;
extern Theme T;

typedef struct {
    int dark;
    int wallpaper;
    int magnify;
    int dock_size;      /* 0 kecil, 1 sedang, 2 besar */
    int clock24;
    int tz;             /* indeks zona waktu */
    int window_mode;    /* 0 = bebas (float), 1 = lajur bergulir (scrolling tiling) */
    int column_width;   /* indeks lebar kolom prasetel (0..2: penuh, 2/3, 1/2) */
} Config;
extern Config CFG;

extern int SCR_W, SCR_H;
extern char *g_clipboard;

/* wm.c */
Window *wm_open(const AppClass *app, int w, int h);
void    wm_close(Window *w, int force);
void    wm_focus(Window *w);
Window *wm_focused(void);
void    wm_damage(Rect r);
void    wm_damage_all(void);
void    wm_window_dirty(Window *w);
void    wm_set_title(Window *w, const char *t);
void    wm_menus_changed(void);
Rect    wm_work_area(void);
void    wm_apply_theme(void);
void    wm_config_save(void);
void    wm_set_wallpaper(int idx);
void    wm_spotlight(void);
void    wm_launchpad(void);          /* semua aplikasi terpasang (F4) */
void    wm_quit(void);
int     wm_count_app(const AppClass *app);
Window *wm_open_bare(const AppClass *app, int x, int y, int w, int h, int popup);
void    wm_set_frame(Window *w, int x, int y, int fw, int fh);   /* tanpa memanggil app->resize */
void    wm_layout_toggle(void);        /* alih mode lajur bergulir (bebas <-> lajur) */
void    wm_layout_set(int on);         /* atur mode lajur secara eksplisit */
void    wm_layout_update(void);        /* susun ulang lajur sesuai mode & lebar sekarang */
void    wm_begin_move(Window *w);
void    wm_begin_resize(Window *w, int edges);                   /* 1 kiri, 2 kanan, 4 bawah, 8 atas */
void    wm_minimize(Window *w);
void    wm_maximize(Window *w, int on);
void    wm_get_cursor(int *x, int *y);
void    wm_raise(Window *w);                                       /* naikkan tanpa mengubah fokus app lain */
void    clipboard_set(const char *t, int n);
long    now_ms(void);
void    open_path(const char *path);     /* buka berkas di aplikasi yang sesuai */
void    spawn_detached(const char *cmd);
enum { CUR_ARROW, CUR_TEXT, CUR_HAND, CUR_RESIZE };

/* wl.c: compositor Wayland (aplikasi luar: GTK, Qt, Electron, Chrome) */
int  wl_init(void);
int  wl_fd(void);
void wl_dispatch(void);
void wl_flush(void);
void wl_tick(void);                       /* sinkron fokus, sebelum render */
void wl_frame_done(void);                 /* setelah frame tampil */
int  wl_press(int x, int y);              /* klik di mana saja: tutup popup; 1 = klik dipakai */
void wl_clipboard_changed(void);
int  wl_cursor(Rect *r);                  /* klien memakai kursor sendiri: kotaknya */
void wl_draw_cursor(Surface *s, int x, int y);
void wl_quit(void);

/* ikon */
enum { IC_FILES, IC_TERMINAL, IC_CODE, IC_MONITOR, IC_SETTINGS, IC_SEARCH, IC_ABOUT, IC_APPS, IC_COUNT };
void draw_icon(Surface *s, int id, int x, int y, int size);
void draw_logo(Surface *s, float cx, float cy, float r, u32 c);
void draw_file_icon(Surface *s, int x, int y, int size, int is_dir, const char *name);
void render_wallpaper(Surface *s, int idx);
extern const char *WALLPAPER_NAMES[];
#define WALLPAPER_COUNT 4

/* aplikasi */
extern const AppClass APP_TERMINAL, APP_EDITOR, APP_FILES, APP_MONITOR, APP_SETTINGS, APP_ABOUT;
Window *terminal_open(const char *cwd, const char *cmd);
Window *editor_open(const char *path);
Window *files_open(const char *dir);
Window *monitor_open(void);
Window *settings_open(void);
Window *about_open(void);

/* widget kecil bersama */
typedef struct {
    int active;
    int purpose;
    char label[160];
    char text[512];
    int cur;
} InputBar;
void inputbar_start(InputBar *b, int purpose, const char *label, const char *init);
int  inputbar_key(InputBar *b, Event *e);   /* 1 = Enter, -1 = batal, 0 = lanjut */
void inputbar_draw(InputBar *b, Surface *s, Rect r);
int  inputbar_disp_h(InputBar *b);   /* displayed bar height while animating (SC(36) when settled/off); hosts offset layout by this */

int  is_cmd(const Event *e);                 /* Ctrl atau Super (seperti Cmd) */
void draw_button(Surface *s, Rect r, const char *label, int primary);

extern const char *TZ_NAMES[];
extern const char *TZ_VALUES[];
#define TZ_COUNT 5

#endif
