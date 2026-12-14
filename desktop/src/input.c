/* input.c - keyboard, mouse, tablet & touchpad lewat evdev */
#include "sde.h"
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <time.h>
#include <sys/ioctl.h>

#define MAXDEV 24
#define BITS(n) (((n) + 63) / 64)
#define TEST(bits, b) ((bits[(b) / 64] >> ((b) % 64)) & 1)

enum { D_KBD = 1, D_REL = 2, D_ABS = 4, D_PAD = 8, D_MEDIA = 16 };

typedef struct {
    int fd;
    char path[32];
    int kind;
    int minx, maxx, miny, maxy;
    /* status touchpad */
    int ax, ay, lastx, lasty, has_last, touching, fingers;
    long touch_t0;
    float moved;
    int clicked;
    float scroll_acc;
    int pend_x, pend_y, got_x, got_y;
    int discard_until_syn;
} Dev;

static Dev devs[MAXDEV];
static int ndev;
static int W, H;
static float mx, my;
static int mods, caps;
static long last_scan;

/* --- peta keyboard US --- */
static const char *KEYS_LO[KEY_MAX + 1] = {
    [KEY_1] = "1", [KEY_2] = "2", [KEY_3] = "3", [KEY_4] = "4", [KEY_5] = "5",
    [KEY_6] = "6", [KEY_7] = "7", [KEY_8] = "8", [KEY_9] = "9", [KEY_0] = "0",
    [KEY_MINUS] = "-", [KEY_EQUAL] = "=", [KEY_Q] = "q", [KEY_W] = "w", [KEY_E] = "e",
    [KEY_R] = "r", [KEY_T] = "t", [KEY_Y] = "y", [KEY_U] = "u", [KEY_I] = "i", [KEY_O] = "o",
    [KEY_P] = "p", [KEY_LEFTBRACE] = "[", [KEY_RIGHTBRACE] = "]", [KEY_A] = "a", [KEY_S] = "s",
    [KEY_D] = "d", [KEY_F] = "f", [KEY_G] = "g", [KEY_H] = "h", [KEY_J] = "j", [KEY_K] = "k",
    [KEY_L] = "l", [KEY_SEMICOLON] = ";", [KEY_APOSTROPHE] = "'", [KEY_GRAVE] = "`",
    [KEY_BACKSLASH] = "\\", [KEY_Z] = "z", [KEY_X] = "x", [KEY_C] = "c", [KEY_V] = "v",
    [KEY_B] = "b", [KEY_N] = "n", [KEY_M] = "m", [KEY_COMMA] = ",", [KEY_DOT] = ".",
    [KEY_SLASH] = "/", [KEY_SPACE] = " ", [KEY_KPASTERISK] = "*", [KEY_KPMINUS] = "-",
    [KEY_KPPLUS] = "+", [KEY_KPSLASH] = "/", [KEY_102ND] = "<",
    [KEY_KP0] = "0", [KEY_KP1] = "1", [KEY_KP2] = "2", [KEY_KP3] = "3", [KEY_KP4] = "4",
    [KEY_KP5] = "5", [KEY_KP6] = "6", [KEY_KP7] = "7", [KEY_KP8] = "8", [KEY_KP9] = "9",
    [KEY_KPDOT] = ".",
};
static const char *KEYS_HI[KEY_MAX + 1] = {
    [KEY_1] = "!", [KEY_2] = "@", [KEY_3] = "#", [KEY_4] = "$", [KEY_5] = "%",
    [KEY_6] = "^", [KEY_7] = "&", [KEY_8] = "*", [KEY_9] = "(", [KEY_0] = ")",
    [KEY_MINUS] = "_", [KEY_EQUAL] = "+", [KEY_LEFTBRACE] = "{", [KEY_RIGHTBRACE] = "}",
    [KEY_SEMICOLON] = ":", [KEY_APOSTROPHE] = "\"", [KEY_GRAVE] = "~", [KEY_BACKSLASH] = "|",
    [KEY_COMMA] = "<", [KEY_DOT] = ">", [KEY_SLASH] = "?", [KEY_102ND] = ">",
};

long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void open_dev(const char *path)
{
    for (int i = 0; i < ndev; i++) if (!strcmp(devs[i].path, path)) return;
    if (ndev >= MAXDEV) return;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    unsigned long ev[BITS(EV_MAX + 1)] = { 0 }, key[BITS(KEY_MAX + 1)] = { 0 },
                  rel[BITS(REL_MAX + 1)] = { 0 }, abs_[BITS(ABS_MAX + 1)] = { 0 },
                  prop[BITS(INPUT_PROP_MAX + 1)] = { 0 };
    ioctl(fd, EVIOCGBIT(0, sizeof ev), ev);
    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key), key);
    ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel);
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs_), abs_);
    ioctl(fd, EVIOCGPROP(sizeof prop), prop);
    Dev d = { .fd = fd };
    snprintf(d.path, sizeof d.path, "%s", path);
    if (TEST(ev, EV_KEY) && TEST(key, KEY_A) && TEST(key, KEY_ENTER)) d.kind |= D_KBD;
    /* tombol volume/kecerahan laptop sering datang dari perangkat terpisah
     * (Video Bus, Intel HID, Asus/Dell WMI hotkeys, ...) */
    else if (TEST(ev, EV_KEY) && (TEST(key, KEY_VOLUMEUP) || TEST(key, KEY_MUTE) || TEST(key, KEY_BRIGHTNESSUP)))
        d.kind |= D_MEDIA;
    if (TEST(ev, EV_REL) && TEST(rel, REL_X) && TEST(rel, REL_Y)) d.kind |= D_REL;
    if (TEST(ev, EV_ABS) && TEST(abs_, ABS_X) && TEST(abs_, ABS_Y)) {
        struct input_absinfo ax, ay;
        ioctl(fd, EVIOCGABS(ABS_X), &ax);
        ioctl(fd, EVIOCGABS(ABS_Y), &ay);
        d.minx = ax.minimum; d.maxx = ax.maximum;
        d.miny = ay.minimum; d.maxy = ay.maximum;
        if (d.maxx > d.minx && d.maxy > d.miny) {
            if (TEST(key, BTN_TOOL_FINGER) && !TEST(prop, INPUT_PROP_DIRECT)) d.kind |= D_PAD;
            else d.kind |= D_ABS;
        }
    }
    if (!d.kind) { close(fd); return; }
    ioctl(fd, EVIOCGRAB, 1);       /* input hanya untuk desktop, bukan konsol */
    devs[ndev++] = d;
    fprintf(stderr, "sde: input %s (%s%s%s%s%s)\n", path, d.kind & D_KBD ? "kbd " : "",
            d.kind & D_REL ? "mouse " : "", d.kind & D_ABS ? "tablet " : "", d.kind & D_PAD ? "touchpad" : "",
            d.kind & D_MEDIA ? "media" : "");
}

void input_rescan(void)
{
    DIR *dir = opendir("/dev/input");
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir)))
        if (!strncmp(e->d_name, "event", 5)) {
            char p[64];
            snprintf(p, sizeof p, "/dev/input/%s", e->d_name);
            open_dev(p);
        }
    closedir(dir);
    last_scan = now_ms();
}

void input_init(int w, int h)
{
    W = w; H = h;
    mx = w / 2.f; my = h / 2.f;
    input_rescan();
}

void input_release(void)
{
    for (int i = 0; i < ndev; i++) { ioctl(devs[i].fd, EVIOCGRAB, 0); close(devs[i].fd); }
    ndev = 0;
}

int input_fds(int *fds, int max)
{
    int n = 0;
    for (int i = 0; i < ndev && n < max; i++) fds[n++] = devs[i].fd;
    return n;
}

void input_cursor(int *x, int *y) { *x = (int)mx; *y = (int)my; }
void input_warp(int x, int y) { mx = x; my = y; }

static int push(Event *out, int *n, int max, Event e)
{
    if (*n >= max) return 0;
    e.x = (int)mx; e.y = (int)my;
    if (!e.mods) e.mods = mods;
    out[(*n)++] = e;
    return 1;
}

static void key_event(Event *out, int *n, int max, int code, int value)
{
    int bit = 0;
    switch (code) {
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: bit = MOD_SHIFT; break;
    case KEY_LEFTCTRL: case KEY_RIGHTCTRL: bit = MOD_CTRL; break;
    case KEY_LEFTALT: case KEY_RIGHTALT: bit = MOD_ALT; break;
    case KEY_LEFTMETA: case KEY_RIGHTMETA: bit = MOD_SUPER; break;
    }
    if (bit) {
        if (value) mods |= bit; else mods &= ~bit;
        Event e = { .type = value ? E_KEY : E_KEYUP, .key = code, .mods = mods ? mods : 0, .repeat = value == 2 };
        push(out, n, max, e);
        return;
    }
    if (code == BTN_LEFT || code == BTN_RIGHT || code == BTN_MIDDLE) {
        if (value == 2) return;
        Event e = { .type = value ? E_DOWN : E_UP,
                    .button = code == BTN_LEFT ? 1 : code == BTN_RIGHT ? 3 : 2 };
        push(out, n, max, e);
        return;
    }
    if (code == KEY_CAPSLOCK && value == 1) caps = !caps;  /* tetap diteruskan (untuk aplikasi Wayland) */
    if (code >= BTN_MISC && code < KEY_OK) return;      /* tombol mouse/joystick lain */
    Event e = { .type = value ? E_KEY : E_KEYUP, .key = code, .mods = mods, .repeat = value == 2 };
    if (value && code <= KEY_MAX) {
        const char *lo = KEYS_LO[code], *hi = KEYS_HI[code];
        if (lo) {
            int shift = (mods & MOD_SHIFT) != 0;
            char c = lo[0];
            if (c >= 'a' && c <= 'z') { if (shift ^ caps) c -= 32; }
            else if (shift && hi) c = hi[0];
            e.ch = (unsigned char)c;
        } else if (code == KEY_ENTER || code == KEY_KPENTER) e.ch = '\n';
        else if (code == KEY_TAB) e.ch = '\t';
    }
    push(out, n, max, e);
}

static void pad_syn(Dev *d, Event *out, int *n, int max, long t)
{
    float scale = 1.7f * W / (float)(d->maxx - d->minx);
    if (d->got_x || d->got_y) {
        if (d->touching && d->has_last) {
            float dx = (d->ax - d->lastx) * scale, dy = (d->ay - d->lasty) * scale;
            d->moved += fabsf(dx) + fabsf(dy);
            if (d->fingers >= 2) {
                d->scroll_acc += dy;
                while (fabsf(d->scroll_acc) >= SC(24)) {
                    int dir = d->scroll_acc > 0 ? -1 : 1;
                    d->scroll_acc += dir * SC(24);
                    push(out, n, max, (Event){ .type = E_SCROLL, .dy = dir });
                }
            } else if (d->fingers == 1) {
                float sp = sqrtf(dx * dx + dy * dy);
                float acc = sp > 6 ? 1.6f : sp > 2 ? 1.2f : 1.f;
                mx = CLAMP(mx + dx * acc, 0, W - 1);
                my = CLAMP(my + dy * acc, 0, H - 1);
                push(out, n, max, (Event){ .type = E_MOTION });
            }
        }
        d->lastx = d->ax; d->lasty = d->ay;
        d->has_last = d->touching;
        d->got_x = d->got_y = 0;
    }
    (void)t;
}

int input_read(Event *out, int max)
{
    int n = 0;
    if (now_ms() - last_scan > 2000) input_rescan();
    for (int i = 0; i < ndev; i++) {
        Dev *d = &devs[i];
        struct input_event ev[64];
        for (;;) {
            ssize_t r = read(d->fd, ev, sizeof ev);
            if (r < 0) {
                if (errno == ENODEV || errno == EBADF) {          /* dicabut */
                    close(d->fd);
                    devs[i] = devs[--ndev];
                    i--;
                }
                break;
            }
            int cnt = r / sizeof(struct input_event);
            int rx = 0, ry = 0, moved = 0;
            for (int k = 0; k < cnt; k++) {
                struct input_event *e = &ev[k];
                long t = e->input_event_sec * 1000L + e->input_event_usec / 1000;
                /* sesudah SYN_DROPPED: buang sisa laporan parsial sampai SYN_REPORT berikutnya */
                if (d->discard_until_syn) {
                    if (e->type == EV_SYN && e->code == SYN_REPORT) d->discard_until_syn = 0;
                    continue;
                }
                if (e->type == EV_KEY) {
                    if (d->kind & D_PAD) {
                        switch (e->code) {
                        case BTN_TOUCH:
                            if (e->value) {
                                d->touching = 1; d->has_last = 0; d->touch_t0 = t;
                                d->moved = 0; d->clicked = 0; d->scroll_acc = 0;
                                if (!d->fingers) d->fingers = 1;
                            } else {
                                d->touching = 0;
                                long dt = t - d->touch_t0;
                                if (dt < 180 && d->moved < SC(8) && !d->clicked) {   /* tap = klik */
                                    int b = d->fingers >= 2 ? 3 : 1;
                                    push(out, &n, max, (Event){ .type = E_DOWN, .button = b });
                                    push(out, &n, max, (Event){ .type = E_UP, .button = b });
                                }
                            }
                            continue;
                        case BTN_TOOL_FINGER: if (e->value) d->fingers = 1; continue;
                        case BTN_TOOL_DOUBLETAP: if (e->value) d->fingers = 2; else if (d->fingers == 2) d->fingers = 1; continue;
                        case BTN_TOOL_TRIPLETAP: if (e->value) d->fingers = 3; continue;
                        case BTN_LEFT: case BTN_RIGHT: case BTN_MIDDLE:
                            d->clicked = 1;
                            break;
                        }
                    }
                    if (e->code >= BTN_DIGI && e->code < BTN_WHEEL && e->code != BTN_TOUCH) continue;
                    if (e->code == BTN_TOUCH && (d->kind & D_ABS)) {      /* layar sentuh */
                        key_event(out, &n, max, BTN_LEFT, e->value);
                        continue;
                    }
                    key_event(out, &n, max, e->code, e->value);
                } else if (e->type == EV_REL) {
                    if (e->code == REL_X) { rx += e->value; moved = 1; }
                    else if (e->code == REL_Y) { ry += e->value; moved = 1; }
                    else if (e->code == REL_WHEEL) push(out, &n, max, (Event){ .type = E_SCROLL, .dy = e->value });
                    else if (e->code == REL_HWHEEL) push(out, &n, max, (Event){ .type = E_SCROLL, .dx = e->value });
                } else if (e->type == EV_ABS) {
                    if (d->kind & D_PAD) {
                        if (e->code == ABS_X) { d->ax = e->value; d->got_x = 1; }
                        else if (e->code == ABS_Y) { d->ay = e->value; d->got_y = 1; }
                    } else if (d->kind & D_ABS) {
                        if (e->code == ABS_X) { mx = (float)(e->value - d->minx) * (W - 1) / (d->maxx - d->minx); moved = 2; }
                        else if (e->code == ABS_Y) { my = (float)(e->value - d->miny) * (H - 1) / (d->maxy - d->miny); moved = 2; }
                    }
                } else if (e->type == EV_SYN && e->code == SYN_DROPPED) {
                    /* kernel membuang event di tengah laporan: status parsial tidak bisa
                     * dipercaya, nulikan dan buang sampai SYN_REPORT. Status tombol tidak
                     * ditanyakan ulang (EVIOCGKEY) — pekerjaan masa depan bila perlu. */
                    rx = ry = moved = 0;
                    d->touching = d->fingers = d->has_last = d->got_x = d->got_y = 0;
                    d->scroll_acc = 0;
                    d->discard_until_syn = 1;
                } else if (e->type == EV_SYN && e->code == SYN_REPORT) {
                    if (d->kind & D_PAD) pad_syn(d, out, &n, max, t);
                    if (moved) {
                        if (moved == 1) {
                            float sp = sqrtf((float)(rx * rx + ry * ry));
                            float acc = sp > 12 ? 2.0f : sp > 5 ? 1.5f : 1.f;
                            mx = CLAMP(mx + rx * acc * S, 0, W - 1);
                            my = CLAMP(my + ry * acc * S, 0, H - 1);
                        }
                        push(out, &n, max, (Event){ .type = E_MOTION });
                        rx = ry = moved = 0;
                    }
                }
            }
            if (moved) {
                mx = CLAMP(mx + rx * S, 0, W - 1);
                my = CLAMP(my + ry * S, 0, H - 1);
                push(out, &n, max, (Event){ .type = E_MOTION });
            }
            if (n >= max - 8) return n;
        }
    }
    return n;
}

int input_capslock(void) { return caps; }
