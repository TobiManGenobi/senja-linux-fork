/* difftest.c - uji banding input: ditautkan dengan desktop/src/input.c atau dengan libsenja_sde.a
 * (fitur senja-input). /dev/input palsu: open/ioctl/read/close/opendir/readdir/clock_gettime
 * didefinisikan di sini, jadi kedua versi melihat perangkat dan event yang sama persis:
 * keyboard, mouse, tablet, touchpad, layar sentuh, tombol media, perangkat lain, colok/cabut.
 * Semua yang dilakukan pustaka (buka, grab, tutup, event, posisi kursor) dicetak. */
#include "sde.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

int S = 1;

static uint64_t rs;
static u32 rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (u32)(rs >> 11); }
static int ri(int lo, int hi) { return lo + (int)(rnd() % (u32)(hi - lo + 1)); }

enum { T_KBD, T_MOUSE, T_TABLET, T_PAD, T_TOUCH, T_MEDIA, T_OTHER, T_COMBO, T_BADABS, T_N };
static const char *TNAME[] = { "kbd", "mouse", "tablet", "pad", "touch", "media", "other", "combo", "badabs" };

#define QMAX 600
typedef struct {
    char name[16];
    int tmpl, minx, maxx, miny, maxy;
    long appear, gone;
    struct input_event q[QMAX];
    int qh, qn, reads;
    /* gerakan touchpad/layar sentuh yang sedang berlangsung */
    int down, fingers, px, py;
} FDev;
static FDev dv[12];
static int ndv;
static long fake_now;
static int fdmap[4096];              /* fd - 100 -> indeks perangkat + 1 (0 = tertutup) */
static int next_fd = 100;

static int present(FDev *d) { return fake_now >= d->appear && fake_now < d->gone; }

/* ---------------------------------------------------------------- sistem palsu */
int clock_gettime(clockid_t c, struct timespec *ts)
{
    ts->tv_sec = fake_now / 1000;
    ts->tv_nsec = (fake_now % 1000) * 1000000L;
    return 0;
}

int open(const char *path, int flags, ...)
{
    for (int i = 0; i < ndv; i++) {
        char p[64];
        snprintf(p, sizeof p, "/dev/input/%s", dv[i].name);
        if (!strcmp(p, path) && present(&dv[i])) {
            if (next_fd >= 4196) { errno = EMFILE; return -1; }
            int fd = next_fd++;
            fdmap[fd - 100] = i + 1;
            printf("open %s -> %d (flags %x)\n", path, fd, flags);
            return fd;
        }
    }
    printf("open %s gagal\n", path);
    errno = ENOENT;
    return -1;
}

int close(int fd)
{
    printf("close %d\n", fd);
    if (fd >= 100 && fd < 4196) fdmap[fd - 100] = 0;
    return 0;
}

static FDev *dev_of(int fd) { return fd >= 100 && fd < 4196 && fdmap[fd - 100] ? &dv[fdmap[fd - 100] - 1] : NULL; }

static void setbits(void *p, int size, const int *bits, int n)
{
    unsigned long *b = p;
    memset(p, 0, size);
    for (int i = 0; i < n; i++)
        if (bits[i] < size * 8) b[bits[i] / 64] |= 1UL << (bits[i] % 64);
}

#ifdef __GLIBC__
int ioctl(int fd, unsigned long req_, ...)
{
    int req = (int)req_;
#define VA_LAST req_
#else
#define VA_LAST req
int ioctl(int fd, int req, ...)
{
#endif
    va_list ap;
    va_start(ap, VA_LAST);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    FDev *d = dev_of(fd);
    if (!d) { errno = EBADF; return -1; }
    unsigned nr = req & 0xFF, size = ((unsigned)req >> 16) & 0x3FFF, type = (req >> 8) & 0xFF;
    if (type != 'E') { errno = ENOTTY; return -1; }
    if (nr == 0x90) { printf("grab %d %d\n", fd, (int)(long)arg); return 0; }
    int t = d->tmpl;
    int bits[400], n = 0;
    if (nr == 0x20) {                                   /* jenis event */
        bits[n++] = EV_SYN;
        bits[n++] = EV_KEY;
        if (t == T_MOUSE || t == T_COMBO) bits[n++] = EV_REL;
        if (t == T_TABLET || t == T_PAD || t == T_TOUCH || t == T_BADABS) bits[n++] = EV_ABS;
        setbits(arg, size, bits, n);
    } else if (nr == 0x20 + EV_KEY) {
        if (t == T_KBD || t == T_COMBO) for (int k = 1; k < 128; k++) bits[n++] = k;
        if (t == T_MOUSE || t == T_COMBO || t == T_TABLET) { bits[n++] = BTN_LEFT; bits[n++] = BTN_RIGHT; bits[n++] = BTN_MIDDLE; }
        if (t == T_PAD) { int b[] = { BTN_LEFT, BTN_TOOL_FINGER, BTN_TOUCH, BTN_TOOL_DOUBLETAP, BTN_TOOL_TRIPLETAP }; for (int i = 0; i < 5; i++) bits[n++] = b[i]; }
        if (t == T_TOUCH) { bits[n++] = BTN_TOUCH; bits[n++] = BTN_TOOL_FINGER; }
        if (t == T_MEDIA) { bits[n++] = KEY_VOLUMEUP; bits[n++] = KEY_MUTE; bits[n++] = KEY_BRIGHTNESSUP; }
        if (t == T_OTHER) bits[n++] = KEY_POWER;
        setbits(arg, size, bits, n);
    } else if (nr == 0x20 + EV_REL) {
        if (t == T_MOUSE || t == T_COMBO) { bits[n++] = REL_X; bits[n++] = REL_Y; bits[n++] = REL_WHEEL; bits[n++] = REL_HWHEEL; }
        setbits(arg, size, bits, n);
    } else if (nr == 0x20 + EV_ABS) {
        if (t == T_TABLET || t == T_PAD || t == T_TOUCH || t == T_BADABS) { bits[n++] = ABS_X; bits[n++] = ABS_Y; }
        setbits(arg, size, bits, n);
    } else if (nr == 0x09) {                            /* properti */
        if (t == T_TOUCH) bits[n++] = INPUT_PROP_DIRECT;
        if (t == T_PAD) bits[n++] = INPUT_PROP_POINTER;
        setbits(arg, size, bits, n);
    } else if (nr == 0x40 || nr == 0x41) {
        struct input_absinfo *a = arg;
        memset(a, 0, sizeof *a);
        a->minimum = nr == 0x40 ? d->minx : d->miny;
        a->maximum = nr == 0x40 ? d->maxx : d->maxy;
    } else { errno = EINVAL; return -1; }
    return 0;
}

ssize_t read(int fd, void *buf, size_t len)
{
    FDev *d = dev_of(fd);
    if (!d) { errno = EBADF; return -1; }
    if (!present(d)) { errno = ENODEV; return -1; }
    if (!d->qn) { errno = EAGAIN; return -1; }
    int want = 1 + (int)((uint32_t)(d->reads++ * 2654435761u + d->tmpl * 977u) % 64u);
    int k = MIN(MIN(d->qn, (int)(len / sizeof(struct input_event))), want);
    memcpy(buf, &d->q[d->qh], k * sizeof(struct input_event));
    d->qh += k; d->qn -= k;
    if (!d->qn) d->qh = 0;
    return k * sizeof(struct input_event);
}

static char dirstate;
static int dirpos;
DIR *opendir(const char *p)
{
    if (strcmp(p, "/dev/input")) { errno = ENOENT; return NULL; }
    dirpos = 0;
    return (DIR *)&dirstate;
}
struct dirent *readdir(DIR *d)
{
    static struct dirent de;
    static const char *extra[] = { ".", "..", "by-id", "mice", "mouse0" };
    for (;;) {
        int i = dirpos++;
        if (i < 5) { snprintf(de.d_name, sizeof de.d_name, "%s", extra[i]); return &de; }
        i -= 5;
        if (i >= ndv) return NULL;
        if (!present(&dv[i])) continue;
        snprintf(de.d_name, sizeof de.d_name, "%s", dv[i].name);
        return &de;
    }
}
int closedir(DIR *d) { return 0; }

/* ---------------------------------------------------------------- pembangkit event */
static void ev(FDev *d, long t, int type, int code, int value)
{
    if (d->qh + d->qn >= QMAX) return;
    struct input_event *e = &d->q[d->qh + d->qn++];
    memset(e, 0, sizeof *e);
    e->input_event_sec = t / 1000;
    e->input_event_usec = (t % 1000) * 1000;
    e->type = type; e->code = code; e->value = value;
}
static void syn(FDev *d, long t) { if (rnd() % 8) ev(d, t, EV_SYN, SYN_REPORT, 0); }

static int some_key(void)
{
    static const int common[] = { KEY_A, KEY_Z, KEY_Q, KEY_1, KEY_0, KEY_MINUS, KEY_EQUAL, KEY_LEFTBRACE, KEY_SEMICOLON,
        KEY_APOSTROPHE, KEY_GRAVE, KEY_BACKSLASH, KEY_COMMA, KEY_DOT, KEY_SLASH, KEY_SPACE, KEY_102ND, KEY_KP7, KEY_KPDOT,
        KEY_KPASTERISK, KEY_KPSLASH, KEY_KPENTER, KEY_ENTER, KEY_TAB, KEY_CAPSLOCK, KEY_LEFTSHIFT, KEY_RIGHTSHIFT,
        KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTALT, KEY_RIGHTALT, KEY_LEFTMETA, KEY_RIGHTMETA, KEY_F1, KEY_UP, KEY_ESC };
    switch (rnd() % 10) {
    case 0: case 1: case 2: return ri(0, KEY_MAX);
    case 3: return ri(BTN_MISC, KEY_OK + 4);
    case 4: return ri(0, 0xFFFF);
    default: return common[rnd() % COUNT(common)];
    }
}

static void gen(FDev *d)
{
    long t = fake_now - ri(0, 50);
    int n = ri(0, 4);
    for (int k = 0; k < n; k++, t += ri(0, 120)) {
        if (rnd() % 25 == 0) { ev(d, t, ri(0, 5), ri(0, 0x2FF), ri(-3, 3)); continue; }   /* sembarang */
        switch (d->tmpl) {
        case T_KBD: case T_MEDIA: case T_OTHER:
            ev(d, t, EV_KEY, d->tmpl == T_MEDIA ? (rnd() % 2 ? KEY_VOLUMEUP : KEY_MUTE) : some_key(), ri(0, 2)); syn(d, t);
            break;
        case T_COMBO:
            if (rnd() % 2) { ev(d, t, EV_KEY, some_key(), ri(0, 2)); syn(d, t); break; }
            /* fallthrough */
        case T_MOUSE:
            switch (rnd() % 6) {
            case 0: ev(d, t, EV_KEY, (int[]){ BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE }[rnd() % 4], ri(0, 2)); syn(d, t); break;
            case 1: ev(d, t, EV_REL, rnd() % 2 ? REL_WHEEL : REL_HWHEEL, ri(-3, 3)); syn(d, t); break;
            default: {
                int big = rnd() % 10 == 0 ? 400 : 30;
                if (rnd() % 4) ev(d, t, EV_REL, REL_X, ri(-big, big));
                if (rnd() % 4) ev(d, t, EV_REL, REL_Y, ri(-big, big));
                syn(d, t);
            }
            }
            break;
        case T_TABLET: case T_BADABS:
            if (rnd() % 5 == 0) { ev(d, t, EV_KEY, BTN_LEFT, ri(0, 1)); syn(d, t); break; }
            if (rnd() % 4) ev(d, t, EV_ABS, ABS_X, ri(d->minx - 50, d->maxx + 50));
            if (rnd() % 4) ev(d, t, EV_ABS, ABS_Y, ri(d->miny - 50, d->maxy + 50));
            syn(d, t);
            break;
        case T_TOUCH: case T_PAD: {
            int pad = d->tmpl == T_PAD;
            if (!d->down) {
                if (rnd() % 3 == 0 && pad) { ev(d, t, EV_KEY, BTN_LEFT, ri(0, 1)); syn(d, t); break; }
                d->down = 1; d->fingers = pad ? ri(1, 3) : 1;
                d->px = ri(d->minx, d->maxx); d->py = ri(d->miny, d->maxy);
                ev(d, t, EV_KEY, BTN_TOUCH, 1);
                if (pad) ev(d, t, EV_KEY, d->fingers == 1 ? BTN_TOOL_FINGER : d->fingers == 2 ? BTN_TOOL_DOUBLETAP : BTN_TOOL_TRIPLETAP, 1);
                ev(d, t, EV_ABS, ABS_X, d->px); ev(d, t, EV_ABS, ABS_Y, d->py); syn(d, t);
            } else if (rnd() % 3) {                        /* gerak */
                int sp = rnd() % 4 ? 15 : 300;
                d->px += ri(-sp, sp); d->py += ri(-sp, sp);
                if (rnd() % 5) ev(d, t, EV_ABS, ABS_X, d->px);
                if (rnd() % 5) ev(d, t, EV_ABS, ABS_Y, d->py);
                if (pad && rnd() % 10 == 0) ev(d, t, EV_KEY, BTN_LEFT, ri(0, 1));
                if (pad && rnd() % 12 == 0) ev(d, t, EV_KEY, BTN_TOOL_DOUBLETAP, ri(0, 1));
                syn(d, t);
            } else {                                       /* angkat */
                d->down = 0;
                ev(d, t, EV_KEY, BTN_TOUCH, 0);
                if (pad) ev(d, t, EV_KEY, d->fingers == 1 ? BTN_TOOL_FINGER : d->fingers == 2 ? BTN_TOOL_DOUBLETAP : BTN_TOOL_TRIPLETAP, 0);
                syn(d, t);
            }
            break;
        }
        }
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "pakai: difftest SEED [LANGKAH]\n"); return 2; }
    setvbuf(stdout, NULL, _IONBF, 0);
    rs = 0x9E3779B97F4A7C15ull ^ (uint64_t)atoi(argv[1]) * 0x100000001B3ull;
    int rounds = argc > 2 ? atoi(argv[2]) : 300;
    S = ri(1, 2);
    fake_now = 1000000 + ri(0, 100000);
    ndv = ri(1, 10);
    for (int i = 0; i < ndv; i++) {
        FDev *d = &dv[i];
        d->tmpl = i < 3 ? (int[]){ T_KBD, T_MOUSE, T_PAD }[i] : ri(0, T_N - 1);
        if (rnd() % 4 == 0) d->tmpl = ri(0, T_N - 1);
        snprintf(d->name, sizeof d->name, "event%d", ri(0, 30));
        d->minx = ri(-2000, 2000); d->maxx = d->minx + ri(1, 40000);
        d->miny = ri(-2000, 2000); d->maxy = d->miny + ri(1, 40000);
        if (d->tmpl == T_BADABS) d->maxx = d->minx;
        d->appear = rnd() % 3 ? 0 : fake_now + ri(0, 60000);
        d->gone = rnd() % 4 ? 1L << 60 : fake_now + ri(0, 90000);
        printf("perangkat %s %s abs %d..%d %d..%d\n", d->name, TNAME[d->tmpl], d->minx, d->maxx, d->miny, d->maxy);
    }
    int W = ri(320, 3000), H = ri(200, 2000);
    printf("layar %dx%d S=%d\n", W, H, S);
    input_init(W, H);
    Event e[256];
    for (int r = 0; r < rounds; r++) {
        fake_now += rnd() % 4 ? ri(0, 40) : ri(0, 2500);
        for (int i = 0; i < ndv; i++) if (present(&dv[i])) gen(&dv[i]);
        int max = (int[]){ 1, 4, 8, 9, 12, 16, 64, 256 }[rnd() % 8];
        int n = input_read(e, max);
        printf("baca(%d) = %d\n", max, n);
        for (int k = 0; k < n; k++)
            printf("  t%d key %d ch %d mods %d at %d,%d btn %d scroll %d,%d clicks %d rep %d\n", e[k].type, e[k].key, e[k].ch,
                   e[k].mods, e[k].x, e[k].y, e[k].button, e[k].dx, e[k].dy, e[k].clicks, e[k].repeat);
        switch (rnd() % 12) {
        case 0: { int x, y; input_cursor(&x, &y); printf("kursor %d,%d caps %d\n", x, y, input_capslock()); break; }
        case 1: input_warp(ri(0, W - 1), ri(0, H - 1)); break;
        case 2: { int fds[32], m = input_fds(fds, ri(0, 32)); printf("fds"); for (int k = 0; k < m; k++) printf(" %d", fds[k]); printf("\n"); break; }
        case 3: input_rescan(); break;
        }
    }
    input_release();
    return 0;
}
