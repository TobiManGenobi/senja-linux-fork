/* difftest.c - uji banding keluaran layar: ditautkan dengan desktop/src/fb.c atau dengan
 * libsenja_sde.a (fitur senja-fb). Driver DRM dan fbdev palsu: open/close/ioctl/read/poll/
 * mmap/munmap didefinisikan di sini. Tiap seed membuat konfigurasi kartu grafis acak (konektor,
 * mode, encoder, CRTC, vblank, page flip ditolak, event flip hilang, buffer gagal dibuat, EINTR,
 * kursor hardware, fbdev 8/16/24/32 bpp, ...). Semua panggilan dicetak beserta hash isi buffer
 * yang dikirim ke layar, jadi keluaran kedua versi harus sama persis. */
#include "sde.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>


static uint64_t rs;
static u32 rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (u32)(rs >> 11); }
static int ri(int lo, int hi) { return lo + (int)(rnd() % (u32)(hi - lo + 1)); }
static int chance(int pct) { return (int)(rnd() % 100) < pct; }
static u32 fnv(const void *p, size_t n)
{
    const u8 *b = p; u32 h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

/* ---------------------------------------------------------------- jam palsu */
static long fake_now = 500000;
long now_ms(void) { return fake_now; }

/* ---------------------------------------------------------------- skenario */
typedef struct { u32 id, type, conn, nmodes, enc, nencs, encs[3], mm; struct drm_mode_modeinfo modes[6]; int getfail; } Conn;
typedef struct { u32 id, crtc, mask; int fail; } Enc;
typedef struct { int present, dumbcap, resfail, ncrtc, nconn, nenc, vblank, flip_ok, ev_mode, ev_delay,
                 cur2, curleg, capw, caph, failpct; u32 crtcs[4]; Conn conn[4]; Enc enc[4]; char name[48]; } Card;
static Card cards[3];
static int card_idx[3];                 /* nomor cardN */

typedef struct { int present, bpp, put32, red0, smem, xres, yres, yoff, line, mmfail, width; char id[16]; } FbDev;
static FbDev fbd;
static int tty0, tty_any;

/* ---------------------------------------------------------------- objek terbuka */
typedef struct { int kind, card; } FdObj;        /* kind: 1 drm, 2 fbdev, 3 tty */
static FdObj fds[256];
static int next_fd = 200;
typedef struct { int live; u32 handle, w, h, pitch, fb; uint64_t size, off; u8 *mem; int mapped; } Bo;
static Bo bos[64];
static int nbo;
static u8 *fbmem; static size_t fbmemlen;
static int ioctl_n;
static int ev_pending; static long ev_due;   /* event flip menunggu */
static int ev_lost;

static FdObj *obj(int fd) { return fd >= 200 && fd < 456 && fds[fd - 200].kind ? &fds[fd - 200] : NULL; }
static Bo *bo_handle(u32 h) { for (int i = 0; i < nbo; i++) if (bos[i].live && bos[i].handle == h) return &bos[i]; return NULL; }
static Bo *bo_fb(u32 f) { for (int i = 0; i < nbo; i++) if (bos[i].live && bos[i].fb == f && f) return &bos[i]; return NULL; }
static u32 bo_hash(Bo *b) { return b && b->mem ? fnv(b->mem, b->size) : 0; }

int open(const char *path, int flags, ...)
{
    int kind = 0, card = -1;
    for (int i = 0; i < 3; i++) {
        char p[32];
        snprintf(p, sizeof p, "/dev/dri/card%d", card_idx[i]);
        if (cards[i].present && !strcmp(p, path)) { kind = 1; card = i; }
    }
    if ((!strcmp(path, "/dev/fb0") || !strcmp(path, "/dev/fb1")) && fbd.present && !strcmp(path, fbd.present == 2 ? "/dev/fb1" : "/dev/fb0")) kind = 2;
    if (!strcmp(path, "/dev/tty0") && tty0) kind = 3;
    if (!strcmp(path, "/dev/tty") && tty_any) kind = 3;
    if (!kind || next_fd >= 456) { printf("open %s gagal\n", path); errno = ENOENT; return -1; }
    int fd = next_fd++;
    fds[fd - 200] = (FdObj){ kind, card };
    printf("open %s %x -> %d\n", path, flags, fd);
    return fd;
}

int close(int fd)
{
    printf("close %d\n", fd);
    if (obj(fd)) fds[fd - 200].kind = 0;
    return 0;
}

static void fail_errno(void) { static const int e[] = { EINVAL, ENODEV, ENXIO, EPERM, ENOENT }; errno = e[rnd() % 5]; }

static int drm_ioctl(Card *c, unsigned long req, void *arg)
{
    if (rnd() % 100 < 3) { printf("  EINTR\n"); errno = EINTR; return -1; }
    int fail = chance(c->failpct);
    switch (req) {
    case DRM_IOCTL_GET_CAP: {
        struct drm_get_cap *g = arg;
        printf("  GET_CAP %llu", (unsigned long long)g->capability);
        if (g->capability == DRM_CAP_DUMB_BUFFER) g->value = c->dumbcap;
        else if (g->capability == DRM_CAP_CURSOR_WIDTH) { if (c->capw < 0) { printf(" gagal\n"); fail_errno(); return -1; } g->value = c->capw; }
        else if (g->capability == DRM_CAP_CURSOR_HEIGHT) { if (c->caph < 0) { printf(" gagal\n"); fail_errno(); return -1; } g->value = c->caph; }
        else g->value = 0;
        printf(" = %llu\n", (unsigned long long)g->value);
        return 0;
    }
    case DRM_IOCTL_SET_MASTER: printf("  SET_MASTER\n"); return 0;
    case DRM_IOCTL_MODE_GETRESOURCES: {
        struct drm_mode_card_res *r = arg;
        printf("  GETRESOURCES in %u %u %u %u ptr %d%d%d%d", r->count_fbs, r->count_crtcs, r->count_connectors, r->count_encoders,
               !!r->fb_id_ptr, !!r->crtc_id_ptr, !!r->connector_id_ptr, !!r->encoder_id_ptr);
        if (c->resfail) { printf(" gagal\n"); fail_errno(); return -1; }
        if (r->crtc_id_ptr) for (u32 i = 0; i < MIN(r->count_crtcs, (u32)c->ncrtc); i++) ((u32 *)(uintptr_t)r->crtc_id_ptr)[i] = c->crtcs[i];
        if (r->connector_id_ptr) for (u32 i = 0; i < MIN(r->count_connectors, (u32)c->nconn); i++) ((u32 *)(uintptr_t)r->connector_id_ptr)[i] = c->conn[i].id;
        if (r->encoder_id_ptr) for (u32 i = 0; i < MIN(r->count_encoders, (u32)c->nenc); i++) ((u32 *)(uintptr_t)r->encoder_id_ptr)[i] = c->enc[i].id;
        r->count_fbs = 0; r->count_crtcs = c->ncrtc; r->count_connectors = c->nconn; r->count_encoders = c->nenc;
        printf(" -> %d %d %d\n", c->ncrtc, c->nconn, c->nenc);
        return 0;
    }
    case DRM_IOCTL_MODE_GETCONNECTOR: {
        struct drm_mode_get_connector *g = arg;
        Conn *k = NULL;
        for (int i = 0; i < c->nconn; i++) if (c->conn[i].id == g->connector_id) k = &c->conn[i];
        printf("  GETCONNECTOR %u in m%u e%u p%u ptr %d%d%d%d", g->connector_id, g->count_modes, g->count_encoders, g->count_props,
               !!g->modes_ptr, !!g->encoders_ptr, !!g->props_ptr, !!g->prop_values_ptr);
        if (!k || (k->getfail && chance(50))) { printf(" gagal\n"); fail_errno(); return -1; }
        if (g->modes_ptr && g->count_modes >= k->nmodes) memcpy((void *)(uintptr_t)g->modes_ptr, k->modes, k->nmodes * sizeof k->modes[0]);
        if (g->encoders_ptr && g->count_encoders >= k->nencs) memcpy((void *)(uintptr_t)g->encoders_ptr, k->encs, k->nencs * 4);
        g->count_modes = k->nmodes; g->count_encoders = k->nencs; g->count_props = 0;
        g->encoder_id = k->enc; g->connector_type = k->type; g->connection = k->conn; g->mm_width = k->mm;
        printf(" -> m%u e%u enc %u type %u conn %u\n", k->nmodes, k->nencs, k->enc, k->type, k->conn);
        return 0;
    }
    case DRM_IOCTL_MODE_GETENCODER: {
        struct drm_mode_get_encoder *g = arg;
        printf("  GETENCODER %u", g->encoder_id);
        for (int i = 0; i < c->nenc; i++)
            if (c->enc[i].id == g->encoder_id && !c->enc[i].fail) {
                g->crtc_id = c->enc[i].crtc; g->possible_crtcs = c->enc[i].mask;
                printf(" -> crtc %u mask %x\n", g->crtc_id, g->possible_crtcs);
                return 0;
            }
        printf(" gagal\n"); fail_errno(); return -1;
    }
    case DRM_IOCTL_MODE_CREATE_DUMB: {
        struct drm_mode_create_dumb *d = arg;
        printf("  CREATE_DUMB %ux%u bpp %u flags %u", d->width, d->height, d->bpp, d->flags);
        if (fail || nbo >= 64 || d->width > 4000 || d->height > 4000) { printf(" gagal\n"); fail_errno(); return -1; }
        Bo *b = &bos[nbo++];
        memset(b, 0, sizeof *b);
        b->live = 1; b->handle = 10 + nbo; b->w = d->width; b->h = d->height;
        b->pitch = (d->width * 4 + 63) & ~63u; b->size = (uint64_t)b->pitch * d->height + (nbo % 3) * 64;
        b->off = 0x100000ull * nbo; b->mem = calloc(1, b->size);
        memset(b->mem, 0xA5, b->size);   /* isi lama: harus dibersihkan oleh pemakai */
        d->handle = b->handle; d->pitch = b->pitch; d->size = b->size;
        printf(" -> h%u pitch %u size %llu\n", b->handle, b->pitch, (unsigned long long)b->size);
        return 0;
    }
    case DRM_IOCTL_MODE_ADDFB: {
        struct drm_mode_fb_cmd *f = arg;
        Bo *b = bo_handle(f->handle);
        printf("  ADDFB %ux%u pitch %u bpp %u depth %u h%u", f->width, f->height, f->pitch, f->bpp, f->depth, f->handle);
        if (!b || fail) { printf(" gagal\n"); fail_errno(); return -1; }
        f->fb_id = b->fb = 100 + b->handle;
        printf(" -> fb %u\n", f->fb_id);
        return 0;
    }
    case DRM_IOCTL_MODE_MAP_DUMB: {
        struct drm_mode_map_dumb *m = arg;
        Bo *b = bo_handle(m->handle);
        printf("  MAP_DUMB h%u", m->handle);
        if (!b || fail) { printf(" gagal\n"); fail_errno(); return -1; }
        m->offset = b->off;
        printf(" -> %llx\n", (unsigned long long)m->offset);
        return 0;
    }
    case DRM_IOCTL_MODE_RMFB: {
        u32 *f = arg; Bo *b = bo_fb(*f);
        printf("  RMFB %u isi %08x\n", *f, bo_hash(b));
        if (b) b->fb = 0;
        return 0;
    }
    case DRM_IOCTL_MODE_DESTROY_DUMB: {
        struct drm_mode_destroy_dumb *d = arg; Bo *b = bo_handle(d->handle);
        printf("  DESTROY_DUMB h%u%s\n", d->handle, b && b->mapped ? " (masih dipetakan!)" : "");
        if (b) { free(b->mem); b->mem = NULL; b->live = 0; }
        return 0;
    }
    case DRM_IOCTL_MODE_SETCRTC: {
        struct drm_mode_crtc *s = arg;
        Bo *b = bo_fb(s->fb_id);
        printf("  SETCRTC crtc %u fb %u conns %u [%u] mode %s %ux%u@%u valid %u isi %08x", s->crtc_id, s->fb_id, s->count_connectors,
               s->set_connectors_ptr ? *(u32 *)(uintptr_t)s->set_connectors_ptr : 0, s->mode.name, s->mode.hdisplay,
               s->mode.vdisplay, s->mode.vrefresh, s->mode_valid, bo_hash(b));
        if (fail) { printf(" gagal\n"); fail_errno(); return -1; }
        printf("\n");
        return 0;
    }
    case DRM_IOCTL_WAIT_VBLANK: {
        union drm_wait_vblank *v = arg;
        printf("  WAIT_VBLANK type %x seq %u", v->request.type, v->request.sequence);
        if (!c->vblank) { printf(" gagal\n"); fail_errno(); return -1; }
        printf("\n");
        return 0;
    }
    case DRM_IOCTL_MODE_PAGE_FLIP: {
        struct drm_mode_crtc_page_flip *p = arg;
        Bo *b = bo_fb(p->fb_id);
        printf("  PAGE_FLIP crtc %u fb %u flags %x isi %08x", p->crtc_id, p->fb_id, p->flags, bo_hash(b));
        if (!chance(c->flip_ok) || ev_pending) { printf(" gagal\n"); errno = ev_pending ? EINVAL : EPERM; return -1; }
        printf("\n");
        ev_pending = 1;
        ev_lost = c->ev_mode == 2 && chance(30);
        ev_due = fake_now + (c->ev_mode == 0 ? 0 : ri(0, c->ev_delay));
        return 0;
    }
    case DRM_IOCTL_MODE_DIRTYFB: {
        struct drm_mode_fb_dirty_cmd *d = arg;
        struct drm_clip_rect *r = (void *)(uintptr_t)d->clips_ptr;
        printf("  DIRTYFB fb %u n %u", d->fb_id, d->num_clips);
        for (u32 i = 0; i < d->num_clips; i++) printf(" [%u %u %u %u]", r[i].x1, r[i].y1, r[i].x2, r[i].y2);
        printf(" isi %08x\n", bo_hash(bo_fb(d->fb_id)));
        return 0;
    }
    case DRM_IOCTL_VERSION: {
        struct drm_version *v = arg;
        printf("  VERSION len %zu", v->name_len);
        if (chance(5)) { printf(" gagal\n"); fail_errno(); return -1; }
        size_t n = strlen(c->name);
        memcpy(v->name, c->name, MIN(n, v->name_len));
        v->name_len = n;
        printf(" -> %zu\n", n);
        return 0;
    }
    case DRM_IOCTL_MODE_CURSOR2: case DRM_IOCTL_MODE_CURSOR: {
        int two = req == DRM_IOCTL_MODE_CURSOR2;
        struct drm_mode_cursor2 *k = arg;     /* awalnya sama dengan drm_mode_cursor */
        Bo *b = (k->flags & DRM_MODE_CURSOR_BO) ? bo_handle(k->handle) : NULL;
        printf("  CURSOR%s flags %u crtc %u pos %d,%d size %ux%u h%u", two ? "2" : "", k->flags, k->crtc_id, k->x, k->y, k->width, k->height, k->handle);
        if (two) printf(" hot %d,%d", k->hot_x, k->hot_y);
        if (b) printf(" isi %08x", bo_hash(b));
        if (!(two ? c->cur2 : c->curleg)) { printf(" gagal\n"); errno = ENXIO; return -1; }
        printf("\n");
        return 0;
    }
    }
    printf("  ioctl tak dikenal %lx\n", req);
    errno = ENOTTY;
    return -1;
}

static int fb_ioctl(unsigned long req, void *arg)
{
    if (req == FBIOGET_VSCREENINFO) {
        struct fb_var_screeninfo *v = arg;
        memset(v, 0, sizeof *v);
        v->xres = fbd.xres; v->yres = fbd.yres; v->xres_virtual = fbd.xres; v->yres_virtual = fbd.yres + fbd.yoff;
        v->yoffset = fbd.yoff; v->bits_per_pixel = fbd.bpp; v->width = fbd.width;
        v->red.offset = fbd.red0 ? 0 : 16; v->green.offset = 8; v->blue.offset = fbd.red0 ? 16 : 0;
        printf("  FBIOGET_V -> %ux%u %ubpp\n", v->xres, v->yres, v->bits_per_pixel);
        return 0;
    }
    if (req == FBIOGET_FSCREENINFO) {
        struct fb_fix_screeninfo *f = arg;
        memset(f, 0, sizeof *f);
        memcpy(f->id, fbd.id, sizeof f->id);
        f->line_length = fbd.line; f->smem_len = fbd.smem;
        printf("  FBIOGET_F -> line %d smem %d\n", fbd.line, fbd.smem);
        return 0;
    }
    if (req == FBIOPUT_VSCREENINFO) {
        struct fb_var_screeninfo *v = arg;
        printf("  FBIOPUT_V bpp %u\n", v->bits_per_pixel);
        if (fbd.put32 && v->bits_per_pixel == 32) {
            fbd.bpp = 32;
            fbd.line = fbd.xres * 4 + ri(0, 2) * 32;
            fbd.smem = fbd.smem ? fbd.line * (fbd.yres + fbd.yoff) : 0;
        }
        return 0;
    }
    printf("  fb ioctl tak dikenal %lx\n", req);
    errno = ENOTTY;
    return -1;
}

#ifdef __GLIBC__
int ioctl(int fd, unsigned long req, ...)
#define VA_LAST req
#else
int ioctl(int fd, int req_, ...)
#define VA_LAST req_
#endif
{
    va_list ap;
    va_start(ap, VA_LAST);
    void *arg = va_arg(ap, void *);
    va_end(ap);
#ifndef __GLIBC__
    unsigned long req = (unsigned)req_;
#endif
    FdObj *o = obj(fd);
    ioctl_n++;
    if (!o) { printf("ioctl %d: fd tidak dikenal\n", fd); errno = EBADF; return -1; }
    if (o->kind == 3) {
        if (req == KDSETMODE) { printf("KDSETMODE %d %ld\n", fd, (long)(int)(intptr_t)arg); return 0; }
        errno = ENOTTY; return -1;
    }
    printf("ioctl %d:\n", fd);
    return o->kind == 1 ? drm_ioctl(&cards[o->card], req, arg) : fb_ioctl(req, arg);
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    FdObj *o = obj(fd);
    if (!o) return (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, off);
    printf("mmap %d len %zu prot %d flags %d off %llx", fd, len, prot, flags, (unsigned long long)off);
    if (o->kind == 2) {
        if (fbd.mmfail) { printf(" gagal\n"); errno = EINVAL; return MAP_FAILED; }
        if (!fbmem) { fbmemlen = len; fbmem = malloc(len); memset(fbmem, 0x5A, len); }
        printf("\n");
        return fbmem;
    }
    for (int i = 0; i < nbo; i++)
        if (bos[i].live && bos[i].off == (uint64_t)off && len <= bos[i].size && !chance(cards[o->card].failpct / 2)) {
            bos[i].mapped++;
            printf(" -> h%u\n", bos[i].handle);
            return bos[i].mem;
        }
    printf(" gagal\n");
    errno = EINVAL;
    return MAP_FAILED;
}

int munmap(void *addr, size_t len)
{
    for (int i = 0; i < nbo; i++)
        if (bos[i].live && bos[i].mem == addr) {
            printf("munmap h%u len %zu isi %08x\n", bos[i].handle, len, fnv(addr, bos[i].size));
            bos[i].mapped--;
            return 0;
        }
    if (addr == fbmem) { printf("munmap fbdev\n"); return 0; }
    return syscall(SYS_munmap, addr, len);
}

static struct drm_event_vblank evbuf[2];
ssize_t read(int fd, void *buf, size_t len)
{
    FdObj *o = obj(fd);
    if (!o || o->kind != 1) { errno = EBADF; return -1; }
    printf("read %d len %zu", fd, len);
    if (!ev_pending || ev_lost || fake_now < ev_due) { printf(" EAGAIN\n"); errno = EAGAIN; return -1; }
    ev_pending = 0;
    memset(evbuf, 0, sizeof evbuf);
    int n = 0;
    if (chance(20)) { evbuf[n].base.type = DRM_EVENT_VBLANK; evbuf[n].base.length = sizeof evbuf[0]; n++; }
    evbuf[n].base.type = DRM_EVENT_FLIP_COMPLETE; evbuf[n].base.length = sizeof evbuf[0]; n++;
    size_t bytes = MIN(len, n * sizeof evbuf[0]);
    memcpy(buf, evbuf, bytes);
    printf(" -> %zu\n", bytes);
    return bytes;
}

int poll(struct pollfd *p, nfds_t n, int timeout)
{
    FdObj *o = n == 1 ? obj(p->fd) : NULL;
    printf("poll %d timeout %d", p->fd, timeout);
    if (!o || o->kind != 1) { printf(" -> 0\n"); return 0; }
    if (ev_pending && !ev_lost && ev_due <= fake_now + timeout) {
        if (ev_due > fake_now) fake_now = ev_due;      /* waktu berjalan selama menunggu */
        p->revents = POLLIN;
        printf(" -> 1\n");
        return 1;
    }
    fake_now += timeout;
    printf(" -> 0\n");
    return 0;
}

static void cleanup(void)            /* untuk LeakSanitizer */
{
    for (int i = 0; i < nbo; i++) free(bos[i].mem);
    free(fbmem);
}

/* ---------------------------------------------------------------- pembuat skenario */
static void mode(struct drm_mode_modeinfo *m)
{
    memset(m, 0, sizeof *m);
    m->hdisplay = ri(1, 4) == 1 ? ri(8, 24) : ri(24, 140);
    m->vdisplay = ri(6, 100);
    static const int hz[] = { 0, 24, 30, 60, 75, 144, 300 };
    m->vrefresh = hz[rnd() % 7];
    m->type = (chance(30) ? DRM_MODE_TYPE_PREFERRED : 0) | (chance(10) ? DRM_MODE_TYPE_USERDEF : 0) | DRM_MODE_TYPE_DRIVER;
    snprintf(m->name, sizeof m->name, "%dx%d", m->hdisplay, m->vdisplay);
}

static void make_card(Card *c)
{
    memset(c, 0, sizeof *c);
    c->present = 1;
    c->dumbcap = !chance(8);
    c->resfail = chance(4);
    c->ncrtc = chance(5) ? 0 : ri(1, 4);
    for (int i = 0; i < c->ncrtc; i++) c->crtcs[i] = 30 + i * 7;
    c->nenc = ri(1, 4);
    for (int i = 0; i < c->nenc; i++) {
        c->enc[i].id = 60 + i * 3;
        c->enc[i].crtc = c->ncrtc && chance(40) ? c->crtcs[rnd() % c->ncrtc] : 0;
        c->enc[i].mask = chance(10) ? 0 : ri(1, 15);
        c->enc[i].fail = chance(8);
    }
    c->nconn = chance(5) ? 0 : ri(1, 4);
    static const u32 types[] = { 1, 7, 10, 11, 14, 16, 3 };
    for (int i = 0; i < c->nconn; i++) {
        Conn *k = &c->conn[i];
        k->id = 80 + i * 5; k->type = types[rnd() % 7]; k->conn = chance(70) ? 1 : ri(2, 3);
        k->nmodes = chance(10) ? 0 : ri(1, 6);
        for (u32 m = 0; m < k->nmodes; m++) mode(&k->modes[m]);
        k->nencs = ri(0, 3);
        for (u32 e = 0; e < k->nencs; e++) k->encs[e] = chance(90) ? c->enc[rnd() % c->nenc].id : 999;
        k->enc = chance(50) && k->nencs ? k->encs[0] : 0;
        k->mm = chance(30) ? 0 : ri(100, 700);
        k->getfail = chance(5);
    }
    c->vblank = chance(60);
    c->flip_ok = (int[]){ 100, 100, 90, 50, 0 }[rnd() % 5];
    c->ev_mode = ri(0, 2);
    c->ev_delay = ri(0, 300);
    c->cur2 = chance(50); c->curleg = c->cur2 || chance(50);
    c->capw = (int[]){ -1, 0, 64, 128, 256, 512 }[rnd() % 6];
    c->caph = (int[]){ -1, 0, 64, 128, 256 }[rnd() % 5];
    c->failpct = (int[]){ 0, 0, 0, 2, 10 }[rnd() % 5];
    static const char *names[] = { "bochs-drm", "virtio_gpu", "i915", "amdgpu", "simpledrm", "a-very-long-driver-name-beyond-31-chars" };
    snprintf(c->name, sizeof c->name, "%s", names[rnd() % 6]);
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "pakai: difftest SEED [LANGKAH]\n"); return 2; }
    setvbuf(stdout, NULL, _IONBF, 0);
    rs = 0x9E3779B97F4A7C15ull ^ (uint64_t)atoi(argv[1]) * 0x100000001B3ull;
    int steps = argc > 2 ? atoi(argv[2]) : 60;
    for (int i = 0; i < 3; i++) { card_idx[i] = i == 0 ? ri(0, 1) : card_idx[i - 1] + ri(1, 3); if (chance(75)) make_card(&cards[i]); }
    fbd.present = chance(80) ? (chance(80) ? 1 : 2) : 0;
    fbd.bpp = (int[]){ 8, 16, 24, 32, 32 }[rnd() % 5];
    fbd.put32 = chance(60); fbd.red0 = chance(30);
    fbd.xres = ri(4, 120); fbd.yres = ri(4, 90);
    fbd.line = fbd.xres * (fbd.bpp == 8 ? 1 : fbd.bpp / 8) + ri(0, 3) * 16;
    fbd.yoff = chance(30) ? ri(1, 20) : 0;
    fbd.smem = chance(70) || fbd.yoff ? fbd.line * (fbd.yres + fbd.yoff) : 0;
    fbd.mmfail = chance(5);
    fbd.width = (int[]){ 0, 300, 20000 }[rnd() % 3];
    snprintf(fbd.id, sizeof fbd.id, "%s", chance(50) ? "EFI VGA" : "bochsdrmfb");
    tty0 = chance(80); tty_any = chance(80);
    if (chance(15)) setenv("SDE_DRM", chance(50) ? "/dev/dri/card1" : "/dev/dri/card9", 1);
    if (chance(15)) setenv("SDE_NOVSYNC", "1", 1);
    if (chance(10)) setenv("SDE_FB", fbd.present == 2 ? "/dev/fb1" : "/dev/fb0", 1);
    else if (fbd.present == 2 && chance(50)) setenv("SDE_FB", "/dev/fb1", 1);
    fb_allow_drm = !chance(10);
    for (int i = 0; i < 3; i++)
        if (cards[i].present) printf("kartu card%d: %s crtc %d conn %d enc %d vblank %d flip %d%% ev %d/%d cur %d%d cap %dx%d gagal %d%%\n",
                                     card_idx[i], cards[i].name, cards[i].ncrtc, cards[i].nconn, cards[i].nenc, cards[i].vblank,
                                     cards[i].flip_ok, cards[i].ev_mode, cards[i].ev_delay, cards[i].cur2, cards[i].curleg,
                                     cards[i].capw, cards[i].caph, cards[i].failpct);
    printf("fbdev %d: %dx%d %dbpp put32 %d line %d smem %d yoff %d\n", fbd.present, fbd.xres, fbd.yres, fbd.bpp, fbd.put32, fbd.line, fbd.smem, fbd.yoff);

    int w = -1, h = -1;
    int r = fb_open(&w, &h);
    printf("fb_open = %d %dx%d info [%s] mm %d pollfd %d frame_ms %d\n", r, w, h, fb_info, fb_mm_w, fb_pollfd(), fb_frame_ms());
    if (r) { cleanup(); return 0; }
    Surface sc = { 0 };
    surf_alloc(&sc, MAX(1, w + ri(-5, 5)), MAX(1, h + ri(-5, 5)));
    for (int i = 0; i < sc.w * sc.h; i++) sc.px[i] = rnd();
    u32 cur[300 * 300];
    for (int st = 0; st < steps; st++) {
        printf("-- langkah %d\n", st);
        for (int k = ri(0, 30); k > 0; k--) sc.px[rnd() % (sc.w * sc.h)] = rnd();
        for (int k = ri(0, 4); k > 0; k--) {
            Rect rr = { ri(-10, w), ri(-10, h), ri(-5, w + 10), ri(-5, h + 10) };
            fb_present(&sc, rr);
        }
        if (chance(85)) fb_frame_end();
        if (chance(30)) { int pf = fb_pollfd(); printf("pollfd %d\n", pf); if (pf >= 0) fb_readable(); }
        printf("busy %d frame_ms %d\n", fb_busy(), fb_frame_ms());
        if (chance(15)) {
            int cw = ri(1, 300), ch = ri(1, 300);
            if (chance(70)) { cw = ri(1, 64); ch = ri(1, 64); }
            for (int i = 0; i < cw * ch; i++) cur[i] = rnd();
            printf("cursor_set = %d\n", fb_cursor_set(cur, cw, ch, ri(0, 10), ri(0, 10), ri(-20, w + 20), ri(-20, h + 20)));
        }
        if (chance(25)) fb_cursor_move(ri(-20, w + 20), ri(-20, h + 20));
        if (chance(5)) fb_cursor_hide();
        if (fbmem) printf("fbdev isi %08x\n", fnv(fbmem, fbmemlen));
        fake_now += chance(50) ? ri(0, 20) : ri(0, 200);
    }
    fb_close();
    if (fbmem) printf("fbdev akhir %08x\n", fnv(fbmem, fbmemlen));
    int live = 0, mapped = 0;
    for (int i = 0; i < nbo; i++) { live += bos[i].live; mapped += bos[i].live && bos[i].mapped; }
    printf("selesai: buffer hidup %d dipetakan %d fd terbuka", live, mapped);
    for (int i = 0; i < 256; i++) if (fds[i].kind) printf(" %d", 200 + i);
    printf("\n");
    surf_free(&sc);
    cleanup();
    return 0;
}
