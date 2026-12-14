/* Senja Desktop - Xwayland + window manager X11 (XWM)
 *
 * Disertakan oleh wl.c (berbagi struktur surface & jendela). Aplikasi X11 berjalan
 * di Xwayland "rootless": setiap jendela X menjadi wl_surface milik klien Xwayland.
 * XWM ini menghubungkan keduanya (pesan WL_SURFACE_ID), memberi bingkai Senja,
 * meneruskan fokus, judul, ukuran, posisi, dan permintaan geser/ubah ukuran.
 *
 * Xwayland dijalankan saat dibutuhkan saja: sde membuka socket /tmp/.X11-unix/X<n>
 * dan menyalakan Xwayland ketika aplikasi X pertama tersambung. Paketnya opsional
 * (spk install xwayland); tanpa /usr/bin/Xwayland, DISPLAY tidak diset.
 */
#include <grp.h>
#include <sys/wait.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>
#include <xcb/composite.h>

#define XWAYLAND_BIN "/usr/bin/Xwayland"

enum {
    A_WM_PROTOCOLS, A_WM_DELETE_WINDOW, A_WM_TAKE_FOCUS, A_WM_STATE, A_WL_SURFACE_ID, A_UTF8_STRING,
    A_NET_WM_NAME, A_NET_SUPPORTED, A_NET_SUPPORTING_WM_CHECK, A_NET_ACTIVE_WINDOW, A_NET_CLIENT_LIST,
    A_NET_WM_WINDOW_TYPE, A_NET_WM_WINDOW_TYPE_MENU, A_NET_WM_WINDOW_TYPE_DROPDOWN_MENU,
    A_NET_WM_WINDOW_TYPE_POPUP_MENU, A_NET_WM_WINDOW_TYPE_TOOLTIP, A_NET_WM_WINDOW_TYPE_NOTIFICATION,
    A_NET_WM_WINDOW_TYPE_COMBO, A_NET_WM_WINDOW_TYPE_DND, A_NET_WM_WINDOW_TYPE_SPLASH,
    A_NET_WM_MOVERESIZE, A_NET_WM_STATE, A_NET_WM_STATE_MAXIMIZED_VERT, A_NET_WM_STATE_MAXIMIZED_HORZ,
    A_NET_WM_STATE_FULLSCREEN, A_NET_WM_STATE_FOCUSED, A_NET_FRAME_EXTENTS, A_NET_REQUEST_FRAME_EXTENTS,
    A_MOTIF_WM_HINTS, A_CLIPBOARD, A_TARGETS, A_TEXT, A_INCR, A_SENJA_SEL, A_WM_S0, A_COUNT
};
static const char *ATOM_NAMES[A_COUNT] = {
    "WM_PROTOCOLS", "WM_DELETE_WINDOW", "WM_TAKE_FOCUS", "WM_STATE", "WL_SURFACE_ID", "UTF8_STRING",
    "_NET_WM_NAME", "_NET_SUPPORTED", "_NET_SUPPORTING_WM_CHECK", "_NET_ACTIVE_WINDOW", "_NET_CLIENT_LIST",
    "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_MENU", "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU",
    "_NET_WM_WINDOW_TYPE_POPUP_MENU", "_NET_WM_WINDOW_TYPE_TOOLTIP", "_NET_WM_WINDOW_TYPE_NOTIFICATION",
    "_NET_WM_WINDOW_TYPE_COMBO", "_NET_WM_WINDOW_TYPE_DND", "_NET_WM_WINDOW_TYPE_SPLASH",
    "_NET_WM_MOVERESIZE", "_NET_WM_STATE", "_NET_WM_STATE_MAXIMIZED_VERT", "_NET_WM_STATE_MAXIMIZED_HORZ",
    "_NET_WM_STATE_FULLSCREEN", "_NET_WM_STATE_FOCUSED", "_NET_FRAME_EXTENTS", "_NET_REQUEST_FRAME_EXTENTS",
    "_MOTIF_WM_HINTS", "CLIPBOARD", "TARGETS", "TEXT", "INCR", "_SENJA_SEL", "WM_S0",
};

typedef struct XWin {
    xcb_window_t id;
    int x, y, w, h;                 /* geometri X (satuan logis) */
    int override;                   /* override-redirect: menu/tooltip yang tidak dikelola WM */
    int popup;                      /* jenis menu/tooltip/combo walau dikelola */
    int mapreq;                     /* klien ingin jendela tampil */
    int deco;                       /* bingkai Senja (bukan _MOTIF_WM_HINTS tanpa dekorasi) */
    int del, take_focus, noinput;
    xcb_window_t transient;
    u32 sid;                        /* id wl_surface dari pesan WL_SURFACE_ID */
    WSurf *s;
    XSurf *xs;
    int sx, sy;                     /* posisi terakhir yang dikirim ke X (jendela kelolaan) */
    struct XWin *next;
} XWin;

static xcb_connection_t *XC;
static xcb_window_t XROOT, XCHECK, xw_active;
static xcb_atom_t A[A_COUNT];
static int xfixes_ev = -1;                  /* event pertama ekstensi XFixes (pemilik selection berganti) */
static XWin *xwins;
static struct wl_client *XWL;               /* klien Wayland milik Xwayland */
static struct wl_listener xwl_destroy_l;
static struct wl_event_source *xw_lsrc[2], *xw_csrc, *xw_dsrc;
static int xw_lfd[2] = { -1, -1 }, xw_wmfd = -1, xw_dispfd = -1, xw_disp = -1;
static pid_t xw_pid, xw_zombie;
static long xw_next_check;
static int xw_from_x;                       /* clipboard Senja sedang diisi dari aplikasi X */
static unsigned long xw_clip_hash = 1;      /* isi clipboard terakhir yang sudah sinkron dengan X */
static char *xw_incr_buf;                   /* akumulator transfer clipboard INCR dari aplikasi X */
static size_t xw_incr_len, xw_incr_cap;
static size_t xw_incr_off;                    /* offset baca properti INCR sekarang (byte) */
static int xw_incr_active, xw_incr_eof;     /* eof: chunk kosong sudah diterima, tinggal tunggu properti dihapus pemilik */

static unsigned long clip_hash(void)
{
    unsigned long h = 5381;
    for (const char *p = g_clipboard ? g_clipboard : ""; *p; p++) h = h * 33 + (unsigned char)*p;
    return h;
}

static int xw_debug;                        /* aktif bila /tmp/xwm-debug ada */
#define XDBG(...) do { if (xw_debug) fprintf(stderr, "xwm: " __VA_ARGS__); } while (0)

static int xw_x(XWin *xw) { return xw->x * S; }
static int xw_y(XWin *xw) { return xw->y * S; }

static XWin *xw_find(xcb_window_t id)
{
    for (XWin *w = xwins; w; w = w->next) if (w->id == id) return w;
    return NULL;
}

/* ------------------------------------------------------------ properti */
static xcb_get_property_reply_t *xw_prop(xcb_window_t win, xcb_atom_t prop, xcb_atom_t type, int len)
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(XC, xcb_get_property(XC, 0, win, prop, type, 0, len), NULL);
    if (r && r->type == XCB_ATOM_NONE) { free(r); return NULL; }
    return r;
}

static void xw_set_atoms(xcb_window_t win, xcb_atom_t prop, xcb_atom_t type, const void *data, int n)
{
    xcb_change_property(XC, XCB_PROP_MODE_REPLACE, win, prop, type, 32, n, data);
}

static void xw_apply_title(XWin *xw)
{
    XSurf *x = xw->xs;
    if (!x) return;
    if (x->win) {
        if (x->title[0]) wm_set_title(x->win, x->title);
        app_name(x);
    }
}

static void xw_read_title(XWin *xw)
{
    if (!xw->xs) return;
    char *t = xw->xs->title;
    t[0] = 0;
    xcb_get_property_reply_t *r = xw_prop(xw->id, A[A_NET_WM_NAME], XCB_ATOM_ANY, 256);
    if (!r) r = xw_prop(xw->id, XCB_ATOM_WM_NAME, XCB_ATOM_ANY, 256);
    if (r) {
        int n = MIN(xcb_get_property_value_length(r), (int)sizeof xw->xs->title - 1);
        memcpy(t, xcb_get_property_value(r), n);
        t[n] = 0;
        free(r);
    }
}

static void xw_read_class(XWin *xw)
{
    if (!xw->xs) return;
    char *a = xw->xs->app_id;
    a[0] = 0;
    xcb_get_property_reply_t *r = xw_prop(xw->id, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 64);
    if (!r) return;
    /* "instance\0Class\0": pakai nama kelas */
    const char *v = xcb_get_property_value(r);
    int n = xcb_get_property_value_length(r), i = 0;
    while (i < n && v[i]) i++;
    if (i + 1 < n) snprintf(a, sizeof xw->xs->app_id, "%.*s", n - i - 1, v + i + 1);
    else snprintf(a, sizeof xw->xs->app_id, "%.*s", i, v);
    free(r);
}

static void xw_read_props(XWin *xw)
{
    xcb_get_property_reply_t *r;
    xw->del = xw->take_focus = 0;
    if ((r = xw_prop(xw->id, A[A_WM_PROTOCOLS], XCB_ATOM_ATOM, 32))) {
        xcb_atom_t *a = xcb_get_property_value(r);
        int n = xcb_get_property_value_length(r) / 4;
        for (int i = 0; i < n; i++) {
            if (a[i] == A[A_WM_DELETE_WINDOW]) xw->del = 1;
            if (a[i] == A[A_WM_TAKE_FOCUS]) xw->take_focus = 1;
        }
        free(r);
    }
    xw->popup = 0;
    if ((r = xw_prop(xw->id, A[A_NET_WM_WINDOW_TYPE], XCB_ATOM_ATOM, 32))) {
        xcb_atom_t *a = xcb_get_property_value(r);
        int n = xcb_get_property_value_length(r) / 4;
        for (int i = 0; i < n; i++)
            for (int k = A_NET_WM_WINDOW_TYPE_MENU; k <= A_NET_WM_WINDOW_TYPE_SPLASH; k++)
                if (a[i] == A[k]) xw->popup = 1;
        free(r);
    }
    xw->deco = 1;
    if ((r = xw_prop(xw->id, A[A_MOTIF_WM_HINTS], XCB_ATOM_ANY, 5))) {
        u32 *m = xcb_get_property_value(r);
        if (xcb_get_property_value_length(r) >= 12 && (m[0] & 2) && m[2] == 0) xw->deco = 0;
        free(r);
    }
    xw->transient = 0;
    if ((r = xw_prop(xw->id, XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, 1))) {
        if (xcb_get_property_value_length(r) >= 4) xw->transient = *(xcb_window_t *)xcb_get_property_value(r);
        free(r);
    }
    xw->noinput = 0;
    if ((r = xw_prop(xw->id, XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, 9))) {
        u32 *h = xcb_get_property_value(r);
        if (xcb_get_property_value_length(r) >= 8 && (h[0] & 1) && !h[1]) xw->noinput = 1;
        free(r);
    }
    xw_read_title(xw);
    xw_read_class(xw);
}

static void xw_client_list(void)
{
    xcb_window_t ids[256];
    int n = 0;
    for (XWin *w = xwins; w && n < 256; w = w->next)
        if (!w->override && w->xs && w->xs->win) ids[n++] = w->id;
    xw_set_atoms(XROOT, A[A_NET_CLIENT_LIST], XCB_ATOM_WINDOW, ids, n);
}

static void xw_send_msg(xcb_window_t win, xcb_atom_t type, u32 d0, u32 d1)
{
    xcb_client_message_event_t ev = { 0 };
    ev.response_type = XCB_CLIENT_MESSAGE;
    ev.format = 32;
    ev.window = win;
    ev.type = type;
    ev.data.data32[0] = d0;
    ev.data.data32[1] = d1;
    xcb_send_event(XC, 0, win, XCB_EVENT_MASK_NO_EVENT, (const char *)&ev);
}

/* ------------------------------------------------------------ posisi & ukuran */
/* letak isi jendela kelolaan di layar (satuan X) */
static void xw_content(XSurf *x, int *cx, int *cy, int *cw, int *ch)
{
    Window *w = x->win;
    *cx = w->x / S;
    *cy = (w->y + WTB(w)) / S;
    *cw = MAX(w->w / S, 1);
    *ch = MAX((w->h - WTB(w)) / S, 1);
}

static void xw_configure(XWin *xw, int x, int y, int w, int h)
{
    u32 v[5] = { (u32)x, (u32)y, (u32)w, (u32)h, 0 };
    xcb_configure_window(XC, xw->id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH |
                         XCB_CONFIG_WINDOW_HEIGHT | XCB_CONFIG_WINDOW_BORDER_WIDTH, v);
    xw->sx = x; xw->sy = y;
}

/* Senja mengubah ukuran bingkai (tarik tepi, perbesar): minta X menyesuaikan */
static void xw_resize(XSurf *x)
{
    XWin *xw = x->xw;
    if (!XC || !xw || !x->win) return;
    int cx, cy, cw, ch;
    xw_content(x, &cx, &cy, &cw, &ch);
    if (cw == xw->w && ch == xw->h && cx == xw->sx && cy == xw->sy) return;
    xw_configure(xw, cx, cy, cw, ch);
    if (cw != xw->w || ch != xw->h) { x->xpend = 1; x->cfg_w = cw; x->cfg_h = ch; }
    xcb_flush(XC);
}

static void xw_close(XSurf *x)
{
    XWin *xw = x->xw;
    if (!XC || !xw || x->kind != 3) return;
    if (xw->del) xw_send_msg(xw->id, A[A_WM_PROTOCOLS], A[A_WM_DELETE_WINDOW], XCB_CURRENT_TIME);
    else xcb_kill_client(XC, xw->id);
    xcb_flush(XC);
}

/* ------------------------------------------------------------ tampil */
static void xw_map(XSurf *x)
{
    XDBG("map %u kind %d %dx%d\n", x->xw->id, x->kind, x->s->bw, x->s->bh);
    XWin *xw = x->xw;
    WSurf *s = x->s;
    int sc = s->scale > 0 ? s->scale : 1, gw = s->bw / sc, gh = s->bh / sc;
    if (gw <= 0 || gh <= 0) return;
    Window *w, *f = wm_focused();
    if (x->kind == 3) {
        if (xw->deco) w = wm_open(&APP_WAYLAND, gw * S, gh * S);
        else {
            Rect wa = wm_work_area();
            int fw = MIN(gw * S, wa.w), fh = MIN(gh * S, wa.h);
            int px = xw->x > 0 || xw->y > 0 ? xw->x * S : MAX((SCR_W - fw) / 2, 0);
            int py = xw->x > 0 || xw->y > 0 ? MAX(xw->y * S, wa.y) : wa.y + MAX((wa.h - fh) / 3, 0);
            w = wm_open_bare(&APP_WAYLAND, px, py, fw, fh, 0);
        }
        if (!w) return;
        w->data = x;
        x->win = w;
        xw_apply_title(xw);
        /* lebih besar dari layar: bingkai sudah dipotong Senja, minta X menyesuaikan */
        int fit = w->w < gw * S || w->h < gh * S + WTB(w);
        if (!fit && (w->w != gw * S || w->h != gh * S + WTB(w))) wm_set_frame(w, w->x, w->y, gw * S, gh * S + WTB(w));
        /* dialog (transient) ikut nama aplikasi induknya */
        XWin *p = xw->transient ? xw_find(xw->transient) : NULL;
        if (p && p->xs && p->xs->win && !x->app_id[0]) snprintf(w->appname, sizeof w->appname, "%s", p->xs->win->appname);
        int cx, cy, cw, ch;
        xw_content(x, &cx, &cy, &cw, &ch);
        if (fit) { xw_configure(xw, cx, cy, cw, ch); x->xpend = 1; x->cfg_w = cw; x->cfg_h = ch; }
        else xw_configure(xw, cx, cy, gw, gh);
        u32 ext[4] = { 0, 0, xw->deco ? (u32)(TB_H / S) : 0, 0 };
        xw_set_atoms(xw->id, A[A_NET_FRAME_EXTENTS], XCB_ATOM_CARDINAL, ext, 4);
        wm_focus(w);
    } else {
        w = wm_open_bare(&APP_WAYLAND, xw_x(xw), xw_y(xw), gw * S, gh * S, 1);
        if (!w) return;
        w->data = x;
        w->nofocus = 1;
        /* menu: induknya jendela X yang sedang aktif (tetap tampak aktif) */
        XSurf *fx = f && f->app == &APP_WAYLAND ? f->data : NULL;
        if (fx && fx->kind >= 3) {
            Window *o = fx->win;
            while (o && o->owner) o = o->owner;
            w->owner = o;
            if (o) snprintf(w->appname, sizeof w->appname, "%s", o->appname);
        }
        x->win = w;
    }
    x->mapped = 1;
    update_frame(x);
    surface_enter_outputs(s);
    damage_window_of(s);
    xw_client_list();
    xcb_flush(XC);
}

static void xw_commit(XSurf *x)
{
    if (!x->xw || !x->s) return;
    if (!x->s->px) { if (x->mapped) xs_unmap(x); return; }
    if (!x->mapped) { if (x->xw->mapreq) xw_map(x); return; }
    if (x->win) { update_frame(x); damage_window_of(x->s); }
}

/* jendela X dan wl_surface-nya bertemu (urutan kedatangan bisa terbalik) */
static void xw_link(XWin *xw, WSurf *s)
{
    XDBG("link %u role %d px %p mapreq %d\n", xw->id, s->role, (void *)s->px, xw->mapreq);
    if (s->role != R_NONE && s->role != R_XWL) return;
    if (!xw->xs) {
        xw->xs = calloc(1, sizeof *xw->xs);
        if (!xw->xs) return;
        xw->xs->xw = xw;
        xw->xs->kind = xw->override || xw->popup ? 4 : 3;
        xw_read_title(xw);
        xw_read_class(xw);
    }
    if (xw->s && xw->s != s) { xw->s->xdg = NULL; xw->s->role = R_NONE; xs_unmap(xw->xs); }
    xw->s = s;
    xw->xs->s = s;
    s->role = R_XWL;
    s->xdg = xw->xs;
    xw->sid = 0;
    if (s->px) xw_commit(xw->xs);
}

static void xw_surface_new(WSurf *s)
{
    if (!XWL || wl_resource_get_client(s->res) != XWL) return;
    u32 id = wl_resource_get_id(s->res);
    for (XWin *w = xwins; w; w = w->next) if (w->sid == id) { xw_link(w, s); return; }
}

static void xw_surface_gone(WSurf *s)
{
    XSurf *x = s->xdg;
    if (x && x->xw && x->xw->s == s) x->xw->s = NULL;
}

static void xw_unlink(XWin *xw)
{
    if (!xw->xs) return;
    xs_unmap(xw->xs);
    if (xw->s) { xw->s->xdg = NULL; xw->s->role = R_NONE; }
    xw->s = NULL;
}

/* ------------------------------------------------------------ fokus */
static void xw_focus(XSurf *x)
{
    xcb_window_t id = x && x->xw ? x->xw->id : XCB_WINDOW_NONE;
    if (!XC || id == xw_active) return;
    xw_active = id;
    if (x && x->xw) {
        XWin *xw = x->xw;
        if (xw->take_focus) xw_send_msg(id, A[A_WM_PROTOCOLS], A[A_WM_TAKE_FOCUS], XCB_CURRENT_TIME);
        if (!xw->noinput) xcb_set_input_focus(XC, XCB_INPUT_FOCUS_POINTER_ROOT, id, XCB_CURRENT_TIME);
        u32 v = XCB_STACK_MODE_ABOVE;
        xcb_configure_window(XC, id, XCB_CONFIG_WINDOW_STACK_MODE, &v);
    } else {
        xcb_set_input_focus(XC, XCB_INPUT_FOCUS_POINTER_ROOT, XCB_NONE, XCB_CURRENT_TIME);
    }
    xw_set_atoms(XROOT, A[A_NET_ACTIVE_WINDOW], XCB_ATOM_WINDOW, &id, 1);
    xcb_flush(XC);
}

/* ------------------------------------------------------------ event X */
static XWin *xw_new(xcb_window_t id, int x, int y, int w, int h, int ovr)
{
    XWin *xw = xw_find(id);
    if (xw) return xw;
    xw = calloc(1, sizeof *xw);
    if (!xw) return NULL;
    xw->id = id; xw->x = x; xw->y = y; xw->w = w; xw->h = h; xw->override = ovr; xw->deco = 1;
    xw->next = xwins;
    xwins = xw;
    u32 mask = XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_FOCUS_CHANGE;
    xcb_change_window_attributes(XC, id, XCB_CW_EVENT_MASK, &mask);
    return xw;
}

static void xw_free(XWin *xw)
{
    xw_unlink(xw);
    free(xw->xs);
    for (XWin **p = &xwins; *p; p = &(*p)->next) if (*p == xw) { *p = xw->next; break; }
    if (xw_active == xw->id) xw_active = 0;
    free(xw);
}

static void xw_set_state(XWin *xw, u32 state)
{
    u32 v[2] = { state, XCB_WINDOW_NONE };
    xw_set_atoms(xw->id, A[A_WM_STATE], A[A_WM_STATE], v, 2);
}

static void xw_moveresize(XWin *xw, u32 dir)
{
    XSurf *x = xw->xs;
    if (!x || !x->win || x->kind != 3) return;
    static const int edges[8] = { 1 | 8, 8, 2 | 8, 2, 2 | 4, 4, 1 | 4, 1 };
    ptr_send_leave();               /* Xwayland melepas tombol yang "tertahan" saat pointer kembali */
    buttons_down = 0;
    if (dir == 8) wm_begin_move(x->win);
    else if (dir < 8) wm_begin_resize(x->win, edges[dir]);
}

static void xw_net_state(XWin *xw, u32 action, u32 p1, u32 p2)
{
    XSurf *x = xw->xs;
    if (!x || !x->win || x->kind != 3) return;
    int max = p1 == A[A_NET_WM_STATE_MAXIMIZED_VERT] || p1 == A[A_NET_WM_STATE_MAXIMIZED_HORZ] ||
              p1 == A[A_NET_WM_STATE_FULLSCREEN] || p2 == A[A_NET_WM_STATE_MAXIMIZED_VERT] ||
              p2 == A[A_NET_WM_STATE_MAXIMIZED_HORZ] || p2 == A[A_NET_WM_STATE_FULLSCREEN];
    if (!max) return;
    int on = action == 1 ? 1 : action == 0 ? 0 : !x->win->maximized;
    wm_maximize(x->win, on);
}

/* ------------------------------------------------------------ clipboard X <-> Senja */
/* Senja (atau aplikasi Wayland) menyalin: XWM menjadi pemilik CLIPBOARD di X */
static void xw_clip_changed(void)
{
    if (!XC || xw_from_x) return;
    unsigned long h = clip_hash();
    if (h == xw_clip_hash) return;          /* isi sama (mis. hanya fokus berpindah) */
    xw_clip_hash = h;
    xcb_set_selection_owner(XC, XCHECK, A[A_CLIPBOARD], XCB_CURRENT_TIME);
    xcb_flush(XC);
}

static void xw_sel_request(xcb_selection_request_event_t *e)
{
    xcb_atom_t prop = e->property ? e->property : e->target;
    if (e->target == A[A_TARGETS]) {
        xcb_atom_t t[] = { A[A_TARGETS], A[A_UTF8_STRING], XCB_ATOM_STRING, A[A_TEXT] };
        xw_set_atoms(e->requestor, prop, XCB_ATOM_ATOM, t, 4);
    } else if (e->target == A[A_UTF8_STRING] || e->target == XCB_ATOM_STRING || e->target == A[A_TEXT]) {
        const char *t = g_clipboard ? g_clipboard : "";
        xcb_change_property(XC, XCB_PROP_MODE_REPLACE, e->requestor, prop,
                            e->target == XCB_ATOM_STRING ? XCB_ATOM_STRING : A[A_UTF8_STRING], 8, strlen(t), t);
    } else {
        prop = XCB_ATOM_NONE;
    }
    xcb_selection_notify_event_t n = { 0 };
    n.response_type = XCB_SELECTION_NOTIFY;
    n.time = e->time;
    n.requestor = e->requestor;
    n.selection = e->selection;
    n.target = e->target;
    n.property = prop;
    xcb_send_event(XC, 0, e->requestor, XCB_EVENT_MASK_NO_EVENT, (const char *)&n);
}

/* tambah satu chunk INCR ke akumulator; batalkan transfer bila > 64 MiB */
static void xw_incr_append(const void *data, size_t n)
{
    if (!n) return;
    if (xw_incr_len + n > (size_t)64 * 1024 * 1024) {
        free(xw_incr_buf);
        xw_incr_buf = NULL;
        xw_incr_len = xw_incr_cap = xw_incr_off = 0;
        xw_incr_active = 0;
        XDBG("clipboard INCR melebihi 64 MiB, transfer dibatalkan\n");
        return;
    }
    if (xw_incr_len + n > xw_incr_cap) {
        size_t cap = xw_incr_cap ? xw_incr_cap : 65536;
        while (cap < xw_incr_len + n) cap *= 2;
        char *b = realloc(xw_incr_buf, cap);
        if (!b) {
            free(xw_incr_buf);
            xw_incr_buf = NULL;
            xw_incr_len = xw_incr_cap = xw_incr_off = 0;
            xw_incr_active = 0;
            XDBG("clipboard INCR: gagal alokasi, transfer dibatalkan\n");
            return;
        }
        xw_incr_buf = b;
        xw_incr_cap = cap;
    }
    memcpy(xw_incr_buf + xw_incr_len, data, n);
    xw_incr_len += n;
}

/* Ambil potongan INCR yang tersedia: baca dengan delete=0 dan offset maju
 * (satuan offset adalah 4 byte; dibulatkan ke atas agar sisa <4 byte di
 * potongan terakhir tidak terbaca ulang), sehingga potongan >4 MiB utuh
 * terbaca. Potongan yang selesai dibaca dihapus sekali dengan delete=1
 * agar pemilik mengirim potongan berikutnya. Selesai saat properti NONE
 * setelah eof, atau NONE pada drain dari PropertyNotify DELETE padahal
 * sudah ada isi (pemilik menghapus properti tanpa chunk kosong). */
static void xw_incr_drain(int from_delete)
{
    while (xw_incr_active) {
        xcb_get_property_reply_t *r = xcb_get_property_reply(XC,
            xcb_get_property(XC, 0, XCHECK, A[A_SENJA_SEL], XCB_ATOM_ANY,
                             (uint32_t)((xw_incr_off + 3) / 4), 1 << 20), NULL);
        if (!r) break;
        int n = xcb_get_property_value_length(r);
        int done = (r->type == XCB_ATOM_NONE);
        int incr = (r->type == A[A_INCR]);
        if (n > 0 && !done && !incr) {
            xw_incr_append(xcb_get_property_value(r), n);
            if (xw_incr_active) xw_incr_off += (size_t)n;
        }
        free(r);
        if (!xw_incr_active) break;                      /* akumulator dibatalkan (batas/OOM; offset ikut ter-reset) */
        if (done) {
            if (xw_incr_eof || (from_delete && xw_incr_len > 0)) {
                xw_from_x = 1;
                clipboard_set(xw_incr_buf ? xw_incr_buf : "", (int)xw_incr_len);
                xw_from_x = 0;
                xw_clip_hash = clip_hash();
                free(xw_incr_buf);
                xw_incr_buf = NULL;
                xw_incr_len = xw_incr_cap = xw_incr_off = 0;
                xw_incr_active = 0;
                xw_incr_eof = 0;
            }
            break;                                       /* NONE: selesai di atas, atau belum ada potongan, tunggu */
        }
        if (incr) break;                                 /* penanda INCR: tunggu potongan pertama */
        if (n == 0) {
            /* potongan ini sudah terambil semua (atau chunk kosong dari pemilik) */
            xw_incr_eof = 1;
            xcb_get_property_reply_t *d = xcb_get_property_reply(XC,
                xcb_get_property(XC, 1, XCHECK, A[A_SENJA_SEL], XCB_ATOM_ANY, 0, 0), NULL);
            if (d) free(d);
            xw_incr_off = 0;                             /* potongan berikutnya mulai dari awal lagi */
            break;
        }
        /* n > 0: lanjutkan membaca sisa potongan besar ini */
    }
}

/* aplikasi X menyalin: ambil teksnya untuk clipboard Senja */
static void xw_sel_notify(xcb_selection_notify_event_t *e)
{
    if (e->requestor != XCHECK || e->property == XCB_ATOM_NONE) return;
    xcb_get_property_reply_t *r = xcb_get_property_reply(XC,
        xcb_get_property(XC, 1, XCHECK, e->property, XCB_ATOM_ANY, 0, 1 << 20), NULL);
    if (!r) return;
    if (r->type == A[A_INCR]) {
        /* nilai penanda INCR (petunjuk ukuran) tidak ikut disalin; baca itu menghapus penandanya */
        free(xw_incr_buf);
        xw_incr_buf = NULL;
        xw_incr_len = xw_incr_cap = xw_incr_off = 0;
        xw_incr_active = 1;
        xw_incr_eof = 0;
        free(r);
        xw_incr_drain(0);
        return;
    }
    if (xcb_get_property_value_length(r) > 0) {
        xw_from_x = 1;
        clipboard_set(xcb_get_property_value(r), xcb_get_property_value_length(r));
        xw_from_x = 0;
        xw_clip_hash = clip_hash();
    }
    free(r);
}

static void xw_event(xcb_generic_event_t *ev)
{
    XDBG("event %d\n", ev->response_type & 0x7F);
    if (xfixes_ev >= 0 && (ev->response_type & 0x7F) == xfixes_ev + XCB_XFIXES_SELECTION_NOTIFY) {
        xcb_xfixes_selection_notify_event_t *e = (void *)ev;
        if (e->selection == A[A_CLIPBOARD] && e->owner != XCHECK && e->owner != XCB_WINDOW_NONE)
            xcb_convert_selection(XC, XCHECK, A[A_CLIPBOARD], A[A_UTF8_STRING], A[A_SENJA_SEL], e->timestamp);
        return;
    }
    switch (ev->response_type & 0x7F) {
    case XCB_CREATE_NOTIFY: {
        xcb_create_notify_event_t *e = (void *)ev;
        if (e->parent == XROOT && e->window != XCHECK)
            xw_new(e->window, e->x, e->y, e->width, e->height, e->override_redirect);
        break;
    }
    case XCB_DESTROY_NOTIFY: {
        XWin *xw = xw_find(((xcb_destroy_notify_event_t *)ev)->window);
        if (xw) { xw_free(xw); xw_client_list(); }
        break;
    }
    case XCB_MAP_REQUEST: {
        XWin *xw = xw_find(((xcb_map_request_event_t *)ev)->window);
        if (!xw) break;
        xw_read_props(xw);
        if (xw->xs) xw->xs->kind = xw->override || xw->popup ? 4 : 3;
        xw_set_state(xw, 1);       /* NormalState */
        xcb_map_window(XC, xw->id);
        xw->mapreq = 1;
        if (xw->xs && xw->xs->s && xw->xs->s->px && !xw->xs->mapped) xw_map(xw->xs);
        break;
    }
    case XCB_MAP_NOTIFY: {
        xcb_map_notify_event_t *e = (void *)ev;
        XWin *xw = xw_find(e->window);
        if (!xw || !e->override_redirect) break;
        xw->override = 1;
        xw->mapreq = 1;
        if (xw->xs) xw->xs->kind = 4;
        if (xw->xs && xw->xs->s && xw->xs->s->px && !xw->xs->mapped) xw_map(xw->xs);
        break;
    }
    case XCB_UNMAP_NOTIFY: {
        XWin *xw = xw_find(((xcb_unmap_notify_event_t *)ev)->window);
        if (!xw) break;
        xw->mapreq = 0;
        if (xw->xs) xs_unmap(xw->xs);
        if (!xw->override) xw_set_state(xw, 0);   /* WithdrawnState */
        if (xw_active == xw->id) xw_active = 0;
        xw_client_list();
        break;
    }
    case XCB_CONFIGURE_REQUEST: {
        xcb_configure_request_event_t *e = (void *)ev;
        XWin *xw = xw_find(e->window);
        if (!xw) break;
        int x = xw->x, y = xw->y, w = xw->w, h = xw->h;
        if (e->value_mask & XCB_CONFIG_WINDOW_WIDTH) w = e->width;
        if (e->value_mask & XCB_CONFIG_WINDOW_HEIGHT) h = e->height;
        XSurf *xs = xw->xs;
        if (xs && xs->win && xs->kind == 3) {
            /* jendela tampil: posisi tetap milik Senja, ukuran mengikuti permintaan aplikasi */
            int cw, ch;
            xw_content(xs, &x, &y, &cw, &ch);
            if (xs->win->maximized) { w = cw; h = ch; }
        } else {
            if (e->value_mask & XCB_CONFIG_WINDOW_X) x = e->x;
            if (e->value_mask & XCB_CONFIG_WINDOW_Y) y = e->y;
        }
        xw_configure(xw, x, y, MAX(w, 1), MAX(h, 1));
        break;
    }
    case XCB_CONFIGURE_NOTIFY: {
        xcb_configure_notify_event_t *e = (void *)ev;
        XWin *xw = xw_find(e->window);
        if (!xw) break;
        xw->x = e->x; xw->y = e->y; xw->w = e->width; xw->h = e->height;
        if (xw->xs && xw->xs->xpend) { xw->xs->cfg_w = e->width; xw->xs->cfg_h = e->height; }
        if (xw->xs && xw->xs->kind == 4 && xw->xs->win) { update_frame(xw->xs); damage_window_of(xw->s); }
        break;
    }
    case XCB_PROPERTY_NOTIFY: {
        xcb_property_notify_event_t *e = (void *)ev;
        if (e->window == XCHECK && e->atom == A[A_SENJA_SEL] &&
            (e->state == XCB_PROPERTY_NEW_VALUE || e->state == XCB_PROPERTY_DELETE)) {
            if (xw_incr_active) xw_incr_drain(e->state == XCB_PROPERTY_DELETE);
            break;
        }
        XWin *xw = xw_find(e->window);
        if (!xw) break;
        if (e->atom == XCB_ATOM_WM_NAME || e->atom == A[A_NET_WM_NAME]) { xw_read_title(xw); xw_apply_title(xw); }
        else if (e->atom == XCB_ATOM_WM_CLASS) { xw_read_class(xw); xw_apply_title(xw); }
        else if (e->atom == A[A_WM_PROTOCOLS] || e->atom == XCB_ATOM_WM_HINTS || e->atom == A[A_MOTIF_WM_HINTS]) {
            int deco = xw->deco;
            xw_read_props(xw);
            xw->deco = deco;        /* bingkai tidak diganti setelah tampil */
        }
        break;
    }
    case XCB_SELECTION_REQUEST:
        xw_sel_request((void *)ev);
        break;
    case XCB_SELECTION_NOTIFY:
        xw_sel_notify((void *)ev);
        break;
    case XCB_CLIENT_MESSAGE: {
        xcb_client_message_event_t *e = (void *)ev;
        XWin *xw = xw_find(e->window);
        if (e->type == A[A_WL_SURFACE_ID]) {
            if (!xw || !XWL) break;
            xw->sid = e->data.data32[0];
            struct wl_resource *r = wl_client_get_object(XWL, xw->sid);
            XDBG("WL_SURFACE_ID %u -> surface %u (%s)\n", xw->id, xw->sid, r ? "ada" : "belum");
            if (r && wl_resource_instance_of(r, &wl_surface_interface, &surface_impl))
                xw_link(xw, wl_resource_get_user_data(r));
        } else if (e->type == A[A_NET_WM_MOVERESIZE] && xw) {
            xw_moveresize(xw, e->data.data32[2]);
        } else if (e->type == A[A_NET_WM_STATE] && xw) {
            xw_net_state(xw, e->data.data32[0], e->data.data32[1], e->data.data32[2]);
        } else if (e->type == A[A_NET_ACTIVE_WINDOW] && xw && xw->xs && xw->xs->win && xw->xs->kind == 3) {
            wm_focus(xw->xs->win);
        } else if (e->type == A[A_NET_REQUEST_FRAME_EXTENTS] && xw) {
            u32 ext[4] = { 0, 0, (u32)(TB_H / S), 0 };
            xw_set_atoms(xw->id, A[A_NET_FRAME_EXTENTS], XCB_ATOM_CARDINAL, ext, 4);
        }
        break;
    }
    }
}

static void xw_drain(void)
{
    if (!XC) return;
    xcb_generic_event_t *ev;
    while ((ev = xcb_poll_for_queued_event(XC))) { xw_event(ev); free(ev); }
    xcb_flush(XC);
}

static int xw_readable(int fd, uint32_t mask, void *data)
{
    if (!XC) return 0;
    xcb_generic_event_t *ev;
    while ((ev = xcb_poll_for_event(XC))) { xw_event(ev); free(ev); }
    xw_drain();
    return 0;
}

/* ------------------------------------------------------------ hubungkan WM */
static void xw_wm_start(void)
{
    XC = xcb_connect_to_fd(xw_wmfd, NULL);
    if (xcb_connection_has_error(XC)) { fprintf(stderr, "sde: koneksi WM ke Xwayland gagal\n"); xcb_disconnect(XC); XC = NULL; return; }
    xw_wmfd = -1;                   /* kini milik xcb */
    xcb_intern_atom_cookie_t ck[A_COUNT];
    for (int i = 0; i < A_COUNT; i++) ck[i] = xcb_intern_atom(XC, 0, strlen(ATOM_NAMES[i]), ATOM_NAMES[i]);
    for (int i = 0; i < A_COUNT; i++) {
        xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(XC, ck[i], NULL);
        A[i] = r ? r->atom : XCB_ATOM_NONE;
        free(r);
    }
    xcb_screen_t *scr = xcb_setup_roots_iterator(xcb_get_setup(XC)).data;
    XROOT = scr->root;
    u32 mask = XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_void_cookie_t c = xcb_change_window_attributes_checked(XC, XROOT, XCB_CW_EVENT_MASK, &mask);
    xcb_generic_error_t *err = xcb_request_check(XC, c);
    if (err) { fprintf(stderr, "sde: WM X lain sudah aktif\n"); free(err); }

    /* rootless: Xwayland hanya membuat wl_surface untuk jendela yang di-redirect (Composite) */
    free(xcb_composite_query_version_reply(XC, xcb_composite_query_version(XC, 0, 4), NULL));
    xcb_composite_redirect_subwindows(XC, XROOT, XCB_COMPOSITE_REDIRECT_MANUAL);

    XCHECK = xcb_generate_id(XC);
    xcb_create_window(XC, XCB_COPY_FROM_PARENT, XCHECK, XROOT, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                      XCB_COPY_FROM_PARENT, 0, NULL);
    {   /* terima PropertyNotify di XCHECK (chunk clipboard INCR) */
        u32 cmask = XCB_EVENT_MASK_PROPERTY_CHANGE;
        xcb_change_window_attributes(XC, XCHECK, XCB_CW_EVENT_MASK, &cmask);
    }
    xw_set_atoms(XROOT, A[A_NET_SUPPORTING_WM_CHECK], XCB_ATOM_WINDOW, &XCHECK, 1);
    xw_set_atoms(XCHECK, A[A_NET_SUPPORTING_WM_CHECK], XCB_ATOM_WINDOW, &XCHECK, 1);
    xcb_change_property(XC, XCB_PROP_MODE_REPLACE, XCHECK, A[A_NET_WM_NAME], A[A_UTF8_STRING], 8, 5, "Senja");
    xcb_atom_t sup[] = { A[A_NET_SUPPORTED], A[A_NET_SUPPORTING_WM_CHECK], A[A_NET_ACTIVE_WINDOW],
                         A[A_NET_CLIENT_LIST], A[A_NET_WM_NAME], A[A_NET_WM_WINDOW_TYPE], A[A_NET_WM_MOVERESIZE],
                         A[A_NET_WM_STATE], A[A_NET_WM_STATE_MAXIMIZED_VERT], A[A_NET_WM_STATE_MAXIMIZED_HORZ],
                         A[A_NET_WM_STATE_FULLSCREEN], A[A_NET_FRAME_EXTENTS], A[A_NET_REQUEST_FRAME_EXTENTS] };
    xw_set_atoms(XROOT, A[A_NET_SUPPORTED], XCB_ATOM_ATOM, sup, (int)COUNT(sup));
    /* WM resmi (ICCCM): Xwayland baru menerima aplikasi setelah WM_S0 dimiliki */
    xcb_set_selection_owner(XC, XCHECK, A[A_WM_S0], XCB_CURRENT_TIME);
    /* Xwayland berjalan sebagai user senja; aplikasi X dari terminal (root) juga boleh tersambung */
    static const char lu[] = "localuser\0root";
    xcb_change_hosts(XC, XCB_HOST_MODE_INSERT, XCB_FAMILY_SERVER_INTERPRETED, sizeof lu - 1, (const uint8_t *)lu);

    /* jendela yang sudah dibuat sebelum WM siap */
    xcb_query_tree_reply_t *t = xcb_query_tree_reply(XC, xcb_query_tree(XC, XROOT), NULL);
    if (t) {
        xcb_window_t *ch = xcb_query_tree_children(t);
        for (int i = 0; i < xcb_query_tree_children_length(t); i++) {
            if (ch[i] == XCHECK) continue;
            xcb_get_window_attributes_reply_t *a = xcb_get_window_attributes_reply(XC, xcb_get_window_attributes(XC, ch[i]), NULL);
            xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(XC, xcb_get_geometry(XC, ch[i]), NULL);
            if (a && g && a->_class == XCB_WINDOW_CLASS_INPUT_OUTPUT) {
                XWin *xw = xw_new(ch[i], g->x, g->y, g->width, g->height, a->override_redirect);
                if (xw && a->map_state != XCB_MAP_STATE_UNMAPPED) { xw->mapreq = 1; if (!xw->override) xw_read_props(xw); }
            }
            free(a); free(g);
        }
        free(t);
    }
    const xcb_query_extension_reply_t *xf = xcb_get_extension_data(XC, &xcb_xfixes_id);
    if (xf && xf->present) {
        free(xcb_xfixes_query_version_reply(XC, xcb_xfixes_query_version(XC, 5, 0), NULL));
        xcb_xfixes_select_selection_input(XC, XCHECK, A[A_CLIPBOARD], XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER);
        xfixes_ev = xf->first_event;
    }
    xw_csrc = wl_event_loop_add_fd(EL, xcb_get_file_descriptor(XC), WL_EVENT_READABLE, xw_readable, NULL);
    xw_clip_changed();              /* isi clipboard Senja langsung bisa ditempel di aplikasi X */
    xcb_flush(XC);
    fprintf(stderr, "sde: Xwayland siap di DISPLAY=:%d\n", xw_disp);
}

static int xw_display_ready(int fd, uint32_t mask, void *data)
{
    char buf[16];
    ssize_t n = read(fd, buf, sizeof buf);
    if (n > 0 && buf[n - 1] != '\n') return 0;     /* tunggu sampai baris lengkap */
    wl_event_source_remove(xw_dsrc);
    xw_dsrc = NULL;
    close(xw_dispfd);
    xw_dispfd = -1;
    if (n > 0) xw_wm_start();
    return 0;
}

static void xw_listen_arm(int on);

static void xw_teardown(void)
{
    while (xwins) xw_free(xwins);
    if (xw_csrc) { wl_event_source_remove(xw_csrc); xw_csrc = NULL; }
    if (xw_dsrc) { wl_event_source_remove(xw_dsrc); xw_dsrc = NULL; }
    if (XC) { xcb_disconnect(XC); XC = NULL; }
    wl_list_remove(&xwl_destroy_l.link);   /* lepas dari daftar klien lama: restart tak menautkannya dua kali */
    wl_list_init(&xwl_destroy_l.link);
    if (xw_wmfd >= 0) { close(xw_wmfd); xw_wmfd = -1; }
    if (xw_dispfd >= 0) { close(xw_dispfd); xw_dispfd = -1; }
    xw_active = 0;
    xw_clip_hash = 1;
    free(xw_incr_buf);
    xw_incr_buf = NULL;
    xw_incr_len = xw_incr_cap = xw_incr_off = 0;
    xw_incr_active = 0;
    xw_incr_eof = 0;
    xfixes_ev = -1;
    XWL = NULL;
    if (xw_pid > 0) { xw_zombie = xw_pid; xw_pid = 0; }
}

static void xwl_client_destroyed(struct wl_listener *l, void *data)
{
    fprintf(stderr, "sde: Xwayland berhenti\n");
    wl_list_remove(&xwl_destroy_l.link);
    xw_teardown();
    xw_listen_arm(1);               /* nyalakan lagi saat aplikasi X berikutnya datang */
}

static int xw_cloexec(int fd, int on)
{
    int f = fcntl(fd, F_GETFD);
    return f < 0 ? -1 : fcntl(fd, F_SETFD, on ? f | FD_CLOEXEC : f & ~FD_CLOEXEC);
}

/* aplikasi X pertama mengetuk socket: nyalakan Xwayland */
static void xw_spawn(void)
{
    int wl_sv[2], wm_sv[2], dp[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, wl_sv) < 0) return;
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, wm_sv) < 0) { close(wl_sv[0]); close(wl_sv[1]); return; }
    if (pipe2(dp, O_CLOEXEC) < 0) { close(wl_sv[0]); close(wl_sv[1]); close(wm_sv[0]); close(wm_sv[1]); return; }
    xw_listen_arm(0);
    /* Xwayland tidak perlu root: jalankan sebagai user aplikasi (senja), seperti aplikasinya */
    struct passwd *pw = getpwnam("senja");
    uid_t uid = pw ? pw->pw_uid : 0;
    gid_t gid = pw ? pw->pw_gid : 0;
    pid_t pid = fork();
    if (pid == 0) {
        if (uid && (setgroups(0, NULL) < 0 || setgid(gid) < 0 || setuid(uid) < 0)) _exit(126);
        if (uid) {
            char rt[32];
            snprintf(rt, sizeof rt, "/run/user/%d", (int)uid);
            setenv("HOME", pw->pw_dir, 1);
            setenv("XDG_RUNTIME_DIR", rt, 1);
        }
        int keep[] = { wl_sv[1], wm_sv[1], dp[1], xw_lfd[0], xw_lfd[1] };
        for (int fd = 3; fd < 1024; fd++) {         /* jangan wariskan DRM, input, dll. */
            int k = 0;
            for (int i = 0; i < 5; i++) if (keep[i] == fd) k = 1;
            if (!k) close(fd);
        }
        for (int i = 0; i < 5; i++) if (keep[i] >= 0) xw_cloexec(keep[i], 0);
        char ws[16], wm[16], df[16], l0[16], l1[16], disp[16];
        snprintf(ws, sizeof ws, "%d", wl_sv[1]);
        snprintf(wm, sizeof wm, "%d", wm_sv[1]);
        snprintf(df, sizeof df, "%d", dp[1]);
        snprintf(l0, sizeof l0, "%d", xw_lfd[0]);
        snprintf(l1, sizeof l1, "%d", xw_lfd[1]);
        snprintf(disp, sizeof disp, ":%d", xw_disp);
        setenv("WAYLAND_SOCKET", ws, 1);
        unsetenv("DISPLAY");
        signal(SIGPIPE, SIG_DFL);
        sigset_t all;
        sigemptyset(&all);
        sigprocmask(SIG_SETMASK, &all, NULL);
        if (xw_lfd[1] >= 0)
            execl(XWAYLAND_BIN, "Xwayland", disp, "-rootless", "-listenfd", l0, "-listenfd", l1,
                  "-wm", wm, "-displayfd", df, "-nolisten", "tcp", (char *)NULL);
        else
            execl(XWAYLAND_BIN, "Xwayland", disp, "-rootless", "-listenfd", l0,
                  "-wm", wm, "-displayfd", df, "-nolisten", "tcp", (char *)NULL);
        _exit(127);
    }
    close(wl_sv[1]); close(wm_sv[1]); close(dp[1]);
    if (pid < 0) { close(wl_sv[0]); close(wm_sv[0]); close(dp[0]); xw_listen_arm(1); return; }
    xw_pid = pid;
    XWL = wl_client_create(D, wl_sv[0]);
    if (!XWL) { close(wl_sv[0]); close(wm_sv[0]); close(dp[0]); kill(pid, SIGTERM); xw_zombie = pid; xw_pid = 0; xw_listen_arm(1); return; }
    xwl_destroy_l.notify = xwl_client_destroyed;
    wl_client_add_destroy_listener(XWL, &xwl_destroy_l);
    xw_wmfd = wm_sv[0];
    xw_dispfd = dp[0];
    xw_dsrc = wl_event_loop_add_fd(EL, xw_dispfd, WL_EVENT_READABLE, xw_display_ready, NULL);
    fprintf(stderr, "sde: menyalakan Xwayland (pid %d) untuk DISPLAY=:%d\n", (int)pid, xw_disp);
}

static int xw_knock(int fd, uint32_t mask, void *data)
{
    if (!XWL) xw_spawn();
    return 0;
}

static void xw_listen_arm(int on)
{
    for (int i = 0; i < 2; i++) {
        if (on && !xw_lsrc[i] && xw_lfd[i] >= 0) xw_lsrc[i] = wl_event_loop_add_fd(EL, xw_lfd[i], WL_EVENT_READABLE, xw_knock, NULL);
        if (!on && xw_lsrc[i]) { wl_event_source_remove(xw_lsrc[i]); xw_lsrc[i] = NULL; }
    }
}

static int xw_bind(const char *path, int abstract)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    socklen_t len;
    if (abstract) {
        a.sun_path[0] = 0;
        size_t n = strlen(path);
        memcpy(a.sun_path + 1, path, n);
        len = offsetof(struct sockaddr_un, sun_path) + 1 + n;
    } else {
        unlink(path);
        snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
        len = sizeof a;
    }
    if (bind(fd, (struct sockaddr *)&a, len) < 0) { close(fd); return -1; }
    if (!abstract) {
        /* socket berkas: hanya pengguna senja (dan root) yang boleh tersambung */
        struct passwd *pw = getpwnam("senja");
        if ((pw && (chown(path, pw->pw_uid, pw->pw_gid) < 0 || chmod(path, 0770) < 0)) ||
            (!pw && chmod(path, 0700) < 0)) { close(fd); return -1; }
    }
    if (listen(fd, 16) < 0) { close(fd); return -1; }
    return fd;
}

/* socket X disiapkan sekali; Xwayland sendiri baru menyala saat dibutuhkan */
static void xw_setup(void)
{
    if (xw_disp >= 0 || access(XWAYLAND_BIN, X_OK)) return;
    free(xw_incr_buf);
    xw_incr_buf = NULL;
    xw_incr_len = xw_incr_cap = xw_incr_off = 0;
    xw_incr_active = 0;
    xw_incr_eof = 0;
    xw_debug = access("/tmp/xwm-debug", F_OK) == 0;
    mkdir("/tmp/.X11-unix", 01777);
    chmod("/tmp/.X11-unix", 01777);
    for (int n = 0; n < 32; n++) {
        char lock[32], path[64], pid[16];
        snprintf(lock, sizeof lock, "/tmp/.X%d-lock", n);
        int lf = open(lock, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0444);
        if (lf < 0) {
            /* kunci basi dari sesi lama? */
            FILE *f = fopen(lock, "r");
            int old = 0;
            if (f) { if (fscanf(f, "%d", &old) != 1) old = 0; fclose(f); }
            if (old > 0 && (kill(old, 0) == 0 || errno == EPERM)) continue;
            unlink(lock);
            lf = open(lock, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0444);
            if (lf < 0) continue;
        }
        snprintf(pid, sizeof pid, "%10d\n", (int)getpid());
        if (write(lf, pid, 11) != 11) { close(lf); unlink(lock); continue; }
        close(lf);
        snprintf(path, sizeof path, "/tmp/.X11-unix/X%d", n);
        xw_lfd[0] = xw_bind(path, 0);
        if (xw_lfd[0] < 0) { unlink(lock); continue; }
        xw_lfd[1] = xw_bind(path, 1);
        xw_disp = n;
        break;
    }
    if (xw_disp < 0) return;
    char d[16];
    snprintf(d, sizeof d, ":%d", xw_disp);
    setenv("DISPLAY", d, 1);
    xw_listen_arm(1);
    fprintf(stderr, "sde: aplikasi X11 lewat Xwayland di DISPLAY=%s\n", d);
}

/* dipanggil tiap putaran wl_tick */
static void xw_tick(void)
{
    if (xw_zombie > 0 && waitpid(xw_zombie, NULL, WNOHANG) != 0) xw_zombie = 0;
    if (xw_disp < 0) {                  /* paket xwayland dipasang setelah sde menyala */
        long t = now32();
        if (t - xw_next_check >= 0) { xw_next_check = t + 3000; xw_setup(); }
        return;
    }
    if (!XC) return;
    if (xcb_connection_has_error(XC)) {
        fprintf(stderr, "sde: koneksi WM ke Xwayland error; mulai ulang\n");
        xw_teardown();
        xw_listen_arm(1);
        return;
    }
    /* posisi jendela kelolaan mengikuti bingkai Senja (penting untuk letak menu X) */
    for (XWin *xw = xwins; xw; xw = xw->next) {
        XSurf *x = xw->xs;
        if (!x || x->kind != 3 || !x->win || !x->mapped) continue;
        int cx, cy, cw, ch;
        xw_content(x, &cx, &cy, &cw, &ch);
        if (cx != xw->sx || cy != xw->sy) {
            u32 v[2] = { (u32)cx, (u32)cy };
            xcb_configure_window(XC, xw->id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, v);
            xw->sx = cx; xw->sy = cy;
        }
    }
    Window *f = wm_focused();
    XSurf *fx = f && f->app == &APP_WAYLAND ? f->data : NULL;
    xw_focus(fx && fx->kind == 3 ? fx : NULL);
    xw_drain();
}

static void xw_quit(void)
{
    if (xw_pid > 0) kill(xw_pid, SIGTERM);
    if (xw_disp >= 0) {
        char p[64];
        snprintf(p, sizeof p, "/tmp/.X11-unix/X%d", xw_disp);
        unlink(p);
        snprintf(p, sizeof p, "/tmp/.X%d-lock", xw_disp);
        unlink(p);
    }
}
