/* wl.c - Senja Desktop sebagai compositor Wayland
 *
 * Aplikasi Wayland (GTK, Qt, Electron, Chrome/Chromium, Firefox) tampil sebagai
 * jendela Senja biasa: ikut dock, Alt+Tab, bayangan, dan menu bar.
 *
 * Yang didukung: wl_compositor, wl_subcompositor, wl_shm (buffer di memori;
 * digambar CPU), wl_seat (pointer + keyboard, keymap xkb "us"), wl_output,
 * xdg_wm_base (jendela, popup/menu), xdg-decoration (bingkai dari Senja bila
 * klien mau), wl_data_device (clipboard teks, menyatu dengan clipboard Senja).
 *
 * Isi buffer klien disalin saat commit lalu buffer langsung dikembalikan, jadi
 * klien bebas menggambar frame berikutnya.
 */
#include "sde.h"

#ifndef SDE_WAYLAND
int  wl_init(void) { return -1; }
int  wl_fd(void) { return -1; }
void wl_dispatch(void) {}
void wl_flush(void) {}
void wl_tick(void) {}
void wl_frame_done(void) {}
int  wl_press(int x, int y) { return 0; }
void wl_clipboard_changed(void) {}
int  wl_cursor(Rect *r) { return 0; }
void wl_draw_cursor(Surface *s, int x, int y) {}
void wl_quit(void) {}
#else

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server.h>
#include "xdg-shell-server-protocol.h"
#include "xdg-decoration-unstable-v1-server-protocol.h"
#include "keymap.h"

static struct wl_display *D;
static struct wl_event_loop *EL;
static int keymap_fd = -1, keymap_size;

static u32 now32(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u32)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static u32 serial(void) { return wl_display_next_serial(D); }

/* daftar resource per jenis (pointer, keyboard, output, data_device) */
static struct wl_list pointers, keyboards, outputs, data_devices;
static void unlink_res(struct wl_resource *r) { wl_list_remove(wl_resource_get_link(r)); }
#define FOR_CLIENT(list, r, client) \
    wl_resource_for_each(r, &(list)) if (wl_resource_get_client(r) == (client))

/* ======================================================= surface */
enum { R_NONE, R_XDG, R_SUB, R_CURSOR, R_XWL };   /* R_XWL: jendela X11 dari Xwayland */

typedef struct WSurf WSurf;
typedef struct XSurf XSurf;
typedef struct WSub {
    struct wl_resource *res;
    WSurf *s, *parent;
    int x, y, px, py, ppos;
    struct wl_list link;            /* di parent->children */
} WSub;

struct WSurf {
    struct wl_resource *res;
    struct wl_list link;            /* semua surface */
    /* tertunda (sampai commit) */
    struct wl_resource *p_buf;
    int p_attach, p_dx, p_dy, p_scale;
    Rect pdmg_s, pdmg_b;                    /* damage tertunda: ruang surface / ruang buffer */
    int has_dmg_s, has_dmg_b;
    struct wl_list p_frames;
    /* sekarang */
    u32 *px;
    int bw, bh, scale;
    struct wl_list frames;
    int role;
    XSurf *xdg;
    WSub *sub;
    struct wl_list children;        /* WSub */
    int cur_hx, cur_hy;             /* hotspot kursor */
};

static struct wl_list surfaces;
static WSurf *cursor_surf;          /* kursor dari klien yang sedang di bawah pointer */
static int cursor_hidden, cur_hx, cur_hy;

/* ======================================================= xdg */
typedef struct {
    int w, h, ax, ay, aw, ah, anchor, gravity, adj, ox, oy;
} Pos;

struct XSurf {
    struct wl_resource *res, *role_res, *deco;
    WSurf *s;
    int kind;                       /* 1 toplevel, 2 popup, 3 jendela X11, 4 menu/tooltip X11 */
    int gx, gy, gw, gh, geo;        /* geometri jendela (logis) */
    int pgx, pgy, pgw, pgh, pgeo;
    u32 sent, acked;
    int configured, mapped;
    Window *win;
    /* toplevel */
    char title[160], app_id[96];
    int ssd, ssd_req;               /* bingkai dari Senja */
    int want_max, cfg_w, cfg_h, cfg_states;
    /* popup */
    XSurf *parent;
    Pos pos;
    int pop_x, pop_y, grab;
    /* X11 (Xwayland) */
    struct XWin *xw;
    int xpend;                      /* ukuran baru sudah diminta ke X, buffer belum menyusul */
};

static XSurf *grabs[16];            /* popup dengan grab (menu), dari bawah ke atas */
static int ngrab;

static const AppClass APP_WAYLAND;
static void xs_unmap(XSurf *x);
/* Xwayland (xwm.inc) */
static void xw_commit(XSurf *x);
static void xw_surface_new(WSurf *s);
static void xw_surface_gone(WSurf *s);
static void xw_close(XSurf *x);
static void xw_resize(XSurf *x);
static int xw_x(struct XWin *xw);
static int xw_y(struct XWin *xw);
static void send_configure(XSurf *x, int force);

static WSurf *focus_kb;             /* surface yang menerima keyboard */
static WSurf *focus_ptr;            /* surface di bawah pointer */
static int buttons_down;
static u32 pressed[32];
static int npressed, last_mods = -1;

static XSurf *root_of(XSurf *x) { int n = 0; while (x && x->kind == 2 && x->parent && ++n < 256) x = x->parent; return x; }

static WSurf *main_surf(WSurf *s) { int n = 0; while (s && s->role == R_SUB && s->sub && s->sub->parent && ++n < 256) s = s->sub->parent; return s; }

/* titik asal geometri jendela di layar (piksel fisik) */
static void geo_origin(XSurf *x, int *ox, int *oy)
{
    if (!x) { *ox = 0; *oy = 0; return; }
    Window *w = x->win;
    *ox = w ? w->x : 0;
    *oy = w ? w->y + WTB(w) : 0;
}

static void geo_get(XSurf *x, int *gx, int *gy, int *gw, int *gh)
{
    WSurf *s = x->s;
    int sc = s->scale > 0 ? s->scale : 1;
    if (x->geo && x->gw > 0 && x->gh > 0) { *gx = x->gx; *gy = x->gy; *gw = x->gw; *gh = x->gh; return; }
    *gx = 0; *gy = 0; *gw = s->bw / sc; *gh = s->bh / sc;
}

/* ======================================================= gambar */
static inline u32 over(u32 d, u32 c)    /* c premultiplied ARGB di atas d */
{
    u32 a = c >> 24;
    if (a == 255) return c;
    if (!a) return d;
    u32 ia = 255 - a;
    u32 rb = ((d & 0xFF00FFu) * ia + 0x800080u) >> 8 & 0xFF00FFu;
    u32 g  = ((d & 0x00FF00u) * ia + 0x008000u) >> 8 & 0x00FF00u;
    u32 r = (c & 0xFF00FFu) + rb, gg = (c & 0x00FF00u) + g;
    if (r & 0x01000000u) r = (r & 0xFFFFu) | 0xFF0000u;
    if ((r & 0x1FFu) > 0xFF) r = (r & 0xFF0000u) | 0xFF;
    if (gg > 0xFF00u) gg = 0xFF00u;
    return 0xFF000000u | (r & 0xFF00FFu) | gg;
}

static void draw_tree(Surface *dst, WSurf *s, int ox, int oy, Rect clip)
{
    if (!dst || !dst->px) return;   /* permukaan tujuan bisa NULL bila alokasi gagal */
    if (s->px && s->bw > 0 && s->bh > 0) {
        int sc = s->scale > 0 ? s->scale : 1;
        int dw = s->bw * S / sc, dh = s->bh * S / sc;
        Rect r = rect_isect(rect_isect((Rect){ ox, oy, dw, dh }, clip), (Rect){ 0, 0, dst->w, dst->h });
        for (int y = r.y; y < r.y + r.h; y++) {
            int sy = (y - oy) * sc / S;
            if (sy >= s->bh) break;
            const u32 *srow = s->px + (size_t)sy * s->bw;
            u32 *d = dst->px + (size_t)y * dst->stride + r.x;
            if (sc == S) {
                const u32 *p = srow + (r.x - ox);
                for (int i = 0; i < r.w; i++) d[i] = over(d[i], p[i]);
            } else {
                for (int i = 0; i < r.w; i++) {
                    int sx = (r.x + i - ox) * sc / S;
                    if (sx < s->bw) d[i] = over(d[i], srow[sx]);
                }
            }
        }
    }
    WSub *c;
    wl_list_for_each(c, &s->children, link)
        draw_tree(dst, c->s, ox + c->x * S, oy + c->y * S, clip);
}

/* batas gambar seluruh pohon surface (fisik, relatif terhadap asal surface) */
static void tree_bounds(WSurf *s, int ox, int oy, Rect *acc)
{
    int sc = s->scale > 0 ? s->scale : 1;
    if (s->px) *acc = rect_union(*acc, (Rect){ ox, oy, s->bw * S / sc, s->bh * S / sc });
    WSub *c;
    wl_list_for_each(c, &s->children, link) tree_bounds(c->s, ox + c->x * S, oy + c->y * S, acc);
}

/* ======================================================= aplikasi "Wayland" di WM */
static void app_draw(Window *w)
{
    XSurf *x = w->data;
    fill_rect(&w->surf, 0, 0, w->surf.w, w->surf.h, w->bare ? 0xFF000000u | 0xF2F2F2 : HEX(0xFFFFFF));
    if (!x) return;
    int gx, gy, gw, gh;
    geo_get(x, &gx, &gy, &gw, &gh);
    draw_tree(&w->surf, x->s, -gx * S, -gy * S, (Rect){ 0, 0, w->surf.w, w->surf.h });
}

static void app_paint(Window *w, Surface *dst)
{
    XSurf *x = w->data;
    if (!x) return;
    int gx, gy, gw, gh;
    geo_get(x, &gx, &gy, &gw, &gh);
    Rect clip = rect_isect(gfx_get_clip(), (Rect){ w->x - w->ext[0], w->y - w->ext[1],
                           w->w + w->ext[0] + w->ext[2], w->h + w->ext[1] + w->ext[3] });
    draw_tree(dst, x->s, w->x - gx * S, w->y - gy * S, clip);
}

static void app_resize(Window *w)
{
    XSurf *x = w->data;
    if (x && x->kind == 1) send_configure(x, 0);
    else if (x && x->kind == 3) xw_resize(x);
}

static int app_close(Window *w)
{
    XSurf *x = w->data;
    if (!x) return 1;
    if (x->kind >= 3) { xw_close(x); return 0; }
    if (x->kind == 1) xdg_toplevel_send_close(x->role_res);
    else if (x->kind == 2) xdg_popup_send_popup_done(x->role_res);
    wl_client_flush(wl_resource_get_client(x->res));
    return 0;                       /* jendela ditutup saat klien menghancurkan surface-nya */
}

static void app_destroy(Window *w)
{
    XSurf *x = w->data;
    if (x && x->win == w) x->win = NULL;
    w->data = NULL;
}

/* --- pointer */
static void ptr_send_leave(void)
{
    if (!focus_ptr) return;
    struct wl_resource *r;
    struct wl_client *c = wl_resource_get_client(focus_ptr->res);
    u32 sr = serial();
    FOR_CLIENT(pointers, r, c) {
        wl_pointer_send_leave(r, sr, focus_ptr->res);
        if (wl_resource_get_version(r) >= 5) wl_pointer_send_frame(r);
    }
    focus_ptr = NULL;
    if (cursor_surf || cursor_hidden) { cursor_surf = NULL; cursor_hidden = 0; wm_damage((Rect){ 0, 0, SCR_W, SCR_H }); }
}

/* surface paling atas di titik (lx, ly) logis relatif ke surface s */
static WSurf *hit(WSurf *s, double lx, double ly, double *ox, double *oy)
{
    WSub *c;
    wl_list_for_each_reverse(c, &s->children, link) {
        WSurf *h = hit(c->s, lx - c->x, ly - c->y, ox, oy);
        if (h) return h;
    }
    int sc = s->scale > 0 ? s->scale : 1;
    if (s->px && lx >= 0 && ly >= 0 && lx < s->bw / sc && ly < s->bh / sc) { *ox = lx; *oy = ly; return s; }
    return NULL;
}

static void surf_offset(WSurf *s, double *x, double *y)   /* posisi s relatif ke surface utamanya */
{
    *x = 0; *y = 0;
    while (s && s->role == R_SUB && s->sub) { *x += s->sub->x; *y += s->sub->y; s = s->sub->parent; }
}

static void app_mouse(Window *w, Event *e, int px, int py)
{
    XSurf *x = w->data;
    if (!x) return;
    int gx, gy, gw, gh;
    geo_get(x, &gx, &gy, &gw, &gh);
    double lx = (double)px / S + gx, ly = (double)py / S + gy;   /* logis, relatif ke surface utama */
    WSurf *target;
    double sx, sy;
    if (buttons_down && focus_ptr && main_surf(focus_ptr) == x->s) {   /* grab implisit selama tombol ditekan */
        double ox, oy;
        surf_offset(focus_ptr, &ox, &oy);
        target = focus_ptr; sx = lx - ox; sy = ly - oy;
    } else {
        target = hit(x->s, lx, ly, &sx, &sy);
        if (!target) { target = x->s; sx = lx; sy = ly; }
    }
    struct wl_client *c = wl_resource_get_client(target->res);
    struct wl_resource *r;
    u32 t = now32();
    if (target != focus_ptr) {
        ptr_send_leave();
        focus_ptr = target;
        u32 sr = serial();
        FOR_CLIENT(pointers, r, c) wl_pointer_send_enter(r, sr, target->res, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
    }
    switch (e->type) {
    case E_MOTION:
        FOR_CLIENT(pointers, r, c) wl_pointer_send_motion(r, t, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
        break;
    case E_DOWN: case E_UP: {
        int b = e->button == 1 ? BTN_LEFT : e->button == 3 ? BTN_RIGHT : BTN_MIDDLE;
        if (e->type == E_DOWN) buttons_down++; else if (buttons_down) buttons_down--;
        u32 sr = serial();
        FOR_CLIENT(pointers, r, c) {
            wl_pointer_send_motion(r, t, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
            wl_pointer_send_button(r, sr, t, b, e->type == E_DOWN ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
        }
        break;
    }
    case E_SCROLL:
        FOR_CLIENT(pointers, r, c) {
            int v = wl_resource_get_version(r);
            if (v >= 5) wl_pointer_send_axis_source(r, WL_POINTER_AXIS_SOURCE_WHEEL);
            if (e->dy) {
                if (v >= 5 && v < 8) wl_pointer_send_axis_discrete(r, WL_POINTER_AXIS_VERTICAL_SCROLL, -e->dy);
                wl_pointer_send_axis(r, t, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(-e->dy * 15));
            }
            if (e->dx) {
                if (v >= 5 && v < 8) wl_pointer_send_axis_discrete(r, WL_POINTER_AXIS_HORIZONTAL_SCROLL, e->dx);
                wl_pointer_send_axis(r, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL, wl_fixed_from_int(e->dx * 15));
            }
        }
        break;
    }
    FOR_CLIENT(pointers, r, c) if (wl_resource_get_version(r) >= 5) wl_pointer_send_frame(r);
}

static void app_leave(Window *w)
{
    XSurf *x = w->data;
    if (x && focus_ptr && main_surf(focus_ptr) == x->s && !buttons_down) ptr_send_leave();
}

/* --- keyboard */
static int xkb_mods(int m)
{
    int d = 0;
    if (m & MOD_SHIFT) d |= 1;
    if (m & MOD_CTRL) d |= 4;
    if (m & MOD_ALT) d |= 8;
    if (m & MOD_SUPER) d |= 64;
    return d;
}

static void send_mods(WSurf *s, int force)
{
    int m = 0;
    for (int i = 0; i < npressed; i++) {
        switch (pressed[i]) {
        case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: m |= MOD_SHIFT; break;
        case KEY_LEFTCTRL: case KEY_RIGHTCTRL: m |= MOD_CTRL; break;
        case KEY_LEFTALT: case KEY_RIGHTALT: m |= MOD_ALT; break;
        case KEY_LEFTMETA: case KEY_RIGHTMETA: m |= MOD_SUPER; break;
        }
    }
    int dep = xkb_mods(m), lock = input_capslock() ? 2 : 0, all = dep | lock << 8;
    if (!s || (!force && all == last_mods)) return;
    last_mods = all;
    struct wl_resource *r;
    u32 sr = serial();
    FOR_CLIENT(keyboards, r, wl_resource_get_client(s->res)) wl_keyboard_send_modifiers(r, sr, dep, 0, lock, 0);
}

static void kb_enter(WSurf *s)
{
    if (s == focus_kb) return;
    struct wl_resource *r;
    if (focus_kb) {
        u32 sr = serial();
        FOR_CLIENT(keyboards, r, wl_resource_get_client(focus_kb->res)) wl_keyboard_send_leave(r, sr, focus_kb->res);
    }
    focus_kb = s;
    last_mods = -1;
    if (!s) { npressed = 0; return; }
    struct wl_array keys;
    wl_array_init(&keys);
    for (int i = 0; i < npressed; i++) {
        u32 *k = wl_array_add(&keys, sizeof *k);
        if (k) *k = pressed[i];
    }
    u32 sr = serial();
    FOR_CLIENT(keyboards, r, wl_resource_get_client(s->res)) wl_keyboard_send_enter(r, sr, s->res, &keys);
    wl_array_release(&keys);
    send_mods(s, 1);
    wl_clipboard_changed();         /* aplikasi yang fokus mendapat isi clipboard */
}

static void app_raw_key(Window *w, Event *e)
{
    int down = e->type == E_KEY, found = -1;
    for (int i = 0; i < npressed; i++) if (pressed[i] == (u32)e->key) found = i;
    if (down && found < 0 && npressed < 32) pressed[npressed++] = e->key;
    if (!down && found >= 0) pressed[found] = pressed[--npressed];
    if (!focus_kb) return;
    struct wl_resource *r;
    u32 sr = serial(), t = now32();
    FOR_CLIENT(keyboards, r, wl_resource_get_client(focus_kb->res))
        wl_keyboard_send_key(r, sr, t, e->key, down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
    send_mods(focus_kb, 0);
}

static int app_cursor(Window *w, int x, int y) { return CUR_ARROW; }

static const AppClass APP_WAYLAND = {
    .name = "Aplikasi", .icon = IC_ABOUT,
    .draw = app_draw, .mouse = app_mouse, .resize = app_resize, .close = app_close,
    .destroy = app_destroy, .cursor = app_cursor,
    .paint = app_paint, .raw_key = app_raw_key, .leave = app_leave,
};

/* ======================================================= wl_surface */
static void cb_unlink(struct wl_resource *r) { unlink_res(r); }

static void frames_done(struct wl_list *l, u32 t)
{
    struct wl_resource *r, *tmp;
    wl_resource_for_each_safe(r, tmp, l) {
        wl_callback_send_done(r, t);
        wl_resource_destroy(r);
    }
}

static void s_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }

static void s_attach(struct wl_client *c, struct wl_resource *r, struct wl_resource *buf, int32_t dx, int32_t dy)
{
    WSurf *s = wl_resource_get_user_data(r);
    s->p_buf = buf;
    s->p_attach = 1;
    if (wl_resource_get_version(r) < 5) { s->p_dx = CLAMP(dx, -65536, 65536); s->p_dy = CLAMP(dy, -65536, 65536); }
}

static void surf_dmg_union(Rect *acc, int *has, Rect r)
{
    if (r.w <= 0 || r.h <= 0) return;
    if (!*has) { *acc = r; *has = 1; }
    else *acc = rect_union(*acc, r);
}

static void s_damage(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    WSurf *s = wl_resource_get_user_data(r);
    surf_dmg_union(&s->pdmg_s, &s->has_dmg_s, (Rect){ x, y, w, h });
}

static void s_frame(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    WSurf *s = wl_resource_get_user_data(r);
    struct wl_resource *cb = wl_resource_create(c, &wl_callback_interface, 1, id);
    if (!cb) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(cb, NULL, NULL, cb_unlink);
    wl_list_insert(s->p_frames.prev, wl_resource_get_link(cb));
}

static void s_region(struct wl_client *c, struct wl_resource *r, struct wl_resource *reg) {}
static void s_transform(struct wl_client *c, struct wl_resource *r, int32_t t) {}

static void s_scale(struct wl_client *c, struct wl_resource *r, int32_t sc)
{
    WSurf *s = wl_resource_get_user_data(r);
    if (sc < 1) { wl_resource_post_error(r, WL_SURFACE_ERROR_INVALID_SCALE, "scale < 1"); return; }
    if (sc > 64) sc = 64;   /* batasi: cegah overflow ukuran buffer dari klien */
    s->p_scale = sc;
}

static void s_offset(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y)
{
    WSurf *s = wl_resource_get_user_data(r);
    s->p_dx = CLAMP(x, -65536, 65536); s->p_dy = CLAMP(y, -65536, 65536);
}

static void damage_window_of(WSurf *s)
{
    WSurf *m = main_surf(s);
    if (m && m->xdg && m->xdg->win) {
        Window *w = m->xdg->win;
        w->dirty = 1;
        if (!w->minimized) {
            Rect b = { w->x - w->ext[0], w->y - w->ext[1], w->w + w->ext[0] + w->ext[2], w->h + w->ext[1] + w->ext[3] };
            wm_damage(b);
        }
    }
}

static void copy_buffer(WSurf *s, struct wl_resource *buf)
{
    struct wl_shm_buffer *sb = wl_shm_buffer_get(buf);
    if (!sb) {                      /* hanya buffer memori (wl_shm) yang didukung */
        wl_resource_post_error(s->res, WL_SURFACE_ERROR_INVALID_SIZE, "senja: hanya wl_shm yang didukung");
        return;
    }
    int w = wl_shm_buffer_get_width(sb), h = wl_shm_buffer_get_height(sb), st = wl_shm_buffer_get_stride(sb);
    u32 fmt = wl_shm_buffer_get_format(sb);
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return;
    int full = (w != s->bw || h != s->bh || !s->px);
    if (full) {
        free(s->px);
        s->px = malloc((size_t)w * h * 4);
        if (!s->px) { s->bw = s->bh = 0; return; }
        s->bw = w; s->bh = h;
    }
    /* hanya daerah yang rusak (dijepit ke ukuran buffer); tanpa damage berarti salin penuh */
    Rect r = { 0, 0, w, h };
    if (!full && (s->has_dmg_s || s->has_dmg_b)) {
        /* kedua kanal damage digabung: damage surface dijepit ke ruang surface
         * dulu (long long agar x/w ekstrem dari klien tidak overflow), baru
         * diskalakan dan dijepit ke buffer; damage buffer dijepit ke buffer */
        Rect u = { 0, 0, 0, 0 };
        if (s->has_dmg_s) {
            int sc = s->p_scale ? s->p_scale : s->scale;
            if (sc < 1) sc = 1;
            long long sw = w / sc, sh = h / sc;
            long long x0 = CLAMP((long long)s->pdmg_s.x, 0LL, sw);
            long long y0 = CLAMP((long long)s->pdmg_s.y, 0LL, sh);
            long long x1 = CLAMP((long long)s->pdmg_s.x + s->pdmg_s.w, 0LL, sw);
            long long y1 = CLAMP((long long)s->pdmg_s.y + s->pdmg_s.h, 0LL, sh);
            if (x1 > x0 && y1 > y0) {
                Rect sr = { (int)(x0 * sc), (int)(y0 * sc), (int)((x1 - x0) * sc), (int)((y1 - y0) * sc) };
                u = rect_union(u, rect_isect(sr, (Rect){ 0, 0, w, h }));
            }
        }
        if (s->has_dmg_b) {
            long long x0 = CLAMP((long long)s->pdmg_b.x, 0LL, (long long)w);
            long long y0 = CLAMP((long long)s->pdmg_b.y, 0LL, (long long)h);
            long long x1 = CLAMP((long long)s->pdmg_b.x + s->pdmg_b.w, 0LL, (long long)w);
            long long y1 = CLAMP((long long)s->pdmg_b.y + s->pdmg_b.h, 0LL, (long long)h);
            if (x1 > x0 && y1 > y0)
                u = rect_union(u, (Rect){ (int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0) });
        }
        r = u;
    }
    wl_shm_buffer_begin_access(sb);
    const u8 *src = wl_shm_buffer_get_data(sb);
    for (int y = r.y; y < r.y + r.h; y++) {
        const u32 *row = (const u32 *)(src + (size_t)y * st);
        u32 *d = s->px + (size_t)y * w + r.x;
        const u32 *sp = row + r.x;
        if (fmt == WL_SHM_FORMAT_XRGB8888) for (int x = 0; x < r.w; x++) d[x] = sp[x] | 0xFF000000u;
        else memcpy(d, sp, (size_t)r.w * 4);
    }
    wl_shm_buffer_end_access(sb);
}

static void xs_commit(XSurf *x);

static void s_commit(struct wl_client *c, struct wl_resource *r)
{
    WSurf *s = wl_resource_get_user_data(r);
    if (s->p_attach) {
        if (s->p_buf) {
            copy_buffer(s, s->p_buf);
            wl_buffer_send_release(s->p_buf);
        } else {
            free(s->px); s->px = NULL; s->bw = s->bh = 0;
        }
        s->p_attach = 0;
        s->p_buf = NULL;
    }
    s->has_dmg_s = s->has_dmg_b = 0;   /* damage hanya berlaku untuk commit ini */
    if (s->p_scale) { s->scale = s->p_scale; s->p_scale = 0; }
    if (s->role == R_CURSOR) { s->cur_hx -= s->p_dx; s->cur_hy -= s->p_dy; }
    s->p_dx = s->p_dy = 0;
    wl_list_insert_list(s->frames.prev, &s->p_frames);
    wl_list_init(&s->p_frames);
    WSub *ch;
    wl_list_for_each(ch, &s->children, link)
        if (ch->ppos) { ch->x = ch->px; ch->y = ch->py; ch->ppos = 0; }
    if (s->role == R_XDG && s->xdg) xs_commit(s->xdg);
    else if (s->role == R_XWL && s->xdg) xw_commit(s->xdg);
    else if (s->role == R_SUB) damage_window_of(s);
    else if (s->role == R_CURSOR && s == cursor_surf) { cur_hx = s->cur_hx; cur_hy = s->cur_hy; wm_damage((Rect){ 0, 0, SCR_W, SCR_H }); }
}

static void s_damage_buffer(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    WSurf *s = wl_resource_get_user_data(r);
    surf_dmg_union(&s->pdmg_b, &s->has_dmg_b, (Rect){ x, y, w, h });
}

static const struct wl_surface_interface surface_impl = {
    .destroy = s_destroy, .attach = s_attach, .damage = s_damage, .frame = s_frame,
    .set_opaque_region = s_region, .set_input_region = s_region, .commit = s_commit,
    .set_buffer_transform = s_transform, .set_buffer_scale = s_scale,
    .damage_buffer = s_damage_buffer, .offset = s_offset,
};

static void surface_gone(struct wl_resource *r)
{
    WSurf *s = wl_resource_get_user_data(r);
    if (s->role == R_XWL) xw_surface_gone(s);
    if (s->xdg) { s->xdg->s = NULL; xs_unmap(s->xdg); }
    if (s->sub) { damage_window_of(s); wl_list_remove(&s->sub->link); wl_list_init(&s->sub->link); s->sub->s = NULL; s->sub->parent = NULL; }
    WSub *ch, *tmp;
    wl_list_for_each_safe(ch, tmp, &s->children, link) { wl_list_remove(&ch->link); wl_list_init(&ch->link); ch->parent = NULL; if (ch->s) ch->s->sub = NULL, ch->s->role = R_NONE; }
    if (focus_kb == s) { focus_kb = NULL; npressed = 0; last_mods = -1; }
    if (focus_ptr == s) focus_ptr = NULL;
    if (cursor_surf == s) { cursor_surf = NULL; wm_damage((Rect){ 0, 0, SCR_W, SCR_H }); }
    struct wl_resource *cb, *t2;
    wl_resource_for_each_safe(cb, t2, &s->p_frames) wl_resource_destroy(cb);
    wl_resource_for_each_safe(cb, t2, &s->frames) wl_resource_destroy(cb);
    wl_list_remove(&s->link);
    free(s->px);
    free(s);
}

static void comp_create_surface(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    WSurf *s = calloc(1, sizeof *s);
    struct wl_resource *res = s ? wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(r), id) : NULL;
    if (!res) { free(s); wl_client_post_no_memory(c); return; }
    s->res = res;
    s->scale = 1;
    wl_list_init(&s->p_frames);
    wl_list_init(&s->frames);
    wl_list_init(&s->children);
    wl_list_insert(&surfaces, &s->link);
    wl_resource_set_implementation(res, &surface_impl, s, surface_gone);
    xw_surface_new(s);
}

/* wl_region: area input/opaque diabaikan (seluruh surface dianggap aktif) */
static void rg_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void rg_op(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {}
static const struct wl_region_interface region_impl = { .destroy = rg_destroy, .add = rg_op, .subtract = rg_op };

static void comp_create_region(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *res = wl_resource_create(c, &wl_region_interface, 1, id);
    if (!res) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(res, &region_impl, NULL, NULL);
}

static const struct wl_compositor_interface compositor_impl = {
    .create_surface = comp_create_surface, .create_region = comp_create_region,
};

static void bind_compositor(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    struct wl_resource *r = wl_resource_create(c, &wl_compositor_interface, ver, id);
    if (r) wl_resource_set_implementation(r, &compositor_impl, NULL, NULL);
}

/* ======================================================= subsurface */
static void sub_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }

static void sub_pos(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y)
{
    WSub *b = wl_resource_get_user_data(r);
    if (!b) return;
    b->px = CLAMP(x, -SCR_W, SCR_W); b->py = CLAMP(y, -SCR_H, SCR_H); b->ppos = 1;
}

static void sub_place(struct wl_client *c, struct wl_resource *r, struct wl_resource *sib)
{
    WSub *b = wl_resource_get_user_data(r);
    if (!b || !b->parent || !sib) return;
    WSurf *t = wl_resource_get_user_data(sib);
    if (t == b->parent) {           /* tepat di atas parent = paling bawah di antara anak */
        wl_list_remove(&b->link);
        wl_list_insert(&b->parent->children, &b->link);
    } else if (t && t->sub && t->sub->parent == b->parent && t->sub != b) {
        wl_list_remove(&b->link);
        wl_list_insert(&t->sub->link, &b->link);
    }
}

static void sub_place_below(struct wl_client *c, struct wl_resource *r, struct wl_resource *sib)
{
    WSub *b = wl_resource_get_user_data(r);
    if (!b || !b->parent || !sib) return;
    WSurf *t = wl_resource_get_user_data(sib);
    if (t && t->sub && t->sub->parent == b->parent && t->sub != b) {
        wl_list_remove(&b->link);
        wl_list_insert(t->sub->link.prev, &b->link);
    }
}

static void sub_sync(struct wl_client *c, struct wl_resource *r) {}

static const struct wl_subsurface_interface subsurface_impl = {
    .destroy = sub_destroy, .set_position = sub_pos, .place_above = sub_place,
    .place_below = sub_place_below, .set_sync = sub_sync, .set_desync = sub_sync,
};

static void sub_gone(struct wl_resource *r)
{
    WSub *b = wl_resource_get_user_data(r);
    if (!b) return;
    if (b->s) { damage_window_of(b->s); b->s->sub = NULL; b->s->role = R_NONE; }
    wl_list_remove(&b->link);
    free(b);
}

static void subc_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }

static void subc_get(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *sr, struct wl_resource *pr)
{
    WSurf *s = wl_resource_get_user_data(sr), *p = wl_resource_get_user_data(pr);
    if (s->role != R_NONE || s == p) { wl_resource_post_error(r, WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE, "role"); return; }
    int depth = 0;
    for (WSurf *q = p; q && q->role == R_SUB && q->sub; ) {
        q = q->sub->parent;
        if (q == s || ++depth > 32) { wl_resource_post_error(r, WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE, "cycle"); return; }
    }
    WSub *b = calloc(1, sizeof *b);
    struct wl_resource *res = b ? wl_resource_create(c, &wl_subsurface_interface, 1, id) : NULL;
    if (!res) { free(b); wl_client_post_no_memory(c); return; }
    b->res = res; b->s = s; b->parent = p;
    s->role = R_SUB; s->sub = b;
    wl_list_insert(p->children.prev, &b->link);
    wl_resource_set_implementation(res, &subsurface_impl, b, sub_gone);
}

static const struct wl_subcompositor_interface subcompositor_impl = { .destroy = subc_destroy, .get_subsurface = subc_get };

static void bind_subcompositor(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    struct wl_resource *r = wl_resource_create(c, &wl_subcompositor_interface, ver, id);
    if (r) wl_resource_set_implementation(r, &subcompositor_impl, NULL, NULL);
}

/* ======================================================= output */
static void out_release(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static const struct wl_output_interface output_impl = { .release = out_release };

static void bind_output(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    struct wl_resource *r = wl_resource_create(c, &wl_output_interface, ver, id);
    if (!r) return;
    wl_resource_set_implementation(r, &output_impl, NULL, unlink_res);
    wl_list_insert(&outputs, wl_resource_get_link(r));
    int mmw = fb_mm_w > 0 ? fb_mm_w : SCR_W * 254 / 960, mmh = mmw * SCR_H / MAX(SCR_W, 1);
    wl_output_send_geometry(r, 0, 0, mmw, mmh, WL_OUTPUT_SUBPIXEL_UNKNOWN, "Senja", "Layar", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(r, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, SCR_W, SCR_H, 60000);
    if (ver >= 2) wl_output_send_scale(r, S);
    if (ver >= 4) { wl_output_send_name(r, "SENJA-1"); wl_output_send_description(r, "Layar Senja"); }
    if (ver >= 2) wl_output_send_done(r);
}

static void surface_enter_outputs(WSurf *s)
{
    struct wl_resource *r;
    FOR_CLIENT(outputs, r, wl_resource_get_client(s->res)) wl_surface_send_enter(s->res, r);
}

/* ======================================================= seat */
static void p_set_cursor(struct wl_client *c, struct wl_resource *r, uint32_t sr, struct wl_resource *surf, int32_t hx, int32_t hy)
{
    if (!focus_ptr || wl_resource_get_client(focus_ptr->res) != c) return;
    if (!surf) { cursor_surf = NULL; cursor_hidden = 1; wm_damage((Rect){ 0, 0, SCR_W, SCR_H }); return; }
    WSurf *s = wl_resource_get_user_data(surf);
    if (s->role != R_NONE && s->role != R_CURSOR) { wl_resource_post_error(r, WL_POINTER_ERROR_ROLE, "role"); return; }
    s->role = R_CURSOR;
    s->cur_hx = hx; s->cur_hy = hy;
    cursor_surf = s; cursor_hidden = 0; cur_hx = hx; cur_hy = hy;
    wm_damage((Rect){ 0, 0, SCR_W, SCR_H });
}

static void res_release(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static const struct wl_pointer_interface pointer_impl = { .set_cursor = p_set_cursor, .release = res_release };
static const struct wl_keyboard_interface keyboard_impl = { .release = res_release };
static const struct wl_touch_interface touch_impl = { .release = res_release };

static void seat_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *p = wl_resource_create(c, &wl_pointer_interface, wl_resource_get_version(r), id);
    if (!p) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(p, &pointer_impl, NULL, unlink_res);
    wl_list_insert(&pointers, wl_resource_get_link(p));
}

static void seat_keyboard(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *k = wl_resource_create(c, &wl_keyboard_interface, wl_resource_get_version(r), id);
    if (!k) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(k, &keyboard_impl, NULL, unlink_res);
    wl_list_insert(&keyboards, wl_resource_get_link(k));
    if (keymap_fd >= 0) wl_keyboard_send_keymap(k, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, keymap_fd, keymap_size);
    if (wl_resource_get_version(k) >= 4) wl_keyboard_send_repeat_info(k, 30, 400);
    if (focus_kb && wl_resource_get_client(focus_kb->res) == c) {
        struct wl_array keys;
        wl_array_init(&keys);
        wl_keyboard_send_enter(k, serial(), focus_kb->res, &keys);
        wl_array_release(&keys);
        last_mods = -1;
        send_mods(focus_kb, 1);
    }
}

static void seat_touch(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *t = wl_resource_create(c, &wl_touch_interface, wl_resource_get_version(r), id);
    if (t) wl_resource_set_implementation(t, &touch_impl, NULL, NULL);
}

static const struct wl_seat_interface seat_impl = {
    .get_pointer = seat_pointer, .get_keyboard = seat_keyboard, .get_touch = seat_touch, .release = res_release,
};

static void bind_seat(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    struct wl_resource *r = wl_resource_create(c, &wl_seat_interface, ver, id);
    if (!r) return;
    wl_resource_set_implementation(r, &seat_impl, NULL, NULL);
    wl_seat_send_capabilities(r, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    if (ver >= 2) wl_seat_send_name(r, "seat0");
}

/* ======================================================= clipboard (wl_data_device) */
static struct wl_resource *sel_source;      /* sumber selection milik klien */
static char *sel_buf;
static int sel_len;
static struct wl_event_source *sel_ev;
static int sel_fd = -1;

static const char *TEXT_MIMES[] = { "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "TEXT", "STRING", NULL };

typedef struct { char *mime[16]; int n; } SrcData;

static void src_offer(struct wl_client *c, struct wl_resource *r, const char *mime)
{
    SrcData *d = wl_resource_get_user_data(r);
    if (d->n < 16) d->mime[d->n++] = strdup(mime);
}
static void src_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void src_actions(struct wl_client *c, struct wl_resource *r, uint32_t a) {}
static const struct wl_data_source_interface source_impl = { .offer = src_offer, .destroy = src_destroy, .set_actions = src_actions };

static void src_gone(struct wl_resource *r)
{
    SrcData *d = wl_resource_get_user_data(r);
    for (int i = 0; i < d->n; i++) free(d->mime[i]);
    free(d);
    if (sel_source == r) sel_source = NULL;
}

static void ddm_create_source(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    SrcData *d = calloc(1, sizeof *d);
    struct wl_resource *s = d ? wl_resource_create(c, &wl_data_source_interface, wl_resource_get_version(r), id) : NULL;
    if (!s) { free(d); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(s, &source_impl, d, src_gone);
}

static int sel_readable(int fd, uint32_t mask, void *data)
{
    char tmp[4096];
    ssize_t n = read(fd, tmp, sizeof tmp);
    if (n > 0 && sel_len < (1 << 22)) {
        char *nb = realloc(sel_buf, sel_len + n + 1);
        if (nb) { memcpy(nb + sel_len, tmp, n); sel_buf = nb; sel_len += n; }
        return 0;
    }
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
    wl_event_source_remove(sel_ev);
    sel_ev = NULL;
    sel_fd = -1;
    close(fd);
    if (sel_buf) {
        char *t = sel_buf; int len = sel_len;
        sel_buf = NULL; sel_len = 0;
        struct wl_resource *keep = sel_source;
        clipboard_set(t, len);      /* teks dari aplikasi Wayland menjadi clipboard Senja */
        sel_source = keep;
        free(t);
    }
    return 0;
}

static void dd_set_selection(struct wl_client *c, struct wl_resource *r, struct wl_resource *src, uint32_t sr)
{
    if (sel_source && sel_source != src) wl_data_source_send_cancelled(sel_source);
    sel_source = src;
    if (!src) return;
    SrcData *d = wl_resource_get_user_data(src);
    const char *mime = NULL;
    for (int k = 0; TEXT_MIMES[k] && !mime; k++)
        for (int i = 0; i < d->n; i++) if (!strcmp(d->mime[i], TEXT_MIMES[k])) { mime = d->mime[i]; break; }
    if (!mime) return;
    int p[2];
    if (pipe2(p, O_CLOEXEC | O_NONBLOCK) < 0) return;
    wl_data_source_send_send(src, mime, p[1]);
    close(p[1]);
    free(sel_buf); sel_buf = NULL; sel_len = 0;
    if (sel_ev) { wl_event_source_remove(sel_ev); close(sel_fd); }
    sel_fd = p[0];
    sel_ev = wl_event_loop_add_fd(EL, p[0], WL_EVENT_READABLE, sel_readable, NULL);
}

static void dd_start_drag(struct wl_client *c, struct wl_resource *r, struct wl_resource *src,
                          struct wl_resource *origin, struct wl_resource *icon, uint32_t sr)
{
    if (src) wl_data_source_send_cancelled(src);   /* drag & drop belum didukung */
}

static const struct wl_data_device_interface device_impl = {
    .start_drag = dd_start_drag, .set_selection = dd_set_selection, .release = res_release,
};

/* offer dari Senja: isi g_clipboard */
static void of_accept(struct wl_client *c, struct wl_resource *r, uint32_t sr, const char *m) {}

static void of_receive(struct wl_client *c, struct wl_resource *r, const char *mime, int32_t fd)
{
    if (!g_clipboard) { close(fd); return; }
    pid_t pid = fork();
    if (pid == 0) {
        /* tutup semua fd warisan selain fd tujuan: isi clipboard hanya untuk klien ini */
        DIR *fd_d = opendir("/proc/self/fd");
        if (fd_d) {
            int dfd = dirfd(fd_d);
            struct dirent *de;
            while ((de = readdir(fd_d))) {
                if (de->d_name[0] == '.') continue;
                int f = atoi(de->d_name);
                if (f != fd && f != dfd) close(f);
            }
            closedir(fd_d);
        }
        int fl = fcntl(fd, F_GETFL);
        if (fl >= 0) fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
        const char *p = g_clipboard;
        size_t n = strlen(p);
        while (n) { ssize_t k = write(fd, p, n); if (k <= 0) { if (k < 0 && errno == EINTR) continue; break; } p += k; n -= k; }
        close(fd);
        _exit(0);
    }
    if (pid > 0) { close(fd); return; }
    /* fork gagal: satu kali tulis tanpa memblokir loop event */
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    ssize_t k = write(fd, g_clipboard, strlen(g_clipboard));
    (void)k;
    close(fd);
}
static void of_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void of_finish(struct wl_client *c, struct wl_resource *r) {}
static void of_actions(struct wl_client *c, struct wl_resource *r, uint32_t a, uint32_t p) {}
static const struct wl_data_offer_interface offer_impl = {
    .accept = of_accept, .receive = of_receive, .destroy = of_destroy, .finish = of_finish, .set_actions = of_actions,
};

static void offer_selection(struct wl_resource *dev)
{
    if (!g_clipboard || !*g_clipboard) { wl_data_device_send_selection(dev, NULL); return; }
    struct wl_client *c = wl_resource_get_client(dev);
    struct wl_resource *o = wl_resource_create(c, &wl_data_offer_interface, wl_resource_get_version(dev), 0);
    if (!o) return;
    wl_resource_set_implementation(o, &offer_impl, NULL, NULL);
    wl_data_device_send_data_offer(dev, o);
    for (int k = 0; TEXT_MIMES[k]; k++) wl_data_offer_send_offer(o, TEXT_MIMES[k]);
    wl_data_device_send_selection(dev, o);
}

static void xw_clip_changed(void);

void wl_clipboard_changed(void)
{
    if (!D) return;
    xw_clip_changed();              /* aplikasi X11 */
    if (!focus_kb) return;
    struct wl_resource *r;
    FOR_CLIENT(data_devices, r, wl_resource_get_client(focus_kb->res)) offer_selection(r);
}

static void ddm_get_device(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *seat)
{
    struct wl_resource *d = wl_resource_create(c, &wl_data_device_interface, wl_resource_get_version(r), id);
    if (!d) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(d, &device_impl, NULL, unlink_res);
    wl_list_insert(&data_devices, wl_resource_get_link(d));
    if (focus_kb && wl_resource_get_client(focus_kb->res) == c) offer_selection(d);
}

static const struct wl_data_device_manager_interface ddm_impl = {
    .create_data_source = ddm_create_source, .get_data_device = ddm_get_device,
};

static void bind_ddm(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    struct wl_resource *r = wl_resource_create(c, &wl_data_device_manager_interface, ver, id);
    if (r) wl_resource_set_implementation(r, &ddm_impl, NULL, NULL);
}

/* ======================================================= xdg_positioner */
static void pos_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void pos_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) { Pos *p = wl_resource_get_user_data(r); p->w = CLAMP(w, 0, 65536); p->h = CLAMP(h, 0, 65536); }
static void pos_rect(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{ Pos *p = wl_resource_get_user_data(r); p->ax = CLAMP(x, -65536, 65536); p->ay = CLAMP(y, -65536, 65536); p->aw = CLAMP(w, 0, 65536); p->ah = CLAMP(h, 0, 65536); }
static void pos_anchor(struct wl_client *c, struct wl_resource *r, uint32_t a) { Pos *p = wl_resource_get_user_data(r); p->anchor = a; }
static void pos_gravity(struct wl_client *c, struct wl_resource *r, uint32_t g) { Pos *p = wl_resource_get_user_data(r); p->gravity = g; }
static void pos_adj(struct wl_client *c, struct wl_resource *r, uint32_t a) { Pos *p = wl_resource_get_user_data(r); p->adj = a; }
static void pos_offset(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y) { Pos *p = wl_resource_get_user_data(r); p->ox = CLAMP(x, -65536, 65536); p->oy = CLAMP(y, -65536, 65536); }
static void pos_reactive(struct wl_client *c, struct wl_resource *r) {}
static void pos_psize(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) {}
static void pos_pconf(struct wl_client *c, struct wl_resource *r, uint32_t s) {}
static const struct xdg_positioner_interface positioner_impl = {
    .destroy = pos_destroy, .set_size = pos_size, .set_anchor_rect = pos_rect, .set_anchor = pos_anchor,
    .set_gravity = pos_gravity, .set_constraint_adjustment = pos_adj, .set_offset = pos_offset,
    .set_reactive = pos_reactive, .set_parent_size = pos_psize, .set_parent_configure = pos_pconf,
};
static void free_data(struct wl_resource *r) { free(wl_resource_get_user_data(r)); }

enum { A_NONE, A_TOP, A_BOTTOM, A_LEFT, A_RIGHT, A_TL, A_BL, A_TR, A_BR };
static int is_top(int a) { return a == A_TOP || a == A_TL || a == A_TR; }
static int is_bottom(int a) { return a == A_BOTTOM || a == A_BL || a == A_BR; }
static int is_left(int a) { return a == A_LEFT || a == A_TL || a == A_BL; }
static int is_right(int a) { return a == A_RIGHT || a == A_TR || a == A_BR; }
static int flip_h(int a) { static const int m[] = { A_NONE, A_TOP, A_BOTTOM, A_RIGHT, A_LEFT, A_TR, A_BR, A_TL, A_BL }; return a >= 0 && a <= 8 ? m[a] : a; }
static int flip_v(int a) { static const int m[] = { A_NONE, A_BOTTOM, A_TOP, A_LEFT, A_RIGHT, A_BL, A_TL, A_BR, A_TR }; return a >= 0 && a <= 8 ? m[a] : a; }

static void place(const Pos *p, int anchor, int gravity, int *x, int *y)
{
    int px = p->ax + p->aw / 2, py = p->ay + p->ah / 2;
    if (is_top(anchor)) py = p->ay;
    if (is_bottom(anchor)) py = p->ay + p->ah;
    if (is_left(anchor)) px = p->ax;
    if (is_right(anchor)) px = p->ax + p->aw;
    *x = px - p->w / 2; *y = py - p->h / 2;
    if (is_top(gravity)) *y = py - p->h;
    if (is_bottom(gravity)) *y = py;
    if (is_left(gravity)) *x = px - p->w;
    if (is_right(gravity)) *x = px;
    *x += p->ox; *y += p->oy;
}

/* posisi popup relatif ke geometri parent; dijaga agar tetap di layar */
static void popup_position(XSurf *x)
{
    if (!x->parent) return;
    Pos *p = &x->pos;
    int ox, oy, pgx, pgy, pgw, pgh;
    XSurf *par = x->parent;
    geo_origin(par, &ox, &oy);
    geo_get(par, &pgx, &pgy, &pgw, &pgh);
    /* batas layar dalam koordinat logis relatif terhadap geometri parent */
    int bx0 = -ox / S, by0 = (MB_H - oy) / S, bx1 = (SCR_W - ox) / S, by1 = (SCR_H - oy) / S;
    int a = p->anchor, g = p->gravity, px, py;
    place(p, a, g, &px, &py);
    if ((px < bx0 || px + p->w > bx1) && (p->adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X)) {
        int fx, fy;
        place(p, flip_h(a), flip_h(g), &fx, &fy);
        if (fx >= bx0 && fx + p->w <= bx1) { px = fx; a = flip_h(a); g = flip_h(g); }
    }
    if ((py < by0 || py + p->h > by1) && (p->adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y)) {
        int fx, fy;
        place(p, flip_v(a), flip_v(g), &fx, &fy);
        if (fy >= by0 && fy + p->h <= by1) py = fy;
    }
    if (p->adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X) {
        if (px + p->w > bx1) px = bx1 - p->w;
        if (px < bx0) px = bx0;
    }
    if (p->adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y) {
        if (py + p->h > by1) py = by1 - p->h;
        if (py < by0) py = by0;
    }
    x->pop_x = px; x->pop_y = py;
}

/* ======================================================= xdg_surface */
static void send_configure(XSurf *x, int force)
{
    if (!x->role_res) return;
    if (x->kind == 1) {
        int w = 0, h = 0, st = 0;
        Window *win = x->win;
        if (win) { w = win->w / S; h = (win->h - WTB(win)) / S; }
        XSurf *fr = focus_kb && focus_kb->xdg ? root_of(focus_kb->xdg) : NULL;
        if (fr == x) st |= 1;
        if (win && win->maximized) st |= 2;
        if (!force && x->configured && w == x->cfg_w && h == x->cfg_h && st == x->cfg_states) return;
        x->cfg_w = w; x->cfg_h = h; x->cfg_states = st;
        struct wl_array states;
        wl_array_init(&states);
        uint32_t *v;
        if (st & 1) { v = wl_array_add(&states, 4); if (v) *v = XDG_TOPLEVEL_STATE_ACTIVATED; }
        if (st & 2) { v = wl_array_add(&states, 4); if (v) *v = XDG_TOPLEVEL_STATE_MAXIMIZED; }
        xdg_toplevel_send_configure(x->role_res, w, h, &states);
        wl_array_release(&states);
        if (x->deco) zxdg_toplevel_decoration_v1_send_configure(x->deco, x->ssd ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE : ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    } else if (x->kind == 2) {
        popup_position(x);
        xdg_popup_send_configure(x->role_res, x->pop_x, x->pop_y, x->pos.w, x->pos.h);
    }
    x->sent = serial();
    xdg_surface_send_configure(x->res, x->sent);
    x->configured = 1;
}

static void popup_ungrab(XSurf *x)
{
    for (int i = 0; i < ngrab; i++)
        if (grabs[i] == x) { memmove(&grabs[i], &grabs[i + 1], (ngrab - i - 1) * sizeof *grabs); ngrab--; i--; }
}

static void xs_unmap(XSurf *x)
{
    popup_ungrab(x);
    if (x->win) {
        Window *w = x->win;
        w->data = NULL;
        x->win = NULL;
        wm_close(w, 1);
    }
    x->mapped = 0;
    x->configured = 0;
    if (focus_kb && x->s == focus_kb) { focus_kb = NULL; npressed = 0; last_mods = -1; }
}

static void update_frame(XSurf *x)
{
    Window *w = x->win;
    int gx, gy, gw, gh;
    geo_get(x, &gx, &gy, &gw, &gh);
    if (gw <= 0 || gh <= 0) return;
    Rect b = { 0, 0, 0, 0 };
    tree_bounds(x->s, 0, 0, &b);
    if (w->bare) {
        w->ext[0] = MAX(0, gx * S - b.x);
        w->ext[1] = MAX(0, gy * S - b.y);
        w->ext[2] = MAX(0, b.x + b.w - (gx + gw) * S);
        w->ext[3] = MAX(0, b.y + b.h - (gy + gh) * S);
    }
    int fx = w->x, fy = w->y;
    if (x->kind == 2 && x->parent && x->parent->win) {
        int ox, oy;
        geo_origin(x->parent, &ox, &oy);
        fx = ox + x->pop_x * S; fy = oy + x->pop_y * S;
    }
    if (x->kind == 4 && x->xw) { fx = xw_x(x->xw) ; fy = xw_y(x->xw); }
    if (x->kind == 3 && x->xpend) {         /* X belum menggambar ukuran yang diminta Senja */
        if (gw == x->cfg_w && gh == x->cfg_h) x->xpend = 0;
        else { if (fx != w->x || fy != w->y) wm_set_frame(w, fx, fy, w->w, w->h); return; }
    }
    /* configure terbaru belum di-ack: buffer ini masih ukuran lama (mis. sedang di-resize).
       Ukuran jendela tetap mengikuti Senja sampai klien menyusul. */
    if (x->kind == 1 && x->acked != x->sent) {
        if (fx != w->x || fy != w->y) wm_set_frame(w, fx, fy, w->w, w->h);
        return;
    }
    wm_set_frame(w, fx, fy, gw * S, gh * S + WTB(w));
}

static void app_name(XSurf *x)
{
    if (!x->win) return;
    const char *id = x->app_id[0] ? x->app_id : x->title;
    const char *dot = strrchr(id, '.');
    if (dot && dot[1] && x->app_id[0]) id = dot + 1;
    snprintf(x->win->appname, sizeof x->win->appname, "%s", id);
    char *a = x->win->appname;
    for (char *q = a; *q; q++) if (*q == '-' || *q == '_') *q = ' ';
    if (a[0] >= 'a' && a[0] <= 'z') a[0] -= 32;
}

static void xs_map(XSurf *x)
{
    int gx, gy, gw, gh;
    geo_get(x, &gx, &gy, &gw, &gh);
    if (gw <= 0 || gh <= 0) return;
    Window *w;
    if (x->kind == 1) {
        if (x->ssd) w = wm_open(&APP_WAYLAND, gw * S, gh * S);
        else {
            Rect wa = wm_work_area();
            int fw = MIN(gw * S, wa.w), fh = MIN(gh * S, wa.h);
            w = wm_open_bare(&APP_WAYLAND, MAX((SCR_W - fw) / 2, 0), wa.y + MAX((wa.h - fh) / 3, 0), fw, fh, 0);
        }
        if (!w) return;
        w->data = x;
        x->win = w;
        if (x->title[0]) wm_set_title(w, x->title);
        app_name(x);
        if (w->w != gw * S || w->h != gh * S + WTB(w)) wm_set_frame(w, w->x, w->y, gw * S, gh * S + WTB(w));
        wm_focus(w);
        if (x->want_max) wm_maximize(w, 1);
    } else {
        if (!x->parent || !x->parent->win) return;
        int ox, oy;
        geo_origin(x->parent, &ox, &oy);
        Rect wa = wm_work_area();
        int fw = MIN(gw * S, wa.w), fh = MIN(gh * S, wa.h);
        w = wm_open_bare(&APP_WAYLAND, ox + x->pop_x * S, oy + x->pop_y * S, fw, fh, 1);
        if (!w) return;
        w->data = x;
        w->nofocus = !x->grab;
        w->owner = x->parent->win;
        x->win = w;
        snprintf(w->appname, sizeof w->appname, "%s", x->parent->win->appname);
    }
    x->mapped = 1;
    update_frame(x);
    surface_enter_outputs(x->s);
    damage_window_of(x->s);
}

static void xs_commit(XSurf *x)
{
    if (x->pgeo) { x->gx = x->pgx; x->gy = x->pgy; x->gw = x->pgw; x->gh = x->pgh; x->geo = 1; x->pgeo = 0; }
    if (!x->kind) return;
    WSurf *s = x->s;
    if (!x->configured) { send_configure(x, 1); return; }      /* commit awal: kirim ukuran */
    if (!s->px) { if (x->mapped) xs_unmap(x); return; }       /* buffer NULL = sembunyikan */
    if (!x->mapped) { xs_map(x); return; }
    if (x->win) { update_frame(x); damage_window_of(s); }
}

static void xs_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }

static void tl_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void tl_parent(struct wl_client *c, struct wl_resource *r, struct wl_resource *p) {}
static void tl_title(struct wl_client *c, struct wl_resource *r, const char *t)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (!x) return;
    snprintf(x->title, sizeof x->title, "%s", t);
    if (x->win) { wm_set_title(x->win, t); if (!x->app_id[0]) app_name(x); }
}
static void tl_app_id(struct wl_client *c, struct wl_resource *r, const char *id)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (!x) return;
    snprintf(x->app_id, sizeof x->app_id, "%s", id);
    app_name(x);
    wm_menus_changed();
}
static void tl_menu(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t sr, int32_t x, int32_t y) {}
static void tl_move(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t sr)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (x && x->win) { buttons_down = 0; wm_begin_move(x->win); }
}
static void tl_resize(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t sr, uint32_t edges)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (!x || !x->win) return;
    int e = 0;
    if (edges & XDG_TOPLEVEL_RESIZE_EDGE_LEFT) e |= 1;
    if (edges & XDG_TOPLEVEL_RESIZE_EDGE_RIGHT) e |= 2;
    if (edges & XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM) e |= 4;
    if (edges & XDG_TOPLEVEL_RESIZE_EDGE_TOP) e |= 8;
    buttons_down = 0;
    wm_begin_resize(x->win, e);
}
static void tl_max_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) {}
static void tl_min_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (x && x->win) { x->win->min_w = MAX(CLAMP(w, 0, MAX(SCR_W, 1)) * S, SC(120)); x->win->min_h = MAX(CLAMP(h, 0, MAX(SCR_H, 1)) * S, SC(60)) + WTB(x->win); }
}
static void tl_set_max(struct wl_client *c, struct wl_resource *r)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (!x) return;
    x->want_max = 1;
    if (x->win) wm_maximize(x->win, 1);
    send_configure(x, 0);
}
static void tl_unset_max(struct wl_client *c, struct wl_resource *r)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (!x) return;
    x->want_max = 0;
    if (x->win) wm_maximize(x->win, 0);
    send_configure(x, 1);
}
static void tl_set_fs(struct wl_client *c, struct wl_resource *r, struct wl_resource *out) { tl_set_max(c, r); }
static void tl_set_min(struct wl_client *c, struct wl_resource *r)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (x && x->win) wm_minimize(x->win);
}
static const struct xdg_toplevel_interface toplevel_impl = {
    .destroy = tl_destroy, .set_parent = tl_parent, .set_title = tl_title, .set_app_id = tl_app_id,
    .show_window_menu = tl_menu, .move = tl_move, .resize = tl_resize, .set_max_size = tl_max_size,
    .set_min_size = tl_min_size, .set_maximized = tl_set_max, .unset_maximized = tl_unset_max,
    .set_fullscreen = tl_set_fs, .unset_fullscreen = tl_unset_max, .set_minimized = tl_set_min,
};

static void role_gone(struct wl_resource *r)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (!x) return;
    xs_unmap(x);
    x->role_res = NULL;
    if (x->deco) wl_resource_set_user_data(x->deco, NULL), x->deco = NULL;
    /* popup anak dari jendela ini ikut tertutup */
    for (int i = ngrab - 1; i >= 0; i--) if (grabs[i]->parent == x) xdg_popup_send_popup_done(grabs[i]->role_res);
}

static void xs_get_toplevel(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    XSurf *x = wl_resource_get_user_data(r);
    struct wl_resource *t = wl_resource_create(c, &xdg_toplevel_interface, wl_resource_get_version(r), id);
    if (!t) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(t, &toplevel_impl, x, role_gone);
    x->role_res = t;
    x->kind = 1;
    x->ssd = 0;                     /* tanpa xdg-decoration: klien menggambar dekorasi sendiri (GTK) */
}

static void pp_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void pp_grab(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t sr)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (!x || x->grab || ngrab >= 16) return;
    x->grab = 1;
    grabs[ngrab++] = x;
    if (x->win) { x->win->nofocus = 0; wm_focus(x->win); }
}
static void pp_reposition(struct wl_client *c, struct wl_resource *r, struct wl_resource *pos, uint32_t token)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (!x) return;
    x->pos = *(Pos *)wl_resource_get_user_data(pos);
    xdg_popup_send_repositioned(r, token);
    send_configure(x, 1);
}
static const struct xdg_popup_interface popup_impl = { .destroy = pp_destroy, .grab = pp_grab, .reposition = pp_reposition };

static void xs_get_popup(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *parent, struct wl_resource *pos)
{
    XSurf *x = wl_resource_get_user_data(r);
    struct wl_resource *p = wl_resource_create(c, &xdg_popup_interface, wl_resource_get_version(r), id);
    if (!p) { wl_client_post_no_memory(c); return; }
    XSurf *par = parent ? wl_resource_get_user_data(parent) : NULL;
    int bad = (!par || par == x), n = 0;
    for (XSurf *q = par; !bad && q && n++ < 256; q = q->parent)
        if (q == x) bad = 1;
    if (bad) { wl_resource_destroy(p); return; }
    wl_resource_set_implementation(p, &popup_impl, x, role_gone);
    x->role_res = p;
    x->kind = 2;
    x->parent = par;
    x->pos = *(Pos *)wl_resource_get_user_data(pos);
}

static void xs_geometry(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    XSurf *s = wl_resource_get_user_data(r);
    s->pgx = CLAMP(x, -SCR_W, SCR_W); s->pgy = CLAMP(y, -SCR_H, SCR_H);
    s->pgw = CLAMP(w, 1, MAX(SCR_W, 1)); s->pgh = CLAMP(h, 1, MAX(SCR_H, 1)); s->pgeo = 1;
}

static void xs_ack(struct wl_client *c, struct wl_resource *r, uint32_t sr)
{
    XSurf *x = wl_resource_get_user_data(r);
    x->acked = sr;
}

static const struct xdg_surface_interface xdg_surface_impl = {
    .destroy = xs_destroy, .get_toplevel = xs_get_toplevel, .get_popup = xs_get_popup,
    .set_window_geometry = xs_geometry, .ack_configure = xs_ack,
};

static void xs_gone(struct wl_resource *r)
{
    XSurf *x = wl_resource_get_user_data(r);
    xs_unmap(x);
    if (x->s) { x->s->xdg = NULL; x->s->role = R_NONE; }
    if (x->role_res) wl_resource_set_user_data(x->role_res, NULL);
    if (x->deco) wl_resource_set_user_data(x->deco, NULL);
    for (int i = 0; i < ngrab; i++) if (grabs[i] == x) popup_ungrab(x);
    /* popup yang menunjuk parent ini kehilangan parent */
    WSurf *s;
    wl_list_for_each(s, &surfaces, link)
        if (s->xdg && s->xdg != x && s->xdg->parent == x) s->xdg->parent = NULL;
    free(x);
}

static void wm_base_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }

static void wm_base_positioner(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    Pos *p = calloc(1, sizeof *p);
    struct wl_resource *res = p ? wl_resource_create(c, &xdg_positioner_interface, wl_resource_get_version(r), id) : NULL;
    if (!res) { free(p); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(res, &positioner_impl, p, free_data);
}

static void wm_base_get_surface(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *sr)
{
    WSurf *s = wl_resource_get_user_data(sr);
    if (s->role != R_NONE) { wl_resource_post_error(r, XDG_WM_BASE_ERROR_ROLE, "role"); return; }
    XSurf *x = calloc(1, sizeof *x);
    struct wl_resource *res = x ? wl_resource_create(c, &xdg_surface_interface, wl_resource_get_version(r), id) : NULL;
    if (!res) { free(x); wl_client_post_no_memory(c); return; }
    x->res = res;
    x->s = s;
    s->role = R_XDG;
    s->xdg = x;
    wl_resource_set_implementation(res, &xdg_surface_impl, x, xs_gone);
}

static void wm_base_pong(struct wl_client *c, struct wl_resource *r, uint32_t sr) {}

static const struct xdg_wm_base_interface wm_base_impl = {
    .destroy = wm_base_destroy, .create_positioner = wm_base_positioner,
    .get_xdg_surface = wm_base_get_surface, .pong = wm_base_pong,
};

static void bind_wm_base(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    struct wl_resource *r = wl_resource_create(c, &xdg_wm_base_interface, ver, id);
    if (r) wl_resource_set_implementation(r, &wm_base_impl, NULL, NULL);
}

/* ======================================================= xdg-decoration */
static void deco_set(XSurf *x, int ssd)
{
    if (!x) return;
    x->ssd = ssd;
    if (x->win && x->win->bare == ssd) {        /* mode berubah setelah tampil: ganti bingkai */
        Window *w = x->win;
        int gx, gy, gw, gh;
        geo_get(x, &gx, &gy, &gw, &gh);
        w->bare = !ssd;
        memset(w->ext, 0, sizeof w->ext);
        wm_set_frame(w, w->x, w->y, gw * S, gh * S + WTB(w));
        surf_alloc(&w->surf, w->w, MAX(w->h - WTB(w), 1));
        w->dirty = 1;
    }
    if (x->configured) send_configure(x, 1);
}

static void deco_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void deco_mode(struct wl_client *c, struct wl_resource *r, uint32_t m)
{
    deco_set(wl_resource_get_user_data(r), m == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}
static void deco_unset(struct wl_client *c, struct wl_resource *r) { deco_set(wl_resource_get_user_data(r), 1); }
static const struct zxdg_toplevel_decoration_v1_interface deco_impl = { .destroy = deco_destroy, .set_mode = deco_mode, .unset_mode = deco_unset };

static void deco_gone(struct wl_resource *r)
{
    XSurf *x = wl_resource_get_user_data(r);
    if (x) x->deco = NULL;
}

static void decom_destroy(struct wl_client *c, struct wl_resource *r) { wl_resource_destroy(r); }
static void decom_get(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *tl)
{
    XSurf *x = wl_resource_get_user_data(tl);
    struct wl_resource *d = wl_resource_create(c, &zxdg_toplevel_decoration_v1_interface, wl_resource_get_version(r), id);
    if (!d) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(d, &deco_impl, x, deco_gone);
    if (!x) return;
    x->deco = d;
    x->ssd = 1;                     /* bawaan: bingkai dari Senja (seperti aplikasi Senja lain) */
    if (x->configured) send_configure(x, 1);
}
static const struct zxdg_decoration_manager_v1_interface decom_impl = { .destroy = decom_destroy, .get_toplevel_decoration = decom_get };

static void bind_decom(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    struct wl_resource *r = wl_resource_create(c, &zxdg_decoration_manager_v1_interface, ver, id);
    if (r) wl_resource_set_implementation(r, &decom_impl, NULL, NULL);
}

#ifdef SDE_XWAYLAND
#include "xwm.inc"
#else
static void xw_commit(XSurf *x) {}
static void xw_surface_new(WSurf *s) {}
static void xw_surface_gone(WSurf *s) {}
static void xw_close(XSurf *x) {}
static void xw_resize(XSurf *x) {}
static int xw_x(struct XWin *xw) { return 0; }
static int xw_y(struct XWin *xw) { return 0; }
static void xw_setup(void) {}
static void xw_tick(void) {}
static void xw_quit(void) {}
static void xw_clip_changed(void) {}
#endif

/* ======================================================= API untuk WM */
/* Aplikasi Flatpak berjalan sebagai user "senja" (bukan root): beri socket kedua
   di runtime dir miliknya, /run/user/<uid>/wayland-0. */
static void add_user_socket(void)
{
    struct passwd *pw = getpwnam("senja");
    if (!pw || !pw->pw_uid) return;
    char dir[64], path[108];
    snprintf(dir, sizeof dir, "/run/user/%d", (int)pw->pw_uid);
    mkdir("/run/user", 0755);
    mkdir(dir, 0700);
    if (chown(dir, pw->pw_uid, pw->pw_gid) < 0) return;
    snprintf(path, sizeof path, "%s/wayland-0", dir);
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || chown(path, pw->pw_uid, pw->pw_gid) < 0 ||
        listen(fd, 128) < 0 || wl_display_add_socket_fd(D, fd) < 0) {
        close(fd);
        unlink(path);
        return;
    }
    fprintf(stderr, "sde: socket Wayland untuk %s di %s\n", pw->pw_name, path);
}

int wl_init(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) {
        mkdir("/run/user", 0755);
        char p[64];
        snprintf(p, sizeof p, "/run/user/%d", (int)getuid());
        mkdir(p, 0700);
        setenv("XDG_RUNTIME_DIR", p, 1);
    }
    D = wl_display_create();
    if (!D) return -1;
    const char *sock = wl_display_add_socket_auto(D);
    if (!sock) { fprintf(stderr, "sde: socket Wayland gagal dibuat\n"); wl_display_destroy(D); D = NULL; return -1; }
    EL = wl_display_get_event_loop(D);
    wl_list_init(&surfaces); wl_list_init(&pointers); wl_list_init(&keyboards);
    wl_list_init(&outputs); wl_list_init(&data_devices);
    wl_display_init_shm(D);
    wl_global_create(D, &wl_compositor_interface, 5, NULL, bind_compositor);
    wl_global_create(D, &wl_subcompositor_interface, 1, NULL, bind_subcompositor);
    wl_global_create(D, &wl_output_interface, 4, NULL, bind_output);
    wl_global_create(D, &wl_seat_interface, 7, NULL, bind_seat);
    wl_global_create(D, &wl_data_device_manager_interface, 3, NULL, bind_ddm);
    wl_global_create(D, &xdg_wm_base_interface, 3, NULL, bind_wm_base);
    wl_global_create(D, &zxdg_decoration_manager_v1_interface, 1, NULL, bind_decom);

    keymap_size = (int)sizeof KEYMAP_US;
    keymap_fd = memfd_create("senja-keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (keymap_fd >= 0) {
        if (write(keymap_fd, KEYMAP_US, keymap_size) != keymap_size) { close(keymap_fd); keymap_fd = -1; }
        else fcntl(keymap_fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
    }
    add_user_socket();
    setenv("WAYLAND_DISPLAY", sock, 1);
    xw_setup();                     /* aplikasi X11 (bila paket xwayland terpasang) */
    /* toolkit: pakai Wayland bila ada */
    setenv("GDK_BACKEND", "wayland", 0);
    setenv("QT_QPA_PLATFORM", "wayland", 0);
    setenv("SDL_VIDEODRIVER", "wayland", 0);
    setenv("MOZ_ENABLE_WAYLAND", "1", 0);
    setenv("ELECTRON_OZONE_PLATFORM_HINT", "wayland", 0);
    setenv("XDG_SESSION_TYPE", "wayland", 0);
    setenv("XDG_CURRENT_DESKTOP", "Senja", 0);
    fprintf(stderr, "sde: compositor Wayland di %s/%s\n", getenv("XDG_RUNTIME_DIR"), sock);
    return 0;
}

int wl_fd(void) { return EL ? wl_event_loop_get_fd(EL) : -1; }
void wl_dispatch(void) { if (EL) wl_event_loop_dispatch(EL, 0); }
void wl_flush(void)
{
    if (D) wl_display_flush_clients(D);
#ifdef SDE_XWAYLAND
    if (XC) xcb_flush(XC);
#endif
}

void wl_tick(void)
{
    if (!D) return;
    /* fokus keyboard mengikuti jendela aktif Senja */
    Window *f = wm_focused();
    /* fokus pindah ke jendela lain saat menu terbuka: tutup menu (popup dengan grab) */
    if (ngrab && f) {
        int in = 0;
        for (int i = 0; i < ngrab; i++) if (grabs[i]->win == f || !grabs[i]->win) in = 1;   /* belum tampil: tunggu */
        if (!in) {
            for (int i = ngrab - 1; i >= 0; i--) if (grabs[i]->role_res) xdg_popup_send_popup_done(grabs[i]->role_res);
            ngrab = 0;
        }
    }
    WSurf *want = NULL;
    if (f && f->app == &APP_WAYLAND && f->data) want = ((XSurf *)f->data)->s;
    if (want != focus_kb) {
        XSurf *old = focus_kb && focus_kb->xdg ? root_of(focus_kb->xdg) : NULL;
        kb_enter(want);
        XSurf *nw = want && want->xdg ? root_of(want->xdg) : NULL;
        if (old && old != nw && old->role_res && old->kind == 1) send_configure(old, 0);
        if (nw && nw->kind == 1) send_configure(nw, 0);
    }
    /* status maximized berubah dari Senja (tombol hijau, klik ganda title bar) */
    WSurf *s;
    wl_list_for_each(s, &surfaces, link)
        if (s->xdg && s->xdg->kind == 1 && s->xdg->win && s->xdg->configured) send_configure(s->xdg, 0);
    xw_tick();
}

void wl_frame_done(void)
{
    if (!D) return;
    u32 t = now32();
    WSurf *s;
    wl_list_for_each(s, &surfaces, link)
        if (!wl_list_empty(&s->frames)) frames_done(&s->frames, t);
}

int wl_press(int x, int y)
{
    if (!ngrab) return 0;
    for (int i = 0; i < ngrab; i++) {
        Window *w = grabs[i]->win;
        if (w && rect_has((Rect){ w->x, w->y, w->w, w->h }, x, y)) return 0;
    }
    for (int i = ngrab - 1; i >= 0; i--)    /* klik di luar menu: tutup semua menu */
        if (grabs[i]->role_res) xdg_popup_send_popup_done(grabs[i]->role_res);
    ngrab = 0;
    wl_flush();
    return 1;
}

int wl_cursor(Rect *r)
{
    if (!D || !focus_ptr) return 0;
    if (cursor_hidden) { *r = (Rect){ 0, 0, 0, 0 }; return 1; }
    if (!cursor_surf || !cursor_surf->px) return 0;
    int x, y, sc = cursor_surf->scale > 0 ? cursor_surf->scale : 1;
    wm_get_cursor(&x, &y);
    *r = (Rect){ x - cur_hx * S, y - cur_hy * S, cursor_surf->bw * S / sc + 1, cursor_surf->bh * S / sc + 1 };
    return 1;
}

void wl_draw_cursor(Surface *s, int x, int y)
{
    if (cursor_hidden || !cursor_surf) return;
    draw_tree(s, cursor_surf, x - cur_hx * S, y - cur_hy * S, gfx_get_clip());
    frames_done(&cursor_surf->frames, now32());
}

void wl_quit(void)
{
    if (!D) return;
    xw_quit();
    wl_display_destroy_clients(D);
    wl_display_destroy(D);
    D = NULL;
    EL = NULL;
}
#endif
