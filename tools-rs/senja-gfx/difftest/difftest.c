/* difftest.c - uji banding primitif gambar: ditautkan dengan desktop/src/gfx.c atau dengan
 * libsenja_sde.a (fitur senja-gfx). Operasi acak (seed) pada beberapa permukaan; setelah tiap
 * operasi dicetak hash permukaan tujuan, jadi keluaran kedua versi harus sama persis. */
#include "sde.h"

static uint64_t rs;
static u32 rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (u32)(rs >> 11); }
static int ri(int lo, int hi) { return lo + (int)(rnd() % (u32)(hi - lo + 1)); }
static float rf(float lo, float hi) { return lo + (hi - lo) * (rnd() % 100000) / 100000.f; }
static u32 rcol(void)
{
    u32 c = rnd() & 0xFFFFFF;
    switch (rnd() % 4) { case 0: return c | 0xFF000000u; case 1: return c; default: return c | (rnd() & 0xFF) << 24; }
}
static u32 hash(const Surface *s)
{
    u32 h = 2166136261u;
    for (int y = 0; y < s->h; y++)
        for (int x = 0; x < s->w; x++) { h ^= s->px[y * s->stride + x]; h *= 16777619u; }
    return h;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "pakai: difftest SEED [LANGKAH]\n"); return 2; }
    rs = 0x9E3779B97F4A7C15ull ^ (uint64_t)atoi(argv[1]) * 0x100000001B3ull;
    int steps = argc > 2 ? atoi(argv[2]) : 300;
    Surface sf[3] = { 0 };
    surf_alloc(&sf[0], ri(40, 160), ri(30, 120));
    surf_alloc(&sf[1], ri(5, 90), ri(5, 70));
    surf_alloc(&sf[2], ri(1, 40), ri(1, 40));
    for (int i = 0; i < 3; i++) for (int k = 0; k < sf[i].w * sf[i].h; k++) sf[i].px[k] = rnd() | 0xFF000000u;
    for (int st = 0; st < steps; st++) {
        int di = rnd() % 2, si = 1 + rnd() % 2;
        if (si == di) si = 2;               /* tidak ada blit ke dirinya sendiri (C: memcpy tumpang tindih) */
        Surface *d = &sf[di], *src = &sf[si];
        int W = d->w, H = d->h;
        if (rnd() % 5 == 0) gfx_clip((Rect){ ri(-20, W), ri(-20, H), ri(-5, W + 20), ri(-5, H + 20) });
        else gfx_noclip(d);
        int op = rnd() % 17;
        int x = ri(-W / 2, W), y = ri(-H / 2, H), w = ri(-3, W), h = ri(-3, H), r = ri(-2, 40);
        float fx = rf(-20, W + 20), fy = rf(-20, H + 20), fr = rf(-2, 40), wd = rf(0, 8);
        switch (op) {
        case 0: fill_rect(d, x, y, w, h, rcol()); break;
        case 1: fill_vgrad(d, x, y, w, h, rcol(), rcol()); break;
        case 2: fill_rrect(d, x, y, w, h, r, rcol()); break;
        case 3: fill_rrect_vgrad(d, x, y, w, h, r, rcol(), rcol()); break;
        case 4: stroke_rrect(d, x, y, w, h, r, rcol()); break;
        case 5: fill_circle(d, fx, fy, fr, rcol()); break;
        case 6: stroke_circle(d, fx, fy, fr, wd, rcol()); break;
        case 7: draw_line(d, fx, fy, rf(-20, W + 20), rf(-20, H + 20), wd, rcol()); break;
        case 8: draw_shadow(d, x, y, w, h, ri(0, 20), ri(-2, 40), ri(-10, 300)); break;
        case 9: draw_shadow_off(d, x, y, w, h, ri(0, 20), ri(-2, 40), ri(-10, 300), ri(-10, 20)); break;
        case 10: {          /* sumber selalu sah: kolom sx..sx+w di dalam src */
            int bw = ri(0, src->w), sx = ri(0, src->w - bw);
            blit(d, x, y, src, sx, ri(-src->h, src->h * 2), bw, ri(-2, src->h * 2));
            break;
        }
        case 11: blit_rounded(d, x, y, src, ri(0, 15), ri(0, 15)); break;
        case 12: blit_scaled(d, x, y, ri(-2, W * 2), ri(-2, H * 2), src, ri(-10, 300)); break;
        case 13: blit_scaled_rr(d, x, y, ri(-2, W * 2), ri(-2, H * 2), src, r, ri(-10, 300)); break;
        case 14: {
            Rect a = { ri(-50, 50), ri(-50, 50), ri(-10, 60), ri(-10, 60) }, b = { ri(-50, 50), ri(-50, 50), ri(-10, 60), ri(-10, 60) };
            Rect i = rect_isect(a, b), u = rect_union(a, b), f = rect_inflate(a, ri(-5, 5));
            printf("rect %d %d %d %d | %d %d %d %d | %d %d %d %d | %d %d\n", i.x, i.y, i.w, i.h, u.x, u.y, u.w, u.h,
                   f.x, f.y, f.w, f.h, rect_empty(a), rect_has(a, ri(-50, 100), ri(-50, 100)));
            continue;
        }
        case 15: printf("blend %08x mix %08x\n", blend(rnd(), rnd(), ri(-5, 300)), mix(rnd(), rnd(), rf(-0.5f, 1.5f))); continue;
        case 16: {
            Rect c = gfx_get_clip();
            printf("clip %d %d %d %d\n", c.x, c.y, c.w, c.h);
            continue;
        }
        }
        printf("%d op%d s%d %08x\n", st, op, di, hash(d));
    }
    for (int i = 0; i < 3; i++) surf_free(&sf[i]);
    return 0;
}
