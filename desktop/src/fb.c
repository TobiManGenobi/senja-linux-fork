/* fb.c - keluaran layar.
 *
 * Dua jalur:
 *   1. DRM/KMS (/dev/dri/cardN): resolusi native monitor, dua buffer dan
 *      page flip yang menunggu vsync, jadi gambar tidak "sobek" (tearing).
 *      Driver tanpa vblank (simpledrm, virtio-gpu, ...) memakai satu buffer
 *      plus DIRTYFB sehingga hanya bagian yang berubah yang dikirim.
 *   2. fbdev (/dev/fb0): cadangan bila DRM tidak tersedia, juga dipakai oleh
 *      layar boot (splash) karena gambarnya harus tetap ada setelah proses
 *      keluar.
 */
#include "sde.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

int  fb_allow_drm;              /* diset main() untuk mode desktop */
int  fb_mm_w;                   /* lebar fisik layar (mm), 0 = tidak diketahui */
char fb_info[128] = "-";

static int tty = -1;

static void tty_graphics(int on)
{
    if (tty < 0) return;
    if (on) {
        /* matikan blanking & kursor konsol, lalu masuk mode grafis */
        dprintf(tty, "\033[9;0]\033[?25l\033[?1c");
        ioctl(tty, KDSETMODE, KD_GRAPHICS);
    } else {
        ioctl(tty, KDSETMODE, KD_TEXT);
        dprintf(tty, "\033[?25h\033[?0c\033c");
    }
}

static void tty_open(void)
{
    tty = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (tty < 0) tty = open("/dev/tty", O_RDWR | O_CLOEXEC);
    tty_graphics(1);
}

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do r = ioctl(fd, req, arg); while (r == -1 && errno == EINTR);
    return r;
}

/* ================================================================ DRM/KMS */
typedef struct { u32 handle, fb, pitch; uint64_t size; u8 *map; } DBuf;

static int dfd = -1;
static DBuf db[2];
static int cur;                         /* buffer yang sedang tampil */
static u32 crtc_id, conn_id;
static struct drm_mode_modeinfo dmode;
static int flipping, flip_pending;
static long flip_t;
/* kotak yang berubah: belum tampil (acc) / frame lalu (prev). Buffer belakang tertinggal
 * dua frame, jadi saat flip keduanya disalin dari scene. */
#define RL_MAX 16
typedef struct { Rect r[RL_MAX]; int n; } RectList;
static RectList acc, prev;
static const Surface *last_s;
static long n_present, n_flip;          /* statistik (dicetak saat keluar) */

static void dbuf_free(DBuf *b)
{
    if (b->map) munmap(b->map, b->size);
    if (b->fb) xioctl(dfd, DRM_IOCTL_MODE_RMFB, &b->fb);
    if (b->handle) {
        struct drm_mode_destroy_dumb d = { .handle = b->handle };
        xioctl(dfd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
    }
    memset(b, 0, sizeof *b);
}

static int dbuf_new(DBuf *b, int w, int h)
{
    struct drm_mode_create_dumb c = { .width = w, .height = h, .bpp = 32 };
    if (xioctl(dfd, DRM_IOCTL_MODE_CREATE_DUMB, &c)) return -1;
    b->handle = c.handle; b->pitch = c.pitch; b->size = c.size;
    struct drm_mode_fb_cmd f = { .width = w, .height = h, .pitch = c.pitch, .bpp = 32, .depth = 24, .handle = c.handle };
    if (xioctl(dfd, DRM_IOCTL_MODE_ADDFB, &f)) return -1;
    b->fb = f.fb_id;
    struct drm_mode_map_dumb m = { .handle = c.handle };
    if (xioctl(dfd, DRM_IOCTL_MODE_MAP_DUMB, &m)) return -1;
    void *p = mmap(NULL, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, dfd, m.offset);
    if (p == MAP_FAILED) return -1;
    b->map = p;
    memset(b->map, 0, c.size);
    return 0;
}

/* tunggu event page flip, maksimal ms milidetik */
static void drm_wait_flip(int ms)
{
    while (flip_pending) {
        struct pollfd p = { dfd, POLLIN, 0 };
        if (poll(&p, 1, ms) <= 0) { flip_pending = 0; break; }
        fb_readable();
    }
}

static void drm_copy(const Surface *s, DBuf *b, Rect r)
{
    for (int y = r.y; y < r.y + r.h; y++)
        memcpy(b->map + (size_t)y * b->pitch + (size_t)r.x * 4, &s->px[y * s->stride + r.x], (size_t)r.w * 4);
}

static void drm_dirty(DBuf *b, Rect r)
{
    struct drm_clip_rect c = { r.x, r.y, r.x + r.w, r.y + r.h };
    struct drm_mode_fb_dirty_cmd d = { .fb_id = b->fb, .num_clips = 1, .clips_ptr = (uintptr_t)&c };
    xioctl(dfd, DRM_IOCTL_MODE_DIRTYFB, &d);
}

static void rl_add(RectList *l, Rect r)
{
    if (rect_empty(r)) return;
    for (int i = 0; i < l->n; i++) {
        Rect u = rect_isect(l->r[i], r);
        if (u.w == r.w && u.h == r.h) return;                       /* sudah tercakup */
    }
    if (l->n == RL_MAX) {                                           /* penuh: gabung ke yang terakhir */
        l->r[RL_MAX - 1] = rect_union(l->r[RL_MAX - 1], r);
        return;
    }
    l->r[l->n++] = r;
}

static void drm_commit(void)
{
    if (!acc.n || !last_s) return;
    int back = cur ^ 1;
    /* buffer belakang tertinggal dua frame: salin kerusakan kini + sebelumnya */
    for (int i = 0; i < prev.n; i++) rl_add(&acc, prev.r[i]);
    for (int i = 0; i < acc.n; i++) drm_copy(last_s, &db[back], acc.r[i]);
    struct drm_mode_crtc_page_flip pf = { .crtc_id = crtc_id, .fb_id = db[back].fb, .flags = DRM_MODE_PAGE_FLIP_EVENT };
    if (xioctl(dfd, DRM_IOCTL_MODE_PAGE_FLIP, &pf)) {
        /* flip ditolak: lanjut dengan satu buffer */
        fprintf(stderr, "sde: page flip gagal (%s), pakai satu buffer\n", strerror(errno));
        flipping = 0;
        Rect all = rect_isect((Rect){ 0, 0, dmode.hdisplay, dmode.vdisplay }, (Rect){ 0, 0, last_s->w, last_s->h });
        drm_copy(last_s, &db[cur], all);
        drm_dirty(&db[cur], all);
        acc.n = 0;
        return;
    }
    flip_pending = 1;
    n_flip++;
    flip_t = now_ms();
    cur = back;
    prev = acc;
    acc.n = 0;
}

void fb_readable(void)
{
    if (dfd < 0) return;
    char buf[512];
    ssize_t n = read(dfd, buf, sizeof buf);
    for (ssize_t i = 0; i + (ssize_t)sizeof(struct drm_event) <= n;) {
        struct drm_event *e = (struct drm_event *)(buf + i);
        if (e->type == DRM_EVENT_FLIP_COMPLETE) flip_pending = 0;
        if (!e->length) break;
        i += e->length;
    }
    if (!flip_pending) drm_commit();
}

int fb_pollfd(void) { return dfd >= 0 && flipping ? dfd : -1; }

static int conn_internal(u32 type)
{
    return type == DRM_MODE_CONNECTOR_eDP || type == DRM_MODE_CONNECTOR_LVDS || type == DRM_MODE_CONNECTOR_DSI;
}

static int drm_try(const char *path, int *w, int *h)
{
    dfd = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (dfd < 0) return -1;
    struct drm_get_cap cap = { .capability = DRM_CAP_DUMB_BUFFER };
    if (xioctl(dfd, DRM_IOCTL_GET_CAP, &cap) || !cap.value) goto fail;
    xioctl(dfd, DRM_IOCTL_SET_MASTER, NULL);

    u32 crtcs[16], conns[32], encs[32];
    struct drm_mode_card_res res = { 0 };
    if (xioctl(dfd, DRM_IOCTL_MODE_GETRESOURCES, &res) || !res.count_crtcs || !res.count_connectors) goto fail;
    res.count_crtcs = MIN(res.count_crtcs, 16u);
    res.count_connectors = MIN(res.count_connectors, 32u);
    res.count_encoders = MIN(res.count_encoders, 32u);
    res.count_fbs = 0;
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.connector_id_ptr = (uintptr_t)conns;
    res.encoder_id_ptr = (uintptr_t)encs;
    if (xioctl(dfd, DRM_IOCTL_MODE_GETRESOURCES, &res)) goto fail;

    /* pilih konektor tersambung; layar internal laptop didahulukan */
    struct drm_mode_modeinfo modes[64];
    u32 cenc[16];
    int best = -1, bestscore = 0;
    struct drm_mode_get_connector bc = { 0 };
    struct drm_mode_modeinfo bm = { 0 };
    u32 bencs[16]; int nbencs = 0;
    for (u32 i = 0; i < res.count_connectors; i++) {
        struct drm_mode_get_connector gc = { .connector_id = conns[i] };
        if (xioctl(dfd, DRM_IOCTL_MODE_GETCONNECTOR, &gc)) continue;         /* probe */
        if (gc.connection != 1 || !gc.count_modes) continue;
        gc.count_modes = MIN(gc.count_modes, 64u);
        gc.count_encoders = MIN(gc.count_encoders, 16u);
        gc.count_props = 0;
        gc.modes_ptr = (uintptr_t)modes;
        gc.encoders_ptr = (uintptr_t)cenc;
        gc.props_ptr = gc.prop_values_ptr = 0;
        if (xioctl(dfd, DRM_IOCTL_MODE_GETCONNECTOR, &gc) || !gc.count_modes) continue;
        int score = conn_internal(gc.connector_type) ? 2 : 1;
        if (score <= bestscore) continue;
        /* mode: dari video= (USERDEF), lalu PREFERRED, lalu yang pertama */
        int pick = 0;
        for (u32 m = 0; m < MIN(gc.count_modes, 64u); m++)
            if (modes[m].type & DRM_MODE_TYPE_USERDEF) { pick = m; goto picked; }
        for (u32 m = 0; m < MIN(gc.count_modes, 64u); m++)
            if (modes[m].type & DRM_MODE_TYPE_PREFERRED) { pick = m; break; }
    picked:
        best = i; bestscore = score; bc = gc; bm = modes[pick];
        nbencs = gc.count_encoders;
        memcpy(bencs, cenc, sizeof(u32) * nbencs);
    }
    if (best < 0) goto fail;

    /* CRTC: pakai yang sedang terhubung, atau cari yang cocok dengan encoder */
    u32 crtc = 0;
    int pipe = 0;
    if (bc.encoder_id) {
        struct drm_mode_get_encoder ge = { .encoder_id = bc.encoder_id };
        if (!xioctl(dfd, DRM_IOCTL_MODE_GETENCODER, &ge)) crtc = ge.crtc_id;
    }
    for (int e = 0; !crtc && e < nbencs; e++) {
        struct drm_mode_get_encoder ge = { .encoder_id = bencs[e] };
        if (xioctl(dfd, DRM_IOCTL_MODE_GETENCODER, &ge)) continue;
        for (u32 j = 0; j < res.count_crtcs; j++)
            if (ge.possible_crtcs & (1u << j)) { crtc = crtcs[j]; break; }
    }
    if (!crtc) goto fail;
    for (u32 j = 0; j < res.count_crtcs; j++) if (crtcs[j] == crtc) pipe = j;

    crtc_id = crtc; conn_id = bc.connector_id; dmode = bm;
    int W = dmode.hdisplay, H = dmode.vdisplay;
    if (dbuf_new(&db[0], W, H)) goto fail;
    struct drm_mode_crtc sc = { .crtc_id = crtc_id, .fb_id = db[0].fb, .set_connectors_ptr = (uintptr_t)&conn_id,
                                .count_connectors = 1, .mode = dmode, .mode_valid = 1 };
    if (xioctl(dfd, DRM_IOCTL_MODE_SETCRTC, &sc)) goto fail;
    cur = 0;

    /* vsync hanya bila driver punya vblank sungguhan; uji satu flip */
    union drm_wait_vblank vb = { .request = { .type = _DRM_VBLANK_RELATIVE |
        ((pipe << _DRM_VBLANK_HIGH_CRTC_SHIFT) & _DRM_VBLANK_HIGH_CRTC_MASK) } };
    flipping = 0;
    if (!getenv("SDE_NOVSYNC") && !xioctl(dfd, DRM_IOCTL_WAIT_VBLANK, &vb) && !dbuf_new(&db[1], W, H)) {
        struct drm_mode_crtc_page_flip pf = { .crtc_id = crtc_id, .fb_id = db[1].fb, .flags = DRM_MODE_PAGE_FLIP_EVENT };
        if (!xioctl(dfd, DRM_IOCTL_MODE_PAGE_FLIP, &pf)) {
            flip_pending = 1;
            drm_wait_flip(200);
            flipping = 1;
            cur = 1;
        }
    }
    if (!flipping && db[1].fb) dbuf_free(&db[1]);

    char name[32] = "drm";
    struct drm_version v = { .name_len = sizeof name - 1, .name = name };
    xioctl(dfd, DRM_IOCTL_VERSION, &v);
    name[MIN(v.name_len, sizeof name - 1)] = 0;
    snprintf(fb_info, sizeof fb_info, "%s \xC2\xB7 %d\xC3\x97%d @ %d Hz \xC2\xB7 %s", name, W, H,
             dmode.vrefresh, flipping ? "KMS + vsync" : "KMS");
    fb_mm_w = bc.mm_width;
    *w = W; *h = H;
    fprintf(stderr, "sde: %s: %s (%s, %u mm)\n", path, fb_info, dmode.name, bc.mm_width);
    return 0;
fail:
    for (int i = 0; i < 2; i++) dbuf_free(&db[i]);
    close(dfd);
    dfd = -1;
    return -1;
}

static int drm_open(int *w, int *h)
{
    char path[32];
    const char *want = getenv("SDE_DRM");      /* mis. SDE_DRM=/dev/dri/card1 */
    if (want) return drm_try(want, w, h);
    for (int i = 0; i < 8; i++) {
        snprintf(path, sizeof path, "/dev/dri/card%d", i);
        if (!drm_try(path, w, h)) return 0;
    }
    return -1;
}

/* ---------------------------------------------------------- kursor hardware
 * Gambar kursor ada di buffer sendiri yang ditumpuk kartu grafis di atas layar
 * (cursor plane): menggerakkannya cukup satu ioctl, tanpa menggambar ulang scene. */
static struct { u32 handle, pitch; uint64_t size; u8 *map; int w, h, hx, hy, on, dead; } hc;

static void hc_free(void)
{
    if (hc.map) munmap(hc.map, hc.size);
    if (hc.handle) {
        struct drm_mode_destroy_dumb d = { .handle = hc.handle };
        xioctl(dfd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
    }
    memset(&hc, 0, sizeof hc);
}

static int hc_alloc(void)
{
    struct drm_get_cap cw = { .capability = DRM_CAP_CURSOR_WIDTH }, ch = { .capability = DRM_CAP_CURSOR_HEIGHT };
    hc.w = xioctl(dfd, DRM_IOCTL_GET_CAP, &cw) || !cw.value ? 64 : (int)MIN(cw.value, 256u);
    hc.h = xioctl(dfd, DRM_IOCTL_GET_CAP, &ch) || !ch.value ? 64 : (int)MIN(ch.value, 256u);
    struct drm_mode_create_dumb c = { .width = hc.w, .height = hc.h, .bpp = 32 };
    if (xioctl(dfd, DRM_IOCTL_MODE_CREATE_DUMB, &c)) return -1;
    hc.handle = c.handle; hc.pitch = c.pitch; hc.size = c.size;
    struct drm_mode_map_dumb m = { .handle = c.handle };
    if (xioctl(dfd, DRM_IOCTL_MODE_MAP_DUMB, &m)) return -1;
    void *p = mmap(NULL, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, dfd, m.offset);
    if (p == MAP_FAILED) return -1;
    hc.map = p;
    return 0;
}

/* pasang gambar kursor (ARGB premultiplied) dengan titik panas (hx,hy) lalu tampilkan di (x,y).
 * 0 = kursor hardware aktif; -1 = tidak didukung (pemanggil memakai kursor software) */
int fb_cursor_set(const u32 *px, int w, int h, int hx, int hy, int x, int y)
{
    if (dfd < 0 || hc.dead) return -1;
    if (!hc.map && hc_alloc()) goto dead;
    if (w > hc.w || h > hc.h) { if (hc.on) fb_cursor_hide(); return -1; }
    memset(hc.map, 0, hc.size);
    for (int r = 0; r < h; r++) memcpy(hc.map + (size_t)r * hc.pitch, px + (size_t)r * w, (size_t)w * 4);
    hc.hx = hx; hc.hy = hy;
    struct drm_mode_cursor2 c2 = { .flags = DRM_MODE_CURSOR_BO | DRM_MODE_CURSOR_MOVE, .crtc_id = crtc_id,
                                   .x = x - hx, .y = y - hy, .width = hc.w, .height = hc.h,
                                   .handle = hc.handle, .hot_x = hx, .hot_y = hy };
    if (xioctl(dfd, DRM_IOCTL_MODE_CURSOR2, &c2)) {
        struct drm_mode_cursor c = { .flags = DRM_MODE_CURSOR_BO | DRM_MODE_CURSOR_MOVE, .crtc_id = crtc_id,
                                     .x = x - hx, .y = y - hy, .width = hc.w, .height = hc.h, .handle = hc.handle };
        if (xioctl(dfd, DRM_IOCTL_MODE_CURSOR, &c)) goto dead;
    }
    if (!hc.on) fprintf(stderr, "sde: kursor hardware %dx%d\n", hc.w, hc.h);
    hc.on = 1;
    return 0;
dead:
    fprintf(stderr, "sde: kursor hardware tidak tersedia (%s), pakai kursor software\n", strerror(errno));
    hc_free();
    hc.dead = 1;
    return -1;
}

void fb_cursor_move(int x, int y)
{
    if (!hc.on) return;
    struct drm_mode_cursor c = { .flags = DRM_MODE_CURSOR_MOVE, .crtc_id = crtc_id, .x = x - hc.hx, .y = y - hc.hy };
    xioctl(dfd, DRM_IOCTL_MODE_CURSOR, &c);
}

void fb_cursor_hide(void)
{
    if (!hc.on) return;
    struct drm_mode_cursor c = { .flags = DRM_MODE_CURSOR_BO, .crtc_id = crtc_id };   /* handle 0 = sembunyikan */
    xioctl(dfd, DRM_IOCTL_MODE_CURSOR, &c);
    hc.on = 0;
}

static void drm_close(void)
{
    fprintf(stderr, "sde: %ld frame, %ld page flip\n", n_present, n_flip);
    fb_cursor_hide();
    hc_free();
    acc.n = 0;
    last_s = NULL;
    drm_wait_flip(50);
    for (int i = 0; i < 2; i++) dbuf_free(&db[i]);
    close(dfd);     /* kernel mengembalikan konsol fbdev saat fd terakhir ditutup */
    dfd = -1;
}

/* ================================================================ fbdev */
static int fd = -1;
static u8 *mem;
static size_t memlen;
static struct fb_var_screeninfo var;
static struct fb_fix_screeninfo fix;
static int bpp, line, swap_rb;

static int fbdev_open(int *w, int *h)
{
    const char *dev = getenv("SDE_FB");
    fd = open(dev ? dev : "/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("sde: /dev/fb0"); return -1; }
    if (ioctl(fd, FBIOGET_VSCREENINFO, &var) || ioctl(fd, FBIOGET_FSCREENINFO, &fix)) {
        perror("sde: ioctl fb");
        return -1;
    }
    bpp = var.bits_per_pixel;
    line = fix.line_length;
    if (bpp != 16 && bpp != 24 && bpp != 32) {
        /* coba minta 32 bpp */
        var.bits_per_pixel = 32;
        ioctl(fd, FBIOPUT_VSCREENINFO, &var);
        ioctl(fd, FBIOGET_VSCREENINFO, &var);
        ioctl(fd, FBIOGET_FSCREENINFO, &fix);
        bpp = var.bits_per_pixel;
        line = fix.line_length;
        if (bpp != 16 && bpp != 24 && bpp != 32) {
            fprintf(stderr, "sde: format %d bpp tidak didukung\n", bpp);
            return -1;
        }
    }
    swap_rb = (bpp >= 24 && var.red.offset == 0);
    memlen = fix.smem_len ? fix.smem_len : (size_t)line * var.yres;
    mem = mmap(NULL, memlen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) { perror("sde: mmap fb"); return -1; }
    *w = var.xres;
    *h = var.yres;
    if (var.width > 0 && var.width < 10000) fb_mm_w = var.width;
    snprintf(fb_info, sizeof fb_info, "%s \xC2\xB7 %d\xC3\x97%d \xC2\xB7 fbdev", fix.id, *w, *h);
    fprintf(stderr, "sde: framebuffer %dx%d %dbpp (%s)\n", *w, *h, bpp, fix.id);
    return 0;
}

static void fbdev_present(const Surface *s, Rect r)
{
    r = rect_isect(r, (Rect){ 0, 0, MIN(s->w, (int)var.xres), MIN(s->h, (int)var.yres) });
    if (rect_empty(r)) return;
    for (int y = r.y; y < r.y + r.h; y++) {
        const u32 *src = &s->px[y * s->stride + r.x];
        u8 *dst = mem + (size_t)(y + var.yoffset) * line;
        if (bpp == 32) {
            u32 *d = (u32 *)dst + r.x;
            if (!swap_rb) memcpy(d, src, (size_t)r.w * 4);
            else for (int i = 0; i < r.w; i++) {
                u32 c = src[i];
                d[i] = (c & 0xFF00FF00u) | ((c >> 16) & 255) | ((c & 255) << 16);
            }
        } else if (bpp == 24) {
            u8 *d = dst + r.x * 3;
            for (int i = 0; i < r.w; i++) {
                u32 c = src[i];
                u8 R = c >> 16, G = c >> 8, B = c;
                if (swap_rb) { d[0] = R; d[1] = G; d[2] = B; }
                else { d[0] = B; d[1] = G; d[2] = R; }
                d += 3;
            }
        } else {
            uint16_t *d = (uint16_t *)dst + r.x;
            for (int i = 0; i < r.w; i++) {
                u32 c = src[i];
                d[i] = ((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x1F);
            }
        }
    }
}

/* ================================================================ umum */
int fb_open(int *w, int *h)
{
    int ok = -1;
    if (fb_allow_drm && !getenv("SDE_FB")) ok = drm_open(w, h);
    if (ok) ok = fbdev_open(w, h);
    if (ok) return -1;
    tty_open();
    return 0;
}

void fb_present(const Surface *s, Rect r)
{
    if (dfd < 0) { fbdev_present(s, r); return; }
    r = rect_isect(r, (Rect){ 0, 0, MIN(s->w, (int)dmode.hdisplay), MIN(s->h, (int)dmode.vdisplay) });
    if (rect_empty(r)) return;
    last_s = s;
    n_present++;
    if (flipping) {
        rl_add(&acc, r);                /* dikirim sekaligus oleh fb_frame_end() */
    } else {
        drm_copy(s, &db[cur], r);
        drm_dirty(&db[cur], r);
    }
}

/* akhir satu frame: dengan vsync, flip sekarang bila layar siap (atau saat event flip tiba) */
void fb_frame_end(void)
{
    if (dfd < 0 || !flipping) return;
    /* event flip hilang (driver bermasalah)? jangan sampai layar membeku */
    if (flip_pending && now_ms() - flip_t > 100) flip_pending = 0;
    if (!flip_pending) drm_commit();
}

/* 1 bila frame sebelumnya belum tampil: tunda menggambar sampai vsync berikutnya */
int fb_busy(void) { return dfd >= 0 && flipping && flip_pending && now_ms() - flip_t <= 100; }

/* jeda minimum antar-frame (ms) untuk keluaran tanpa vsync: kejadian input yang rapat
 * digabung menjadi satu frame, tidak digambar berkali-kali di antara refresh layar */
int fb_frame_ms(void)
{
    if (dfd >= 0 && flipping) return 0;
    int hz = dfd >= 0 && dmode.vrefresh ? (int)dmode.vrefresh : 60;
    return 1000 / CLAMP(hz, 30, 240);
}

void fb_close(void)
{
    if (dfd >= 0) drm_close();
    if (fd >= 0) {
        if (mem && mem != MAP_FAILED) memset(mem, 0, memlen);
        close(fd);
        fd = -1;
    }
    tty_graphics(0);
    if (tty >= 0) close(tty);
    tty = -1;
}
