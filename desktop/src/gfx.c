/* gfx.c - primitif gambar software dengan anti-aliasing */
#include "sde.h"
#include <math.h>

static Rect CL = { 0, 0, 1 << 28, 1 << 28 };

Rect rect_isect(Rect a, Rect b)
{
    int x0 = MAX(a.x, b.x), y0 = MAX(a.y, b.y);
    int x1 = MIN(a.x + a.w, b.x + b.w), y1 = MIN(a.y + a.h, b.y + b.h);
    Rect r = { x0, y0, x1 - x0, y1 - y0 };
    if (r.w <= 0 || r.h <= 0) r.w = r.h = 0;
    return r;
}

Rect rect_union(Rect a, Rect b)
{
    if (rect_empty(a)) return b;
    if (rect_empty(b)) return a;
    int x0 = MIN(a.x, b.x), y0 = MIN(a.y, b.y);
    int x1 = MAX(a.x + a.w, b.x + b.w), y1 = MAX(a.y + a.h, b.y + b.h);
    return (Rect){ x0, y0, x1 - x0, y1 - y0 };
}

int rect_empty(Rect r) { return r.w <= 0 || r.h <= 0; }
int rect_has(Rect r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
Rect rect_inflate(Rect r, int d) { return (Rect){ r.x - d, r.y - d, r.w + 2 * d, r.h + 2 * d }; }

int surf_alloc(Surface *s, int w, int h)
{
    w = MAX(w, 1); h = MAX(h, 1);
    if (s->px && s->w == w && s->h == h) return 0;
    free(s->px);
    s->px = calloc((size_t)w * h, 4);
    s->w = w; s->h = h; s->stride = w;
    return s->px ? 0 : -1;
}

void surf_free(Surface *s) { free(s->px); s->px = NULL; s->w = s->h = 0; }

void gfx_clip(Rect r) { CL = r; }
Rect gfx_get_clip(void) { return CL; }
void gfx_noclip(Surface *s) { CL = (Rect){ 0, 0, s->w, s->h }; }

static inline Rect bounds(const Surface *s, int x, int y, int w, int h)
{
    Rect r = rect_isect((Rect){ x, y, w, h }, CL);
    return rect_isect(r, (Rect){ 0, 0, s->w, s->h });
}

u32 blend(u32 d, u32 s, int a)
{
    if (a >= 255) return s | 0xFF000000u;
    if (a <= 0) return d;
    u32 ia = 256 - (a + (a >> 7));
    u32 sa = a + (a >> 7);
    u32 rb = (((s & 0xFF00FFu) * sa + (d & 0xFF00FFu) * ia) >> 8) & 0xFF00FFu;
    u32 g  = (((s & 0x00FF00u) * sa + (d & 0x00FF00u) * ia) >> 8) & 0x00FF00u;
    return 0xFF000000u | rb | g;
}

u32 mix(u32 a, u32 b, float t)
{
    t = CLAMP(t, 0.f, 1.f);
    int r = 0;
    u32 out = 0;
    for (r = 0; r < 32; r += 8) {
        float ca = (a >> r) & 255, cb = (b >> r) & 255;
        out |= (u32)(ca + (cb - ca) * t + 0.5f) << r;
    }
    return out;
}

static inline void put(Surface *s, int x, int y, u32 c, float cov)
{
    int a = (int)((c >> 24) * cov + 0.5f);
    if (a <= 0) return;
    u32 *p = &s->px[y * s->stride + x];
    *p = blend(*p, c, a);
}

void fill_rect(Surface *s, int x, int y, int w, int h, u32 c)
{
    Rect b = bounds(s, x, y, w, h);
    int a = c >> 24;
    if (rect_empty(b) || a == 0) return;
    for (int yy = b.y; yy < b.y + b.h; yy++) {
        u32 *p = &s->px[yy * s->stride + b.x];
        if (a == 255) for (int i = 0; i < b.w; i++) p[i] = c;
        else for (int i = 0; i < b.w; i++) p[i] = blend(p[i], c, a);
    }
}

void fill_vgrad(Surface *s, int x, int y, int w, int h, u32 top, u32 bot)
{
    Rect b = bounds(s, x, y, w, h);
    if (rect_empty(b)) return;
    for (int yy = b.y; yy < b.y + b.h; yy++) {
        u32 c = mix(top, bot, h > 1 ? (float)(yy - y) / (h - 1) : 0);
        int a = c >> 24;
        u32 *p = &s->px[yy * s->stride + b.x];
        for (int i = 0; i < b.w; i++) p[i] = blend(p[i], c, a);
    }
}

/* cakupan (0..1) titik (fx,fy) di dalam rounded-rect */
static inline float corner_cov(float fx, float fy, float x, float y, float w, float h, float r)
{
    float cx, cy;
    if (fx < x + r) cx = x + r; else if (fx > x + w - r) cx = x + w - r; else return 1.f;
    if (fy < y + r) cy = y + r; else if (fy > y + h - r) cy = y + h - r; else return 1.f;
    float dx = fx - cx, dy = fy - cy;
    float d = sqrtf(dx * dx + dy * dy) - r;
    return CLAMP(0.5f - d, 0.f, 1.f);
}

static void rrect_impl(Surface *s, int x, int y, int w, int h, int r, u32 top, u32 bot, int grad)
{
    if (w <= 0 || h <= 0) return;
    r = MIN(r, MIN(w, h) / 2);
    Rect b = bounds(s, x, y, w, h);
    if (rect_empty(b)) return;
    for (int yy = b.y; yy < b.y + b.h; yy++) {
        u32 c = grad ? mix(top, bot, h > 1 ? (float)(yy - y) / (h - 1) : 0) : top;
        int a = c >> 24;
        if (!a) continue;
        u32 *row = &s->px[yy * s->stride];
        int corner = (yy < y + r) || (yy >= y + h - r);
        if (!corner) {
            for (int xx = b.x; xx < b.x + b.w; xx++) row[xx] = blend(row[xx], c, a);
            continue;
        }
        float fy = yy + 0.5f;
        for (int xx = b.x; xx < b.x + b.w; xx++) {
            float cov = (xx >= x + r && xx < x + w - r) ? 1.f
                       : corner_cov(xx + 0.5f, fy, x, y, w, h, r);
            if (cov >= 1.f) row[xx] = blend(row[xx], c, a);
            else if (cov > 0) row[xx] = blend(row[xx], c, (int)(a * cov + .5f));
        }
    }
}

void fill_rrect(Surface *s, int x, int y, int w, int h, int r, u32 c) { rrect_impl(s, x, y, w, h, r, c, c, 0); }
void fill_rrect_vgrad(Surface *s, int x, int y, int w, int h, int r, u32 t, u32 b) { rrect_impl(s, x, y, w, h, r, t, b, 1); }

void stroke_rrect(Surface *s, int x, int y, int w, int h, int r, u32 c)
{
    if (w <= 2 || h <= 2) return;
    r = MIN(r, MIN(w, h) / 2);
    Rect b = bounds(s, x, y, w, h);
    if (rect_empty(b)) return;
    int a = c >> 24;
    for (int yy = b.y; yy < b.y + b.h; yy++) {
        u32 *row = &s->px[yy * s->stride];
        int band = (yy < y + r + 1) || (yy >= y + h - r - 1);
        float fy = yy + .5f;
        for (int xx = b.x; xx < b.x + b.w; xx++) {
            if (!band && xx > x && xx < x + w - 1) { xx = x + w - 2; continue; }
            float fx = xx + .5f;
            float co = corner_cov(fx, fy, x, y, w, h, r);
            float ci = (xx <= x || yy <= y || xx >= x + w - 1 || yy >= y + h - 1) ? 0.f
                     : corner_cov(fx, fy, x + 1, y + 1, w - 2, h - 2, MAX(r - 1, 0));
            float cov = co - ci;
            if (cov > 0) row[xx] = blend(row[xx], c, (int)(a * cov + .5f));
        }
    }
}

void fill_circle(Surface *s, float cx, float cy, float r, u32 c)
{
    Rect b = bounds(s, (int)floorf(cx - r - 1), (int)floorf(cy - r - 1), (int)(2 * r + 3), (int)(2 * r + 3));
    for (int y = b.y; y < b.y + b.h; y++)
        for (int x = b.x; x < b.x + b.w; x++) {
            float dx = x + .5f - cx, dy = y + .5f - cy;
            float cov = r - sqrtf(dx * dx + dy * dy) + .5f;
            if (cov > 0) put(s, x, y, c, MIN(cov, 1.f));
        }
}

void stroke_circle(Surface *s, float cx, float cy, float r, float wd, u32 c)
{
    float R = r + wd;
    Rect b = bounds(s, (int)floorf(cx - R - 1), (int)floorf(cy - R - 1), (int)(2 * R + 3), (int)(2 * R + 3));
    for (int y = b.y; y < b.y + b.h; y++)
        for (int x = b.x; x < b.x + b.w; x++) {
            float dx = x + .5f - cx, dy = y + .5f - cy;
            float cov = wd / 2 - fabsf(sqrtf(dx * dx + dy * dy) - r) + .5f;
            if (cov > 0) put(s, x, y, c, MIN(cov, 1.f));
        }
}

void draw_line(Surface *s, float x0, float y0, float x1, float y1, float wd, u32 c)
{
    float hw = wd / 2;
    int bx = (int)floorf(MIN(x0, x1) - hw - 1), by = (int)floorf(MIN(y0, y1) - hw - 1);
    int bw = (int)(fabsf(x1 - x0) + wd + 3), bh = (int)(fabsf(y1 - y0) + wd + 3);
    Rect b = bounds(s, bx, by, bw, bh);
    float vx = x1 - x0, vy = y1 - y0, ll = vx * vx + vy * vy;
    for (int y = b.y; y < b.y + b.h; y++)
        for (int x = b.x; x < b.x + b.w; x++) {
            float px = x + .5f - x0, py = y + .5f - y0;
            float t = ll > 0 ? CLAMP((px * vx + py * vy) / ll, 0.f, 1.f) : 0;
            float dx = px - vx * t, dy = py - vy * t;
            float cov = hw - sqrtf(dx * dx + dy * dy) + .5f;
            if (cov > 0) put(s, x, y, c, MIN(cov, 1.f));
        }
}

/* bayangan lembut untuk objek di (x,y,w,h); bayangan digeser oy ke bawah.
 * Nilai alfa hanya bergantung pada jarak bulat piksel ke tepi terdekat (ix, iy), jadi
 * dihitung sekali per (r, spread, alpha) ke tabel; menggambar tinggal mencari di tabel.
 * Piksel yang tertutup objek itu sendiri dilewati. */
typedef struct { int r, spread, alpha, lo, n; u8 *a; } ShadowTab;

static const ShadowTab *shadow_tab(int r, int spread, int alpha)
{
    static ShadowTab tabs[8];
    static int next;
    for (int i = 0; i < 8; i++)
        if (tabs[i].a && tabs[i].r == r && tabs[i].spread == spread && tabs[i].alpha == alpha) return &tabs[i];
    ShadowTab *t = &tabs[next];
    next = (next + 1) % 8;
    free(t->a);
    /* ix <= lo: q <= 0 (di dalam), nilainya sama dengan di lo; ix >= lo + n - 1: di luar spread */
    t->r = r; t->spread = spread; t->alpha = alpha;
    t->lo = (int)floorf(.5f - r);
    t->n = spread + 2 * r + 3;
    t->a = malloc((size_t)t->n * t->n);
    if (!t->a) return NULL;
    for (int j = 0; j < t->n; j++)
        for (int i = 0; i < t->n; i++) {
            float qx = (t->lo + i) - .5f + r, qy = (t->lo + j) - .5f + r;
            float ox = MAX(qx, 0.f), oyy = MAX(qy, 0.f);
            float sd = sqrtf(ox * ox + oyy * oyy) + MIN(MAX(qx, qy), 0.f) - r;
            float tt = sd <= 0 ? 1.f : 1.f - sd / spread;
            t->a[j * t->n + i] = tt <= 0 ? 0 : (u8)(int)(alpha * tt * tt);
        }
    return t;
}

void draw_shadow_off(Surface *s, int x, int y, int w, int h, int r, int spread, int alpha, int oy)
{
    int sy = y + oy;
    Rect b = bounds(s, x - spread, sy - spread, w + 2 * spread, h + 2 * spread);
    if (rect_empty(b) || spread <= 0 || alpha <= 0) return;
    const ShadowTab *t = shadow_tab(r, spread, MIN(alpha, 255));
    if (!t) return;
    float cx = x + w / 2.f, cy = sy + h / 2.f;
    for (int yy = b.y; yy < b.y + b.h; yy++) {
        u32 *row = &s->px[yy * s->stride];
        int covered_row = yy >= y + r && yy < y + h - r;
        int iy = yy + .5f < cy ? sy - yy : yy - (sy + h - 1);
        const u8 *trow = &t->a[CLAMP(iy - t->lo, 0, t->n - 1) * t->n];
        for (int xx = b.x; xx < b.x + b.w; xx++) {
            if (covered_row && xx >= x + 1 && xx < x + w - 1) { xx = x + w - 2; continue; }
            int ix = xx + .5f < cx ? x - xx : xx - (x + w - 1);
            int a = trow[CLAMP(ix - t->lo, 0, t->n - 1)];
            if (a > 0) row[xx] = blend(row[xx], 0, a);
        }
    }
}

void draw_shadow(Surface *s, int x, int y, int w, int h, int r, int spread, int alpha)
{
    draw_shadow_off(s, x, y, w, h, r, spread, alpha, 0);
}

void blit(Surface *dst, int dx, int dy, const Surface *src, int sx, int sy, int w, int h)
{
    Rect b = bounds(dst, dx, dy, w, h);
    if (rect_empty(b)) return;
    int ox = b.x - dx + sx, oy = b.y - dy + sy;
    for (int y = 0; y < b.h; y++) {
        if (oy + y < 0 || oy + y >= src->h) continue;
        memcpy(&dst->px[(b.y + y) * dst->stride + b.x], &src->px[(oy + y) * src->stride + ox], (size_t)b.w * 4);
    }
}

void blit_rounded(Surface *dst, int dx, int dy, const Surface *src, int rt, int rb)
{
    int w = src->w, h = src->h;
    Rect b = bounds(dst, dx, dy, w, h);
    if (rect_empty(b)) return;
    for (int y = b.y; y < b.y + b.h; y++) {
        int sy = y - dy;
        const u32 *sp = &src->px[sy * src->stride];
        u32 *dp = &dst->px[y * dst->stride];
        int r = sy < rt ? rt : (sy >= h - rb ? rb : 0);
        if (!r) { memcpy(dp + b.x, sp + (b.x - dx), (size_t)b.w * 4); continue; }
        for (int x = b.x; x < b.x + b.w; x++) {
            int sx = x - dx;
            if (sx >= r && sx < w - r) { dp[x] = sp[sx]; continue; }
            /* hitung terhadap rounded-rect dengan radius r pada sisi yang relevan */
            float fx = sx + .5f, fy = sy + .5f, cx = sx < r ? r : w - r;
            float cy = sy < rt ? rt : h - rb;
            float ddx = fx - cx, ddy = fy - cy, d = sqrtf(ddx * ddx + ddy * ddy) - r;
            float cov = CLAMP(.5f - d, 0.f, 1.f);
            if ((sy < rt && fy > cy) || (sy >= h - rb && fy < cy)) cov = 1.f;
            if (cov >= 1.f) dp[x] = sp[sx];
            else if (cov > 0) dp[x] = blend(dp[x], sp[sx], (int)(255 * cov));
        }
    }
}

void blit_scaled(Surface *dst, int dx, int dy, int dw, int dh, const Surface *src, int alpha)
{
    Rect b = bounds(dst, dx, dy, dw, dh);
    if (rect_empty(b) || dw <= 0 || dh <= 0) return;
    for (int y = b.y; y < b.y + b.h; y++) {
        float fy = (y - dy + .25f) * src->h / dh, fy2 = (y - dy + .75f) * src->h / dh;
        int sy0 = CLAMP((int)fy, 0, src->h - 1), sy1 = CLAMP((int)fy2, 0, src->h - 1);
        for (int x = b.x; x < b.x + b.w; x++) {
            float fx = (x - dx + .25f) * src->w / dw, fx2 = (x - dx + .75f) * src->w / dw;
            int sx0 = CLAMP((int)fx, 0, src->w - 1), sx1 = CLAMP((int)fx2, 0, src->w - 1);
            u32 p[4] = { src->px[sy0 * src->stride + sx0], src->px[sy0 * src->stride + sx1],
                         src->px[sy1 * src->stride + sx0], src->px[sy1 * src->stride + sx1] };
            u32 rr = 0, gg = 0, bb = 0;
            for (int i = 0; i < 4; i++) { rr += (p[i] >> 16) & 255; gg += (p[i] >> 8) & 255; bb += p[i] & 255; }
            u32 c = RGB(rr / 4, gg / 4, bb / 4);
            u32 *d = &dst->px[y * dst->stride + x];
            *d = blend(*d, c, alpha);
        }
    }
}

/* src diskalakan ke (dx,dy,dw,dh) dengan sampel bilinear, sudut membulat r dan alfa 0..255
 * (untuk animasi jendela). Titik tetap 8 bit agar cukup cepat untuk tiap frame. */
void blit_scaled_rr(Surface *dst, int dx, int dy, int dw, int dh, const Surface *src, int r, int alpha)
{
    Rect b = bounds(dst, dx, dy, dw, dh);
    if (rect_empty(b) || dw <= 0 || dh <= 0 || alpha <= 0 || src->w <= 0 || src->h <= 0) return;
    r = MIN(r, MIN(dw, dh) / 2);
    int stx = (int)((float)src->w * 256 / dw), sty = (int)((float)src->h * 256 / dh);
    for (int y = b.y; y < b.y + b.h; y++) {
        int fy = (y - dy) * sty + sty / 2 - 128;
        fy = CLAMP(fy, 0, (src->h - 1) * 256);
        int y0 = fy >> 8, y1 = MIN(y0 + 1, src->h - 1), wy = fy & 255;
        const u32 *r0 = &src->px[y0 * src->stride], *r1 = &src->px[y1 * src->stride];
        u32 *out = &dst->px[y * dst->stride];
        int corner = y < dy + r || y >= dy + dh - r;
        for (int x = b.x; x < b.x + b.w; x++) {
            int a = alpha;
            if (corner && (x < dx + r || x >= dx + dw - r)) {
                float cov = corner_cov(x + .5f, y + .5f, dx, dy, dw, dh, r);
                if (cov <= 0) continue;
                a = (int)(a * cov + .5f);
            }
            int fx = (x - dx) * stx + stx / 2 - 128;
            fx = CLAMP(fx, 0, (src->w - 1) * 256);
            int x0 = fx >> 8, x1 = MIN(x0 + 1, src->w - 1), wx = fx & 255;
            u32 p00 = r0[x0], p01 = r0[x1], p10 = r1[x0], p11 = r1[x1];
            u32 c = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                int t = (((p00 >> sh) & 255) * (256 - wx) + ((p01 >> sh) & 255) * wx) >> 8;
                int u = (((p10 >> sh) & 255) * (256 - wx) + ((p11 >> sh) & 255) * wx) >> 8;
                c |= (u32)((t * (256 - wy) + u * wy) >> 8) << sh;
            }
            out[x] = blend(out[x], c, a);
        }
    }
}
