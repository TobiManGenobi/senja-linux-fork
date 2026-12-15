/* wm.c - window manager, compositor, menu bar, dock, Spotlight, main loop */
#include "sde.h"
#include "mixer.h"
#include <math.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/utsname.h>

int S = 1, SCR_W, SCR_H;
Theme T;
Config CFG = { .dark = 0, .wallpaper = 0, .magnify = 1, .dock_size = 1, .clock24 = 1, .tz = 1 };
char *g_clipboard;

const char *TZ_NAMES[] = { "UTC", "WIB (UTC+7)", "WITA (UTC+8)", "WIT (UTC+9)", "Singapura (UTC+8)" };
const char *TZ_VALUES[] = { "UTC0", "WIB-7", "WITA-8", "WIT-9", "SGT-8" };

static Surface scene, wall;
#define MAXWIN 64
static Window *wins[MAXWIN];
static int nwin, next_id = 1;
static int menus_built;             /* menus[] masih sesuai keadaan jendela sekarang */
void wm_menus_changed(void) { menus_built = 0; }
/* daerah layar yang harus digambar ulang: daftar kotak kecil (bukan satu kotak pembungkus),
 * agar mis. kursor di bawah dan jam di atas tidak memaksa seluruh layar digambar ulang */
#define DMG_MAX 8
static Rect dmg[DMG_MAX];
static int ndmg;

enum { AN_OPEN, AN_CLOSE, AN_MIN, AN_RESTORE };
static void anim_win(Window *w, int kind);
static volatile int running = 1;
static int cur_x, cur_y, cur_shape, headless;
static Window *hover_win;   /* jendela terakhir yang menerima gerak pointer (untuk event "leave") */

enum {
    ACT_NONE, ACT_ABOUT, ACT_SETTINGS, ACT_MONITOR, ACT_LOGOUT, ACT_REBOOT, ACT_POWEROFF,
    ACT_NEW_TERM, ACT_NEW_EDITOR, ACT_NEW_FILES, ACT_SPOTLIGHT, ACT_CLOSE_WIN, ACT_QUIT_APP,
    ACT_MINIMIZE, ACT_ZOOM, ACT_HELP, ACT_LAUNCHPAD, ACT_UPDATE, ACT_INSTALL, ACT_REBOOT_WIN, ACT_WIN_BASE = 500
};

/* ------------------------------------------------------------ util */
static long rect_area(Rect r) { return rect_empty(r) ? 0 : (long)r.w * r.h; }

void wm_damage(Rect r)
{
    r = rect_isect(r, (Rect){ 0, 0, SCR_W, SCR_H });
    if (rect_empty(r)) return;
    /* gabung dengan kotak yang tumpang tindih / berdekatan bila hampir tidak menambah luas */
    for (int i = 0; i < ndmg; i++) {
        Rect u = rect_union(dmg[i], r);
        if (rect_area(u) <= rect_area(dmg[i]) + rect_area(r) + 64 * 64) {
            r = u;
            dmg[i] = dmg[--ndmg];
            i = -1;                         /* kotak membesar: periksa ulang semua */
        }
    }
    if (ndmg == DMG_MAX) {                  /* penuh: gabung ke kotak dengan pertambahan luas terkecil */
        int best = 0;
        long bc = -1;
        for (int i = 0; i < ndmg; i++) {
            long c = rect_area(rect_union(dmg[i], r)) - rect_area(dmg[i]);
            if (bc < 0 || c < bc) { bc = c; best = i; }
        }
        r = rect_union(dmg[best], r);
        dmg[best] = dmg[--ndmg];
        wm_damage(r);
        return;
    }
    dmg[ndmg++] = r;
}

void wm_damage_all(void) { ndmg = 1; dmg[0] = (Rect){ 0, 0, SCR_W, SCR_H }; }

static Rect frame_rect(Window *w) { return (Rect){ w->x, w->y, w->w, w->h }; }
static Rect shadow_rect(Window *w)
{
    if (w->bare) {   /* klien menggambar bayangannya sendiri di luar bingkai */
        int l = MAX(w->ext[0], SC(2)), t = MAX(w->ext[1], SC(2)), r = MAX(w->ext[2], SC(2)), b = MAX(w->ext[3], SC(2));
        return (Rect){ w->x - l, w->y - t, w->w + l + r, w->h + t + b };
    }
    return (Rect){ w->x - SC(32), w->y - SC(24), w->w + SC(64), w->h + SC(64) };
}

void wm_window_dirty(Window *w) { w->dirty = 1; if (!w->minimized) wm_damage(frame_rect(w)); }

void wm_set_title(Window *w, const char *t)
{
    if (strcmp(w->title, t)) {
        menus_built = 0;
        snprintf(w->title, sizeof w->title, "%s", t);
        wm_damage((Rect){ w->x, w->y, w->w, MAX(WTB(w), 1) });
        wm_damage((Rect){ 0, 0, SCR_W, MB_H });
    }
}

Window *wm_focused(void)
{
    for (int i = nwin - 1; i >= 0; i--)
        if (!wins[i]->minimized && !wins[i]->closing && !wins[i]->nofocus) return wins[i];
    return NULL;
}

static const char *win_appname(Window *w) { return w->appname[0] ? w->appname : w->app->name; }

int wm_count_app(const AppClass *app)
{
    int n = 0;
    for (int i = 0; i < nwin; i++) if (wins[i]->app == app && !wins[i]->closing) n++;
    return n;
}

static int dock_base(void) { return CFG.dock_size == 0 ? SC(40) : CFG.dock_size == 1 ? SC(50) : SC(62); }
static int dock_pad(void) { return SC(6); }
static int dock_panel_h(void) { return dock_base() + 2 * dock_pad(); }

Rect wm_work_area(void)
{
    int bottom = dock_panel_h() + SC(10);
    return (Rect){ 0, MB_H, SCR_W, SCR_H - MB_H - bottom };
}

void clipboard_set(const char *t, int n)
{
    free(g_clipboard);
    g_clipboard = malloc(n + 1);
    if (!g_clipboard) return;
    memcpy(g_clipboard, t, n);
    g_clipboard[n] = 0;
    wl_clipboard_changed();
}

int is_cmd(const Event *e) { return (e->mods & (MOD_CTRL | MOD_SUPER)) != 0; }

void spawn_detached(const char *cmd)
{
    pid_t p = fork();
    if (p == 0) {
        setsid();
        signal(SIGPIPE, SIG_DFL);
        if (fork() == 0) {
            execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (p > 0) waitpid(p, NULL, 0);
}

/* ------------------------------------------------------------ tema & config */
void wm_apply_theme(void)
{
    menus_built = 0;
    if (CFG.dark) {
        T = (Theme){ .dark = 1, .accent = HEX(0x0A84FF), .text = HEX(0xF2F2F7), .text2 = HEX(0x98989F),
                     .bg = HEX(0x1E1E20), .bg2 = HEX(0x2A2A2D), .sep = ARGB(40, 255, 255, 255),
                     .sel_text = HEX(0xFFFFFF), .tb = HEX(0x2E2E31), .tb_inactive = HEX(0x252527),
                     .menubar = ARGB(140, 18, 18, 24), .menu_bg = ARGB(240, 42, 42, 46),
                     .border = ARGB(110, 0, 0, 0) };
    } else {
        T = (Theme){ .dark = 0, .accent = HEX(0x0A7CFF), .text = HEX(0x1D1D1F), .text2 = HEX(0x6E6E73),
                     .bg = HEX(0xFFFFFF), .bg2 = HEX(0xF4F4F6), .sep = ARGB(30, 0, 0, 0),
                     .sel_text = HEX(0xFFFFFF), .tb = HEX(0xEBEAED), .tb_inactive = HEX(0xF5F5F6),
                     .menubar = ARGB(165, 250, 250, 252), .menu_bg = ARGB(245, 246, 246, 248),
                     .border = ARGB(55, 0, 0, 0) };
    }
    for (int i = 0; i < nwin; i++) wins[i]->dirty = 1;
    wm_damage_all();
}

static void config_path(char *p, size_t n)
{
    const char *h = getenv("HOME");
    snprintf(p, n, "%s/.config/senja/desktop.conf", h ? h : "/root");
}

static void config_load(void)
{
    char p[512], line[256];
    config_path(p, sizeof p);
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        int v;
        char k[64];
        if (sscanf(line, "%63[^=]=%d", k, &v) != 2) continue;
        if (!strcmp(k, "dark")) CFG.dark = v;
        else if (!strcmp(k, "wallpaper")) CFG.wallpaper = CLAMP(v, 0, WALLPAPER_COUNT - 1);
        else if (!strcmp(k, "magnify")) CFG.magnify = v;
        else if (!strcmp(k, "dock_size")) CFG.dock_size = CLAMP(v, 0, 2);
        else if (!strcmp(k, "clock24")) CFG.clock24 = v;
        else if (!strcmp(k, "tz")) CFG.tz = CLAMP(v, 0, TZ_COUNT - 1);
        else if (!strcmp(k, "window_mode")) CFG.window_mode = CLAMP(v, 0, 1);
        else if (!strcmp(k, "column_width")) CFG.column_width = CLAMP(v, 0, 2);
    }
    fclose(f);
}

void wm_config_save(void)
{
    char p[512];
    config_path(p, sizeof p);
    char d[512];
    snprintf(d, sizeof d, "%s", p);
    *strrchr(d, '/') = 0;
    char *q = strrchr(d, '/');
    if (q) { *q = 0; mkdir(d, 0755); *q = '/'; }
    mkdir(d, 0755);
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "dark=%d\nwallpaper=%d\nmagnify=%d\ndock_size=%d\nclock24=%d\ntz=%d\nwindow_mode=%d\ncolumn_width=%d\n",
            CFG.dark, CFG.wallpaper, CFG.magnify, CFG.dock_size, CFG.clock24, CFG.tz,
            CFG.window_mode, CFG.column_width);
    fclose(f);
    setenv("TZ", TZ_VALUES[CFG.tz], 1);
    tzset();
    wm_damage((Rect){ 0, 0, SCR_W, MB_H });
}

/* Wallpaper crossfade: the previous wallpaper is retained and blended out
 * over WALL_FADE_MS by draw_wall_fade() (called from compose() right after
 * the wall blit). When animations are off (senja_anim_off: SDE_NOANIM or
 * headless) the switch is instant exactly as before and no retained copy is
 * made, so headless snapshots keep their settled pixels. A second switch
 * mid-fade retargets from the previous target wallpaper; the in-flight
 * blend is dropped. */
#define WALL_FADE_MS 350
static Surface prev_wall;
static long wall_fade_t0;
static int wall_fade_active;


static void wall_fade_clear(void)
{
    surf_free(&prev_wall);
    wall_fade_active = 0;
    wall_fade_t0 = 0;
}

void wm_set_wallpaper(int idx)
{
    CFG.wallpaper = idx;
    int fade = !senja_anim_off() && !headless && wall.px && wall.w > 0 && wall.h > 0;
    if (fade && !surf_alloc(&prev_wall, wall.w, wall.h)) {
        Rect clip = gfx_get_clip();
        gfx_noclip(&prev_wall);
        blit(&prev_wall, 0, 0, &wall, 0, 0, wall.w, wall.h);
        gfx_clip(clip);
        wall_fade_active = 1;
    } else {
        fade = 0;
        wall_fade_clear();
    }
    render_wallpaper(&wall, idx);
    if (fade) wall_fade_t0 = now_ms();
    wm_damage_all();
}

/* Blend the retained previous wallpaper over the new one by the eased
 * fraction. Called from compose() immediately after the wall blit, so the
 * current damage clip applies. While fading, damage the whole screen so
 * the next frame continues the fade (render() snapshots the damage list
 * before composing, so this re-queues a full repaint). On settle the
 * retained surface is freed; the frame being composed already shows the
 * new wallpaper opaque, so no extra repaint is needed. */
static void draw_wall_fade(void)
{
    if (!wall_fade_active || !prev_wall.px) return;
    long el = now_ms() - wall_fade_t0;
    if (el >= WALL_FADE_MS) { wall_fade_clear(); return; }
    float t = CLAMP(el / (float)WALL_FADE_MS, 0.f, 1.f);
    float e = t * t * (3.f - 2.f * t);          /* smoothstep */
    int alpha = (int)(255.f * (1.f - e) + .5f);
    if (alpha > 0) blit_scaled(&scene, 0, 0, prev_wall.w, prev_wall.h, &prev_wall, alpha);
    wm_damage_all();
}

/* ------------------------------------------------------------ jendela */
static void apply_size(Window *w)
{
    surf_alloc(&w->surf, w->w, MAX(w->h - WTB(w), 1));
    if (w->app->resize) w->app->resize(w);
    w->dirty = 1;
}

/* ------------------------------------------------------------ lajur bergulir
 * Mode tata letak ala niri: jendela biasa dalam kolom-kolom horizontal yang
 * boleh melampaui tepi layar; layout_view digeser agar kolom fokus terlihat.
 * bare/popup/minimized tidak ikut; maximized tetap di lajur selebar penuh. */
typedef struct {
    Window *win[MAXWIN];
    int n;
    Window *maxwin;        /* jendela maximized di kolom ini (atau NULL) */
    int width_override;    /* lebar dari resize manual, 0 = pakai prasetel */
} LayoutCol;

#define LAYOUT_COL_MAX 64
static LayoutCol layout_cols[LAYOUT_COL_MAX];
static int layout_ncol, layout_view, layout_focus_col = -1;
static int layout_pending;   /* jendela baru menunggu ditempatkan di render() berikutnya */
static const int layout_col_pct[3] = { 100, 67, 50 };   /* prasetel lebar kolom (% area kerja) */

static int layout_debug(void)
{
    static int d = -1;
    if (d < 0) d = getenv("SDE_LAYDBG") != NULL;
    return d;
}

static int layout_on(void) { return CFG.window_mode != 0; }

static int layout_find_col(Window *w)
{
    for (int i = 0; i < layout_ncol; i++)
        for (int j = 0; j < layout_cols[i].n; j++)
            if (layout_cols[i].win[j] == w) return i;
    return -1;
}

static void layout_sync_idx(void)
{
    for (int i = 0; i < layout_ncol; i++)
        for (int j = 0; j < layout_cols[i].n; j++)
            layout_cols[i].win[j]->col_idx = i;
    layout_focus_col = CLAMP(layout_focus_col, -1, layout_ncol - 1);
}

static int layout_col_w(int i)
{
    Rect wa = wm_work_area();
    LayoutCol *c = &layout_cols[i];
    int full = wa.w - SC(8);
    if (c->maxwin) return full;
    if (c->width_override > 0) return c->width_override;
    int p = layout_col_pct[CLAMP(CFG.column_width, 0, 2)];
    return MAX(full * p / 100, SC(120));
}

static int layout_span(void)
{
    if (!layout_ncol) return 0;
    int total = SC(8);
    for (int i = 0; i < layout_ncol; i++) total += layout_col_w(i);
    total += (layout_ncol - 1) * SC(8);
    return total;
}

static void lay_place(Window *w, int x, int y, int fw, int fh)
{
    fw = MAX(fw, 1); fh = MAX(fh, SC(40));
    if (x == w->x && y == w->y && fw == w->w && fh == w->h) return;
    wm_damage(shadow_rect(w));
    int resized = fw != w->w || fh != w->h;
    w->x = x; w->y = y; w->w = fw; w->h = fh;
    if (resized) apply_size(w);
    else { w->dirty = 1; wm_damage(frame_rect(w)); }
    wm_damage(shadow_rect(w));
}

static void lay_capture(Window *w)
{
    if (!w->lay_saved_ok) {
        w->lay_saved = w->maximized ? w->saved : frame_rect(w);
        w->lay_saved_ok = 1;
    }
}

static void lay_restore(Window *w)
{
    if (!w->lay_saved_ok) return;
    wm_damage(shadow_rect(w));
    w->x = w->lay_saved.x; w->y = w->lay_saved.y;
    w->w = w->lay_saved.w; w->h = w->lay_saved.h;
    w->maximized = 0;
    w->lay_saved_ok = 0;
    apply_size(w);
    wm_damage(shadow_rect(w));
}

static void layout_apply(void)
{
    if (!layout_on()) {
        for (int i = 0; i < nwin; i++) lay_restore(wins[i]);
        return;
    }
    Rect wa = wm_work_area();
    int gap = SC(8), margin = SC(4);
    int maxview = MAX(layout_span() - wa.w, 0);
    layout_view = CLAMP(layout_view, 0, maxview);
    int x = wa.x + margin - layout_view;
    for (int i = 0; i < layout_ncol; i++) {
        LayoutCol *c = &layout_cols[i];
        int cw = layout_col_w(i);
        if (c->maxwin && !c->maxwin->closing) {
            lay_place(c->maxwin, wa.x + margin, wa.y + margin, wa.w - SC(8), wa.h - SC(4));
            int y = wa.y + wa.h + gap;
            for (int j = 0; j < c->n; j++) {
                Window *w = c->win[j];
                if (w == c->maxwin) continue;
                int h = w->lay_saved_ok ? w->lay_saved.h : w->h;
                lay_place(w, x, y, cw, h);
                y += h + gap;
            }
        } else {
            int avail = wa.h - SC(8);
            int hh = c->n ? (avail - gap * (c->n - 1)) / c->n : avail;
            hh = MAX(hh, SC(60));
            int y = wa.y + margin;
            for (int j = 0; j < c->n; j++) {
                Window *w = c->win[j];
                if (w->maximized && !w->closing) {
                    lay_place(w, wa.x + margin, wa.y + margin, wa.w - SC(8), wa.h - SC(4));
                    continue;
                }
                lay_place(w, x, y, cw, hh);
                y += hh + gap;
            }
        }
        x += cw + gap;
    }
    layout_sync_idx();
    if (layout_debug()) {
        for (int i = 0; i < nwin; i++) {
            Window *w = wins[i];
            if (w->col_idx >= 0)
                fprintf(stderr, "LAYDBG win=%d col=%d x=%d y=%d w=%d h=%d view=%d\n",
                        w->id, w->col_idx, w->x, w->y, w->w, w->h, layout_view);
        }
    }
}

static int layout_eligible(Window *w)
{
    return layout_on() && !w->bare && !w->popup && !w->closing && !w->minimized;
}

static void layout_insert_col(int at, Window *w)
{
    if (layout_ncol >= LAYOUT_COL_MAX) return;
    at = CLAMP(at, 0, layout_ncol);
    memmove(&layout_cols[at + 1], &layout_cols[at], (layout_ncol - at) * sizeof *layout_cols);
    memset(&layout_cols[at], 0, sizeof layout_cols[at]);
    layout_cols[at].win[0] = w;
    layout_cols[at].n = 1;
    layout_ncol++;
    layout_sync_idx();
}

static int layout_remove_window(Window *w)
{
    int ci = layout_find_col(w);
    if (ci < 0) return -1;
    LayoutCol *c = &layout_cols[ci];
    int j;
    for (j = 0; j < c->n; j++) if (c->win[j] == w) break;
    if (j < c->n) {
        memmove(&c->win[j], &c->win[j + 1], (c->n - j - 1) * sizeof *c->win);
        c->n--;
    }
    if (c->maxwin == w) c->maxwin = NULL;
    if (!c->n) {
        memmove(&layout_cols[ci], &layout_cols[ci + 1], (layout_ncol - ci - 1) * sizeof *layout_cols);
        layout_ncol--;
        if (layout_focus_col > ci) layout_focus_col--;
    }
    w->col_idx = -1;
    layout_sync_idx();
    return ci;
}

static void layout_ensure_visible(int ci)
{
    if (!layout_on() || ci < 0 || ci >= layout_ncol) return;
    Rect wa = wm_work_area();
    int margin = SC(4), gap = SC(8);
    int x = wa.x + margin;
    for (int i = 0; i < ci; i++) x += layout_col_w(i) + gap;
    int cw = layout_col_w(ci);
    int vx = x - layout_view;
    if (vx < wa.x + margin) layout_view = x - (wa.x + margin);
    else if (vx + cw > wa.x + wa.w - margin) layout_view = x + cw - (wa.x + wa.w - margin);
    layout_apply();
}

static Window *layout_col_target(int ci)
{
    if (ci < 0 || ci >= layout_ncol || !layout_cols[ci].n) return NULL;
    LayoutCol *c = &layout_cols[ci];
    if (c->maxwin && !c->maxwin->closing && !c->maxwin->minimized) return c->maxwin;
    for (int j = 0; j < c->n; j++)
        if (!c->win[j]->closing && !c->win[j]->minimized) return c->win[j];
    return NULL;
}

static void layout_focus_step(int dir)
{
    if (!layout_on() || !layout_ncol) return;
    int cur = layout_focus_col;
    Window *f = wm_focused();
    int fc = f ? layout_find_col(f) : -1;
    if (fc >= 0) cur = fc;
    cur = CLAMP(cur, 0, layout_ncol - 1);
    int ni = CLAMP(cur + dir, 0, layout_ncol - 1);
    layout_focus_col = ni;
    Window *w = layout_col_target(ni);
    if (w) wm_focus(w);
    else layout_ensure_visible(ni);
}

static void layout_focus_window_step(int dir)
{
    if (!layout_on()) return;
    Window *f = wm_focused();
    int ci = f ? layout_find_col(f) : -1;
    if (ci < 0) return;
    LayoutCol *c = &layout_cols[ci];
    if (c->maxwin) { if (f != c->maxwin) wm_focus(c->maxwin); return; }
    int idx = -1;
    for (int j = 0; j < c->n; j++) if (c->win[j] == f) idx = j;
    if (idx < 0) return;
    int ni = CLAMP(idx + dir, 0, c->n - 1);
    if (ni != idx && c->win[ni]) wm_focus(c->win[ni]);
}

static void layout_move_focused(int dir)
{
    if (!layout_on()) return;
    Window *f = wm_focused();
    int ci = f ? layout_find_col(f) : -1;
    if (ci < 0) return;
    int ti = ci + dir, before = layout_ncol;
    layout_remove_window(f);
    if (layout_ncol < before && dir > 0) ti--;
    lay_capture(f);
    if (ti >= 0 && ti < layout_ncol) {
        LayoutCol *c = &layout_cols[ti];
        if (c->n < MAXWIN) c->win[c->n++] = f;
        else layout_insert_col(ti + 1, f);
    } else {
        layout_insert_col(CLAMP(ti, 0, layout_ncol), f);
    }
    layout_focus_col = layout_find_col(f);
    layout_sync_idx();
    layout_ensure_visible(layout_focus_col);
}

static void layout_cycle_width(void)
{
    CFG.column_width = (CFG.column_width + 1) % 3;
    if (layout_on()) layout_apply();
}

static void layout_center_focused(void)
{
    if (!layout_on() || !layout_ncol) return;
    int ci = layout_focus_col;
    Window *f = wm_focused();
    int fc = f ? layout_find_col(f) : -1;
    if (fc >= 0) ci = fc;
    if (ci < 0 || ci >= layout_ncol) return;
    Rect wa = wm_work_area();
    int x = wa.x + SC(4);
    for (int i = 0; i < ci; i++) x += layout_col_w(i) + SC(8);
    layout_view = (x - wa.x) - (wa.w - layout_col_w(ci)) / 2;
    layout_apply();
}

static void layout_enter(void)
{
    memset(layout_cols, 0, sizeof layout_cols);
    layout_ncol = 0;
    layout_view = 0;
    layout_focus_col = -1;
    for (int i = 0; i < nwin && layout_ncol < LAYOUT_COL_MAX; i++) {
        Window *w = wins[i];
        w->col_idx = -1;
        if (!layout_eligible(w)) continue;
        lay_capture(w);
        LayoutCol *c = &layout_cols[layout_ncol++];
        memset(c, 0, sizeof *c);
        c->win[0] = w;
        c->n = 1;
        if (w->maximized) c->maxwin = w;
        if (w == wm_focused()) layout_focus_col = layout_ncol - 1;
    }
    if (layout_focus_col < 0 && layout_ncol) layout_focus_col = 0;
    layout_sync_idx();
    layout_apply();
}

static void layout_exit(void)
{
    for (int i = 0; i < nwin; i++) {
        lay_restore(wins[i]);
        wins[i]->col_idx = -1;
    }
    memset(layout_cols, 0, sizeof layout_cols);
    layout_ncol = 0;
    layout_view = 0;
    layout_focus_col = -1;
    wm_damage_all();
}

static void layout_add_window(Window *w)
{
    lay_capture(w);
    int at = layout_ncol;
    if (layout_focus_col >= 0 && layout_focus_col < layout_ncol) at = layout_focus_col + 1;
    layout_insert_col(at, w);
    if (layout_find_col(w) < 0) return;   /* lajur penuh: jendela tetap bebas */
    layout_focus_col = at;
    layout_pending = 1;   /* penempatan ditunda ke render(): pemanggil wm_open
                             baru menetapkan w->data setelah wm_open kembali */
}

void wm_layout_set(int on)
{
    on = !!on;
    if (CFG.window_mode == on) { if (on) layout_apply(); return; }
    CFG.window_mode = on ? 1 : 0;
    if (on) layout_enter();
    else layout_exit();
}

void wm_layout_toggle(void)
{
    wm_layout_set(!CFG.window_mode);
    wm_config_save();
}

void wm_layout_update(void)
{
    if (layout_on()) layout_apply();
}

Window *wm_open(const AppClass *app, int cw, int ch)
{
    if (nwin >= MAXWIN) return NULL;
    Window *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->col_idx = -1;
    Rect wa = wm_work_area();
    w->id = next_id++;
    w->app = app;
    w->w = MIN(cw, wa.w - SC(20));
    w->h = MIN(ch + TB_H, wa.h - SC(10));
    w->min_w = SC(320);
    w->min_h = SC(200);
    int k = nwin % 6;
    w->x = CLAMP((SCR_W - w->w) / 2 + (k - 2) * SC(28), 0, MAX(SCR_W - w->w, 0));
    w->y = CLAMP(wa.y + (wa.h - w->h) / 3 + (k - 2) * SC(24), MB_H, MAX(wa.y + wa.h - w->h, MB_H));
    snprintf(w->title, sizeof w->title, "%s", app->name);
    if (surf_alloc(&w->surf, w->w, w->h - TB_H)) { free(w); return NULL; }
    w->dirty = 1;
    w->anim_open = 1;
    wins[nwin++] = w;
    menus_built = 0;
    wm_damage(shadow_rect(w));
    wm_damage((Rect){ 0, 0, SCR_W, MB_H });
    if (layout_eligible(w)) layout_add_window(w);
    return w;
}

Window *wm_open_bare(const AppClass *app, int x, int y, int fw, int fh, int popup)
{
    if (nwin >= MAXWIN) return NULL;
    Window *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->col_idx = -1;
    w->id = next_id++;
    w->app = app;
    w->bare = 1;
    w->popup = popup;
    w->x = x; w->y = y; w->w = MAX(fw, 1); w->h = MAX(fh, 1);
    w->min_w = SC(120);
    w->min_h = SC(60);
    snprintf(w->title, sizeof w->title, "%s", app->name);
    if (surf_alloc(&w->surf, w->w, w->h)) { free(w); return NULL; }
    w->anim_open = 1;       /* penerbangan AN_OPEN dimulai saat isinya pertama digambar (render) */
    w->dirty = 1;
    wins[nwin++] = w;
    menus_built = 0;
    wm_damage(shadow_rect(w));
    return w;
}

void wm_set_frame(Window *w, int x, int y, int fw, int fh)
{
    fw = MAX(fw, 1); fh = MAX(fh, 1);
    if (x == w->x && y == w->y && fw == w->w && fh == w->h) return;
    wm_damage(shadow_rect(w));
    int resized = fw != w->w || fh != w->h;
    w->x = x; w->y = y; w->w = fw; w->h = fh;
    if (resized && surf_alloc(&w->surf, w->w, MAX(w->h - WTB(w), 1))) {
        /* alokasi gagal: surf.px bisa NULL; gambar aplikasi dilewati sampai berhasil lagi */
        w->dirty = 1;
        return;
    }
    w->dirty = 1;
    wm_damage(shadow_rect(w));
}

void wm_get_cursor(int *x, int *y) { *x = cur_x; *y = cur_y; }

void wm_raise(Window *w)
{
    int idx = -1;
    for (int i = 0; i < nwin; i++) if (wins[i] == w) idx = i;
    if (idx < 0 || idx == nwin - 1) return;
    memmove(&wins[idx], &wins[idx + 1], (nwin - idx - 1) * sizeof *wins);
    wins[nwin - 1] = w;
    menus_built = 0;
    wm_damage(shadow_rect(w));
}

void wm_focus(Window *w)
{
    int idx = -1;
    for (int i = 0; i < nwin; i++) if (wins[i] == w) idx = i;
    if (idx < 0) return;
    Window *prev = wm_focused();
    if (w->minimized) {
        anim_win(w, AN_RESTORE);            /* dari ikon dock, selagi masih tercatat terminimalkan */
        w->minimized = 0;
    }
    memmove(&wins[idx], &wins[idx + 1], (nwin - idx - 1) * sizeof *wins);
    wins[nwin - 1] = w;
    menus_built = 0;
    if (prev && prev != w) wm_damage(shadow_rect(prev));
    wm_damage(shadow_rect(w));
    wm_damage((Rect){ 0, 0, SCR_W, MB_H });
    wm_damage((Rect){ 0, SCR_H - dock_panel_h() * 2, SCR_W, dock_panel_h() * 2 });
    if (layout_on()) {
        int ci = layout_find_col(w);
        if (ci >= 0) { layout_focus_col = ci; layout_ensure_visible(ci); }
    }
}

void wm_minimize(Window *w);

void wm_close(Window *w, int force)
{
    if (w->closing) return;
    if (!force && w->app->close && !w->app->close(w)) return;
    if (!w->minimized) anim_win(w, AN_CLOSE);
    w->closing = 1;
    menus_built = 0;
    wm_damage(shadow_rect(w));
    wm_damage((Rect){ 0, 0, SCR_W, MB_H });
    wm_damage((Rect){ 0, SCR_H - dock_panel_h() * 2, SCR_W, dock_panel_h() * 2 });
}

enum { DR_NONE, DR_MOVE, DR_RESIZE, DR_CONTENT };
static struct { int mode; Window *w; int ox, oy, edges; Rect start; int sx, sy; } DR;

static void reap(void)
{
    int changed = 0;
    for (int i = 0; i < nwin; i++) {
        Window *w = wins[i];
        if (!w->closing) continue;
        if (w == hover_win) hover_win = NULL;
        for (int k = 0; k < nwin; k++) if (wins[k]->owner == w) wins[k]->owner = NULL;
        if (w->app->destroy) w->app->destroy(w);
        surf_free(&w->surf);
        if (layout_remove_window(w) >= 0) changed = 1;
        memmove(&wins[i], &wins[i + 1], (nwin - i - 1) * sizeof *wins);
        nwin--;
        i--;
        if (DR.w == w) { DR.w = NULL; DR.mode = DR_NONE; }
        free(w);
    }
    if (changed) layout_apply();
}

void wm_minimize(Window *w)
{
    if (w->minimized || w->closing) return;
    w->minimized = 1;
    menus_built = 0;
    anim_win(w, AN_MIN);
    wm_damage(shadow_rect(w));
    wm_damage((Rect){ 0, 0, SCR_W, MB_H });
    wm_damage((Rect){ 0, SCR_H - dock_panel_h() * 2, SCR_W, dock_panel_h() * 2 });
}

#define minimize wm_minimize
static void zoom(Window *w)
{
    int ci = CFG.window_mode ? layout_find_col(w) : -1;
    if (ci >= 0) layout_cols[ci].maxwin = w->maximized ? NULL : w;
    wm_damage(shadow_rect(w));
    if (w->maximized) {
        w->x = w->saved.x; w->y = w->saved.y; w->w = w->saved.w; w->h = w->saved.h;
        w->maximized = 0;
    } else {
        w->saved = frame_rect(w);
        Rect wa = wm_work_area();
        w->x = wa.x + SC(4); w->y = wa.y + SC(4); w->w = wa.w - SC(8); w->h = wa.h - SC(4);
        w->maximized = 1;
    }
    apply_size(w);
    wm_damage(shadow_rect(w));
    if (ci >= 0) layout_apply();
}

void wm_maximize(Window *w, int on) { if (!!on != !!w->maximized) zoom(w); }

static Window *win_at(int x, int y, int margin)
{
    for (int i = nwin - 1; i >= 0; i--) {
        Window *w = wins[i];
        if (w->minimized || w->closing) continue;
        if (rect_has(rect_inflate(frame_rect(w), margin), x, y)) return w;
    }
    return NULL;
}

/* menu popup (Wayland) digambar di atas dock & bilah menu, jadi ia juga menang saat diklik */
static Window *popup_at(int x, int y)
{
    for (int i = nwin - 1; i >= 0; i--) {
        Window *w = wins[i];
        if (w->popup && !w->minimized && !w->closing && rect_has(frame_rect(w), x, y)) return w;
    }
    return NULL;
}

/* ------------------------------------------------------------ dock */
typedef struct { int kind; int icon; const char *name; const AppClass *app; Window *win; } DockDef;
enum { DK_APP, DK_SEARCH, DK_MIN, DK_RUN, DK_LAUNCH };

static const DockDef DOCK[] = {
    { DK_SEARCH, IC_SEARCH, "Pencarian", NULL, NULL },
    { DK_LAUNCH, IC_APPS, "Aplikasi", NULL, NULL },
    { DK_APP, IC_FILES, "Berkas", &APP_FILES, NULL },
    { DK_APP, IC_TERMINAL, "Terminal", &APP_TERMINAL, NULL },
    { DK_APP, IC_CODE, "Kode", &APP_EDITOR, NULL },
    { DK_APP, IC_MONITOR, "Monitor Aktivitas", &APP_MONITOR, NULL },
    { DK_APP, IC_SETTINGS, "Pengaturan", &APP_SETTINGS, NULL },
};

typedef struct { DockDef def; float cx; int x, y, size; float disp; float env_from; int env_to, env_dur, env_on; long env_t0; } DockSlot;
static DockSlot slots[32];
static int nslots, dock_hover = -1, dock_in;
static Rect dock_panel;

/* ---- animasi tampilan lokal (dock, tooltip, InputBar) + overlay registry ----
 * Dock memakai amplop finite ala Apple (dock_env_dur); overlay memakai slot
 * registry AM_OVERLAY worker A. Semua fraksi dapat diinterupsi (retarget dari
 * nilai tampil sekarang), dan senja_anim_off() (SDE_NOANIM/headless) selalu
 * settle seketika ke target logis sehingga frame diam identik byte-per-byte. */
enum { OV_OWNER_MENU = 1, OV_OWNER_SPOT, OV_OWNER_LP, OV_OWNER_SW, OV_OWNER_OSD };
static int ov_slot_menu = -2, ov_slot_spot = -2, ov_slot_lp = -2, ov_slot_sw = -2, ov_slot_osd = -2;
static int sw_prev_on;

static int ov_slot(int *slot, int owner)
{
    if (*slot < -1) *slot = senja_anim_reg(AM_OVERLAY, owner, 0, NULL);
    return *slot;
}

static void ov_target(int *slot, int owner, int open)
{
    int s = ov_slot(slot, owner);
    if (s >= 0) senja_anim_set_target(s, 0, open ? 1.0 : 0.0);
}

/* fraksi tampil overlay; slot penuh/invalid = settle seketika ke target logis */
static double ov_frac(int *slotp, int owner, int logical_open)
{
    if (senja_anim_off()) return logical_open ? 1.0 : 0.0;
    int s = ov_slot(slotp, owner);
    if (s < 0) return logical_open ? 1.0 : 0.0;
    double f = senja_anim_get(s, 0);
    if (f >= 0.9995) return 1.0;
    if (f <= 0.0005) return 0.0;
    return f;
}

/* warna dengan alfa dikali fraksi (identitas tepat pada f==1) */
static u32 ov_al(u32 c, double f)
{
    if (f >= 1.0) return c;
    int a = (int)((c >> 24) * f);
    return ALPHA(c, a < 0 ? 0 : a > 255 ? 255 : a);
}

static int ov_ai(int a, double f) { return f >= 1.0 ? a : (int)(a * f); }

/* persegi menyusut ke 92% di sekitar jangkar (ax,ay); f==1 persegi utuh */
static Rect ov_scale(Rect b, double f, float ax, float ay)
{
    if (f >= 1.0) return b;
    float s = (float)(0.92 + 0.08 * f);
    int w = (int)lroundf(b.w * s), h = (int)lroundf(b.h * s);
    return (Rect){ b.x + (int)lroundf((b.w - w) * ax), b.y + (int)lroundf((b.h - h) * ay), w, h };
}

static int ov_icon_sz(int sz, double f)
{
    return f >= 1.0 ? sz : MAX(1, (int)lroundf(sz * (0.92f + 0.08f * (float)f)));
}

/* durasi amplop dock (ms): floor(1 + 42*ln(1 + |delta_px|/2)) */
static int dock_env_dur(float delta_px)
{
    int d = (int)floor(1.0 + 42.0 * log(1.0 + fabs((double)delta_px) / 2.0));
    return d < 1 ? 1 : d;
}

static int dock_same_def(const DockDef *a, const DockDef *b)
{
    if (a->kind != b->kind || a->app != b->app || a->win != b->win) return 0;
    if (!a->name || !b->name) return a->name == b->name;
    return !strcmp(a->name, b->name);
}

/* label tooltip dock: tampil setelah TIP_DELAY_MS, pindah ikon langsung bila sudah tampil */
#define TIP_DELAY_MS 180
static char tip_label[64];
static long tip_t0;
static int tip_shown;

/* InputBar: fraksi tumbuh IB_OPEN_MS setelah inputbar_start, tabel sisi per
 * pointer (struct InputBar di sde.h tidak diubah). Host memakai
 * inputbar_disp_h() untuk offset layout; inputbar_draw() menggambar pada
 * fraksi yang sama dari rect penuh yang diterimanya. */
#define IB_OPEN_MS 180
#define IB_TAB_MAX 16
static struct { InputBar *b; long t0; } ib_tab[IB_TAB_MAX];
static int ib_ntab, ib_next;

static void ib_register(InputBar *b)
{
    int i;
    for (i = 0; i < ib_ntab; i++) if (ib_tab[i].b == b) break;
    if (i == ib_ntab) {
        if (ib_ntab < IB_TAB_MAX) i = ib_ntab++;
        else i = ib_next++ % IB_TAB_MAX;
        ib_tab[i].b = b;
    }
    ib_tab[i].t0 = now_ms();
}

static double ib_frac(InputBar *b)
{
    for (int i = 0; i < ib_ntab; i++) if (ib_tab[i].b == b) {
        double p = (now_ms() - ib_tab[i].t0) / (double)IB_OPEN_MS;
        if (p >= 1) return 1.0;
        if (p <= 0) return 0.0;
        double q = 1 - p;
        return 1 - q * q * q;
    }
    return 1.0;
}

/* tinggi tampil InputBar dalam px: fraksi dari SC(36); penuh bila animasi mati */
int inputbar_disp_h(InputBar *b)
{
    if (senja_anim_off()) return SC(36);
    return (int)lroundf(SC(36) * ib_frac(b));
}

static Rect dock_zone(void)
{
    int b = dock_base();
    int h = dock_panel_h() + b + SC(48);
    return (Rect){ 0, SCR_H - h, SCR_W, h };
}

static int dock_pinned(const AppClass *a)
{
    for (int i = 0; i < COUNT(DOCK); i++) if (DOCK[i].app == a) return 1;
    return 0;
}

/* ikon aplikasi tanpa gambar sendiri: ubin berwarna dengan huruf awal namanya */
static void draw_letter_icon(Surface *dst, const char *name, int x, int y, int size)
{
    static const u32 pal[] = { 0x3B82F6, 0x10B981, 0xF59E0B, 0xEF4444, 0x8B5CF6, 0x14B8A6, 0xEC4899, 0x6366F1 };
    unsigned h = 5381;
    for (const char *p = name; *p; p++) h = h * 33 + (unsigned char)*p;
    u32 c = pal[h % COUNT(pal)];
    int m = size / 12;
    u32 top = HEX(c), bot = HEX(((c >> 16 & 0xFF) * 3 / 4) << 16 | ((c >> 8 & 0xFF) * 3 / 4) << 8 | (c & 0xFF) * 3 / 4);
    fill_rrect_vgrad(dst, x + m, y + m, size - 2 * m, size - 2 * m, size / 4, top, bot);
    char t[2] = { name[0] >= 'a' && name[0] <= 'z' ? name[0] - 32 : name[0] ? name[0] : '?', 0 };
    text_draw_center(dst, FONT_UI_BOLD, size / 2, (Rect){ x, y, size, size }, t, HEX(0xFFFFFF));
}

static void dock_layout(void)
{
    DockSlot prev[32];
    int nprev = nslots, used[32] = { 0 };
    if (nprev > 0) memcpy(prev, slots, sizeof *slots * (size_t)nprev);
    int b = dock_base(), gap = SC(8), pad = dock_pad();
    long now = now_ms();
    nslots = 0;
    for (int i = 0; i < COUNT(DOCK); i++) slots[nslots++].def = DOCK[i];
    /* aplikasi yang berjalan tapi tidak di-pin (mis. aplikasi Wayland): satu ikon per aplikasi */
    int npin = nslots;
    for (int i = 0; i < nwin && nslots < COUNT(slots); i++) {
        Window *w = wins[i];
        if (w->closing || w->popup || dock_pinned(w->app)) continue;
        const char *nm = win_appname(w);
        int dup = 0;
        for (int k = npin; k < nslots; k++) if (slots[k].def.app == w->app && !strcmp(slots[k].def.name, nm)) dup = 1;
        if (!dup) slots[nslots++].def = (DockDef){ DK_RUN, w->app->raw_key ? -1 : w->app->icon, nm, w->app, w };
    }
    int napps = nslots;
    for (int i = 0; i < nwin && nslots < COUNT(slots); i++)
        if (wins[i]->minimized && !wins[i]->closing && !wins[i]->popup)
            slots[nslots++].def = (DockDef){ DK_MIN, -1, wins[i]->title, NULL, wins[i] };
    int sepw = nslots > napps ? SC(14) : 0;
    /* posisi dasar (tanpa perbesaran) */
    int total = nslots * b + (nslots - 1) * gap + sepw;
    int x = (SCR_W - total) / 2;
    for (int i = 0; i < nslots; i++) {
        if (i == napps) x += sepw;
        slots[i].cx = x + b / 2.f;
        x += b + gap;
    }
    /* perbesaran ala dock: posisi pointer (cx) tetap langsung, jumlah
     * perbesarannya dihaluskan amplop finite dari nilai tampil terakhir.
     * Slot dicocokkan lintas rebuild lewat identitas (kind/app/win/nama),
     * bukan indeks, karena slot berjalan/terminimalkan bergeser. */
    float range = b * 2.6f;
    int mag = CFG.magnify && dock_in;
    total = 0;
    for (int i = 0; i < nslots; i++) {
        float f = 0;
        if (mag) {
            float d = fabsf(cur_x - slots[i].cx);
            if (d < range) f = (cosf(d / range * (float)M_PI) + 1) / 2;
        }
        int logical = (int)(b * (1 + 0.55f * f));
        DockSlot *s = &slots[i];
        const DockSlot *pv = NULL;
        for (int k = 0; k < nprev; k++)
            if (!used[k] && dock_same_def(&prev[k].def, &s->def)) { pv = &prev[k]; used[k] = 1; break; }
        if (senja_anim_off() || !pv) {
            s->disp = s->env_from = logical;
            s->env_to = logical; s->env_t0 = now; s->env_dur = 1; s->env_on = 1;
        } else {
            float cur = pv->disp;
            if (pv->env_on && pv->env_dur > 0) {
                float p = (now - pv->env_t0) / (float)pv->env_dur;
                if (p >= 1) cur = pv->env_to;
                else if (p > 0) cur = pv->env_from + (pv->env_to - pv->env_from) * (0.5f - 0.5f * cosf((float)M_PI * p));
            }
            if (!pv->env_on || logical != pv->env_to) {
                s->env_from = cur; s->env_to = logical; s->env_t0 = now;
                s->env_dur = dock_env_dur(logical - cur);
            } else {
                s->env_from = pv->env_from; s->env_to = pv->env_to;
                s->env_t0 = pv->env_t0; s->env_dur = pv->env_dur;
            }
            s->env_on = 1;
            float p = (now - s->env_t0) / (float)s->env_dur;
            if (p >= 1) s->disp = logical;
            else {
                float e = 0.5f - 0.5f * cosf((float)M_PI * CLAMP(p, 0.f, 1.f));
                s->disp = s->env_from + (s->env_to - s->env_from) * e;
            }
        }
        s->size = (int)lroundf(s->disp);
        total += s->size;
    }
    total += (nslots - 1) * gap + sepw;
    x = (SCR_W - total) / 2;
    int base_y = SCR_H - SC(6) - pad;
    for (int i = 0; i < nslots; i++) {
        if (i == napps) x += sepw;
        slots[i].x = x;
        slots[i].y = base_y - slots[i].size;
        x += slots[i].size + gap;
    }
    dock_panel = (Rect){ (SCR_W - total) / 2 - pad * 2, SCR_H - SC(6) - dock_panel_h(), total + pad * 4, dock_panel_h() };
    if (!senja_anim_off())
        for (int i = 0; i < nslots; i++)
            if (slots[i].disp != (float)slots[i].env_to) { wm_damage(dock_zone()); break; }
}

static void draw_dock(void)
{
    if (rect_empty(rect_isect(gfx_get_clip(), dock_zone()))) return;
    dock_layout();
    Rect p = dock_panel;
    int r = SC(18);
    draw_shadow(&scene, p.x, p.y, p.w, p.h, r, SC(18), 60);
    fill_rrect(&scene, p.x, p.y, p.w, p.h, r, T.dark ? ARGB(150, 40, 40, 46) : ARGB(110, 255, 255, 255));
    stroke_rrect(&scene, p.x, p.y, p.w, p.h, r, T.dark ? ARGB(70, 255, 255, 255) : ARGB(120, 255, 255, 255));
    int napps = COUNT(DOCK);
    if (nslots > napps) {
        int sx = slots[napps].x - SC(11);
        fill_rect(&scene, sx, p.y + SC(10), 1, p.h - SC(20), T.dark ? ARGB(70, 255, 255, 255) : ARGB(60, 0, 0, 0));
    }
    for (int i = 0; i < nslots; i++) {
        DockSlot *s = &slots[i];
        if (s->def.kind == DK_MIN) {
            Window *w = s->def.win;
            int sz = s->size, tw = sz, th = sz * 3 / 4;
            if (w->w * th > w->h * tw) th = tw * w->h / w->w; else tw = th * w->w / w->h;
            int tx = s->x + (sz - tw) / 2, ty = s->y + (sz - th) / 2;
            int tbh = WTB(w) ? MAX(th * TB_H / w->h, 2) : 0;
            if (tbh) fill_rect(&scene, tx, ty, tw, tbh, T.tb);
            blit_scaled(&scene, tx, ty + tbh, tw, th - tbh, &w->surf, 255);
            stroke_rrect(&scene, tx - 1, ty - 1, tw + 2, th + 2, SC(2), ARGB(80, 0, 0, 0));
        } else if (s->def.icon < 0) {
            draw_letter_icon(&scene, s->def.name, s->x, s->y, s->size);
        } else {
            draw_icon(&scene, s->def.icon, s->x, s->y, s->size);
        }
        if ((s->def.kind == DK_APP && wm_count_app(s->def.app)) || s->def.kind == DK_RUN)
            fill_circle(&scene, s->x + s->size / 2.f, p.y + p.h - SC(3), SC(2), T.dark ? HEX(0xE5E5EA) : HEX(0x3A3A3C));
    }
    if (dock_hover >= 0 && dock_hover < nslots) {
        DockSlot *s = &slots[dock_hover];
        const char *name = s->def.name ? s->def.name : "";
        long now = now_ms();
        if (strcmp(name, tip_label)) {
            snprintf(tip_label, sizeof tip_label, "%s", name);
            tip_t0 = (tip_shown || senja_anim_off()) ? now - TIP_DELAY_MS : now;
        }
        if (senja_anim_off() || now - tip_t0 >= TIP_DELAY_MS) {
            tip_shown = 1;
            int tw = text_width(FONT_UI, SC(13), name) + SC(20), th = SC(26);
            int tx = CLAMP(s->x + s->size / 2 - tw / 2, SC(4), SCR_W - tw - SC(4)), ty = s->y - th - SC(10);
            draw_shadow(&scene, tx, ty, tw, th, SC(6), SC(8), 50);
            fill_rrect(&scene, tx, ty, tw, th, SC(6), T.menu_bg);
            stroke_rrect(&scene, tx, ty, tw, th, SC(6), T.border);
            text_draw_center(&scene, FONT_UI, SC(13), (Rect){ tx, ty, tw, th }, name, T.text);
        }
    } else {
        tip_label[0] = 0;
        tip_shown = 0;
    }
}

/* kotak ikon jendela w di dock (jendela terminimalkan), kosong bila tidak ada */
static Rect dock_slot_of(Window *w)
{
    dock_layout();
    for (int i = 0; i < nslots; i++)
        if (slots[i].def.kind == DK_MIN && slots[i].def.win == w) {
            DockSlot *s = &slots[i];
            int sz = s->size, tw = sz, th = sz * 3 / 4;
            if (w->w * th > w->h * tw) th = tw * w->h / w->w; else tw = th * w->w / w->h;
            return (Rect){ s->x + (sz - tw) / 2, s->y + (sz - th) / 2, tw, th };
        }
    return (Rect){ 0 };
}

static int dock_hit(int x, int y)
{
    dock_layout();
    if (!rect_has(rect_inflate(dock_panel, SC(2)), x, y) && y < dock_panel.y - dock_base()) return -1;
    for (int i = 0; i < nslots; i++)
        if (x >= slots[i].x - SC(4) && x < slots[i].x + slots[i].size + SC(4) && y >= slots[i].y - SC(4) && y < SCR_H)
            return i;
    return -1;
}

static void app_launch(const AppClass *app)
{
    const char *home = getenv("HOME");
    if (app == &APP_FILES) files_open(home);
    else if (app == &APP_TERMINAL) terminal_open(home, NULL);
    else if (app == &APP_EDITOR) editor_open(NULL);
    else if (app == &APP_MONITOR) monitor_open();
    else if (app == &APP_SETTINGS) settings_open();
    else if (app == &APP_ABOUT) about_open();
}

static void app_activate(const AppClass *app)
{
    /* bila sudah ada jendela, fokuskan yang terakhir; bila tidak, buka baru */
    for (int i = nwin - 1; i >= 0; i--)
        if (wins[i]->app == app && !wins[i]->closing) {
            if (wm_focused() == wins[i] && !wins[i]->minimized) { minimize(wins[i]); return; }
            wm_focus(wins[i]);
            return;
        }
    app_launch(app);
}

static void dock_click(int i)
{
    DockSlot *s = &slots[i];
    if (s->def.kind == DK_SEARCH) wm_spotlight();
    else if (s->def.kind == DK_LAUNCH) wm_launchpad();
    else if (s->def.kind == DK_MIN) wm_focus(s->def.win);
    else if (s->def.kind == DK_RUN) {
        for (int k = nwin - 1; k >= 0; k--) {
            Window *w = wins[k];
            if (w->closing || w->popup || w->app != s->def.app || strcmp(win_appname(w), s->def.name)) continue;
            if (wm_focused() == w && !w->minimized) minimize(w); else wm_focus(w);
            return;
        }
    }
    else app_activate(s->def.app);
}

/* ------------------------------------------------------------ menu */
static Menu menus[12];
static Rect menu_rects[12];
static int nmenus, menu_open = -1, menu_hover = -1, menu_last = -1;
static Rect status_search, status_vol, status_net;

/* ---- audio, kecerahan, OSD -------------------------------------------- */
static struct { int kind, val, muted; long until; } OSD;      /* kind 1 = volume, 2 = kecerahan */
static long last_click;

static Rect osd_box(void)
{
    int w = SC(200), h = SC(200);
    return (Rect){ (SCR_W - w) / 2, SCR_H - h - SC(150), w, h };
}

static void osd_show(int kind, int val, int muted)
{
    OSD.kind = kind; OSD.val = val; OSD.muted = muted;
    OSD.until = now_ms() + 1500;
    ov_target(&ov_slot_osd, OV_OWNER_OSD, 1);   /* retrigger: retarget dari alfa sekarang */
    wm_damage(rect_inflate(osd_box(), SC(40)));
    wm_damage((Rect){ SCR_W / 2, 0, SCR_W / 2, MB_H });
}

static void volume_change(int delta, int toggle_mute)
{
    int vol, muted;
    if (mixer_get(&vol, &muted) < 0) { mixer_close(); if (mixer_get(&vol, &muted) < 0) return; }
    if (toggle_mute) { muted = !muted; mixer_set_mute(muted); }
    else {
        vol = CLAMP(vol + delta, 0, 100);
        mixer_set(vol);
        muted = vol == 0;
        if (now_ms() - last_click > 150) { last_click = now_ms(); spawn_detached("senja-audio click"); }
    }
    osd_show(1, vol, muted);
}

/* layar laptop: /sys/class/backlight (firmware > platform > raw, seperti systemd) */
static int backlight_change(int delta)
{
    static const char *pref[] = { "firmware", "platform", "raw" };
    char best[300] = "";
    for (int k = 0; k < 3 && !best[0]; k++) {
        DIR *d = opendir("/sys/class/backlight");
        if (!d) return -1;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char p[300], t[32] = "";
            snprintf(p, sizeof p, "/sys/class/backlight/%s/type", e->d_name);
            FILE *f = fopen(p, "r");
            if (f) { if (fscanf(f, "%31s", t) != 1) t[0] = 0; fclose(f); }
            if (!strcmp(t, pref[k])) { snprintf(best, sizeof best, "/sys/class/backlight/%s", e->d_name); break; }
        }
        closedir(d);
    }
    if (!best[0]) return -1;
    char p[340];
    long cur = 0, max = 0;
    snprintf(p, sizeof p, "%s/max_brightness", best);
    FILE *f = fopen(p, "r");
    if (f) { if (fscanf(f, "%ld", &max) != 1) max = 0; fclose(f); }
    snprintf(p, sizeof p, "%s/brightness", best);
    if ((f = fopen(p, "r"))) { if (fscanf(f, "%ld", &cur) != 1) cur = 0; fclose(f); }
    if (max <= 0) return -1;
    int pct = (int)((cur * 100 + max / 2) / max);
    pct = CLAMP(pct + delta, 5, 100);
    if ((f = fopen(p, "w"))) { fprintf(f, "%ld", (pct * max + 50) / 100); fclose(f); }
    osd_show(2, pct, 0);
    return pct;
}

/* ikon speaker: badan + corong + gelombang sesuai volume */
static void draw_speaker(Surface *s, float cx, float cy, float k, int vol, int muted, u32 c)
{
    fill_rect(s, (int)(cx - 6 * k), (int)(cy - 2.5f * k), (int)(3 * k + 1), (int)(5 * k + 1), c);
    for (float x = 0; x <= 4 * k; x += 1) {
        float h = 2.5f * k + x / (4 * k) * 3.5f * k;
        fill_rect(s, (int)(cx - 3 * k + x), (int)(cy - h), 1, (int)(2 * h + 1), c);
    }
    if (muted) {
        float x0 = cx + 3 * k, d = 2.6f * k;
        draw_line(s, x0, cy - d, x0 + 2 * d, cy + d, 1.6f * k / 1.4f, c);
        draw_line(s, x0, cy + d, x0 + 2 * d, cy - d, 1.6f * k / 1.4f, c);
        return;
    }
    int arcs = vol <= 0 ? 0 : vol < 34 ? 1 : vol < 67 ? 2 : 3;
    for (int i = 1; i <= 3; i++) {
        float r = 3.2f * k * i;
        u32 ac = i <= arcs ? c : ALPHA(c, 50);
        for (float a = -0.75f; a <= 0.75f; a += 0.05f)
            fill_circle(s, cx + 1 * k + cosf(a) * r, cy + sinf(a) * r, 0.75f * k, ac);
    }
}

static void draw_sun(Surface *s, float cx, float cy, float k, u32 c)
{
    fill_circle(s, cx, cy, 4 * k, c);
    for (int i = 0; i < 8; i++) {
        float a = i * (float)M_PI / 4;
        draw_line(s, cx + cosf(a) * 6.5f * k, cy + sinf(a) * 6.5f * k, cx + cosf(a) * 9 * k, cy + sinf(a) * 9 * k, 1.6f * k, c);
    }
}

static void draw_osd(void)
{
    if (!OSD.until) return;
    if (!senja_anim_off() && now_ms() >= OSD.until - 400)
        ov_target(&ov_slot_osd, OV_OWNER_OSD, 0);   /* fade-out menjelang kedaluwarsa */
    double f = ov_frac(&ov_slot_osd, OV_OWNER_OSD, 1);
    if (f <= 0.001) return;
    Rect b = osd_box();
    draw_shadow(&scene, b.x, b.y, b.w, b.h, SC(22), SC(30), ov_ai(70, f));
    fill_rrect(&scene, b.x, b.y, b.w, b.h, SC(22), ov_al(T.dark ? ARGB(225, 40, 40, 44) : ARGB(220, 236, 236, 240), f));
    u32 c0 = T.dark ? ARGB(235, 255, 255, 255) : ARGB(220, 30, 30, 36);
    u32 c = ov_al(c0, f);
    float cx = b.x + b.w / 2.f, cy = b.y + SC(80);
    if (OSD.kind == 1) draw_speaker(&scene, cx - SC(6), cy, SC(4.2f), OSD.val, OSD.muted, c);
    else draw_sun(&scene, cx, cy, SC(3.6f), c);
    int segs = 16, gap = SC(2), bw = b.w - SC(40), bx = b.x + SC(20), by = b.y + b.h - SC(42), bh = SC(8);
    int sw = (bw - gap * (segs - 1)) / segs;
    int lit = OSD.muted ? 0 : (OSD.val * segs + 50) / 100;
    for (int i = 0; i < segs; i++)
        fill_rect(&scene, bx + i * (sw + gap), by, sw, bh, i < lit ? c : ov_al(ALPHA(c0, 45), f));
}

/* jaringan: Wi-Fi (kekuatan sinyal dari /proc/net/wireless) atau kabel */
static void net_state(int *wifi, int *wifi_bars, int *wired)
{
    *wifi = *wired = 0; *wifi_bars = 0;
    DIR *d = opendir("/sys/class/net");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "lo")) continue;
        char p[300], st[16] = "";
        snprintf(p, sizeof p, "/sys/class/net/%s/operstate", e->d_name);
        FILE *g = fopen(p, "r");
        if (g) { if (fscanf(g, "%15s", st) != 1) st[0] = 0; fclose(g); }
        snprintf(p, sizeof p, "/sys/class/net/%s/wireless", e->d_name);
        struct stat sb;
        int wl = stat(p, &sb) == 0;
        if (wl) *wifi = !strcmp(st, "up") ? 2 : (*wifi ? *wifi : 1);
        else if (!strcmp(st, "up")) *wired = 1;
    }
    closedir(d);
    FILE *f = fopen("/proc/net/wireless", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            char nm[32]; float q;
            if (sscanf(line, " %31[^:]: %*x %f", nm, &q) == 2) *wifi_bars = CLAMP((int)(q * 3 / 70 + 0.7f), 1, 3);
        }
        fclose(f);
    }
}

static void menu_add(Menu *m, const char *label, const char *sc, int act, int flags)
{
    if (m->n >= COUNT(m->items)) return;
    m->items[m->n++] = (MenuItem){ label, sc, act, flags };
}

static void build_menus(void)
{
    nmenus = 0;
    Window *f = wm_focused();
    Menu *m = &menus[nmenus++];
    *m = (Menu){ .title = "" };
    menu_add(m, "Tentang Senja Linux", NULL, ACT_ABOUT, 0);
    menu_add(m, NULL, NULL, 0, MI_SEP);
    menu_add(m, "Pengaturan Sistem\xE2\x80\xA6", NULL, ACT_SETTINGS, 0);
    menu_add(m, "Monitor Aktivitas", NULL, ACT_MONITOR, 0);
    menu_add(m, "Perbarui Sistem\xE2\x80\xA6", NULL, ACT_UPDATE, 0);
    menu_add(m, "Pasang ke Disk\xE2\x80\xA6", NULL, ACT_INSTALL, 0);
    menu_add(m, NULL, NULL, 0, MI_SEP);
    menu_add(m, "Keluar ke Konsol", NULL, ACT_LOGOUT, 0);
    menu_add(m, "Mulai Ulang", NULL, ACT_REBOOT, 0);
    /* PC dengan Windows di menu boot UEFI (rcS menandainya) */
    if (!access("/run/senja-windows", F_OK)) menu_add(m, "Mulai Ulang ke Windows", NULL, ACT_REBOOT_WIN, 0);
    menu_add(m, "Matikan", NULL, ACT_POWEROFF, 0);

    m = &menus[nmenus++];
    *m = (Menu){ .title = f ? win_appname(f) : "Senja" };
    menu_add(m, "Tentang Senja", NULL, ACT_ABOUT, 0);
    menu_add(m, NULL, NULL, 0, MI_SEP);
    menu_add(m, "Pencarian", "Alt+Spasi", ACT_SPOTLIGHT, 0);
    menu_add(m, "Semua Aplikasi", "F4", ACT_LAUNCHPAD, 0);
    if (f) {
        menu_add(m, NULL, NULL, 0, MI_SEP);
        menu_add(m, "Keluar dari Aplikasi", "Super+Q", ACT_QUIT_APP, 0);
    }

    if (f && f->app->menus) {
        nmenus += f->app->menus(f, &menus[nmenus], COUNT(menus) - nmenus - 2);
    } else {
        m = &menus[nmenus++];
        *m = (Menu){ .title = "Berkas" };
        menu_add(m, "Jendela Terminal Baru", "Super+Enter", ACT_NEW_TERM, 0);
        menu_add(m, "Dokumen Kode Baru", NULL, ACT_NEW_EDITOR, 0);
        menu_add(m, "Jendela Berkas Baru", "Super+E", ACT_NEW_FILES, 0);
    }

    m = &menus[nmenus++];
    *m = (Menu){ .title = "Jendela" };
    menu_add(m, "Minimalkan", "Super+M", ACT_MINIMIZE, f ? 0 : MI_DISABLED);
    menu_add(m, "Perbesar", NULL, ACT_ZOOM, f ? 0 : MI_DISABLED);
    menu_add(m, "Tutup Jendela", "Super+W", ACT_CLOSE_WIN, f ? 0 : MI_DISABLED);
    if (nwin) menu_add(m, NULL, NULL, 0, MI_SEP);
    for (int i = 0; i < nwin && m->n < COUNT(m->items); i++)
        if (!wins[i]->closing && !wins[i]->popup)
            menu_add(m, wins[i]->title, NULL, ACT_WIN_BASE + i, wins[i] == f ? MI_CHECKED : 0);

    m = &menus[nmenus++];
    *m = (Menu){ .title = "Bantuan" };
    menu_add(m, "Panduan Senja Linux", NULL, ACT_HELP, 0);
}

static int menu_item_h(const MenuItem *it) { return it->flags & MI_SEP ? SC(9) : SC(24); }

static Rect menu_box(int mi)
{
    Menu *m = &menus[mi];
    int w = SC(200), h = SC(10);
    for (int i = 0; i < m->n; i++) {
        MenuItem *it = &m->items[i];
        if (!(it->flags & MI_SEP)) {
            int iw = text_width(FONT_UI, SC(13), it->label) + SC(56);
            if (it->shortcut) iw += text_width(FONT_UI, SC(13), it->shortcut) + SC(24);
            w = MAX(w, iw);
        }
        h += menu_item_h(it);
    }
    int x = MIN(menu_rects[mi].x, SCR_W - w - SC(4));
    return (Rect){ x, MB_H + SC(2), w, h };
}

static void draw_menu(void)
{
    int mi = menu_open >= 0 ? menu_open : menu_last;
    if (mi < 0) return;
    double f = ov_frac(&ov_slot_menu, OV_OWNER_MENU, menu_open >= 0);
    if (f <= 0.001) return;
    Rect b = menu_box(mi);
    Rect db = ov_scale(b, f, 0.f, 0.f);   /* jangkar bilah menu */
    Rect saveclip = gfx_get_clip();
    Menu *m = &menus[mi];
    draw_shadow(&scene, db.x, db.y, db.w, db.h, SC(8), SC(20), ov_ai(70, f));
    fill_rrect(&scene, db.x, db.y, db.w, db.h, SC(8), ov_al(T.menu_bg, f));
    stroke_rrect(&scene, db.x, db.y, db.w, db.h, SC(8), ov_al(T.border, f));
    if (f < 1.0) gfx_clip(rect_isect(saveclip, db));
    int y = b.y + SC(5);
    for (int i = 0; i < m->n; i++) {
        MenuItem *it = &m->items[i];
        int h = menu_item_h(it);
        if (it->flags & MI_SEP) {
            fill_rect(&scene, b.x + SC(10), y + h / 2, b.w - SC(20), 1, ov_al(T.sep, f));
        } else {
            int hot = i == menu_hover && !(it->flags & MI_DISABLED);
            if (hot) fill_rrect(&scene, b.x + SC(5), y, b.w - SC(10), h, SC(5), ov_al(T.accent, f));
            u32 c = ov_al((it->flags & MI_DISABLED) ? T.text2 : hot ? T.sel_text : T.text, f);
            if (it->flags & MI_CHECKED) text_draw_mid(&scene, FONT_UI, SC(13), b.x + SC(12), y, h, "\xE2\x9C\x93", c);
            text_draw_fit(&scene, FONT_UI, SC(13), b.x + SC(28), y, h, b.w - SC(40), it->label, c);
            if (it->shortcut) {
                int sw = text_width(FONT_UI, SC(12), it->shortcut);
                text_draw_mid(&scene, FONT_UI, SC(12), b.x + b.w - SC(16) - sw, y, h, it->shortcut, hot ? c : ov_al(T.text2, f));
            }
        }
        y += h;
    }
    gfx_clip(saveclip);
}

static int menu_item_at(int mi, int x, int y)
{
    Rect b = menu_box(mi);
    if (!rect_has(b, x, y)) return -1;
    int yy = b.y + SC(5);
    for (int i = 0; i < menus[mi].n; i++) {
        int h = menu_item_h(&menus[mi].items[i]);
        if (y >= yy && y < yy + h) return (menus[mi].items[i].flags & (MI_SEP | MI_DISABLED)) ? -1 : i;
        yy += h;
    }
    return -1;
}

static void menu_close(void)
{
    if (menu_open >= 0) {
        wm_damage(rect_inflate(menu_box(menu_open), SC(24)));
        wm_damage((Rect){ 0, 0, SCR_W, MB_H });
        menu_last = menu_open;   /* tetap digambar selama menutup */
        ov_target(&ov_slot_menu, OV_OWNER_MENU, 0);
    }
    menu_open = -1;
    menu_hover = -1;
}

static void menu_show(int mi)
{
    if (mi == menu_open) return;
    int was = menu_open >= 0;
    double f = ov_frac(&ov_slot_menu, OV_OWNER_MENU, was);
    if (was) {
        wm_damage(rect_inflate(menu_box(menu_open), SC(24)));
        wm_damage((Rect){ 0, 0, SCR_W, MB_H });
    }
    menu_open = mi;
    menu_last = mi;
    menu_hover = -1;
    if (!senja_anim_off() && was && f > 0.05) {
        int s = ov_slot(&ov_slot_menu, OV_OWNER_MENU);
        if (s >= 0) senja_anim_set_display(s, 0, f * 0.7);   /* ganti-menu-saat-terbuka: fade pendek */
    }
    ov_target(&ov_slot_menu, OV_OWNER_MENU, 1);
    wm_damage(rect_inflate(menu_box(mi), SC(24)));
    wm_damage((Rect){ 0, 0, SCR_W, MB_H });
}

static void do_action(int act);

/* cache status menubar: baterai/volume/jaringan hanya dibaca ulang tiap >= 1000 ms */
static struct {
    long t;
    int wifi, bars, wired, vol, muted, cap, has_batt, mixer_ok;
} status_cache = { .t = -1000 };

static void draw_status_icons(int *xr)
{
    int x = *xr, cy = MB_H / 2;
    u32 c = T.text;
    /* jam */
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    static const char *days[] = { "Min", "Sen", "Sel", "Rab", "Kam", "Jum", "Sab" };
    static const char *mons[] = { "Jan", "Feb", "Mar", "Apr", "Mei", "Jun", "Jul", "Agu", "Sep", "Okt", "Nov", "Des" };
    char buf[64];
    if (CFG.clock24) snprintf(buf, sizeof buf, "%s %d %s  %02d.%02d", days[tm.tm_wday], tm.tm_mday, mons[tm.tm_mon], tm.tm_hour, tm.tm_min);
    else snprintf(buf, sizeof buf, "%s %d %s  %d.%02d %s", days[tm.tm_wday], tm.tm_mday, mons[tm.tm_mon],
                  tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
    int w = text_width(FONT_UI, SC(13), buf);
    x -= w;
    text_draw_mid(&scene, FONT_UI, SC(13), x, 0, MB_H, buf, c);
    x -= SC(18);

    /* pencarian */
    status_search = (Rect){ x - SC(14), 0, SC(20), MB_H };
    stroke_circle(&scene, x - SC(6), cy - SC(1), SC(4.5), SC(1.6), c);
    draw_line(&scene, x - SC(2.5), cy + SC(2.5), x + SC(1), cy + SC(6), SC(1.8), c);
    x -= SC(30);

    /* segarkan cache status bila sudah 1 detik (jam di atas tetap tiap gambar) */
    {
        long now = now_ms();
        if (now - status_cache.t >= 1000) {
            status_cache.t = now;
            FILE *f = fopen("/sys/class/power_supply/BAT0/capacity", "r");
            if (!f) f = fopen("/sys/class/power_supply/BAT1/capacity", "r");
            status_cache.has_batt = f != NULL;
            status_cache.cap = 0;
            if (f) {
                if (fscanf(f, "%d", &status_cache.cap) != 1) status_cache.cap = 0;
                fclose(f);
            }
            status_cache.mixer_ok = mixer_get(&status_cache.vol, &status_cache.muted) == 0;
            net_state(&status_cache.wifi, &status_cache.bars, &status_cache.wired);
        }
    }

    /* baterai (bila ada) */
    if (status_cache.has_batt) {
        int cap = status_cache.cap;
        snprintf(buf, sizeof buf, "%d%%", cap);
        int tw = text_width(FONT_UI, SC(12), buf);
        int bw = SC(22), bh = SC(11);
        x -= bw;
        stroke_rrect(&scene, x, cy - bh / 2, bw, bh, SC(3), ALPHA(c, 160));
        fill_rect(&scene, x + bw, cy - SC(2), SC(2), SC(4), ALPHA(c, 160));
        fill_rrect(&scene, x + SC(2), cy - bh / 2 + SC(2), MAX((bw - SC(4)) * cap / 100, 1), bh - SC(4), SC(1),
                   cap <= 15 ? HEX(0xFF453A) : c);
        x -= tw + SC(5);
        text_draw_mid(&scene, FONT_UI, SC(12), x, 0, MB_H, buf, c);
        x -= SC(16);
    }

    /* volume */
    if (status_cache.mixer_ok) {
        status_vol = (Rect){ x - SC(24), 0, SC(26), MB_H };
        draw_speaker(&scene, x - SC(13), cy, SC(1.05f), status_cache.vol, status_cache.muted, c);
        x -= SC(30);
    } else status_vol = (Rect){ 0 };

    /* jaringan: Wi-Fi (busur = kekuatan sinyal) atau kabel */
    int wifi = status_cache.wifi, bars = status_cache.bars, wired = status_cache.wired;
    status_net = (Rect){ x - SC(20), 0, SC(22), MB_H };
    if (wired && wifi != 2) {
        float ix = x - SC(9);
        stroke_rrect(&scene, (int)(ix - SC(6)), cy - SC(5), SC(12), SC(9), SC(2), c);
        for (int i = 0; i < 3; i++) fill_rect(&scene, (int)(ix - SC(3.5f) + i * SC(3)), cy - SC(2), SC(1.4f), SC(3), c);
        fill_rect(&scene, (int)(ix - SC(2)), cy + SC(4), SC(4), SC(2), c);
    } else {
        float ix = x - SC(8), iy = cy + SC(5);
        int lit = wifi == 2 ? bars : 0;
        u32 dim = ALPHA(c, wifi ? 70 : 45);
        fill_circle(&scene, ix, iy, SC(1.6), wifi == 2 ? c : dim);
        for (int i = 1; i <= 2; i++) {
            float r = SC(4.5f) * i;
            u32 nc = i < lit ? c : dim;
            for (float a = -2.35f; a <= -0.79f; a += 0.06f)
                fill_circle(&scene, ix + cosf(a) * r, iy + sinf(a) * r, SC(0.9f), nc);
        }
    }
    x -= SC(26);
    *xr = x;
}

static void draw_menubar(void)
{
    if (rect_empty(rect_isect(gfx_get_clip(), (Rect){ 0, 0, SCR_W, MB_H }))) return;
    if (!menus_built) { build_menus(); menus_built = 1; }
    fill_rect(&scene, 0, 0, SCR_W, MB_H, T.menubar);
    fill_rect(&scene, 0, MB_H - 1, SCR_W, 1, T.dark ? ARGB(60, 0, 0, 0) : ARGB(25, 0, 0, 0));
    int x = SC(10);
    for (int i = 0; i < nmenus; i++) {
        int font = i == 1 ? FONT_UI_BOLD : FONT_UI;
        int w = i == 0 ? SC(22) : text_width(font, SC(13), menus[i].title);
        Rect r = { x, 0, w + SC(18), MB_H };
        menu_rects[i] = r;
        if (menu_open == i) fill_rrect(&scene, r.x, SC(3), r.w, MB_H - SC(6), SC(5), T.dark ? ARGB(60, 255, 255, 255) : ARGB(40, 0, 0, 0));
        if (i == 0) draw_logo(&scene, r.x + r.w / 2.f, MB_H / 2.f, SC(7.5f), T.text);
        else text_draw_mid(&scene, font, SC(13), x + SC(9), 0, MB_H, menus[i].title, T.text);
        x += r.w;
    }
    int xr = SCR_W - SC(14);
    draw_status_icons(&xr);
}

/* status peluncur Aplikasi (lihat bagian "Aplikasi" di bawah) */
typedef struct { char name[96], run[320]; int icon, term; const AppClass *app; } LApp;

static struct {
    int open, page, sel, hover;
    InputBar in;
    LApp *all;
    int nall;
    int vis[1024], nvis;
    long scroll_t;
} LP;

/* ------------------------------------------------------------ Spotlight */
enum { R_APP, R_FILE, R_RUN, R_CALC, R_EXT };
typedef struct { int kind, icon; char title[160], sub[300], path[512]; const AppClass *app; } Result;

static struct {
    int open;
    InputBar in;
    Result res[9];
    int nres, sel;
    char **files;
    int nfiles;
} SP;

static void index_dir(const char *dir, int depth)
{
    if (depth > 5 || SP.nfiles >= 5000) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && SP.nfiles < 5000) {
        if (e->d_name[0] == '.') continue;
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        char **nf = realloc(SP.files, (SP.nfiles + 1) * sizeof *nf);
        if (!nf) break;
        SP.files = nf;
        SP.files[SP.nfiles++] = strdup(p);
        struct stat st;
        if (e->d_type == DT_DIR || (e->d_type == DT_UNKNOWN && !stat(p, &st) && S_ISDIR(st.st_mode)))
            index_dir(p, depth + 1);
    }
    closedir(d);
}

static int ci_contains(const char *h, const char *n)
{
    size_t ln = strlen(n);
    if (!ln) return 1;
    for (; *h; h++)
        if (!strncasecmp(h, n, ln)) return 1;
    return 0;
}

/* kalkulator kecil: + - * / % ^ ( ) */
static const char *cp_;
static int cerr;
static double c_expr(void);
static void c_ws(void) { while (*cp_ == ' ') cp_++; }
static double c_atom(void)
{
    c_ws();
    if (*cp_ == '(') { cp_++; double v = c_expr(); c_ws(); if (*cp_ == ')') cp_++; else cerr = 1; return v; }
    if (*cp_ == '-') { cp_++; return -c_atom(); }
    char *end;
    double v = strtod(cp_, &end);
    if (end == cp_) { cerr = 1; return 0; }
    cp_ = end;
    return v;
}
static double c_pow(void)
{
    double b = c_atom();
    c_ws();
    if (*cp_ == '^') { cp_++; return pow(b, c_pow()); }
    return b;
}
static double c_term(void)
{
    double v = c_pow();
    for (;;) {
        c_ws();
        char o = *cp_;
        if (o != '*' && o != '/' && o != '%') return v;
        cp_++;
        double r = c_pow();
        if (o == '*') v *= r; else if (o == '/') v /= r; else v = fmod(v, r);
    }
}
static double c_expr(void)
{
    double v = c_term();
    for (;;) {
        c_ws();
        char o = *cp_;
        if (o != '+' && o != '-') return v;
        cp_++;
        double r = c_term();
        v = o == '+' ? v + r : v - r;
    }
}

/* aplikasi dari berkas .desktop: aplikasi Flatpak (dijalankan sebagai user senja lewat
   senja-app) dan aplikasi grafis lain di /usr/share/applications */
typedef struct { char name[96], keys[200], run[320]; } ExtApp;
static ExtApp *extapps;
static int nextapps;

static void scan_desktop_dir(const char *dir, int flatpak)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n < 9 || strcmp(e->d_name + n - 8, ".desktop")) continue;
        char path[600], line[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        ExtApp a = { 0 };
        char exec[300] = "";
        int in = 0, hide = 0, app = 0;
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] == '[') { in = !strcmp(line, "[Desktop Entry]"); continue; }
            if (!in) continue;
            if (!strncmp(line, "Name=", 5) && !a.name[0]) snprintf(a.name, sizeof a.name, "%s", line + 5);
            else if (!strncmp(line, "Keywords=", 9) || !strncmp(line, "GenericName=", 12))
                snprintf(a.keys + strlen(a.keys), sizeof a.keys - strlen(a.keys), "%s ", strchr(line, '=') + 1);
            else if (!strncmp(line, "Exec=", 5)) snprintf(exec, sizeof exec, "%s", line + 5);
            else if (!strcmp(line, "NoDisplay=true") || !strcmp(line, "Hidden=true") || !strcmp(line, "Terminal=true")) hide = 1;
            else if (!strcmp(line, "Type=Application")) app = 1;
        }
        fclose(f);
        if (hide || !app || !a.name[0] || !exec[0]) continue;
        if (flatpak) {                  /* id aplikasi = nama berkas tanpa .desktop */
            e->d_name[n - 8] = 0;
            snprintf(a.run, sizeof a.run, "senja-app '%s'", e->d_name);
        } else {                        /* buang kode %f %U dsb. */
            char *o = a.run;
            for (const char *q = exec; *q && o < a.run + sizeof a.run - 1; q++) {
                if (*q == '%' && q[1]) { q++; continue; }
                *o++ = *q;
            }
            *o = 0;
        }
        ExtApp *na = realloc(extapps, (nextapps + 1) * sizeof *na);
        if (!na) break;
        extapps = na;
        extapps[nextapps++] = a;
    }
    closedir(d);
}

static void scan_ext_apps(void)
{
    free(extapps);
    extapps = NULL;
    nextapps = 0;
    scan_desktop_dir("/var/lib/flatpak/exports/share/applications", 1);
    scan_desktop_dir("/usr/share/applications", 0);
}

static void spot_update(void)
{
    const char *q = SP.in.text;
    SP.nres = 0;
    SP.sel = 0;
    /* kalkulator */
    if (strpbrk(q, "0123456789") && strpbrk(q, "+-*/%^") && strspn(q, "0123456789.+-*/%^() ") == strlen(q)) {
        cp_ = q; cerr = 0;
        double v = c_expr();
        c_ws();
        if (!cerr && !*cp_ && isfinite(v)) {
            Result *r = &SP.res[SP.nres++];
            *r = (Result){ .kind = R_CALC, .icon = IC_SEARCH };
            snprintf(r->title, sizeof r->title, "= %.12g", v);
            snprintf(r->sub, sizeof r->sub, "Kalkulator \xE2\x80\x94 Enter untuk menyalin");
            snprintf(r->path, sizeof r->path, "%.12g", v);
        }
    }
    static const struct { const AppClass *app; int icon; const char *keys; } apps[] = {
        { &APP_TERMINAL, IC_TERMINAL, "terminal shell konsol console" },
        { &APP_EDITOR, IC_CODE, "kode code editor teks text ide" },
        { &APP_FILES, IC_FILES, "berkas files finder folder" },
        { &APP_MONITOR, IC_MONITOR, "monitor aktivitas activity proses task" },
        { &APP_SETTINGS, IC_SETTINGS, "pengaturan settings preferensi wallpaper tema" },
        { &APP_ABOUT, IC_ABOUT, "tentang about info sistem" },
    };
    for (int i = 0; i < COUNT(apps) && SP.nres < 9; i++)
        if (*q && (ci_contains(apps[i].app->name, q) || ci_contains(apps[i].keys, q))) {
            Result *r = &SP.res[SP.nres++];
            *r = (Result){ .kind = R_APP, .icon = apps[i].icon, .app = apps[i].app };
            snprintf(r->title, sizeof r->title, "%s", apps[i].app->name);
            snprintf(r->sub, sizeof r->sub, "Aplikasi");
        }
    for (int i = 0; i < nextapps && SP.nres < 8 && *q; i++)
        if (ci_contains(extapps[i].name, q) || ci_contains(extapps[i].keys, q)) {
            Result *r = &SP.res[SP.nres++];
            *r = (Result){ .kind = R_EXT, .icon = -2 };
            snprintf(r->title, sizeof r->title, "%s", extapps[i].name);
            snprintf(r->sub, sizeof r->sub, "%s", strncmp(extapps[i].run, "senja-app ", 10) ? "Aplikasi" : "Aplikasi Flatpak");
            snprintf(r->path, sizeof r->path, "%s", extapps[i].run);
        }
    for (int i = 0; i < SP.nfiles && SP.nres < 7 && *q; i++) {
        const char *base = strrchr(SP.files[i], '/');
        base = base ? base + 1 : SP.files[i];
        if (!ci_contains(base, q)) continue;
        Result *r = &SP.res[SP.nres++];
        *r = (Result){ .kind = R_FILE, .icon = -1 };
        snprintf(r->title, sizeof r->title, "%s", base);
        snprintf(r->sub, sizeof r->sub, "%s", SP.files[i]);
        snprintf(r->path, sizeof r->path, "%s", SP.files[i]);
    }
    if (*q && SP.nres < 9) {
        Result *r = &SP.res[SP.nres++];
        *r = (Result){ .kind = R_RUN, .icon = IC_TERMINAL };
        snprintf(r->title, sizeof r->title, "Jalankan \xE2\x80\x9C%s\xE2\x80\x9D", q);
        snprintf(r->sub, sizeof r->sub, "Perintah di Terminal");
        snprintf(r->path, sizeof r->path, "%s", q);
    }
}

static Rect spot_box(void)
{
    int w = MIN(SC(640), SCR_W - SC(40));
    int h = SC(56) + (SP.nres ? SC(8) + SP.nres * SC(44) : 0);
    return (Rect){ (SCR_W - w) / 2, SCR_H / 5, w, h };
}

void wm_spotlight(void)
{
    if (SP.open) {
        wm_damage(rect_inflate(spot_box(), SC(40)));
        SP.open = 0;
        ov_target(&ov_slot_spot, OV_OWNER_SPOT, 0);
        return;
    }
    menu_close();
    if (LP.open) wm_launchpad();
    for (int i = 0; i < SP.nfiles; i++) free(SP.files[i]);
    free(SP.files);
    SP.files = NULL;
    SP.nfiles = 0;
    const char *h = getenv("HOME");
    index_dir(h ? h : "/root", 0);
    scan_ext_apps();
    SP.open = 1;
    ov_target(&ov_slot_spot, OV_OWNER_SPOT, 1);
    inputbar_start(&SP.in, 0, "", "");
    spot_update();
    wm_damage(rect_inflate(spot_box(), SC(40)));
}

static void spot_run(int i)
{
    if (i < 0 || i >= SP.nres) return;
    Result r = SP.res[i];
    wm_spotlight();
    if (r.kind == R_APP) app_launch(r.app);
    else if (r.kind == R_FILE) open_path(r.path);
    else if (r.kind == R_CALC) clipboard_set(r.path, (int)strlen(r.path));
    else if (r.kind == R_EXT) spawn_detached(r.path);
    else if (r.kind == R_RUN) {
        char cmd[700];
        snprintf(cmd, sizeof cmd, "%s", r.path);
        terminal_open(getenv("HOME"), cmd);
    }
}

static void draw_spotlight(void)
{
    double f = ov_frac(&ov_slot_spot, OV_OWNER_SPOT, SP.open);
    if (f <= 0.001) return;
    Rect b = spot_box();
    Rect db = ov_scale(b, f, .5f, 0.f);   /* jangkar tepi atas-tengah */
    Rect saveclip = gfx_get_clip();
    int r = SC(14);
    draw_shadow(&scene, db.x, db.y, db.w, db.h, r, SC(40), ov_ai(110, f));
    fill_rrect(&scene, db.x, db.y, db.w, db.h, r, ov_al(T.dark ? ARGB(245, 38, 38, 42) : ARGB(248, 248, 248, 250), f));
    stroke_rrect(&scene, db.x, db.y, db.w, db.h, r, ov_al(T.border, f));
    if (f < 1.0) gfx_clip(rect_isect(saveclip, db));
    int cy = b.y + SC(28);
    stroke_circle(&scene, b.x + SC(26), cy - SC(2), SC(8), SC(2.2f), ov_al(T.text2, f));
    draw_line(&scene, b.x + SC(32), cy + SC(4), b.x + SC(38), cy + SC(10), SC(2.6f), ov_al(T.text2, f));
    Rect ir = { b.x + SC(48), b.y, b.w - SC(60), SC(56) };
    if (!SP.in.text[0]) text_draw_mid(&scene, FONT_UI, SC(22), ir.x, ir.y, ir.h, "Pencarian Senja", ov_al(T.text2, f));
    int tw = text_draw_mid(&scene, FONT_UI, SC(22), ir.x, ir.y, ir.h, SP.in.text, ov_al(T.text, f));
    int cx = ir.x + text_width_n(FONT_UI, SC(22), SP.in.text, SP.in.cur);
    (void)tw;
    fill_rect(&scene, cx + 1, ir.y + SC(16), SC(2), SC(26), ov_al(T.accent, f));
    if (!SP.nres) { gfx_clip(saveclip); return; }
    fill_rect(&scene, b.x, b.y + SC(56), b.w, 1, ov_al(T.sep, f));
    int isz = ov_icon_sz(SC(32), f);
    int y = b.y + SC(60);
    for (int i = 0; i < SP.nres; i++) {
        Result *rs = &SP.res[i];
        int hot = i == SP.sel;
        if (hot) fill_rrect(&scene, b.x + SC(6), y, b.w - SC(12), SC(44), SC(8), ov_al(T.accent, f));
        if (rs->icon >= 0) draw_icon(&scene, rs->icon, b.x + SC(14) + (SC(32) - isz) / 2, y + SC(6) + (SC(32) - isz) / 2, isz);
        else if (rs->icon == -2) draw_letter_icon(&scene, rs->title, b.x + SC(14) + (SC(32) - isz) / 2, y + SC(6) + (SC(32) - isz) / 2, isz);
        else {
            struct stat st;
            int dir = !stat(rs->path, &st) && S_ISDIR(st.st_mode);
            draw_file_icon(&scene, b.x + SC(14) + (SC(32) - isz) / 2, y + SC(6) + (SC(32) - isz) / 2, isz, dir, rs->title);
        }
        u32 tc = ov_al(hot ? T.sel_text : T.text, f), sc = ov_al(hot ? ARGB(200, 255, 255, 255) : T.text2, f);
        text_draw_fit(&scene, FONT_UI_BOLD, SC(14), b.x + SC(56), y + SC(4), SC(20), b.w - SC(70), rs->title, tc);
        text_draw_fit(&scene, FONT_UI, SC(12), b.x + SC(56), y + SC(22), SC(18), b.w - SC(70), rs->sub, sc);
        y += SC(44);
    }
    gfx_clip(saveclip);
}

static void spot_key(Event *e)
{
    Rect before = spot_box();
    if (e->key == KEY_ESC) { wm_spotlight(); return; }
    if (e->key == KEY_DOWN) SP.sel = MIN(SP.sel + 1, SP.nres - 1);
    else if (e->key == KEY_UP) SP.sel = MAX(SP.sel - 1, 0);
    else {
        int r = inputbar_key(&SP.in, e);
        if (r == 1) { spot_run(SP.sel); return; }
        if (r == -1) { wm_spotlight(); return; }
        spot_update();
    }
    wm_damage(rect_inflate(rect_union(before, spot_box()), SC(40)));
}

/* ------------------------------------------------------------ pengalih jendela (Alt+Tab) */
static struct { int on, sel; } SW;

/* ------------------------------------------------------------ Aplikasi (peluncur, ala Launchpad) */
/* Semua yang bisa dijalankan, dalam satu kisi: aplikasi bawaan Senja, aplikasi Flatpak dan
   .desktop lain, serta program terminal yang terpasang (htop, vim, python, ...). */

static int in_path(const char *cmd)
{
    const char *p = getenv("PATH");
    char dir[256], f[400];
    if (!p) p = "/bin:/usr/bin";
    while (*p) {
        size_t n = strcspn(p, ":");
        snprintf(dir, sizeof dir, "%.*s", (int)n, p);
        snprintf(f, sizeof f, "%s/%s", dir[0] ? dir : ".", cmd);
        if (!access(f, X_OK)) return 1;
        p += n + (p[n] == ':');
    }
    return 0;
}

static void lp_add(const char *name, const char *run, int icon, int term, const AppClass *app)
{
    LApp *na = realloc(LP.all, (LP.nall + 1) * sizeof *na);
    if (!na) return;
    LP.all = na;
    LApp *a = &LP.all[LP.nall++];
    *a = (LApp){ .icon = icon, .term = term, .app = app };
    snprintf(a->name, sizeof a->name, "%s", name);
    snprintf(a->run, sizeof a->run, "%s", run ? run : "");
}

static int lp_cmp(const void *a, const void *b)
{
    return strcasecmp(((const LApp *)a)->name, ((const LApp *)b)->name);
}

static void lp_scan(void)
{
    free(LP.all);
    LP.all = NULL;
    LP.nall = 0;
    /* bawaan Senja: urutan tetap di depan */
    lp_add("Berkas", NULL, IC_FILES, 0, &APP_FILES);
    lp_add("Terminal", NULL, IC_TERMINAL, 0, &APP_TERMINAL);
    lp_add("Kode", NULL, IC_CODE, 0, &APP_EDITOR);
    lp_add("Monitor Aktivitas", NULL, IC_MONITOR, 0, &APP_MONITOR);
    lp_add("Pengaturan", NULL, IC_SETTINGS, 0, &APP_SETTINGS);
    lp_add("Pencarian", NULL, IC_SEARCH, 0, NULL);
    lp_add("Tentang Senja", NULL, IC_ABOUT, 0, &APP_ABOUT);
    int nfix = LP.nall;
    /* aplikasi grafis: Flatpak + /usr/share/applications */
    scan_ext_apps();
    for (int i = 0; i < nextapps; i++) {
        int dup = 0;
        for (int k = nfix; k < LP.nall; k++) if (!strcmp(LP.all[k].name, extapps[i].name)) dup = 1;
        if (!dup) lp_add(extapps[i].name, extapps[i].run, -2, 0, NULL);
    }
    /* program terminal interaktif yang terpasang (bawaan atau dari spk) */
    static const struct { const char *name, *cmd, *alt; } TT[] = {
        { "Python 3", "python3", NULL }, { "MicroPython", "python", "python3" }, { "Node.js", "node", NULL },
        { "Lua", "lua", NULL }, { "Vim", "vim", NULL }, { "vi", "vi", "vim" }, { "nano", "nano", NULL },
        { "htop", "htop", NULL }, { "tmux", "tmux", NULL }, { "Mixer Suara", "alsamixer", NULL },
        { "Wi-Fi", "senja-wifi menu", NULL },
    };
    for (int i = 0; i < COUNT(TT); i++) {
        char c[64];
        snprintf(c, sizeof c, "%s", TT[i].cmd);
        c[strcspn(c, " ")] = 0;
        if (in_path(c) && !(TT[i].alt && in_path(TT[i].alt))) lp_add(TT[i].name, TT[i].cmd, -2, 1, NULL);
    }
    /* VS Code versi terbuka: tawarkan pemasangan selama belum ada (entri Flatpak-nya muncul sendiri) */
    if (access("/var/lib/flatpak/app/com.vscodium.codium", F_OK) && in_path("senja-vscodium"))
        lp_add("VSCodium (pasang)", "senja-vscodium", -2, 1, NULL);
    qsort(LP.all + nfix, LP.nall - nfix, sizeof *LP.all, lp_cmp);
}

static void lp_filter(void)
{
    LP.nvis = 0;
    for (int i = 0; i < LP.nall && LP.nvis < COUNT(LP.vis); i++)
        if (ci_contains(LP.all[i].name, LP.in.text) || ci_contains(LP.all[i].run, LP.in.text)) LP.vis[LP.nvis++] = i;
    LP.page = 0;
    LP.sel = LP.in.text[0] && LP.nvis ? 0 : -1;
    LP.hover = -1;
}

/* batas bawah isi peluncur: di atas dock */
static int lp_bottom(void) { return SCR_H - SC(6) - dock_panel_h() - SC(8); }

/* tata letak kisi */
typedef struct { int cols, rows, cw, ch, x0, y0, icon; } LGrid;
static LGrid lp_grid(void)
{
    LGrid g;
    g.cw = SC(150);
    g.ch = SC(132);
    g.icon = SC(76);
    int top = SC(116), bottom = lp_bottom() - SC(64);
    g.cols = CLAMP((SCR_W - SC(120)) / g.cw, 3, 8);
    g.rows = CLAMP((bottom - top) / g.ch, 1, 6);
    g.x0 = (SCR_W - g.cols * g.cw) / 2;
    g.y0 = top + (bottom - top - g.rows * g.ch) / 2;
    return g;
}
static int lp_pages(void)
{
    LGrid g = lp_grid();
    int per = g.cols * g.rows;
    return MAX((LP.nvis + per - 1) / per, 1);
}
static Rect lp_cell(int k)        /* k: indeks dalam halaman */
{
    LGrid g = lp_grid();
    return (Rect){ g.x0 + (k % g.cols) * g.cw, g.y0 + (k / g.cols) * g.ch, g.cw, g.ch };
}
static int lp_at(int x, int y)    /* indeks dalam LP.vis, atau -1 */
{
    LGrid g = lp_grid();
    int per = g.cols * g.rows;
    for (int k = 0; k < per; k++) {
        int i = LP.page * per + k;
        if (i >= LP.nvis) break;
        Rect c = lp_cell(k);
        Rect hit = { c.x + SC(16), c.y, c.w - SC(32), c.h - SC(8) };
        if (rect_has(hit, x, y)) return i;
    }
    return -1;
}
static Rect lp_dot(int p)
{
    int n = lp_pages(), sp = SC(20);
    return (Rect){ SCR_W / 2 - n * sp / 2 + p * sp, lp_bottom() - SC(54), sp, SC(20) };
}

void wm_launchpad(void)
{
    wm_damage((Rect){ 0, 0, SCR_W, SCR_H });
    if (LP.open) { LP.open = 0; ov_target(&ov_slot_lp, OV_OWNER_LP, 0); return; }
    menu_close();
    if (SP.open) wm_spotlight();
    SW.on = 0;
    lp_scan();
    inputbar_start(&LP.in, 0, "", "");
    lp_filter();
    LP.open = 1;
    ov_target(&ov_slot_lp, OV_OWNER_LP, 1);
}

static void lp_run(int i)
{
    if (i < 0 || i >= LP.nvis) return;
    LApp a = LP.all[LP.vis[i]];
    wm_launchpad();
    if (a.app) app_activate(a.app);
    else if (a.icon == IC_SEARCH) wm_spotlight();
    else if (a.term) terminal_open(getenv("HOME"), a.run);
    else spawn_detached(a.run);
}

static void lp_set_page(int p)
{
    p = CLAMP(p, 0, lp_pages() - 1);
    if (p == LP.page) return;
    LP.page = p;
    LP.hover = -1;
    wm_damage((Rect){ 0, 0, SCR_W, SCR_H });
}

static void draw_launchpad(void)
{
    double f = ov_frac(&ov_slot_lp, OV_OWNER_LP, LP.open);
    if (f <= 0.001) return;
    fill_rect(&scene, 0, 0, SCR_W, SCR_H, ov_al(ARGB(185, 14, 12, 24), f));
    /* kotak cari */
    int sw = SC(280), sh = SC(34), sx = (SCR_W - sw) / 2, sy = SC(48);
    fill_rrect(&scene, sx, sy, sw, sh, SC(9), ov_al(ARGB(45, 255, 255, 255), f));
    stroke_rrect(&scene, sx, sy, sw, sh, SC(9), ov_al(ARGB(60, 255, 255, 255), f));
    u32 dim = ov_al(ARGB(160, 255, 255, 255), f);
    stroke_circle(&scene, sx + SC(19), sy + sh / 2 - SC(1), SC(5.5f), SC(1.6f), dim);
    draw_line(&scene, sx + SC(23), sy + sh / 2 + SC(3), sx + SC(27), sy + sh / 2 + SC(7), SC(1.8f), dim);
    int tx = sx + SC(36);
    if (!LP.in.text[0]) text_draw_mid(&scene, FONT_UI, SC(15), tx, sy, sh, "Cari aplikasi", dim);
    text_draw_mid(&scene, FONT_UI, SC(15), tx, sy, sh, LP.in.text, ov_al(HEX(0xFFFFFF), f));
    int cx = tx + text_width_n(FONT_UI, SC(15), LP.in.text, LP.in.cur);
    fill_rect(&scene, cx + 1, sy + SC(8), SC(2), sh - SC(16), ov_al(HEX(0xFFFFFF), f));

    LGrid g = lp_grid();
    int per = g.cols * g.rows;
    if (!LP.nvis)
        text_draw_center(&scene, FONT_UI, SC(16), (Rect){ 0, g.y0, SCR_W, SC(60) }, "Tidak ada aplikasi yang cocok", dim);
    for (int k = 0; k < per; k++) {
        int i = LP.page * per + k;
        if (i >= LP.nvis) break;
        LApp *a = &LP.all[LP.vis[i]];
        Rect c = lp_cell(k);
        if (i == LP.sel || i == LP.hover)
            fill_rrect(&scene, c.x + SC(14), c.y - SC(6), c.w - SC(28), c.h - SC(4), SC(14),
                       ov_al(i == LP.sel ? ARGB(70, 255, 255, 255) : ARGB(36, 255, 255, 255), f));
        int ix = c.x + (c.w - g.icon) / 2, iy = c.y + SC(4);
        int isz = ov_icon_sz(g.icon, f), ioff = (g.icon - isz) / 2;
        if (a->icon >= 0) draw_icon(&scene, a->icon, ix + ioff, iy + ioff, isz);
        else draw_letter_icon(&scene, a->name, ix + ioff, iy + ioff, isz);
        if (a->term) {                  /* lencana: program terminal */
            int b = g.icon * 2 / 5, bx = ix + ioff + isz - b + SC(4), by = iy + ioff + isz - b + SC(4);
            fill_rrect(&scene, bx, by, b, b, b / 4, ov_al(HEX(0x1B1B21), f));
            stroke_rrect(&scene, bx, by, b, b, b / 4, ov_al(ARGB(90, 255, 255, 255), f));
            text_draw_center(&scene, FONT_MONO_BOLD, b * 2 / 5, (Rect){ bx, by, b, b }, ">_", ov_al(HEX(0x7CF29A), f));
        }
        int nw = text_width(FONT_UI, SC(13), a->name), maxw = c.w - SC(16);
        int nx = c.x + (c.w - MIN(nw, maxw)) / 2;
        text_draw_fit(&scene, FONT_UI, SC(13), nx, iy + g.icon + SC(8), SC(20), maxw, a->name, ov_al(HEX(0xFFFFFF), f));
    }
    int np = lp_pages();
    if (np > 1)
        for (int p = 0; p < np; p++) {
            Rect d = lp_dot(p);
            fill_circle(&scene, d.x + d.w / 2.f, d.y + d.h / 2.f, SC(3.5f), ov_al(p == LP.page ? HEX(0xFFFFFF) : ARGB(90, 255, 255, 255), f));
        }
    text_draw_center(&scene, FONT_UI, SC(12), (Rect){ 0, lp_bottom() - SC(26), SCR_W, SC(24) },
                     "Tambah aplikasi:  flatpak install flathub NAMA   \xC2\xB7   spk install NAMA", ov_al(ARGB(120, 255, 255, 255), f));
}

static void lp_key(Event *e)
{
    LGrid g = lp_grid();
    int per = g.cols * g.rows, n = LP.nvis;
    if (e->key == KEY_ESC) {
        if (LP.in.text[0]) { LP.in.text[0] = 0; LP.in.cur = 0; lp_filter(); wm_damage((Rect){ 0, 0, SCR_W, SCR_H }); }
        else wm_launchpad();
        return;
    }
    if (e->key == KEY_ENTER || e->key == KEY_KPENTER) { lp_run(LP.sel >= 0 ? LP.sel : 0); return; }
    if (e->key == KEY_PAGEDOWN) { lp_set_page(LP.page + 1); return; }
    if (e->key == KEY_PAGEUP) { lp_set_page(LP.page - 1); return; }
    int nav = e->key == KEY_LEFT || e->key == KEY_RIGHT || e->key == KEY_UP || e->key == KEY_DOWN;
    if (nav && n) {
        int s = LP.sel < 0 ? LP.page * per - 1 + (e->key == KEY_LEFT || e->key == KEY_UP ? 1 : 0) : LP.sel;
        if (e->key == KEY_RIGHT) s++;
        else if (e->key == KEY_LEFT) s--;
        else if (e->key == KEY_DOWN) s += g.cols;
        else s -= g.cols;
        LP.sel = CLAMP(s, 0, n - 1);
        LP.page = LP.sel / per;
        wm_damage((Rect){ 0, 0, SCR_W, SCR_H });
        return;
    }
    inputbar_key(&LP.in, e);
    lp_filter();
    wm_damage((Rect){ 0, 0, SCR_W, SCR_H });
}

static void lp_down(Event *e)
{
    int di = dock_hit(e->x, e->y);
    if (di >= 0) {                      /* klik di dock: tutup peluncur, lalu jalankan ikon dock */
        if (slots[di].def.kind != DK_LAUNCH) wm_launchpad();
        dock_click(di);
        return;
    }
    int i = lp_at(e->x, e->y);
    if (i >= 0) { lp_run(i); return; }
    int np = lp_pages();
    for (int p = 0; p < np && np > 1; p++)
        if (rect_has(rect_inflate(lp_dot(p), SC(4)), e->x, e->y)) { lp_set_page(p); return; }
    int sw = SC(280), sx = (SCR_W - sw) / 2;
    if (rect_has((Rect){ sx, SC(48), sw, SC(34) }, e->x, e->y)) return;
    wm_launchpad();                     /* klik di area kosong: tutup */
}

static void lp_motion(Event *e)
{
    int h = lp_at(e->x, e->y);
    if (h != LP.hover) { LP.hover = h; wm_damage((Rect){ 0, 0, SCR_W, SCR_H }); }
}

static void lp_scroll(Event *e)
{
    long t = now_ms();
    if (t - LP.scroll_t < 300) return;          /* touchpad: satu halaman per gerakan */
    int d = e->dy ? -e->dy : e->dx;
    if (!d) return;
    LP.scroll_t = t;
    lp_set_page(LP.page + (d > 0 ? 1 : -1));
}


static Window *switch_list(int i)
{
    int k = 0;
    for (int j = nwin - 1; j >= 0; j--) {
        if (wins[j]->closing || wins[j]->popup) continue;
        if (k++ == i) return wins[j];
    }
    return NULL;
}

static int switch_count(void)
{
    int n = 0;
    for (int i = 0; i < nwin; i++) if (!wins[i]->closing && !wins[i]->popup) n++;
    return n;
}

static Rect switch_box(void)
{
    int n = switch_count(), cell = SC(110);
    int w = MAX(n * cell + SC(24), SC(200)), h = SC(150);
    return (Rect){ (SCR_W - w) / 2, (SCR_H - h) / 2, w, h };
}

static int icon_of(const AppClass *a)
{
    return a == &APP_TERMINAL ? IC_TERMINAL : a == &APP_EDITOR ? IC_CODE : a == &APP_FILES ? IC_FILES
         : a == &APP_MONITOR ? IC_MONITOR : a == &APP_SETTINGS ? IC_SETTINGS : IC_ABOUT;
}

static void draw_switcher(void)
{
    double f = ov_frac(&ov_slot_sw, OV_OWNER_SW, SW.on);
    if (f <= 0.001) return;
    Rect b = switch_box();
    Rect db = ov_scale(b, f, .5f, .5f);   /* jangkar tengah */
    Rect saveclip = gfx_get_clip();
    draw_shadow(&scene, db.x, db.y, db.w, db.h, SC(18), SC(30), ov_ai(90, f));
    fill_rrect(&scene, db.x, db.y, db.w, db.h, SC(18), ov_al(T.dark ? ARGB(230, 40, 40, 44) : ARGB(225, 240, 240, 244), f));
    if (f < 1.0) gfx_clip(rect_isect(saveclip, db));
    int n = switch_count(), cell = SC(110);
    int isz = ov_icon_sz(SC(72), f);
    int x = b.x + (b.w - n * cell) / 2;
    for (int i = 0; i < n; i++) {
        Window *w = switch_list(i);
        int cx = x + i * cell;
        if (i == SW.sel) fill_rrect(&scene, cx + SC(8), b.y + SC(14), cell - SC(16), cell - SC(10), SC(12), ov_al(T.dark ? ARGB(70, 255, 255, 255) : ARGB(40, 0, 0, 0), f));
        if (w->app->raw_key) draw_letter_icon(&scene, win_appname(w), cx + (cell - SC(72)) / 2 + (SC(72) - isz) / 2, b.y + SC(24) + (SC(72) - isz) / 2, isz);
        else draw_icon(&scene, icon_of(w->app), cx + (cell - SC(72)) / 2 + (SC(72) - isz) / 2, b.y + SC(24) + (SC(72) - isz) / 2, isz);
        if (i == SW.sel)
            text_draw_fit(&scene, FONT_UI, SC(12), cx + SC(6), b.y + SC(116), SC(20), cell - SC(12), w->title, ov_al(T.text, f));
    }
    gfx_clip(saveclip);
}

/* ------------------------------------------------------------ kursor */
static const char *CUR_ARROW_BM[] = {
    "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ", "X....X      ",
    "X.....X     ", "X......X    ", "X.......X   ", "X........X  ", "X.........X ", "X......XXXXX",
    "X...X..X    ", "X..XX..X    ", "X.X  X..X   ", "XX   X..X   ", "X     X..X  ", "      X..X  ", "       XX   ",
};
static const char *CUR_TEXT_BM[] = {
    "XXX.XXX", " XX.XX ", "   X   ", "   X   ", "   X   ", "   X   ", "   X   ", "   X   ",
    "   X   ", "   X   ", "   X   ", "   X   ", "   X   ", " XX.XX ", "XXX.XXX",
};
static const char *CUR_HAND_BM[] = {
    "    XX      ", "   X..X     ", "   X..X     ", "   X..X     ", "   X..XXX   ", "   X..X..XX ",
    "XX X..X..X.X", "X..X.......X", "X...X......X", " X.........X", "  X........X", "  X.......X ",
    "   X......X ", "   X.....X  ", "    XXXXXX  ",
};

static Rect cursor_rect(void)
{
    Rect r = { cur_x - SC(8), cur_y - SC(8), SC(24), SC(28) }, c;
    if (wl_cursor(&c)) r = rect_union(r, c);
    return r;
}

/* kursor bawaan berbentuk shape dengan titik panas di (x,y) */
static void draw_cursor_shape(Surface *s, int shape, int x0, int y0)
{
    const char **bm = CUR_ARROW_BM;
    int n = COUNT(CUR_ARROW_BM), ox = 0, oy = 0;
    if (shape == CUR_TEXT) { bm = CUR_TEXT_BM; n = COUNT(CUR_TEXT_BM); ox = 3; oy = 7; }
    else if (shape == CUR_HAND) { bm = CUR_HAND_BM; n = COUNT(CUR_HAND_BM); ox = 5; oy = 0; }
    if (shape == CUR_RESIZE) {
        float x = x0, y = y0, d = SC(7);
        for (int pass = 0; pass < 2; pass++) {
            u32 c = pass ? HEX(0x000000) : HEX(0xFFFFFF);
            float wd = pass ? SC(1.4f) : SC(3.4f);
            draw_line(s, x - d, y - d, x + d, y + d, wd, c);
            draw_line(s, x - d, y - d, x - d + SC(4), y - d, wd, c);
            draw_line(s, x - d, y - d, x - d, y - d + SC(4), wd, c);
            draw_line(s, x + d, y + d, x + d - SC(4), y + d, wd, c);
            draw_line(s, x + d, y + d, x + d, y + d - SC(4), wd, c);
        }
        return;
    }
    for (int y = 0; y < n; y++)
        for (int x = 0; bm[y][x]; x++) {
            char ch = bm[y][x];
            if (ch == ' ') continue;
            u32 c = (ch == 'X') ? (shape == CUR_TEXT ? HEX(0x000000) : HEX(0xFFFFFF)) : (shape == CUR_TEXT ? HEX(0xFFFFFF) : HEX(0x000000));
            fill_rect(s, x0 + (x - ox) * S, y0 + (y - oy) * S, S, S, c);
        }
}

/* Kursor hardware: dipakai bila kartu grafis punya cursor plane dan kursor bukan milik
 * aplikasi Wayland. Gerakan mouse lalu tidak menggambar ulang layar sama sekali. */
static int hw_cur, hw_shape = -1, hw_off = -1;    /* hw_off: SDE_SWCURSOR=1 atau tidak didukung */

/* gambar kursor ke ARGB premultiplied: digambar di atas hitam dan di atas putih,
 * selisihnya memberi alpha (anti-aliasing draw_line ikut terbawa) */
static int hw_cursor_upload(int shape)
{
    int w = SC(24), h = SC(28), hx = SC(8), hy = SC(8);
    Surface b = { 0 }, wt = { 0 };
    if (surf_alloc(&b, w, h) || surf_alloc(&wt, w, h)) { surf_free(&b); surf_free(&wt); return -1; }
    for (int i = 0; i < w * h; i++) { b.px[i] = HEX(0x000000); wt.px[i] = HEX(0xFFFFFF); }
    Rect clip = gfx_get_clip();
    gfx_noclip(&b);
    draw_cursor_shape(&b, shape, hx, hy);
    draw_cursor_shape(&wt, shape, hx, hy);
    gfx_clip(clip);
    for (int i = 0; i < w * h; i++) {
        u32 k = b.px[i], l = wt.px[i];
        int d = MAX(MAX((int)((l >> 16) & 255) - (int)((k >> 16) & 255), (int)((l >> 8) & 255) - (int)((k >> 8) & 255)),
                    (int)(l & 255) - (int)(k & 255));
        int a = 255 - CLAMP(d, 0, 255);
        b.px[i] = ((u32)a << 24) | (k & 0xFFFFFF);
    }
    int r = fb_cursor_set(b.px, w, h, hx, hy, cur_x, cur_y);
    surf_free(&b); surf_free(&wt);
    return r;
}

/* pilih kursor hardware/software sesuai keadaan sekarang; dipanggil sebelum tiap frame */
static void sync_cursor(void)
{
    Rect wc;
    if (hw_off < 0) hw_off = getenv("SDE_SWCURSOR") != NULL;
    int want = !headless && !hw_off && !wl_cursor(&wc);
    if (want && hw_shape != cur_shape) {
        if (hw_cursor_upload(cur_shape)) { want = 0; hw_shape = -1; hw_off = 1; }
        else hw_shape = cur_shape;
    }
    if (want == hw_cur) return;
    if (!want) { fb_cursor_hide(); hw_shape = -1; }
    hw_cur = want;
    wm_damage(cursor_rect());           /* kursor software muncul/hilang dari scene */
}

static void draw_cursor(void)
{
    Rect wc;
    if (hw_cur) return;
    if (wl_cursor(&wc)) { wl_draw_cursor(&scene, cur_x, cur_y); return; }   /* kursor dari aplikasi Wayland */
    draw_cursor_shape(&scene, cur_shape, cur_x, cur_y);
}

/* ------------------------------------------------------------ gambar jendela */
static int light_hover_win = -1;

static void win_shadow(int x, int y, int w, int h, int r, int active, int alpha)
{
    draw_shadow_off(&scene, x, y, w, h, r, active ? SC(30) : SC(20), (active ? 85 : 50) * alpha / 255, SC(8));
    draw_shadow(&scene, x, y, w, h, r, SC(3), 40 * alpha / 255);
}

static void draw_window_ex(Window *w, int active, int shadow)
{
    Rect fr = frame_rect(w);
    if (rect_empty(rect_isect(shadow_rect(w), gfx_get_clip()))) return;
    if (w->bare && w->app->paint) { w->app->paint(w, &scene); return; }   /* dekorasi milik klien */
    if (shadow) win_shadow(w->x, w->y, w->w, w->h, WIN_R, active, 255);
    u32 tb = w->tb_color ? w->tb_color : (active ? T.tb : T.tb_inactive);
    fill_rrect(&scene, fr.x, fr.y, fr.w, fr.h, WIN_R, tb);
    if (w->surf.px) blit_rounded(&scene, w->x, w->y + TB_H, &w->surf, 0, WIN_R);   /* px NULL bila alokasi gagal */
    fill_rect(&scene, w->x, w->y + TB_H - 1, w->w, 1, w->tb_dark || T.dark ? ARGB(90, 0, 0, 0) : ARGB(28, 0, 0, 0));
    stroke_rrect(&scene, fr.x, fr.y, fr.w, fr.h, WIN_R, T.border);
    if (T.dark) stroke_rrect(&scene, fr.x + 1, fr.y + 1, fr.w - 2, fr.h - 2, WIN_R - 1, ARGB(22, 255, 255, 255));

    /* lampu jendela: tutup, minimalkan, perbesar */
    static const u32 cols[3] = { 0xFF5F57, 0xFEBC2E, 0x28C840 };
    int hover = light_hover_win == w->id;
    for (int i = 0; i < 3; i++) {
        float cx = w->x + SC(20) + i * SC(20), cy = w->y + TB_H / 2.f;
        u32 c = (active || hover) ? HEX(cols[i]) : (T.dark || w->tb_dark ? HEX(0x4A4A4E) : HEX(0xD3D3D6));
        fill_circle(&scene, cx, cy, SC(6.2f), c);
        stroke_circle(&scene, cx, cy, SC(6.0f), 1, ARGB(40, 0, 0, 0));
        if (hover) {
            u32 g = ARGB(170, 60, 0, 0);
            float d = SC(2.6f);
            if (i == 0) { draw_line(&scene, cx - d, cy - d, cx + d, cy + d, SC(1.3f), g); draw_line(&scene, cx - d, cy + d, cx + d, cy - d, SC(1.3f), g); }
            if (i == 1) draw_line(&scene, cx - SC(3.4f), cy, cx + SC(3.4f), cy, SC(1.4f), ARGB(170, 90, 50, 0));
            if (i == 2) { draw_line(&scene, cx - SC(3.4f), cy, cx + SC(3.4f), cy, SC(1.4f), ARGB(170, 0, 70, 0)); draw_line(&scene, cx, cy - SC(3.4f), cx, cy + SC(3.4f), SC(1.4f), ARGB(170, 0, 70, 0)); }
        }
    }
    u32 tc = w->tb_dark ? HEX(0xF2F2F7) : T.text;
    if (!active) tc = ALPHA(tc, 120);
    int tw = text_width(FONT_UI_BOLD, SC(13), w->title);
    int maxw = w->w - SC(150);
    int tx = w->x + (w->w - MIN(tw, maxw)) / 2;
    if (maxw > SC(30)) text_draw_fit(&scene, FONT_UI_BOLD, SC(13), MAX(tx, w->x + SC(80)), w->y, TB_H, maxw, w->title, tc);
}

static void draw_window(Window *w, int active) { draw_window_ex(w, active, 1); }

/* ------------------------------------------------------------ animasi jendela
 * Buka/tutup: membesar/mengecil sedikit sambil memudar. Minimalkan/pulihkan: terbang
 * ke/dari ikonnya di dock. Yang dianimasikan adalah gambar jendela (bingkai + isi) yang
 * diambil sekali; jendela aslinya disembunyikan sampai animasi selesai (buka/pulihkan)
 * atau sudah ditutup (tutup), jadi aplikasi tidak menunggu. SDE_NOANIM=1 mematikannya.
 * Semua penerbangan berjalan sebagai slot AM_WINDOW pada registry spring di bawah
 * (senja_anim_*); slot generik lain (dock/overlay/widget) memakai registry yang sama. */
/* Registry spring: slot generik (dock/overlay/widget) berumur panjang dan
 * dipertahankan setelah selesai agar bisa di-retarget; slot penerbangan
 * jendela (is_flight) dilepas begitu selesai. */
#define SENJA_ANIM_MAX 128
#define SENJA_ANIM_FLIGHT_MAX 8
#define SENJA_SPRING_DT_MS 10
#define SENJA_SPRING_FAILSAFE_MS 2000
#define SENJA_SPRING_NAXES 5

typedef struct {
    int in_use;
    AnimKind kind;
    int owner_id, sub_id;
    void *owner_ptr;
    SenjaSpring spr[SENJA_SPRING_NAXES];
    long t_start;           /* saat slot mulai bergerak (batas failsafe) */
    int is_flight;          /* spr = x,y,w,h,alpha dari snapshot jendela */
    int win_kind;           /* AN_* */
    Window *win;            /* hanya dibandingkan: jendela CLOSE bisa sudah di-reap */
    int win_id;
    Surface img;            /* snapshot penerbangan */
    Rect last;              /* daerah yang digambar frame lalu (termasuk bayangan) */
    int bare;
    int shadow_active;
} AnimSlot;

static AnimSlot anim_slots[SENJA_ANIM_MAX];

int senja_anim_off(void)
{
    static int cached = -1;
    if (cached < 0) cached = getenv("SDE_NOANIM") != NULL;
    return cached || headless;
}

int senja_anim_axes(AnimKind kind)
{
    return kind == AM_WINDOW ? 5 : kind == AM_DOCK || kind == AM_OVERLAY || kind == AM_WIDGET ? 1 : 0;
}

static int anim_slot_valid(int slot) { return slot >= 0 && slot < SENJA_ANIM_MAX && anim_slots[slot].in_use; }

static void anim_eps(const AnimSlot *s, int axis, double *eps, double *veps)
{
    if (s->kind == AM_WINDOW && axis < 4) { *eps = 0.5; *veps = 10.0; }
    else { *eps = 0.001; *veps = 0.02; }
}

static int spring_done(const AnimSlot *s, int axis)
{
    double eps, veps;
    anim_eps(s, axis, &eps, &veps);
    return fabs(s->spr[axis].pos - s->spr[axis].anchor) <= eps && fabs(s->spr[axis].vel) <= veps;
}

static int anim_slot_settled(const AnimSlot *s)
{
    int n = senja_anim_axes(s->kind);
    for (int i = 0; i < n; i++) if (!spring_done(s, i)) return 0;
    return 1;
}

static void spring_snap(SenjaSpring *sp) { sp->pos = sp->anchor; sp->vel = 0; sp->running = 0; }

static void anim_slot_drop(AnimSlot *s)
{
    if (s->is_flight) surf_free(&s->img);
    memset(s, 0, sizeof *s);
}

void senja_anim_init(void)
{
    for (int i = 0; i < SENJA_ANIM_MAX; i++) anim_slot_drop(&anim_slots[i]);
}

int senja_anim_reg(AnimKind kind, int owner_id, int sub_id, void *owner_ptr)
{
    if (senja_anim_axes(kind) <= 0) return -1;
    for (int i = 0; i < SENJA_ANIM_MAX; i++) {
        AnimSlot *s = &anim_slots[i];
        if (s->in_use && s->kind == kind && s->owner_id == owner_id && s->sub_id == sub_id) {
            s->owner_ptr = owner_ptr;       /* slot yang sama: springnya diteruskan */
            return i;
        }
    }
    for (int i = 0; i < SENJA_ANIM_MAX; i++) {
        AnimSlot *s = &anim_slots[i];
        if (s->in_use) continue;
        memset(s, 0, sizeof *s);
        s->in_use = 1;
        s->kind = kind;
        s->owner_id = owner_id;
        s->sub_id = sub_id;
        s->owner_ptr = owner_ptr;
        s->t_start = now_ms();
        for (int a = 0; a < senja_anim_axes(kind); a++) {
            s->spr[a].sc = 600;             /* bawaan: wn ~24,5 rad/s, hampir kritis */
            s->spr[a].damp = 47;
            s->spr[a].t0 = now_ms();
        }
        return i;
    }
    return -1;                              /* penuh: pemakai harus selesai seketika */
}

static void anim_slot_kicked(AnimSlot *s, int was_settled)
{
    if (was_settled && !anim_slot_settled(s)) s->t_start = now_ms();
}

void senja_anim_set_target(int slot, int axis, double target)
{
    if (!anim_slot_valid(slot) || axis < 0 || axis >= senja_anim_axes(anim_slots[slot].kind)) return;
    AnimSlot *s = &anim_slots[slot];
    SenjaSpring *sp = &s->spr[axis];
    int was = anim_slot_settled(s);
    sp->anchor = target;
    if (senja_anim_off()) { spring_snap(sp); sp->t0 = now_ms(); return; }
    if (!sp->running) sp->t0 = now_ms();    /* sedang bergerak: jam integrasi & momentum tak direset */
    if (spring_done(s, axis)) spring_snap(sp); else sp->running = 1;
    anim_slot_kicked(s, was);
}

void senja_anim_set_display(int slot, int axis, double display)
{
    if (!anim_slot_valid(slot) || axis < 0 || axis >= senja_anim_axes(anim_slots[slot].kind)) return;
    AnimSlot *s = &anim_slots[slot];
    SenjaSpring *sp = &s->spr[axis];
    int was = anim_slot_settled(s);
    sp->pos = display;
    sp->vel = 0;
    sp->t0 = now_ms();
    if (senja_anim_off()) { spring_snap(sp); return; }   /* tampilan selalu = target */
    if (spring_done(s, axis)) spring_snap(sp); else sp->running = 1;
    anim_slot_kicked(s, was);
}

double senja_anim_get(int slot, int axis)
{
    if (!anim_slot_valid(slot) || axis < 0 || axis >= senja_anim_axes(anim_slots[slot].kind)) return 0;
    return anim_slots[slot].spr[axis].pos;
}

int senja_anim_settled(int slot)
{
    if (!anim_slot_valid(slot)) return 1;
    return anim_slot_settled(&anim_slots[slot]);
}

static Rect anim_area(Rect r) { return (Rect){ r.x - SC(32), r.y - SC(24), r.w + SC(64), r.h + SC(64) }; }

static Rect rect_scale_c(Rect r, float k)
{
    int w = (int)lroundf(r.w * k), h = (int)lroundf(r.h * k);
    return (Rect){ r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h };
}

static Rect flight_rect(const AnimSlot *s)
{
    return (Rect){ (int)lround(s->spr[0].pos), (int)lround(s->spr[1].pos),
                   MAX((int)lround(s->spr[2].pos), 0), MAX((int)lround(s->spr[3].pos), 0) };
}

static int flight_alpha(const AnimSlot *s) { return (int)(CLAMP(s->spr[4].pos, 0.0, 1.0) * 255); }

static Window *anim_owner_window(const AnimSlot *s)
{
    for (int i = 0; i < nwin; i++) if (wins[i]->id == s->owner_id) return wins[i];
    return NULL;
}

static Rect anim_slot_damage_rect(const AnimSlot *s)
{
    switch (s->kind) {
    case AM_WINDOW:
        if (s->is_flight) return rect_union(anim_area(flight_rect(s)), s->last);
        { Window *w = anim_owner_window(s); return w ? shadow_rect(w) : (Rect){ 0, 0, SCR_W, SCR_H }; }
    case AM_DOCK:
        return dock_zone();
    case AM_WIDGET: {
        Window *w = anim_owner_window(s);
        return w ? shadow_rect(w) : (Rect){ 0, 0, SCR_W, SCR_H };
    }
    default:                                    /* overlay: seluruh layar */
        return (Rect){ 0, 0, SCR_W, SCR_H };
    }
}

void senja_anim_damage(int slot)
{
    if (!anim_slot_valid(slot)) return;
    wm_damage(anim_slot_damage_rect(&anim_slots[slot]));
}

void senja_anim_frame_pending(int *any)
{
    if (!any) return;
    *any = 0;
    for (int i = 0; i < SENJA_ANIM_MAX; i++)
        if (anim_slots[i].in_use && !anim_slot_settled(&anim_slots[i])) { *any = 1; return; }
}

static int anim_hides(const Window *w)
{
    for (int i = 0; i < SENJA_ANIM_MAX; i++) {
        const AnimSlot *s = &anim_slots[i];
        if (s->in_use && s->is_flight && s->win == w && s->win_id == w->id &&
            (s->win_kind == AN_OPEN || s->win_kind == AN_RESTORE)) return 1;
    }
    return 0;
}

/* gambar jendela utuh (tanpa bayangan) ke surface sebesar bingkainya */
static int win_snapshot(Window *w, Surface *img)
{
    if (w->bare && !w->app->paint && !w->surf.px) return -1;   /* tak ada sumber gambar */
    if (surf_alloc(img, w->w, w->h)) return -1;
    if (w->dirty && w->app->draw && w->surf.px) { gfx_noclip(&w->surf); w->app->draw(w); w->dirty = 0; }
    Surface save = scene;
    int sx = w->x, sy = w->y;
    scene = *img;
    w->x = 0; w->y = 0;
    gfx_noclip(&scene);
    if (!w->bare) fill_rect(&scene, 0, 0, img->w, img->h, T.dark ? HEX(0x2C2C2E) : HEX(0xECECEC));   /* bare: transparan, klien yang menggambar */
    draw_window_ex(w, 1, 0);
    *img = scene;
    scene = save;
    w->x = sx; w->y = sy;
    return 0;
}

static Rect dock_slot_of(Window *w);

static void anim_win(Window *w, int kind)
{
    if (senja_anim_off() || w->w <= 0 || w->h <= 0) return;
    if (w->anim_open) return;           /* belum pernah digambar (mis. gagal dibuka): datanya belum lengkap */
    int nflight = 0;
    for (int i = 0; i < SENJA_ANIM_MAX; i++) {          /* animasi lama jendela ini digantikan */
        AnimSlot *s = &anim_slots[i];
        if (!s->in_use || !s->is_flight) continue;
        if (s->win == w && s->win_id == w->id) { wm_damage(s->last); anim_slot_drop(s); }
        else nflight++;
    }
    if (nflight >= SENJA_ANIM_FLIGHT_MAX) return;
    Surface img;
    memset(&img, 0, sizeof img);
    if (win_snapshot(w, &img)) return;
    Rect fr = frame_rect(w), disp, targ;
    double da, ta, geo_sc, geo_damp, alp_sc, alp_damp;
    switch (kind) {
    case AN_OPEN:    disp = rect_scale_c(fr, .92f); targ = fr; da = 0; ta = 1;
                     geo_sc = 750; geo_damp = 50; alp_sc = 2200; alp_damp = 88; break;
    case AN_CLOSE:   disp = fr; targ = rect_scale_c(fr, .93f); da = 1; ta = 0;
                     geo_sc = 2000; geo_damp = 90; alp_sc = 2000; alp_damp = 90; break;
    case AN_MIN:     disp = fr; targ = dock_slot_of(w); da = 1; ta = .5;   /* sudah tercatat terminimalkan */
                     geo_sc = 850; geo_damp = 56; alp_sc = 900; alp_damp = 56; break;
    default:         disp = dock_slot_of(w); targ = fr; da = .5; ta = 1;   /* masih tercatat terminimalkan */
                     geo_sc = 850; geo_damp = 56; alp_sc = 900; alp_damp = 56; break;
    }
    if (rect_empty(disp) || rect_empty(targ)) { surf_free(&img); return; }
    int slot = senja_anim_reg(AM_WINDOW, w->id, kind, w);
    if (slot < 0) { surf_free(&img); return; }          /* registry penuh: selesai seketika, tanpa penerbangan */
    AnimSlot *s = &anim_slots[slot];
    s->is_flight = 1;
    s->win_kind = kind;
    s->win = w;
    s->win_id = w->id;
    s->img = img;
    s->bare = w->bare;
    s->shadow_active = 1;
    s->last = (Rect){ 0 };
    for (int a = 0; a < 4; a++) { s->spr[a].sc = geo_sc; s->spr[a].damp = geo_damp; }
    s->spr[4].sc = alp_sc;
    s->spr[4].damp = alp_damp;
    senja_anim_set_display(slot, 0, disp.x);
    senja_anim_set_display(slot, 1, disp.y);
    senja_anim_set_display(slot, 2, disp.w);
    senja_anim_set_display(slot, 3, disp.h);
    senja_anim_set_display(slot, 4, da);
    senja_anim_set_target(slot, 0, targ.x);
    senja_anim_set_target(slot, 1, targ.y);
    senja_anim_set_target(slot, 2, targ.w);
    senja_anim_set_target(slot, 3, targ.h);
    senja_anim_set_target(slot, 4, ta);
}

static double spring_accel(const SenjaSpring *sp, double pos, double vel)
{
    return sp->sc * (sp->anchor - pos) - sp->damp * vel;
}

/* satu langkah RK4 mass-spring-damper */
static void spring_step(SenjaSpring *sp, double dt)
{
    double p = sp->pos, v = sp->vel;
    double a1 = spring_accel(sp, p, v);
    double v2 = v + 0.5 * dt * a1, a2 = spring_accel(sp, p + 0.5 * dt * v, v2);
    double v3 = v + 0.5 * dt * a2, a3 = spring_accel(sp, p + 0.5 * dt * v2, v3);
    double v4 = v + dt * a3, a4 = spring_accel(sp, p + dt * v3, v4);
    sp->pos = p + dt * (v + 2 * v2 + 2 * v3 + v4) / 6;
    sp->vel = v + dt * (a1 + 2 * a2 + 2 * a3 + a4) / 6;
}

static void flight_finish(AnimSlot *s)
{
    int kind = s->win_kind;
    wm_damage(s->last);
    if (kind == AN_OPEN || kind == AN_RESTORE)
        for (int i = 0; i < nwin; i++)
            if (wins[i] == s->win && wins[i]->id == s->win_id) { wm_damage(shadow_rect(wins[i])); break; }
    anim_slot_drop(s);
}

/* sekali per frame, sebelum compose: majukan semua spring selangkah 10ms,
 * rusakkan daerah lama+baru tiap slot yang bergerak, selesaikan yang habis.
 * Slot yang sudah diam tidak dirusakkan (agar tak menggambar ulang terus). */
void senja_anim_tick(void)
{
    long now = now_ms();
    for (int i = 0; i < SENJA_ANIM_MAX; i++) {
        AnimSlot *s = &anim_slots[i];
        if (!s->in_use) continue;
        int n = senja_anim_axes(s->kind);
        if (senja_anim_off()) {
            for (int a = 0; a < n; a++) spring_snap(&s->spr[a]);
            if (s->is_flight) flight_finish(s);
            continue;
        }
        if (anim_slot_settled(s)) {
            if (s->is_flight) flight_finish(s);
            continue;
        }
        Rect oldr = anim_slot_damage_rect(s);
        if (now - s->t_start >= SENJA_SPRING_FAILSAFE_MS) {
            for (int a = 0; a < n; a++) spring_snap(&s->spr[a]);   /* tak ada slot yang bocor */
        } else {
            for (int a = 0; a < n; a++) {
                SenjaSpring *sp = &s->spr[a];
                if (!sp->running) continue;
                if (sp->sc <= 0) { spring_snap(sp); continue; }
                long dtms = now - sp->t0;
                if (dtms >= SENJA_SPRING_DT_MS) {
                    long steps;
                    if (dtms > 200 * SENJA_SPRING_DT_MS) { steps = 200; sp->t0 = now; }
                    else { steps = dtms / SENJA_SPRING_DT_MS; sp->t0 += steps * SENJA_SPRING_DT_MS; }
                    for (long k = 0; k < steps; k++) {
                        spring_step(sp, SENJA_SPRING_DT_MS / 1000.0);
                        if (spring_done(s, a)) break;
                    }
                }
                if (spring_done(s, a)) spring_snap(sp);
            }
        }
        wm_damage(oldr);
        wm_damage(anim_slot_damage_rect(s));
        if (s->is_flight) {
            s->last = anim_area(flight_rect(s));
            if (anim_slot_settled(s)) flight_finish(s);
        }
    }
}

static void draw_anims(void)
{
    for (int i = 0; i < SENJA_ANIM_MAX; i++) {
        const AnimSlot *s = &anim_slots[i];
        if (!s->in_use || !s->is_flight || !s->img.px) continue;
        Rect r = flight_rect(s);
        int al = flight_alpha(s);
        if (rect_empty(rect_isect(anim_area(r), gfx_get_clip())) || r.w < 2 || r.h < 2) continue;
        int rad = s->bare ? 0 : (int)lroundf(WIN_R * (float)r.w / MAX(s->img.w, 1));
        win_shadow(r.x, r.y, r.w, r.h, rad, s->shadow_active, al);
        blit_scaled_rr(&scene, r.x, r.y, r.w, r.h, &s->img, rad, al);
    }
}

static void compose(Rect d);

/* keadaan tampil lokal yang belum settle (amplop dock, tunggu tooltip,
 * tumbuh InputBar); slot registry sudah dicakup senja_anim_frame_pending */
static int anim_local_pending(void)
{
    if (senja_anim_off()) return 0;
    long now = now_ms();
    for (int i = 0; i < nslots; i++)
        if (slots[i].disp != (float)slots[i].env_to) return 1;
    if (dock_hover >= 0 && dock_hover < nslots && tip_label[0] && !tip_shown && now - tip_t0 < TIP_DELAY_MS) return 1;
    for (int i = 0; i < ib_ntab; i++)
        if (now - ib_tab[i].t0 < IB_OPEN_MS) return 1;   /* hanya waktu: tanpa deref InputBar */
    return 0;
}

/* sinkronkan target switcher (SW.on diubah di handle_key, di luar wilayah
 * ini) dan teruskan frame tooltip yang menunggu; senja_anim_tick() sendiri
 * dipanggil render() oleh pemilik registry */
static void anim_local_tick(void)
{
    if (SW.on != sw_prev_on) { ov_target(&ov_slot_sw, OV_OWNER_SW, SW.on); sw_prev_on = SW.on; }
    if (senja_anim_off()) return;
    if (dock_hover >= 0 && dock_hover < nslots && tip_label[0] && !tip_shown && now_ms() - tip_t0 < TIP_DELAY_MS)
        wm_damage(dock_zone());
}

/* ada yang perlu digambar? (kerusakan layar atau isi jendela kotor) */
static int frame_pending(void)
{
    int any = 0;
    senja_anim_frame_pending(&any);
    if (ndmg || any) return 1;
    for (int i = 0; i < nwin; i++) if (wins[i]->dirty && !wins[i]->closing) return 1;
    if (anim_local_pending()) return 1;
    return 0;
}

static void render(void)
{
    if (layout_pending) { layout_pending = 0; if (layout_on()) layout_apply(); }
    /* isi jendela yang kotor digambar ulang oleh aplikasinya */
    for (int i = 0; i < nwin; i++) {
        Window *w = wins[i];
        if (w->dirty && !w->closing) {
            gfx_noclip(&w->surf);
            if (w->app->draw && w->surf.px) w->app->draw(w);   /* px NULL: lewati sampai alokasi berhasil */
            w->dirty = 0;
            if (!w->minimized) wm_damage(frame_rect(w));
        }
        if (w->anim_open && !w->closing && !w->dirty) { w->anim_open = 0; if (!w->minimized) anim_win(w, AN_OPEN); }
    }
    senja_anim_tick();
    sync_cursor();
    Rect list[DMG_MAX];
    int nl = ndmg;
    memcpy(list, dmg, sizeof(Rect) * nl);
    ndmg = 0;
    for (int k = 0; k < nl; k++) compose(list[k]);
    if (nl && !headless) fb_frame_end();
    if (nl) wl_frame_done();
}

/* gambar ulang satu kotak layar: wallpaper, jendela, dock, menu, kursor */
static void compose(Rect d)
{
    anim_local_tick();
    gfx_clip(d);
    blit(&scene, d.x, d.y, &wall, d.x, d.y, d.w, d.h);
    draw_wall_fade();   /* wallpaper crossfade (settled: no-op) */
    Window *f = wm_focused(), *fo = f;
    while (fo && fo->owner) fo = fo->owner;
    for (int i = 0; i < nwin; i++)
        if (!wins[i]->minimized && !wins[i]->closing && !wins[i]->popup && !anim_hides(wins[i]))
            draw_window(wins[i], wins[i] == f || wins[i] == fo);
    draw_launchpad();                   /* di bawah dock: dock tetap terlihat dan bisa diklik */
    draw_dock();
    draw_anims();                       /* di atas dock: jendela terbang ke/dari ikonnya */
    draw_menubar();
    for (int i = 0; i < nwin; i++)
        if (!wins[i]->minimized && !wins[i]->closing && wins[i]->popup && !anim_hides(wins[i])) draw_window(wins[i], 1);
    draw_menu();
    draw_switcher();
    draw_spotlight();
    draw_osd();
    draw_cursor();
    if (!headless) fb_present(&scene, d);
}

/* ------------------------------------------------------------ aksi */
static void do_action(int act)
{
    Window *f = wm_focused();
    if (act >= 1000) { if (f && f->app->action) f->app->action(f, act); return; }
    if (act >= ACT_WIN_BASE) { int i = act - ACT_WIN_BASE; if (i < nwin) wm_focus(wins[i]); return; }
    switch (act) {
    case ACT_ABOUT: about_open(); break;
    case ACT_SETTINGS: app_activate(&APP_SETTINGS); break;
    case ACT_MONITOR: app_activate(&APP_MONITOR); break;
    case ACT_SPOTLIGHT: wm_spotlight(); break;
    case ACT_LAUNCHPAD: wm_launchpad(); break;
    case ACT_UPDATE: terminal_open(getenv("HOME"), "senja-update menu"); break;
    case ACT_INSTALL: terminal_open(getenv("HOME"), "senja-install menu"); break;
    case ACT_NEW_TERM: terminal_open(getenv("HOME"), NULL); break;
    case ACT_NEW_EDITOR: editor_open(NULL); break;
    case ACT_NEW_FILES: files_open(getenv("HOME")); break;
    case ACT_HELP: editor_open("/usr/share/senja/PANDUAN.txt"); break;
    case ACT_CLOSE_WIN: if (f) wm_close(f, 0); break;
    case ACT_MINIMIZE: if (f) minimize(f); break;
    case ACT_ZOOM: if (f) zoom(f); break;
    case ACT_QUIT_APP:
        if (f) {
            const AppClass *a = f->app;
            char nm[48];
            snprintf(nm, sizeof nm, "%s", win_appname(f));
            for (int i = nwin - 1; i >= 0; i--)
                if (i < nwin && wins[i]->app == a && !strcmp(win_appname(wins[i]), nm)) wm_close(wins[i], 0);
        }
        break;
    case ACT_LOGOUT: wm_quit(); break;
    case ACT_REBOOT: sync(); spawn_detached("reboot"); break;
    case ACT_REBOOT_WIN:
        /* hanya boot berikutnya (BootNext); urutan boot biasa tidak berubah */
        if (system("senja-efiboot next windows >/dev/null 2>&1") == 0) { sync(); spawn_detached("reboot"); }
        else terminal_open(getenv("HOME"), "senja-efiboot next windows; echo; printf 'Gagal memilih Windows "
                                           "untuk boot berikutnya. Tekan Enter. '; read _");
        break;
    case ACT_POWEROFF: sync(); spawn_detached("poweroff"); break;
    }
}

void wm_quit(void) { running = 0; }

void open_path(const char *path)
{
    struct stat st;
    if (stat(path, &st)) return;
    if (S_ISDIR(st.st_mode)) { files_open(path); return; }
    if (!S_ISREG(st.st_mode)) return;
    /* ELF yang bisa dieksekusi -> jalankan di terminal */
    FILE *f = fopen(path, "rb");
    char magic[4] = { 0 };
    if (f) { if (fread(magic, 1, 4, f) != 4) magic[0] = 0; fclose(f); }
    if (!memcmp(magic, "\x7f" "ELF", 4) && (st.st_mode & 0111)) {
        char dir[512], cmd[1100];
        snprintf(dir, sizeof dir, "%s", path);
        char *sl = strrchr(dir, '/');
        if (sl) *sl = 0;
        snprintf(cmd, sizeof cmd, "'%s'", path);
        terminal_open(dir[0] ? dir : "/", cmd);
        return;
    }
    editor_open(path);
}

/* ------------------------------------------------------------ input */
static long last_click_t;
static int last_click_x, last_click_y, click_count;

void wm_begin_move(Window *w)
{
    if (DR.mode != DR_CONTENT || DR.w != w || w->maximized) return;   /* hanya selama tombol ditekan */
    DR = (typeof(DR)){ DR_MOVE, w, cur_x - w->x, cur_y - w->y };
}

void wm_begin_resize(Window *w, int edges)
{
    if (DR.mode != DR_CONTENT || DR.w != w || w->maximized || !edges) return;
    DR = (typeof(DR)){ DR_RESIZE, w, 0, 0, edges, frame_rect(w), cur_x, cur_y };
}

static void set_hover(Window *w)
{
    if (w == hover_win) return;
    for (int i = 0; i < nwin; i++)
        if (wins[i] == hover_win && !hover_win->closing && hover_win->app->leave) hover_win->app->leave(hover_win);
    hover_win = w;
}

static int resize_edges(Window *w, int x, int y)
{
    if (w->maximized || w->bare) return 0;      /* jendela bare: klien sendiri yang meminta resize */
    int m = SC(5), e = 0;
    if (x < w->x + m) e |= 1;
    if (x >= w->x + w->w - m) e |= 2;
    if (y >= w->y + w->h - m) e |= 4;
    if (y < w->y + SC(3)) e |= 8;
    return e;
}

static void set_cursor(int shape)
{
    if (shape == cur_shape) return;
    cur_shape = shape;
    if (hw_cur) sync_cursor();          /* ganti gambar di cursor plane saja */
    else wm_damage(cursor_rect());
}

static void handle_motion(Event *e)
{
    if (hw_cur) {                       /* cukup geser cursor plane, scene tidak berubah */
        cur_x = e->x; cur_y = e->y;
        fb_cursor_move(cur_x, cur_y);
    } else {
        wm_damage(cursor_rect());
        cur_x = e->x; cur_y = e->y;
        wm_damage(cursor_rect());
    }

    if (DR.mode == DR_MOVE) {
        Window *w = DR.w;
        wm_damage(shadow_rect(w));
        w->x = e->x - DR.ox;
        w->y = MAX(e->y - DR.oy, MB_H);
        if (w->maximized) w->maximized = 0;
        wm_damage(shadow_rect(w));
        return;
    }
    if (DR.mode == DR_RESIZE) {
        Window *w = DR.w;
        Rect s = DR.start;
        int dx = e->x - DR.sx, dy = e->y - DR.sy;
        Rect n = s;
        if (DR.edges & 2) n.w = MAX(s.w + dx, w->min_w);
        if (DR.edges & 4) n.h = MAX(s.h + dy, w->min_h);
        if (DR.edges & 1) { n.w = MAX(s.w - dx, w->min_w); n.x = s.x + s.w - n.w; }
        if (DR.edges & 8) { n.h = MAX(s.h - dy, w->min_h); n.y = MAX(s.y + s.h - n.h, MB_H); n.h = s.y + s.h - n.y; }
        if (n.x != w->x || n.y != w->y || n.w != w->w || n.h != w->h) {
            wm_damage(shadow_rect(w));
            w->x = n.x; w->y = n.y; w->w = n.w; w->h = n.h;
            apply_size(w);
            wm_damage(shadow_rect(w));
        }
        return;
    }
    if (DR.mode == DR_CONTENT) {
        Window *w = DR.w;
        if (w->app->mouse) w->app->mouse(w, e, e->x - w->x, e->y - w->y - WTB(w));
        return;
    }
    if (LP.open && !SP.open && !SW.on) { set_hover(NULL); set_cursor(CUR_ARROW); lp_motion(e); return; }
    if (SP.open || SW.on) { set_hover(NULL); set_cursor(CUR_ARROW); return; }

    /* menu: hover */
    if (menu_open >= 0) {
        if (e->y < MB_H) {
            for (int i = 0; i < nmenus; i++)
                if (rect_has(menu_rects[i], e->x, e->y)) menu_show(i);
        } else {
            int h = menu_item_at(menu_open, e->x, e->y);
            if (h != menu_hover) { menu_hover = h; wm_damage(menu_box(menu_open)); }
        }
        set_hover(NULL);
        set_cursor(CUR_ARROW);
        return;
    }

    /* dock */
    int in_dock = rect_has(dock_zone(), e->x, e->y) && e->y >= dock_panel.y - SC(4) - (dock_in ? dock_base() * 6 / 10 : 0)
                  && !popup_at(e->x, e->y);
    int hov = in_dock ? dock_hit(e->x, e->y) : -1;
    if (in_dock || dock_in || hov != dock_hover) {
        dock_in = in_dock;
        dock_hover = hov;
        wm_damage(dock_zone());
    }

    /* lampu jendela & kursor */
    Window *w = e->y >= MB_H || popup_at(e->x, e->y) ? win_at(e->x, e->y, SC(4)) : NULL;
    int lh = -1, shape = CUR_ARROW;
    Window *hv = NULL;
    if (w && !in_dock) {
        int lx = e->x - w->x, ly = e->y - w->y, tb = WTB(w);
        if (tb && lx >= SC(10) && lx < SC(72) && ly >= 0 && ly < tb) lh = w->id;
        int ed = resize_edges(w, e->x, e->y);
        if (ed && w == wm_focused()) shape = CUR_RESIZE;
        else if (ly >= tb && w->app->cursor && w == wm_focused())
            shape = w->app->cursor(w, e->x - w->x, e->y - w->y - tb);
        /* aplikasi Wayland menerima gerak pointer walau tidak fokus (efek hover) */
        if (!ed && ly >= tb && w->app->mouse && (w == wm_focused() || w->app->leave)) {
            if (w->app->leave) hv = w;
            set_hover(hv);
            w->app->mouse(w, e, e->x - w->x, e->y - w->y - tb);
        }
    }
    set_hover(hv);
    if (lh != light_hover_win) {
        Window *old = NULL;
        for (int i = 0; i < nwin; i++) if (wins[i]->id == light_hover_win) old = wins[i];
        if (old) wm_damage((Rect){ old->x, old->y, SC(80), TB_H });
        light_hover_win = lh;
        if (w) wm_damage((Rect){ w->x, w->y, SC(80), TB_H });
    }
    set_cursor(shape);
}

static void handle_down(Event *e)
{
    if (DR.mode == DR_NONE && wl_press(e->x, e->y)) return;   /* klik di luar menu popup: tutup menu */
    long t = now_ms();
    if (t - last_click_t < 400 && abs(e->x - last_click_x) < SC(5) && abs(e->y - last_click_y) < SC(5)) click_count++;
    else click_count = 1;
    last_click_t = t; last_click_x = e->x; last_click_y = e->y;
    e->clicks = click_count;

    if (SW.on) return;
    if (LP.open && !SP.open) { lp_down(e); return; }
    if (SP.open) {
        Rect b = spot_box();
        if (!rect_has(b, e->x, e->y)) { wm_spotlight(); return; }
        int i = (e->y - b.y - SC(60)) / SC(44);
        if (e->y > b.y + SC(60) && i >= 0 && i < SP.nres) spot_run(i);
        return;
    }
    if (menu_open >= 0) {
        int it = menu_item_at(menu_open, e->x, e->y);
        if (it >= 0) {
            int act = menus[menu_open].items[it].action;
            menu_close();
            do_action(act);
            return;
        }
        if (e->y < MB_H) {
            for (int i = 0; i < nmenus; i++)
                if (rect_has(menu_rects[i], e->x, e->y)) { if (i == menu_open) menu_close(); else menu_show(i); return; }
        }
        menu_close();
        return;
    }
    if (e->y < MB_H && !popup_at(e->x, e->y)) {
        if (rect_has(status_search, e->x, e->y)) { wm_spotlight(); return; }
        if (rect_has(status_vol, e->x, e->y)) { volume_change(0, 1); return; }
        if (rect_has(status_net, e->x, e->y)) { terminal_open(getenv("HOME"), "senja-wifi menu"); return; }
        for (int i = 0; i < nmenus; i++)
            if (rect_has(menu_rects[i], e->x, e->y)) { menu_show(i); return; }
        return;
    }
    int di = popup_at(e->x, e->y) ? -1 : dock_hit(e->x, e->y);
    if (di >= 0 && e->button == 1) { dock_click(di); return; }

    Window *w = win_at(e->x, e->y, SC(4));
    if (!w) return;
    if (w != wm_focused()) wm_focus(w);
    int lx = e->x - w->x, ly = e->y - w->y;
    int ed = resize_edges(w, e->x, e->y);
    if (ed && e->button == 1) {
        DR = (typeof(DR)){ DR_RESIZE, w, 0, 0, ed, frame_rect(w), e->x, e->y };
        return;
    }
    if (ly < WTB(w)) {
        if (e->button != 1) return;
        for (int i = 0; i < 3; i++) {
            float cx = SC(20) + i * SC(20), cy = TB_H / 2.f;
            if ((lx - cx) * (lx - cx) + (ly - cy) * (ly - cy) <= SC(9) * SC(9)) {
                if (i == 0) wm_close(w, 0); else if (i == 1) minimize(w); else zoom(w);
                return;
            }
        }
        if (e->clicks == 2) { zoom(w); return; }
        DR = (typeof(DR)){ DR_MOVE, w, lx, ly, 0, frame_rect(w), e->x, e->y };
        return;
    }
    DR = (typeof(DR)){ DR_CONTENT, w };
    if (w->app->mouse) w->app->mouse(w, e, lx, ly - WTB(w));
}

static void handle_up(Event *e)
{
    if (DR.mode == DR_CONTENT && DR.w && !DR.w->closing && DR.w->app->mouse)
        DR.w->app->mouse(DR.w, e, e->x - DR.w->x, e->y - DR.w->y - WTB(DR.w));
    if (DR.w && !DR.w->closing && layout_on()) {
        int ci = layout_find_col(DR.w);
        if (ci >= 0 && DR.mode == DR_MOVE) {
            Rect s = DR.start;
            if (abs(DR.w->x - s.x) > SC(3) || abs(DR.w->y - s.y) > SC(3)) {
                layout_remove_window(DR.w);   /* seret keluar lajur: bebas di posisi sekarang */
                DR.w->lay_saved_ok = 0;
                layout_apply();
            }
        } else if (ci >= 0 && DR.mode == DR_RESIZE) {
            if (DR.w->w != DR.start.w) layout_cols[ci].width_override = DR.w->w;
            layout_apply();
        }
    }
    DR.mode = DR_NONE;
    DR.w = NULL;
}

static void handle_key(Event *e)
{
    Window *rk = wm_focused();
    if (!(rk && rk->app->raw_key && !SP.open && !LP.open && menu_open < 0 && !SW.on)) rk = NULL;
    if (e->type == E_KEYUP) {
        if (rk) rk->app->raw_key(rk, e);
        if (SW.on && (e->key == KEY_LEFTALT || e->key == KEY_RIGHTALT || e->key == KEY_LEFTMETA || e->key == KEY_RIGHTMETA)) {
            Window *w = switch_list(SW.sel);
            wm_damage(rect_inflate(switch_box(), SC(40)));
            SW.on = 0;
            if (w) wm_focus(w);
        }
        return;
    }
    switch (e->key) {                               /* tombol media: selalu berlaku */
    case KEY_VOLUMEUP: volume_change((e->mods & MOD_SHIFT) ? 2 : 6, 0); return;
    case KEY_VOLUMEDOWN: volume_change((e->mods & MOD_SHIFT) ? -2 : -6, 0); return;
    case KEY_MUTE: volume_change(0, 1); return;
    case KEY_BRIGHTNESSUP: backlight_change(6); return;
    case KEY_BRIGHTNESSDOWN: backlight_change(-6); return;
    }
    int m = e->mods;
    if (e->key == KEY_LEFTSHIFT || e->key == KEY_RIGHTSHIFT || e->key == KEY_LEFTCTRL || e->key == KEY_RIGHTCTRL ||
        e->key == KEY_LEFTALT || e->key == KEY_RIGHTALT || e->key == KEY_LEFTMETA || e->key == KEY_RIGHTMETA) {
        if (rk && !e->repeat) rk->app->raw_key(rk, e);
        return;
    }
    if ((m & MOD_CTRL) && (m & MOD_ALT) && e->key == KEY_BACKSPACE) { wm_quit(); return; }
    if (e->key == KEY_TAB && (m & (MOD_ALT | MOD_SUPER))) {
        int n = switch_count();
        if (!n) return;
        if (!SW.on) { SW.on = 1; SW.sel = n > 1 ? 1 : 0; }
        else SW.sel = (SW.sel + ((m & MOD_SHIFT) ? n - 1 : 1)) % n;
        wm_damage(rect_inflate(switch_box(), SC(40)));
        return;
    }
    if (e->key == KEY_SPACE && (m & (MOD_ALT | MOD_SUPER)) && !(m & MOD_CTRL)) { wm_spotlight(); return; }
    if (SP.open) { spot_key(e); return; }
    if (e->key == KEY_F4 && !(m & (MOD_CTRL | MOD_ALT | MOD_SUPER))) { wm_launchpad(); return; }
    if (LP.open) { lp_key(e); return; }
    if (menu_open >= 0) {
        Menu *mm = &menus[menu_open];
        if (e->key == KEY_ESC) menu_close();
        else if (e->key == KEY_DOWN || e->key == KEY_UP) {
            int d = e->key == KEY_DOWN ? 1 : -1, i = menu_hover;
            for (int k = 0; k < mm->n; k++) {
                i = (i + d + mm->n) % mm->n;
                if (!(mm->items[i].flags & (MI_SEP | MI_DISABLED))) break;
            }
            menu_hover = i;
            wm_damage(menu_box(menu_open));
        } else if (e->key == KEY_LEFT || e->key == KEY_RIGHT) {
            menu_show((menu_open + (e->key == KEY_RIGHT ? 1 : nmenus - 1)) % nmenus);
        } else if (e->key == KEY_ENTER && menu_hover >= 0) {
            int act = mm->items[menu_hover].action;
            menu_close();
            do_action(act);
        }
        return;
    }
    Window *f = wm_focused();
    if (m & MOD_SUPER) {
        switch (e->key) {
        case KEY_ENTER: case KEY_T: terminal_open(getenv("HOME"), NULL); return;
        case KEY_E: files_open(getenv("HOME")); return;
        case KEY_W: if (f) wm_close(f, 0); return;
        case KEY_Q: do_action(ACT_QUIT_APP); return;
        case KEY_M: if (f) minimize(f); return;
        case KEY_UP: if (f) zoom(f); return;
        case KEY_LEFT: case KEY_H: if (m & MOD_CTRL) layout_move_focused(-1); else layout_focus_step(-1); return;
        case KEY_RIGHT: case KEY_L: if (m & MOD_CTRL) layout_move_focused(1); else layout_focus_step(1); return;
        case KEY_K: layout_focus_window_step(-1); return;
        case KEY_J: layout_focus_window_step(1); return;
        case KEY_R: layout_cycle_width(); wm_config_save(); return;
        case KEY_C: layout_center_focused(); return;
        case KEY_F8: wm_layout_toggle(); return;
        }
    }
    if (rk) { if (!e->repeat) rk->app->raw_key(rk, e); return; }   /* klien mengulang tombol sendiri */
    if (e->key == KEY_F10 && !m) { menus_built = 0; build_menus(); menus_built = 1; menu_show(1); return; }
    if (f && f->app->key) f->app->key(f, e);
}

static void handle_scroll(Event *e)
{
    if (SP.open || menu_open >= 0) return;
    if (LP.open) { lp_scroll(e); return; }
    if (CFG.window_mode && (e->mods & MOD_SUPER)) {
        int d = e->dx ? e->dx : -e->dy;   /* dy<0 = maju (konvensi aplikasi Senja) */
        if (d) { layout_focus_step(d > 0 ? 1 : -1); return; }
    }
    if (e->y < MB_H && rect_has(status_vol, e->x, e->y)) { volume_change(e->dy > 0 ? 4 : -4, 0); return; }
    Window *w = win_at(e->x, e->y, 0);
    if (w && e->y >= w->y + WTB(w) && w->app->mouse) w->app->mouse(w, e, e->x - w->x, e->y - w->y - WTB(w));
}

/* ------------------------------------------------------------ widget bersama */
void inputbar_start(InputBar *b, int purpose, const char *label, const char *init)
{
    b->active = 1;
    b->purpose = purpose;
    snprintf(b->label, sizeof b->label, "%s", label);
    snprintf(b->text, sizeof b->text, "%s", init ? init : "");
    b->cur = (int)strlen(b->text);
    ib_register(b);
}

int inputbar_key(InputBar *b, Event *e)
{
    int n = (int)strlen(b->text);
    if (e->key == KEY_ENTER || e->key == KEY_KPENTER) return 1;
    if (e->key == KEY_ESC) { b->active = 0; return -1; }
    if (e->key == KEY_BACKSPACE && b->cur > 0) {
        int p = b->cur - 1;
        while (p > 0 && (b->text[p] & 0xC0) == 0x80) p--;
        memmove(b->text + p, b->text + b->cur, n - b->cur + 1);
        b->cur = p;
    } else if (e->key == KEY_DELETE && b->cur < n) {
        int q = b->cur + 1;
        while (q < n && (b->text[q] & 0xC0) == 0x80) q++;
        memmove(b->text + b->cur, b->text + q, n - q + 1);
    } else if (e->key == KEY_LEFT && b->cur > 0) {
        b->cur--;
        while (b->cur > 0 && (b->text[b->cur] & 0xC0) == 0x80) b->cur--;
    } else if (e->key == KEY_RIGHT && b->cur < n) {
        b->cur++;
        while (b->cur < n && (b->text[b->cur] & 0xC0) == 0x80) b->cur++;
    } else if (e->key == KEY_HOME) b->cur = 0;
    else if (e->key == KEY_END) b->cur = n;
    else if (is_cmd(e) && e->key == KEY_V && g_clipboard) {
        int l = (int)strcspn(g_clipboard, "\n");
        if (n + l < (int)sizeof b->text - 1) {
            memmove(b->text + b->cur + l, b->text + b->cur, n - b->cur + 1);
            memcpy(b->text + b->cur, g_clipboard, l);
            b->cur += l;
        }
    } else if (is_cmd(e) && e->key == KEY_A) b->cur = n;
    else if (is_cmd(e) && e->key == KEY_U) { b->text[0] = 0; b->cur = 0; }
    else if (e->ch >= 32 && !(e->mods & (MOD_CTRL | MOD_SUPER | MOD_ALT)) && n < (int)sizeof b->text - 2) {
        memmove(b->text + b->cur + 1, b->text + b->cur, n - b->cur + 1);
        b->text[b->cur++] = (char)e->ch;
    }
    return 0;
}

void inputbar_draw(InputBar *b, Surface *s, Rect r)
{
    double f = senja_anim_off() ? 1.0 : ib_frac(b);
    if (f >= 1.0) {
        fill_rect(s, r.x, r.y, r.w, r.h, T.bg2);
        fill_rect(s, r.x, r.y + r.h - 1, r.w, 1, T.sep);
        int lw = text_draw_mid(s, FONT_UI_BOLD, SC(13), r.x + SC(12), r.y, r.h, b->label, T.text2);
        Rect fld = { r.x + SC(20) + lw, r.y + SC(5), r.w - lw - SC(32), r.h - SC(10) };
        fill_rrect(s, fld.x, fld.y, fld.w, fld.h, SC(6), T.bg);
        stroke_rrect(s, fld.x, fld.y, fld.w, fld.h, SC(6), T.accent);
        text_draw_mid(s, FONT_UI, SC(13), fld.x + SC(8), fld.y, fld.h, b->text, T.text);
        int cx = fld.x + SC(8) + text_width_n(FONT_UI, SC(13), b->text, b->cur);
        fill_rect(s, cx, fld.y + SC(4), MAX(S, 1) + 1, fld.h - SC(8), T.accent);
        return;
    }
    if (f <= 0.001) return;
    Rect dr = { r.x, r.y, r.w, MAX(1, (int)lroundf(r.h * f)) };
    Rect saveclip = gfx_get_clip();
    gfx_clip(rect_isect(saveclip, dr));
    fill_rect(s, dr.x, dr.y, dr.w, dr.h, T.bg2);
    fill_rect(s, dr.x, dr.y + dr.h - 1, dr.w, 1, T.sep);
    int lw = text_draw_mid(s, FONT_UI_BOLD, SC(13), dr.x + SC(12), dr.y, dr.h, b->label, T.text2);
    Rect fld = { dr.x + SC(20) + lw, dr.y + MAX(SC(5), (dr.h - SC(26)) / 2), dr.w - lw - SC(32), MAX(dr.h - SC(10), 1) };
    fill_rrect(s, fld.x, fld.y, fld.w, fld.h, SC(6), T.bg);
    stroke_rrect(s, fld.x, fld.y, fld.w, fld.h, SC(6), T.accent);
    text_draw_mid(s, FONT_UI, SC(13), fld.x + SC(8), fld.y, fld.h, b->text, T.text);
    int cx = fld.x + SC(8) + text_width_n(FONT_UI, SC(13), b->text, b->cur);
    fill_rect(s, cx, fld.y + SC(4), MAX(S, 1) + 1, MAX(fld.h - SC(8), 1), T.accent);
    gfx_clip(saveclip);
}

void draw_button(Surface *s, Rect r, const char *label, int primary)
{
    if (primary) fill_rrect_vgrad(s, r.x, r.y, r.w, r.h, SC(6), mix(T.accent, HEX(0xFFFFFF), .15f), T.accent);
    else {
        fill_rrect(s, r.x, r.y, r.w, r.h, SC(6), T.dark ? HEX(0x4A4A4E) : HEX(0xFFFFFF));
        stroke_rrect(s, r.x, r.y, r.w, r.h, SC(6), T.dark ? ARGB(40, 255, 255, 255) : ARGB(45, 0, 0, 0));
    }
    text_draw_center(s, FONT_UI, SC(13), r, label, primary ? HEX(0xFFFFFF) : T.text);
}

/* ------------------------------------------------------------ layar boot */
static void splash(int pct)
{
    gfx_noclip(&scene);
    fill_vgrad(&scene, 0, 0, SCR_W, SCR_H, HEX(0x1C1547), HEX(0x09071A));
    int sz = SC(104), cy = SCR_H / 2 - SC(30);
    draw_icon(&scene, IC_ABOUT, SCR_W / 2 - sz / 2, cy - sz / 2, sz);
    text_draw_center(&scene, FONT_UI_BOLD, SC(22), (Rect){ 0, cy + sz / 2 + SC(18), SCR_W, SC(32) }, "Senja Linux", HEX(0xF5F0FF));
    int bw = SC(180), bh = SC(5), bx = (SCR_W - bw) / 2, by = cy + sz / 2 + SC(68);
    fill_rrect(&scene, bx, by, bw, bh, bh / 2, ARGB(55, 255, 255, 255));
    fill_rrect(&scene, bx, by, MAX(bw * CLAMP(pct, 0, 100) / 100, bh), bh, bh / 2, HEX(0xFFB36B));
    fb_present(&scene, (Rect){ 0, 0, SCR_W, SCR_H });
}

/* ------------------------------------------------------------ main */
static void on_signal(int sig)
{
    if (sig == SIGTERM || sig == SIGINT || sig == SIGHUP) { running = 0; return; }
    input_release();
    fb_close();
    signal(sig, SIG_DFL);
    raise(sig);
}

/* SDE_BENCH=N (bersama SDE_SNAPSHOT): ukur biaya satu frame untuk beberapa kasus umum */
static double bench_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static void bench(int n)
{
    n = MAX(n, 1);
    Window *f = wm_focused();
    double t;
#define CASE(name, body) do { t = bench_us(); for (int k = 0; k < n; k++) { body; render(); } \
        fprintf(stderr, "bench %-26s %8.2f ms/frame\n", name, (bench_us() - t) / 1e3 / n); } while (0)
    CASE("full (app+composite)", for (int i = 0; i < nwin; i++) wins[i]->dirty = 1; wm_damage_all());
    CASE("composite full", wm_damage_all());
    CASE("app redraw (focused)", if (f) wm_window_dirty(f));
    CASE("cursor move", wm_damage(cursor_rect()); cur_x = 200 + (k * 7) % 800; wm_damage(cursor_rect()));
    CASE("cursor + clock", wm_damage(cursor_rect()); cur_x = 200 + (k * 7) % 400; cur_y = SCR_H - SC(120); wm_damage(cursor_rect());
         wm_damage((Rect){ SCR_W / 2, 0, SCR_W / 2, MB_H }));
    if (f) CASE("window drag", wm_damage(shadow_rect(f)); f->x += (k & 32) ? -3 : 3; f->y = MAX(f->y + ((k & 16) ? -2 : 2), MB_H);
                wm_damage(shadow_rect(f)));
    CASE("text 100 lines", gfx_noclip(&scene); for (int i = 0; i < 100; i++)
         text_draw(&scene, i & 1 ? FONT_UI : FONT_MONO, SC(13), 10, 20 + (i % 40) * 18, "The quick brown fox jumps over the lazy dog 0123456789", HEX(0xFFFFFF)));
#undef CASE
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--reset-tty")) {
        int w, h;
        if (!fb_open(&w, &h)) fb_close();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "--splash")) {
        if (fb_open(&SCR_W, &SCR_H)) return 1;
        S = SCR_W >= 2400 ? 2 : 1;
        font_init();
        surf_alloc(&scene, SCR_W, SCR_H);
        splash(argc > 2 ? atoi(argv[2]) : 0);
        return 0;                       /* layar tetap dalam mode grafis */
    }
    if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        puts("sde - Senja Desktop\n  sde              jalankan desktop\n  sde --reset-tty  kembalikan konsol teks");
        return 0;
    }
    if (!getenv("HOME")) setenv("HOME", "/root", 1);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_DFL);
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_flags = SA_RESETHAND;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);

    const char *snap = getenv("SDE_SNAPSHOT");     /* render ke berkas PPM tanpa layar (untuk uji) */
    if (snap) {
        headless = 1;
        SCR_W = 1280; SCR_H = 800;
        if (getenv("SDE_SIZE")) sscanf(getenv("SDE_SIZE"), "%dx%d", &SCR_W, &SCR_H);
    } else {
        fb_allow_drm = 1;
        if (fb_open(&SCR_W, &SCR_H)) return 1;
    }
    S = SCR_W >= 2400 ? 2 : 1;
    if (fb_mm_w >= 100) {
        /* ukuran fisik diketahui: skala 2x untuk layar rapat (laptop HiDPI, monitor 4K) */
        int dpi = SCR_W * 254 / (fb_mm_w * 10);
        S = (dpi >= 180 || SCR_W >= 3000) ? 2 : 1;
    }
    if (getenv("SDE_SCALE")) S = CLAMP(atoi(getenv("SDE_SCALE")), 1, 3);
    if (font_init()) fprintf(stderr, "sde: peringatan - font tidak ditemukan\n");
    config_load();
    setenv("TZ", TZ_VALUES[CFG.tz], 1);
    tzset();
    wm_apply_theme();
    surf_alloc(&scene, SCR_W, SCR_H);
    surf_alloc(&wall, SCR_W, SCR_H);
    if (!headless) splash(95);
    render_wallpaper(&wall, CFG.wallpaper);
    if (!headless) input_init(SCR_W, SCR_H);
    if (!headless && !getenv("SDE_NO_WAYLAND")) wl_init();      /* aplikasi luar (GTK/Qt/Chrome) */
    input_cursor(&cur_x, &cur_y);
    if (headless) { cur_x = SCR_W * 2 / 3; cur_y = SCR_H / 2; }
    senja_anim_init();
    wm_damage_all();
    if (headless) {
        const char *demo = getenv("SDE_DEMO") ? getenv("SDE_DEMO") : "";
        if (strchr(demo, 'f')) files_open("/root/Projects");
        if (strchr(demo, 'e')) editor_open("/root/Projects/hello.c");
        if (strchr(demo, 'm')) monitor_open();
        if (strchr(demo, 's')) settings_open();
        if (strchr(demo, 'a')) about_open();
        if (strchr(demo, 't')) {
            terminal_open("/root/Projects", getenv("SDE_CMD") ? getenv("SDE_CMD") : "ls -la; echo; cat hello.c | head -5");
            for (int k = 0; k < 40; k++) {
                for (int i = 0; i < nwin; i++)
                    if (wins[i]->app->pollfd && wins[i]->app->pollfd(wins[i]) >= 0 && !wins[i]->closing) wins[i]->app->readable(wins[i]);
                usleep(25000);
            }
        }
        if (strchr(demo, 'p')) { wm_spotlight(); snprintf(SP.in.text, sizeof SP.in.text, "hel"); SP.in.cur = 3; spot_update(); }
        if (strchr(demo, 'M')) { menus_built = 0; build_menus(); menus_built = 1; menu_open = 2; menu_hover = 1; }
        if (strchr(demo, 'd')) { dock_in = 1; cur_x = SCR_W / 2 + SC(30); cur_y = SCR_H - SC(30); dock_layout(); dock_hover = dock_hit(cur_x, cur_y); }
        if (strchr(demo, 'D')) { CFG.dark = 1; wm_apply_theme(); }
        if (strchr(demo, 'l')) {
            files_open("/root/Projects");
            editor_open("/root/Projects/hello.c");
            monitor_open();
            settings_open();
            wm_layout_set(1);
            if (layout_ncol > 0) {
                layout_focus_col = layout_ncol - 1;
                if (layout_cols[layout_focus_col].n) wm_focus(layout_cols[layout_focus_col].win[0]);
            }
            layout_apply();
            for (int i = 0; i < nwin; i++)
                fprintf(stderr, "LAYDBG win=%d col=%d x=%d y=%d w=%d h=%d view=%d\n",
                        wins[i]->id, wins[i]->col_idx, wins[i]->x, wins[i]->y, wins[i]->w, wins[i]->h, layout_view);
        }
        if (getenv("SDE_WALL")) wm_set_wallpaper(atoi(getenv("SDE_WALL")));
        render();
        render();
        if (getenv("SDE_BENCH")) bench(atoi(getenv("SDE_BENCH")));
        FILE *f = fopen(snap, "wb");
        if (!f) return 1;
        fprintf(f, "P6\n%d %d\n255\n", SCR_W, SCR_H);
        for (int i = 0; i < SCR_W * SCR_H; i++) { u32 c = scene.px[i]; fputc(c >> 16, f); fputc(c >> 8, f); fputc(c, f); }
        fclose(f);
        return 0;
    }

    /* sekali jalan setelah instalasi (mis. pemasangan VSCodium yang disetujui di senja-install):
     * skrip di SENJA_DATA menghapus dirinya sendiri bila berhasil */
    if (!access("/mnt/data/system/firstboot", R_OK))
        terminal_open(getenv("HOME"), "sh /mnt/data/system/firstboot");

    time_t last_sec = 0;
    int last_min = -1;
    long last_frame = 0;
    while (running) {
        reap();
        struct pollfd pfd[160];
        Window *pw[160];
        int fds[32], n = 0;
        int ni = input_fds(fds, 32);
        for (int i = 0; i < ni; i++) { pfd[n] = (struct pollfd){ fds[i], POLLIN, 0 }; pw[n++] = NULL; }
        for (int i = 0; i < nwin && n < COUNT(pfd) - 3; i++) {
            Window *w = wins[i];
            int fd = w->app->pollfd ? w->app->pollfd(w) : -1;
            if (fd >= 0 && !w->closing) { pfd[n] = (struct pollfd){ fd, POLLIN, 0 }; pw[n++] = w; }
        }
        int wfd = wl_fd();
        if (wfd >= 0 && n < COUNT(pfd)) { pfd[n] = (struct pollfd){ wfd, POLLIN, 0 }; pw[n++] = NULL; }
        wl_flush();
        int dfd = fb_pollfd(), dslot = -1;
        if (dfd >= 0 && n < COUNT(pfd)) { dslot = n; pfd[n] = (struct pollfd){ dfd, POLLIN, 0 }; pw[n++] = NULL; }
        int timeout = 1000 - (int)(now_ms() % 1000) + 5;
        if (OSD.until) timeout = MIN(timeout, MAX(10, (int)(OSD.until - now_ms())));
        if (frame_pending()) {
            /* frame tertunda: dengan vsync tunggu event flip (fd DRM), tanpa vsync tunggu jedanya */
            if (fb_busy()) timeout = MIN(timeout, 20);
            else timeout = MIN(timeout, MAX(0, fb_frame_ms() - (int)(now_ms() - last_frame)));
        }
        if (poll(pfd, n, timeout) < 0 && errno != EINTR) break;

        if (dslot >= 0 && (pfd[dslot].revents & POLLIN)) fb_readable();   /* vsync: kirim frame berikutnya */

        Event ev[128];
        int ne = input_read(ev, COUNT(ev));
        for (int i = 0; i < ne && running; i++) {
            Event *e = &ev[i];
            switch (e->type) {
            case E_MOTION: handle_motion(e); break;
            case E_DOWN: handle_down(e); break;
            case E_UP: handle_up(e); break;
            case E_KEY: case E_KEYUP: handle_key(e); break;
            case E_SCROLL: handle_scroll(e); break;
            }
        }
        for (int i = 0; i < n; i++)
            if (pw[i] && (pfd[i].revents & (POLLIN | POLLHUP | POLLERR)) && !pw[i]->closing && pw[i]->app->readable)
                pw[i]->app->readable(pw[i]);
        wl_dispatch();

        time_t now = time(NULL);
        if (now != last_sec) {
            last_sec = now;
            for (int i = 0; i < nwin; i++) if (wins[i]->app->tick && !wins[i]->closing) wins[i]->app->tick(wins[i]);
            struct tm tm;
            localtime_r(&now, &tm);
            if (tm.tm_min != last_min || tm.tm_sec % 5 == 0) {
                last_min = tm.tm_min;
                wm_damage((Rect){ SCR_W / 2, 0, SCR_W / 2, MB_H });
            }
            while (waitpid(-1, NULL, WNOHANG) > 0) {}
            wl_frame_done();            /* jendela tersembunyi tetap mendapat frame (pelan) */
        }
        if (OSD.until && now_ms() >= OSD.until) { OSD.until = 0; wm_damage(rect_inflate(osd_box(), SC(40))); }
        wl_tick();
        /* paling banyak satu frame per refresh layar: kejadian input di antaranya digabung */
        if (frame_pending() && !fb_busy() && now_ms() - last_frame >= fb_frame_ms()) {
            render();
            last_frame = now_ms();
        }
    }
    wl_quit();
    for (int i = 0; i < nwin; i++) if (wins[i]->app->destroy) wins[i]->app->destroy(wins[i]);
    input_release();
    fb_close();
    return 0;
}
