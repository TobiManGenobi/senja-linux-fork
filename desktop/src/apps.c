/* apps.c - ikon, wallpaper, Monitor Aktivitas, Pengaturan, Tentang */
#include "sde.h"
#include <math.h>
#include <dirent.h>
#include <signal.h>
#include <unistd.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/statvfs.h>

/* ================================================================ ikon */
static void glyph_center(Surface *s, int font, int size, float cx, float cy, const char *t, u32 c)
{
    int w = text_width(font, size, t);
    int a = font_ascent(font, size), d = font_descent(font, size);
    text_draw(s, font, size, (int)(cx - w / 2.f), (int)(cy + (a - d) / 2.f), t, c);
}

void draw_logo(Surface *s, float cx, float cy, float r, u32 c)
{
    /* matahari terbenam: setengah lingkaran + dua garis pantulan */
    Rect old = gfx_get_clip();
    int small = r < 14;
    float hy = cy + r * (small ? 0.35f : 0.25f);
    gfx_clip(rect_isect(old, (Rect){ (int)(cx - r - 2), (int)(cy - r - 2), (int)(2 * r + 4), (int)(hy - (cy - r - 2)) }));
    fill_circle(s, cx, hy, r * (small ? 0.95f : 0.82f), c);
    gfx_clip(old);
    draw_line(s, cx - r, hy + r * 0.32f, cx + r, hy + r * 0.32f, MAX(r * 0.2f, 1.4f), c);
    if (!small) draw_line(s, cx - r * 0.55f, hy + r * 0.7f, cx + r * 0.55f, hy + r * 0.7f, MAX(r * 0.2f, 1.2f), c);
}

void draw_icon(Surface *s, int id, int x, int y, int size)
{
    float z = size, r = z * 0.225f;
    draw_shadow(s, x, y + (int)(z * 0.03f), size, size, (int)r, MAX((int)(z * 0.09f), 2), 70);
    u32 top = 0, bot = 0;
    switch (id) {
    case IC_FILES: top = HEX(0x7CCBFF); bot = HEX(0x1F7FE0); break;
    case IC_TERMINAL: top = HEX(0x4B4B57); bot = HEX(0x1B1B21); break;
    case IC_CODE: top = HEX(0xA07BFF); bot = HEX(0x4338CA); break;
    case IC_MONITOR: top = HEX(0x34343C); bot = HEX(0x111115); break;
    case IC_SETTINGS: top = HEX(0xD1D1D6); bot = HEX(0x8A8A90); break;
    case IC_SEARCH: top = HEX(0xFFB86B); bot = HEX(0xF2557A); break;
    case IC_APPS: top = HEX(0x6B7280); bot = HEX(0x2B303B); break;
    default: top = HEX(0xFF9A5C); bot = HEX(0x6A2C70); break;
    }
    fill_rrect_vgrad(s, x, y, size, size, (int)r, top, bot);
    fill_rrect_vgrad(s, x, y, size, size / 2, (int)r, ARGB(40, 255, 255, 255), ARGB(0, 255, 255, 255));
    stroke_rrect(s, x, y, size, size, (int)r, ARGB(50, 0, 0, 0));
    float cx = x + z / 2, cy = y + z / 2;
    switch (id) {
    case IC_FILES: {
        u32 w1 = ARGB(235, 255, 255, 255);
        fill_rrect(s, x + (int)(z * .17f), y + (int)(z * .27f), (int)(z * .3f), (int)(z * .16f), (int)(z * .04f), ARGB(200, 230, 243, 255));
        fill_rrect_vgrad(s, x + (int)(z * .17f), y + (int)(z * .34f), (int)(z * .66f), (int)(z * .44f), (int)(z * .06f), w1, ARGB(235, 214, 234, 252));
        fill_rect(s, x + (int)(z * .17f), y + (int)(z * .40f), (int)(z * .66f), MAX((int)(z * .02f), 1), ARGB(60, 30, 110, 220));
        break;
    }
    case IC_TERMINAL:
        fill_rect(s, x + (int)(z * .12f), y + (int)(z * .2f), (int)(z * .76f), MAX(1, (int)(z * .015f)), ARGB(40, 255, 255, 255));
        text_draw(s, FONT_MONO_BOLD, (int)(z * .34f), x + (int)(z * .18f), y + (int)(z * .58f), ">_", HEX(0x7CF29A));
        break;
    case IC_CODE:
        glyph_center(s, FONT_MONO_BOLD, (int)(z * .40f), cx, cy, "{}", HEX(0xFFFFFF));
        break;
    case IC_MONITOR: {
        for (int i = 1; i < 4; i++) fill_rect(s, x + (int)(z * .14f), y + (int)(z * (.25f + i * .14f)), (int)(z * .72f), 1, ARGB(30, 255, 255, 255));
        static const float pts[] = { .74f, .62f, .68f, .40f, .52f, .30f, .58f, .36f };
        float px = x + z * .14f, py = y + z * pts[0];
        for (int i = 1; i < 8; i++) {
            float nx = x + z * (.14f + i * .72f / 7), ny = y + z * pts[i];
            draw_line(s, px, py, nx, ny, MAX(z * .045f, 1.5f), HEX(0x34D399));
            px = nx; py = ny;
        }
        break;
    }
    case IC_SETTINGS: {
        u32 g = HEX(0x3A3A3E);
        for (int i = 0; i < 8; i++) {
            float a = i * (float)M_PI / 4;
            draw_line(s, cx + cosf(a) * z * .18f, cy + sinf(a) * z * .18f, cx + cosf(a) * z * .32f, cy + sinf(a) * z * .32f, z * .11f, g);
        }
        fill_circle(s, cx, cy, z * .25f, g);
        fill_circle(s, cx, cy, z * .11f, HEX(0xB4B4B9));
        break;
    }
    case IC_APPS: {                 /* kisi 3x3 ubin aplikasi */
        static const u32 c[9] = { 0xFF6B6B, 0xFFB84D, 0xFFE14D, 0x5AD27A, 0x4DB8FF, 0x7C6BFF,
                                  0xC86BFF, 0xFF6BB5, 0xE8E8EE };
        float t = z * .17f, g = z * .075f, o = (z - 3 * t - 2 * g) / 2;
        for (int i = 0; i < 9; i++)
            fill_rrect(s, x + (int)(o + (i % 3) * (t + g)), y + (int)(o + (i / 3) * (t + g)), (int)t, (int)t,
                       MAX((int)(t * .3f), 1), HEX(c[i]));
        break;
    }
    case IC_SEARCH:
        stroke_circle(s, x + z * .44f, y + z * .44f, z * .17f, z * .075f, HEX(0xFFFFFF));
        draw_line(s, x + z * .57f, y + z * .57f, x + z * .73f, y + z * .73f, z * .095f, HEX(0xFFFFFF));
        break;
    default:
        draw_logo(s, cx, cy - z * .04f, z * .32f, HEX(0xFFFFFF));
        break;
    }
}

void draw_file_icon(Surface *s, int x, int y, int size, int is_dir, const char *name)
{
    float z = size;
    if (is_dir) {
        fill_rrect(s, x, y + (int)(z * .08f), (int)(z * .45f), (int)(z * .25f), MAX((int)(z * .08f), 1), HEX(0x5BA8F5));
        fill_rrect_vgrad(s, x, y + (int)(z * .2f), size, (int)(z * .7f), MAX((int)(z * .1f), 1), HEX(0x8CC8FF), HEX(0x4A9BF0));
        return;
    }
    const char *dot = strrchr(name, '.');
    u32 badge = 0;
    if (dot) {
        dot++;
        if (!strcasecmp(dot, "c") || !strcasecmp(dot, "h")) badge = HEX(0x3B82F6);
        else if (!strcasecmp(dot, "py")) badge = HEX(0xEAB308);
        else if (!strcasecmp(dot, "lua")) badge = HEX(0x6366F1);
        else if (!strcasecmp(dot, "sh")) badge = HEX(0x22C55E);
        else if (!strcasecmp(dot, "js") || !strcasecmp(dot, "ts") || !strcasecmp(dot, "json")) badge = HEX(0xF59E0B);
        else if (!strcasecmp(dot, "md") || !strcasecmp(dot, "txt")) badge = HEX(0x94A3B8);
        else if (!strcasecmp(dot, "go") || !strcasecmp(dot, "rs")) badge = HEX(0x06B6D4);
    }
    int pw = (int)(z * .76f), px = x + (size - pw) / 2;
    fill_rrect(s, px, y, pw, size, MAX((int)(z * .1f), 1), HEX(0xFFFFFF));
    stroke_rrect(s, px, y, pw, size, MAX((int)(z * .1f), 1), ARGB(70, 0, 0, 0));
    if (badge) fill_rrect(s, px + (int)(z * .1f), y + (int)(z * .58f), pw - (int)(z * .2f), (int)(z * .28f), MAX((int)(z * .06f), 1), badge);
    else for (int i = 0; i < 3; i++) fill_rect(s, px + (int)(z * .16f), y + (int)(z * (.3f + i * .18f)), pw - (int)(z * .32f), MAX(1, (int)(z * .06f)), ARGB(60, 0, 0, 0));
}

/* ================================================================ wallpaper */
const char *WALLPAPER_NAMES[] = { "Senja", "Laut", "Hutan", "Malam" };

typedef struct { float t; u32 c; } Stop;

static u32 grad(const Stop *st, int n, float t)
{
    if (t <= st[0].t) return st[0].c;
    for (int i = 1; i < n; i++)
        if (t <= st[i].t) return mix(st[i - 1].c, st[i].c, (t - st[i - 1].t) / (st[i].t - st[i - 1].t));
    return st[n - 1].c;
}

static unsigned rnd_state = 12345;
static unsigned rnd(void) { rnd_state = rnd_state * 1103515245u + 12345u; return rnd_state >> 8; }

void render_wallpaper(Surface *s, int idx)
{
    int W = s->w, H = s->h;
    static const Stop sky[4][6] = {
        { { 0, HEX(0x1A1446) }, { .35f, HEX(0x4B2A6E) }, { .58f, HEX(0xB2416F) }, { .72f, HEX(0xF07A5E) }, { .8f, HEX(0xFBB370) }, { 1, HEX(0xFBB370) } },
        { { 0, HEX(0x081A33) }, { .4f, HEX(0x15457E) }, { .7f, HEX(0x2E8BC0) }, { .82f, HEX(0x7FD3E6) }, { 1, HEX(0x7FD3E6) }, { 1, HEX(0x7FD3E6) } },
        { { 0, HEX(0x0D1F22) }, { .45f, HEX(0x1F4D4F) }, { .7f, HEX(0x5C8F6B) }, { .8f, HEX(0xC9D8A0) }, { 1, HEX(0xC9D8A0) }, { 1, HEX(0xC9D8A0) } },
        { { 0, HEX(0x03040C) }, { .5f, HEX(0x0E1433) }, { .8f, HEX(0x283066) }, { 1, HEX(0x3A3F7A) }, { 1, HEX(0x3A3F7A) }, { 1, HEX(0x3A3F7A) } },
    };
    static const u32 layers[4][3] = {
        { HEX(0x5A2A5E), HEX(0x3A1A48), HEX(0x200F30) },
        { HEX(0x1C5E96), HEX(0x12406F), HEX(0x0A2547) },
        { HEX(0x2F5F45), HEX(0x1E4532), HEX(0x112A20) },
        { HEX(0x1B2050), HEX(0x12163A), HEX(0x0A0C24) },
    };
    idx = CLAMP(idx, 0, 3);
    float sunx = W * .68f, suny = H * .74f, sunr = H * .075f;
    if (idx == 3) { sunx = W * .78f; suny = H * .2f; sunr = H * .05f; }
    float horizon = idx == 3 ? .80f : .76f;
    float *wy[3];
    for (int l = 0; l < 3; l++) {
        wy[l] = malloc(sizeof(float) * W);
        float base = horizon + l * .075f, amp = .018f + l * .012f;
        float f1 = 2.2f + l * 1.3f, f2 = 5.1f + l * 2.0f, p1 = 1.3f * l + idx, p2 = 2.7f * l;
        for (int x = 0; x < W; x++) {
            float u = (float)x / W;
            wy[l][x] = H * (base + amp * sinf(u * f1 * 3.14159f + p1) + amp * .45f * sinf(u * f2 * 3.14159f + p2));
        }
    }
    rnd_state = 777 + idx;
    for (int y = 0; y < H; y++) {
        u32 *row = &s->px[y * s->stride];
        u32 base = grad(sky[idx], 6, (float)y / H);
        for (int x = 0; x < W; x++) {
            u32 c = base;
            float dx = x - sunx, dy = y - suny, d = sqrtf(dx * dx + dy * dy);
            if (idx != 2) {
                float glow = expf(-d / (H * (idx == 3 ? .05f : .16f)));
                u32 gc = idx == 0 ? HEX(0xFFD08A) : idx == 1 ? HEX(0xE6F7FF) : HEX(0xDDE3FF);
                c = blend(c, gc, (int)(glow * (idx == 3 ? 90 : 150)));
                if (d < sunr + 1) c = blend(c, idx == 0 ? HEX(0xFFE3A8) : HEX(0xF4F6FF), (int)(255 * CLAMP(sunr - d + .5f, 0.f, 1.f)));
            }
            for (int l = 0; l < 3; l++) {
                float e = y + .5f - wy[l][x];
                if (e > -1) {
                    u32 lc = layers[idx][l];
                    float t = CLAMP((y - wy[l][x]) / (H * .25f), 0.f, 1.f);
                    lc = mix(lc, HEX(0x000000), t * .35f);
                    c = blend(c, lc, (int)(255 * CLAMP(e + .5f, 0.f, 1.f)));
                }
            }
            /* dithering halus agar gradasi tidak "berpita" */
            int n = (int)(rnd() % 3) - 1;
            int R = CLAMP((int)((c >> 16) & 255) + n, 0, 255), G = CLAMP((int)((c >> 8) & 255) + n, 0, 255), B = CLAMP((int)(c & 255) + n, 0, 255);
            row[x] = RGB(R, G, B);
        }
    }
    /* bintang */
    if (idx == 0 || idx == 3) {
        int stars = idx == 3 ? W * H / 3500 : W * H / 16000;
        Rect old = gfx_get_clip();
        gfx_noclip(s);
        for (int i = 0; i < stars; i++) {
            int x = rnd() % W, y = rnd() % (int)(H * (idx == 3 ? .7f : .35f));
            int a = 60 + rnd() % (idx == 3 ? 180 : 110);
            float rr = (rnd() % 10) < 8 ? .7f : 1.2f;
            fill_circle(s, x + .5f, y + .5f, rr * S, ARGB(a, 255, 255, 255));
        }
        gfx_clip(old);
    }
    for (int l = 0; l < 3; l++) free(wy[l]);
}

/* ================================================================ Monitor Aktivitas */
typedef struct { int pid; char name[32]; char st; unsigned long long ticks; long rss; float cpu; } Proc;
typedef struct { int pid; unsigned long long ticks; } Prev;

typedef struct {
    unsigned long long ptotal, pidle;
    float hist[90];
    int nh;
    long mem_total, mem_avail;
    Proc *p;
    int np;
    Prev *prev;
    int nprev;
    int sel_pid, scroll;
    double uptime;
    int ncpu;
    float cpu_now;
} Mon;

static int proc_cmp(const void *a, const void *b)
{
    const Proc *x = a, *y = b;
    if (x->cpu != y->cpu) return x->cpu < y->cpu ? 1 : -1;
    return (y->rss > x->rss) - (y->rss < x->rss);
}

static void mon_sample(Mon *m)
{
    FILE *f = fopen("/proc/stat", "r");
    unsigned long long dt = 1;
    if (f) {
        unsigned long long v[10] = { 0 };
        if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) >= 4) {
            unsigned long long total = 0, idle = v[3] + v[4];
            for (int i = 0; i < 8; i++) total += v[i];
            if (m->ptotal) {
                dt = MAX(total - m->ptotal, 1ULL);
                float u = 100.f * (1.f - (float)(idle - m->pidle) / dt);
                m->cpu_now = CLAMP(u, 0.f, 100.f);
                if (m->nh == COUNT(m->hist)) { memmove(m->hist, m->hist + 1, sizeof(float) * (m->nh - 1)); m->nh--; }
                m->hist[m->nh++] = m->cpu_now;
            }
            m->ptotal = total;
            m->pidle = idle;
        }
        char line[256];
        m->ncpu = 0;
        while (fgets(line, sizeof line, f)) if (!strncmp(line, "cpu", 3) && line[3] >= '0' && line[3] <= '9') m->ncpu++;
        fclose(f);
    }
    f = fopen("/proc/meminfo", "r");
    if (f) {
        char k[64];
        long v;
        while (fscanf(f, "%63s %ld kB\n", k, &v) == 2) {
            if (!strcmp(k, "MemTotal:")) m->mem_total = v;
            else if (!strcmp(k, "MemAvailable:")) m->mem_avail = v;
        }
        fclose(f);
    }
    f = fopen("/proc/uptime", "r");
    if (f) { if (fscanf(f, "%lf", &m->uptime) != 1) m->uptime = 0; fclose(f); }

    DIR *d = opendir("/proc");
    if (!d) return;
    Proc *np = NULL;
    int n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        int pid = atoi(e->d_name);
        if (pid <= 0) continue;
        char p[64], buf[512];
        snprintf(p, sizeof p, "/proc/%d/stat", pid);
        FILE *g = fopen(p, "r");
        if (!g) continue;
        size_t r = fread(buf, 1, sizeof buf - 1, g);
        fclose(g);
        buf[r] = 0;
        char *lp = strchr(buf, '('), *rp = strrchr(buf, ')');
        if (!lp || !rp) continue;
        Proc pr = { .pid = pid };
        snprintf(pr.name, sizeof pr.name, "%.*s", (int)MIN(rp - lp - 1, 31), lp + 1);
        unsigned long long ut = 0, stt = 0;
        long rss = 0;
        sscanf(rp + 2, "%c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %*d %*d %*u %*u %ld", &pr.st, &ut, &stt, &rss);
        pr.ticks = ut + stt;
        pr.rss = rss * (sysconf(_SC_PAGESIZE) / 1024);
        for (int i = 0; i < m->nprev; i++)
            if (m->prev[i].pid == pid) { pr.cpu = 100.f * (pr.ticks - m->prev[i].ticks) / (float)dt * MAX(m->ncpu, 1); break; }
        if (n == cap) { cap = cap ? cap * 2 : 128; Proc *q = realloc(np, sizeof(Proc) * cap); if (!q) break; np = q; }
        np[n++] = pr;
    }
    closedir(d);
    qsort(np, n, sizeof(Proc), proc_cmp);
    free(m->p);
    m->p = np;
    m->np = n;
    free(m->prev);
    m->prev = malloc(sizeof(Prev) * MAX(n, 1));
    for (int i = 0; i < n; i++) m->prev[i] = (Prev){ np[i].pid, np[i].ticks };
    m->nprev = n;
}

#define MON_TOP SC(150)
#define MON_ROW SC(24)

static void mon_draw(Window *w)
{
    Mon *m = w->data;
    Surface *s = &w->surf;
    fill_rect(s, 0, 0, s->w, s->h, T.bg);
    /* kartu CPU */
    int cw = (s->w - SC(48)) * 3 / 5, chh = SC(118);
    Rect c1 = { SC(16), SC(16), cw, chh };
    fill_rrect(s, c1.x, c1.y, c1.w, c1.h, SC(10), T.bg2);
    char b[128];
    snprintf(b, sizeof b, "CPU  %.0f%%", m->cpu_now);
    text_draw_mid(s, FONT_UI_BOLD, SC(13), c1.x + SC(12), c1.y + SC(4), SC(24), b, T.text);
    snprintf(b, sizeof b, "%d inti", MAX(m->ncpu, 1));
    int bw = text_width(FONT_UI, SC(12), b);
    text_draw_mid(s, FONT_UI, SC(12), c1.x + c1.w - bw - SC(12), c1.y + SC(4), SC(24), b, T.text2);
    Rect g = { c1.x + SC(12), c1.y + SC(32), c1.w - SC(24), c1.h - SC(44) };
    for (int i = 0; i <= 4; i++) fill_rect(s, g.x, g.y + g.h * i / 4, g.w, 1, T.sep);
    int N = COUNT(m->hist);
    for (int i = 0; i < m->nh; i++) {
        int x0 = g.x + g.w * (N - m->nh + i) / N, x1 = g.x + g.w * (N - m->nh + i + 1) / N;
        int hh = (int)(g.h * m->hist[i] / 100.f);
        fill_vgrad(s, x0, g.y + g.h - hh, MAX(x1 - x0, 1), hh, ALPHA(T.accent, 200), ALPHA(T.accent, 60));
        fill_rect(s, x0, g.y + g.h - hh, MAX(x1 - x0, 1), MAX(S, 1) + 1, T.accent);
    }
    /* kartu memori */
    Rect c2 = { c1.x + c1.w + SC(16), SC(16), s->w - c1.w - SC(48), chh };
    fill_rrect(s, c2.x, c2.y, c2.w, c2.h, SC(10), T.bg2);
    text_draw_mid(s, FONT_UI_BOLD, SC(13), c2.x + SC(12), c2.y + SC(4), SC(24), "Memori", T.text);
    long used = m->mem_total - m->mem_avail;
    snprintf(b, sizeof b, "%.0f MB dari %.0f MB", used / 1024.0, m->mem_total / 1024.0);
    text_draw_mid(s, FONT_UI, SC(12), c2.x + SC(12), c2.y + SC(32), SC(20), b, T.text2);
    Rect bar = { c2.x + SC(12), c2.y + SC(58), c2.w - SC(24), SC(12) };
    fill_rrect(s, bar.x, bar.y, bar.w, bar.h, SC(6), T.sep);
    if (m->mem_total) fill_rrect(s, bar.x, bar.y, MAX(bar.w * used / m->mem_total, SC(12)), bar.h, SC(6), HEX(0x34C759));
    int up = (int)m->uptime;
    snprintf(b, sizeof b, "Menyala %d j %02d m  \xC2\xB7  %d proses", up / 3600, up / 60 % 60, m->np);
    text_draw_fit(s, FONT_UI, SC(12), c2.x + SC(12), c2.y + SC(82), SC(20), c2.w - SC(24), b, T.text2);

    /* tabel proses */
    int y = MON_TOP;
    int xc[4] = { SC(20), s->w - SC(250), s->w - SC(170), s->w - SC(90) };
    static const char *hd[4] = { "Nama Proses", "PID", "% CPU", "Memori" };
    for (int i = 0; i < 4; i++) text_draw_mid(s, FONT_UI_BOLD, SC(12), xc[i], y, SC(24), hd[i], T.text2);
    fill_rect(s, 0, y + SC(24) - 1, s->w, 1, T.sep);
    y += SC(24);
    int rows = (s->h - y) / MON_ROW;
    for (int r = 0; r < rows; r++) {
        int i = m->scroll + r;
        if (i >= m->np) break;
        Proc *p = &m->p[i];
        int ry = y + r * MON_ROW;
        int sel = p->pid == m->sel_pid;
        if (sel) fill_rrect(s, SC(6), ry, s->w - SC(12), MON_ROW, SC(5), T.accent);
        else if (i % 2) fill_rect(s, 0, ry, s->w, MON_ROW, T.dark ? ARGB(10, 255, 255, 255) : ARGB(9, 0, 0, 0));
        u32 tc = sel ? T.sel_text : T.text;
        text_draw_fit(s, FONT_UI, SC(13), xc[0], ry, MON_ROW, xc[1] - xc[0] - SC(10), p->name, tc);
        snprintf(b, sizeof b, "%d", p->pid);
        text_draw_mid(s, FONT_UI, SC(12), xc[1], ry, MON_ROW, b, tc);
        snprintf(b, sizeof b, "%.1f", p->cpu);
        text_draw_mid(s, FONT_UI, SC(12), xc[2], ry, MON_ROW, b, tc);
        if (p->rss >= 1024) snprintf(b, sizeof b, "%.1f MB", p->rss / 1024.0);
        else snprintf(b, sizeof b, "%ld KB", p->rss);
        text_draw_mid(s, FONT_UI, SC(12), xc[3], ry, MON_ROW, b, tc);
    }
}

static void mon_tick(Window *w) { mon_sample(w->data); wm_window_dirty(w); }

static void mon_action(Window *w, int act)
{
    Mon *m = w->data;
    if (m->sel_pid > 1 && (act == 1001 || act == 1002)) kill(m->sel_pid, act == 1001 ? SIGTERM : SIGKILL);
    mon_sample(m);
    wm_window_dirty(w);
}

static void mon_key(Window *w, Event *e)
{
    Mon *m = w->data;
    int idx = -1;
    for (int i = 0; i < m->np; i++) if (m->p[i].pid == m->sel_pid) idx = i;
    if (e->key == KEY_DOWN) idx = MIN(idx + 1, m->np - 1);
    else if (e->key == KEY_UP) idx = MAX(idx - 1, 0);
    else if (e->key == KEY_DELETE) { mon_action(w, 1001); return; }
    else if (is_cmd(e) && e->key == KEY_W) { wm_close(w, 0); return; }
    else return;
    if (idx >= 0 && idx < m->np) m->sel_pid = m->p[idx].pid;
    int rows = (w->surf.h - MON_TOP - SC(24)) / MON_ROW;
    if (idx >= 0 && idx < m->scroll) m->scroll = idx;
    if (idx >= 0 && idx >= m->scroll + rows) m->scroll = idx - rows + 1;
    wm_window_dirty(w);
}

static void mon_mouse(Window *w, Event *e, int x, int y)
{
    Mon *m = w->data;
    (void)x;
    if (e->type == E_SCROLL) { m->scroll = CLAMP(m->scroll - e->dy * 3, 0, MAX(m->np - 5, 0)); wm_window_dirty(w); return; }
    if (e->type != E_DOWN) return;
    int i = m->scroll + (y - MON_TOP - SC(24)) / MON_ROW;
    if (y > MON_TOP + SC(24) && i < m->np) { m->sel_pid = m->p[i].pid; wm_window_dirty(w); }
}

static int mon_menus(Window *w, Menu *m, int max)
{
    (void)w;
    if (max < 1) return 0;
    m[0] = (Menu){ "Proses", { { "Hentikan Proses", "Delete", 1001, 0 }, { "Paksa Hentikan", NULL, 1002, 0 } }, 2 };
    return 1;
}

static void mon_destroy(Window *w) { Mon *m = w->data; free(m->p); free(m->prev); free(m); }

const AppClass APP_MONITOR = {
    .name = "Monitor Aktivitas", .icon = IC_MONITOR,
    .draw = mon_draw, .key = mon_key, .mouse = mon_mouse, .tick = mon_tick,
    .menus = mon_menus, .action = mon_action, .destroy = mon_destroy,
};

Window *monitor_open(void)
{
    Mon *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    Window *w = wm_open(&APP_MONITOR, SC(640), SC(520));
    if (!w) { free(m); return NULL; }
    w->data = m;
    mon_sample(m);
    wm_focus(w);
    return w;
}

/* ================================================================ Pengaturan */
typedef struct { Rect r; int id, val; } Ctl;
typedef struct {
    Ctl c[64]; int n; Surface thumbs[WALLPAPER_COUNT]; int scroll;
    double disp[16]; int disp_init[16], disp_slot[16];   /* displayed value by control id: switch 0..1, segmented index */
    double wall_disp[WALLPAPER_COUNT];                   /* wallpaper ring fraction per item */
    int wall_init[WALLPAPER_COUNT], wall_slot[WALLPAPER_COUNT];
} Set;

enum { S_DARK = 1, S_WALL, S_MAG, S_DOCK, S_CLOCK, S_TZ, S_WMODE, S_WCOL };

static void ctl_add(Set *st, Rect r, int id, int val) { if (st->n < 64) st->c[st->n++] = (Ctl){ r, id, val }; }
/* Registry-backed displayed value: seeded to logical on first sight, snapped
 * instantly when animations are off, otherwise mirrors senja_anim_get(). */
static double widget_disp(Window *w, int sub, double logical, double *disp, int *inited, int *slot)
{
    if (senja_anim_off()) { *disp = logical; *inited = 1; return logical; }
    if (!*inited) {
        *inited = 1;
        *slot = senja_anim_reg(AM_WIDGET, w->id, sub, w);
        *disp = logical;
        if (*slot >= 0) senja_anim_set_display(*slot, 0, logical);
        return logical;
    }
    if (*slot < 0) { *disp = logical; return logical; }   /* registry full: settle instantly */
    if (senja_anim_settled(*slot)) { *disp = logical; return logical; }
    *disp = senja_anim_get(*slot, 0);
    if (fabs(*disp - logical) <= 0.001) *disp = logical;
    return *disp;
}

static void widget_retarget(Window *w, int sub, double logical, double *disp, int *inited, int *slot)
{
    (void)w; (void)sub;
    if (senja_anim_off()) { *disp = logical; *inited = 1; return; }
    if (!*inited) return;                                  /* first draw seeds at then-logical */
    if (*slot >= 0) senja_anim_set_target(*slot, 0, logical);
    else *disp = logical;
}

/* Keep frames flowing while displayed != logical (independent of frame_pending). */
static void widget_dirty(Window *w, Rect r, double disp, double logical)
{
    if (fabs(disp - logical) <= 0.001) return;
    wm_window_dirty(w);
    wm_damage((Rect){ w->x + r.x, w->y + WTB(w) + r.y, r.w, r.h });
}

static void draw_switch(Window *w, Set *st, Surface *s, int x, int y, int on, int id)
{
    int tw = SC(40), th = SC(24);
    double logical = on ? 1.0 : 0.0;
    double frac = widget_disp(w, id, logical, &st->disp[id], &st->disp_init[id], &st->disp_slot[id]);
    frac = CLAMP(frac, 0.0, 1.0);
    u32 offc = T.dark ? HEX(0x48484C) : HEX(0xD8D8DC);
    fill_rrect(s, x, y, tw, th, th / 2, mix(offc, HEX(0x34C759), (float)frac));
    float kx = x + th / 2.f + (float)frac * (tw - th);
    draw_shadow(s, (int)(kx - th / 2.f + SC(2)), y + SC(2), th - SC(4), th - SC(4), th / 2 - SC(2), SC(3), 40);
    fill_circle(s, kx, y + th / 2.f, th / 2.f - SC(2), HEX(0xFFFFFF));
    widget_dirty(w, (Rect){ x, y, tw, th }, frac, logical);
}

static void draw_segmented(Window *w, Set *st, Surface *s, int xr, int y, int id, const char **labels, int n, int cur)
{
    int segw = 0;
    for (int i = 0; i < n; i++) segw = MAX(segw, text_width(FONT_UI, SC(12), labels[i]) + SC(20));
    int tw = segw * n + SC(4), h = SC(26), x = xr - tw;
    double logical = cur;
    double d = widget_disp(w, id, logical, &st->disp[id], &st->disp_init[id], &st->disp_slot[id]);
    d = CLAMP(d, 0.0, (double)(n - 1));
    fill_rrect(s, x, y, tw, h, SC(7), T.dark ? HEX(0x3A3A3E) : HEX(0xE3E3E8));
    Rect pill = { x + SC(2) + (int)lrint(d * segw), y + SC(2), segw, h - SC(4) };
    draw_shadow(s, pill.x, pill.y, pill.w, pill.h, SC(6), SC(3), 40);
    fill_rrect(s, pill.x, pill.y, pill.w, pill.h, SC(6), T.dark ? HEX(0x6A6A70) : HEX(0xFFFFFF));
    for (int i = 0; i < n; i++) {
        Rect r = { x + SC(2) + i * segw, y + SC(2), segw, h - SC(4) };
        text_draw_center(s, i == cur ? FONT_UI_BOLD : FONT_UI, SC(12), r, labels[i], T.text);
        ctl_add(st, r, id, i);
    }
    widget_dirty(w, (Rect){ x, y, tw, h }, d, logical);
}

static int section(Surface *s, int y, const char *title, int h)
{
    text_draw_mid(s, FONT_UI_BOLD, SC(13), SC(24), y, SC(24), title, T.text);
    y += SC(28);
    fill_rrect(s, SC(16), y, s->w - SC(32), h, SC(10), T.bg2);
    stroke_rrect(s, SC(16), y, s->w - SC(32), h, SC(10), T.sep);
    return y;
}

static void row_label(Surface *s, int y, int h, const char *label, const char *sub)
{
    if (sub) {
        text_draw_mid(s, FONT_UI, SC(13), SC(32), y + SC(4), h / 2, label, T.text);
        text_draw_mid(s, FONT_UI, SC(11), SC(32), y + h / 2 - SC(2), h / 2, sub, T.text2);
    } else text_draw_mid(s, FONT_UI, SC(13), SC(32), y, h, label, T.text);
}

static void set_draw(Window *w)
{
    Set *st = w->data;
    Surface *s = &w->surf;
    st->n = 0;
    fill_rect(s, 0, 0, s->w, s->h, T.bg);
    int y = SC(14) - st->scroll;
    int right = s->w - SC(32);

    int y0 = section(s, y, "Tampilan", SC(48));
    row_label(s, y0, SC(48), "Mode", NULL);
    static const char *modes[] = { "Terang", "Gelap" };
    draw_segmented(w, st, s, right, y0 + SC(11), S_DARK, modes, 2, CFG.dark);
    y = y0 + SC(48) + SC(16);

    int tw = (s->w - SC(32) - SC(16) * 5) / 4, th = tw * 10 / 16;
    y0 = section(s, y, "Wallpaper", th + SC(52));
    for (int i = 0; i < WALLPAPER_COUNT; i++) {
        int x = SC(32) + i * (tw + SC(16)) - SC(0);
        if (!st->thumbs[i].px || st->thumbs[i].w != tw) {
            surf_alloc(&st->thumbs[i], tw, th);
            Rect old = gfx_get_clip();
            render_wallpaper(&st->thumbs[i], i);
            gfx_clip(old);
        }
        {
            double wlogical = CFG.wallpaper == i ? 1.0 : 0.0;
            double wf = widget_disp(w, S_WALL * 16 + i, wlogical, &st->wall_disp[i], &st->wall_init[i], &st->wall_slot[i]);
            wf = CLAMP(wf, 0.0, 1.0);
            if (wf > 0.001) {
                int pad = (int)lrint(SC(3) * wf);
                fill_rrect(s, x - pad, y0 + SC(16) - pad, tw + 2 * pad, th + 2 * pad, SC(9),
                           ALPHA(T.accent, (int)lrint(wf * 255)));
            }
            widget_dirty(w, (Rect){ x - SC(3), y0 + SC(13), tw + SC(6), th + SC(6) }, wf, wlogical);
        }
        Surface *tsf = &st->thumbs[i];
        Rect old = gfx_get_clip();
        blit_rounded(s, x, y0 + SC(16), tsf, SC(6), SC(6));
        gfx_clip(old);
        text_draw_center(s, CFG.wallpaper == i ? FONT_UI_BOLD : FONT_UI, SC(12), (Rect){ x, y0 + SC(20) + th, tw, SC(24) }, WALLPAPER_NAMES[i], T.text);
        ctl_add(st, (Rect){ x, y0 + SC(16), tw, th + SC(28) }, S_WALL, i);
    }
    y = y0 + th + SC(52) + SC(16);

    y0 = section(s, y, "Dock", SC(96));
    row_label(s, y0, SC(48), "Perbesaran saat kursor lewat", NULL);
    draw_switch(w, st, s, right - SC(40), y0 + SC(12), CFG.magnify, S_MAG);
    ctl_add(st, (Rect){ right - SC(40), y0 + SC(12), SC(40), SC(24) }, S_MAG, !CFG.magnify);
    fill_rect(s, SC(32), y0 + SC(48), s->w - SC(64), 1, T.sep);
    row_label(s, y0 + SC(48), SC(48), "Ukuran ikon", NULL);
    static const char *sizes[] = { "Kecil", "Sedang", "Besar" };
    draw_segmented(w, st, s, right, y0 + SC(59), S_DOCK, sizes, 3, CFG.dock_size);
    y = y0 + SC(96) + SC(16);

    y0 = section(s, y, "Jam & Zona Waktu", SC(96));
    row_label(s, y0, SC(48), "Format 24 jam", NULL);
    draw_switch(w, st, s, right - SC(40), y0 + SC(12), CFG.clock24, S_CLOCK);
    ctl_add(st, (Rect){ right - SC(40), y0 + SC(12), SC(40), SC(24) }, S_CLOCK, !CFG.clock24);
    fill_rect(s, SC(32), y0 + SC(48), s->w - SC(64), 1, T.sep);
    row_label(s, y0 + SC(48), SC(48), "Zona waktu", TZ_NAMES[CFG.tz]);
    static const char *tzs[] = { "UTC", "WIB", "WITA", "WIT", "SGT" };
    draw_segmented(w, st, s, right, y0 + SC(59), S_TZ, tzs, 5, CFG.tz);
    y = y0 + SC(96) + SC(16);

    y0 = section(s, y, "Jendela", SC(96));
    row_label(s, y0, SC(48), "Mode tata letak", NULL);
    static const char *wmodes[] = { "Bebas", "Lajur" };
    draw_segmented(w, st, s, right, y0 + SC(11), S_WMODE, wmodes, 2, CFG.window_mode);
    fill_rect(s, SC(32), y0 + SC(48), s->w - SC(64), 1, T.sep);
    row_label(s, y0 + SC(48), SC(48), "Lebar kolom", NULL);
    static const char *wcols[] = { "Penuh", "2/3", "1/2" };
    draw_segmented(w, st, s, right, y0 + SC(59), S_WCOL, wcols, 3, CFG.column_width);
    y = y0 + SC(96) + SC(16);

    /* info jaringan & penyimpanan */
    char net[256] = "";
    struct ifaddrs *ifa, *i;
    if (!getifaddrs(&ifa)) {
        for (i = ifa; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !strcmp(i->ifa_name, "lo")) continue;
            char a[64];
            inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, a, sizeof a);
            size_t l = strlen(net);
            snprintf(net + l, sizeof net - l, "%s%s %s", l ? ",  " : "", i->ifa_name, a);
        }
        freeifaddrs(ifa);
    }
    struct stat sb;
    int persist = !stat("/mnt/data/home", &sb);
    y0 = section(s, y, "Sistem", SC(96));
    row_label(s, y0, SC(48), "Jaringan", net[0] ? net : "Tidak terhubung (kabel / USB tethering memakai DHCP otomatis)");
    fill_rect(s, SC(32), y0 + SC(48), s->w - SC(64), 1, T.sep);
    row_label(s, y0 + SC(48), SC(48), "Penyimpanan",
              persist ? "Persisten: folder rumah disimpan di partisi SENJA_DATA"
                      : "Mode live (RAM). Beri label SENJA_DATA pada sebuah partisi agar /root tersimpan.");
}

static void set_mouse(Window *w, Event *e, int x, int y)
{
    Set *st = w->data;
    if (e->type == E_SCROLL) { st->scroll = CLAMP(st->scroll - e->dy * SC(30), 0, SC(400)); wm_window_dirty(w); return; }
    if (e->type != E_DOWN || e->button != 1) return;
    for (int i = 0; i < st->n; i++) {
        Ctl *c = &st->c[i];
        if (!rect_has(c->r, x, y)) continue;
        switch (c->id) {
        case S_DARK: CFG.dark = c->val; wm_apply_theme();
            widget_retarget(w, c->id, CFG.dark, &st->disp[c->id], &st->disp_init[c->id], &st->disp_slot[c->id]); break;
        case S_WALL: wm_set_wallpaper(c->val);
            for (int wi = 0; wi < WALLPAPER_COUNT; wi++)
                widget_retarget(w, S_WALL * 16 + wi, CFG.wallpaper == wi ? 1.0 : 0.0,
                                &st->wall_disp[wi], &st->wall_init[wi], &st->wall_slot[wi]);
            break;
        case S_MAG: CFG.magnify = c->val;
            widget_retarget(w, c->id, CFG.magnify, &st->disp[c->id], &st->disp_init[c->id], &st->disp_slot[c->id]); break;
        case S_DOCK: CFG.dock_size = c->val; wm_damage_all();
            widget_retarget(w, c->id, CFG.dock_size, &st->disp[c->id], &st->disp_init[c->id], &st->disp_slot[c->id]); break;
        case S_CLOCK: CFG.clock24 = c->val;
            widget_retarget(w, c->id, CFG.clock24, &st->disp[c->id], &st->disp_init[c->id], &st->disp_slot[c->id]); break;
        case S_TZ: CFG.tz = c->val;
            widget_retarget(w, c->id, CFG.tz, &st->disp[c->id], &st->disp_init[c->id], &st->disp_slot[c->id]); break;
        case S_WMODE: wm_layout_set(c->val);
            widget_retarget(w, c->id, CFG.window_mode, &st->disp[c->id], &st->disp_init[c->id], &st->disp_slot[c->id]); break;
        case S_WCOL: CFG.column_width = c->val; if (CFG.window_mode) wm_layout_update();
            widget_retarget(w, c->id, CFG.column_width, &st->disp[c->id], &st->disp_init[c->id], &st->disp_slot[c->id]); break;
        }
        wm_config_save();
        wm_window_dirty(w);
        return;
    }
}

static void set_key(Window *w, Event *e) { if (is_cmd(e) && e->key == KEY_W) wm_close(w, 0); }
static void set_destroy(Window *w) { Set *st = w->data; for (int i = 0; i < WALLPAPER_COUNT; i++) surf_free(&st->thumbs[i]); free(st); }
static void set_tick(Window *w) { static int c; if (++c % 5 == 0) wm_window_dirty(w); }

const AppClass APP_SETTINGS = {
    .name = "Pengaturan", .icon = IC_SETTINGS,
    .draw = set_draw, .mouse = set_mouse, .key = set_key, .destroy = set_destroy, .tick = set_tick,
};

Window *settings_open(void)
{
    Set *st = calloc(1, sizeof *st);
    if (!st) return NULL;
    Window *w = wm_open(&APP_SETTINGS, SC(640), SC(640));
    if (!w) { free(st); return NULL; }
    w->data = st;
    wm_focus(w);
    return w;
}

/* ================================================================ Tentang */
static void about_draw(Window *w)
{
    Surface *s = &w->surf;
    fill_rect(s, 0, 0, s->w, s->h, T.bg);
    int cx = s->w / 2;
    draw_icon(s, IC_ABOUT, cx - SC(48), SC(20), SC(96));
    text_draw_center(s, FONT_UI_BOLD, SC(22), (Rect){ 0, SC(126), s->w, SC(32) }, "Senja Linux", T.text);
    text_draw_center(s, FONT_UI, SC(12), (Rect){ 0, SC(156), s->w, SC(20) }, "Versi 0.1  \xC2\xB7  Senja Desktop", T.text2);

    struct utsname u;
    uname(&u);
    char cpu[128] = "Tidak diketahui", mem[64] = "", disp[64], line[256];
    FILE *f = fopen("/proc/cpuinfo", "r");
    int ncpu = 0;
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "model name", 10) && cpu[0] == 'T') {
                char *c = strchr(line, ':');
                if (c) { snprintf(cpu, sizeof cpu, "%s", c + 2); cpu[strcspn(cpu, "\n")] = 0; }
            }
            if (!strncmp(line, "processor", 9)) ncpu++;
        }
        fclose(f);
    }
    f = fopen("/proc/meminfo", "r");
    if (f) { long kb = 0; if (fscanf(f, "MemTotal: %ld kB", &kb) == 1) snprintf(mem, sizeof mem, "%.1f GB", kb / 1048576.0); fclose(f); }
    snprintf(disp, sizeof disp, "%d \xC3\x97 %d%s", SCR_W, SCR_H, S > 1 ? " (HiDPI)" : "");
    char kern[128];
    snprintf(kern, sizeof kern, "Linux %s", u.release);
    char cores[160];
    snprintf(cores, sizeof cores, "%s (%d inti)", cpu, ncpu);
    const char *keys[] = { "Kernel", "Prosesor", "Memori", "Layar", "Grafis", "Lisensi", "Kontak" };
    const char *vals[] = { kern, cores, mem, disp, fb_info, "GPL \xC2\xB7 MIT \xC2\xB7 OFL", "ahyo.haryanto@gmail.com" };
    int y = SC(196);
    for (int i = 0; i < 7; i++) {
        int kw = text_width(FONT_UI_BOLD, SC(12), keys[i]);
        text_draw_mid(s, FONT_UI_BOLD, SC(12), cx - SC(10) - kw, y, SC(22), keys[i], T.text);
        text_draw_fit(s, FONT_UI, SC(12), cx + SC(4), y, SC(22), s->w / 2 - SC(24), vals[i], T.text2);
        y += SC(24);
    }
    draw_button(s, (Rect){ cx - SC(80), s->h - SC(48), SC(160), SC(28) }, "Pengaturan Sistem\xE2\x80\xA6", 0);
}

static void about_mouse(Window *w, Event *e, int x, int y)
{
    int cx = w->surf.w / 2;
    if (e->type == E_DOWN && rect_has((Rect){ cx - SC(80), w->surf.h - SC(48), SC(160), SC(28) }, x, y)) settings_open();
}

static void about_key(Window *w, Event *e) { if ((is_cmd(e) && e->key == KEY_W) || e->key == KEY_ESC) wm_close(w, 0); }

const AppClass APP_ABOUT = { .name = "Tentang Senja", .icon = IC_ABOUT, .draw = about_draw, .mouse = about_mouse, .key = about_key };

Window *about_open(void)
{
    Window *w = wm_open(&APP_ABOUT, SC(460), SC(424));
    if (w) wm_focus(w);
    return w;
}
