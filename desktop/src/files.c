/* files.c - "Berkas": pengelola berkas */
#define _XOPEN_SOURCE 700
#include "sde.h"
#include <dirent.h>
#include <ftw.h>
#include <ctype.h>
#include <time.h>
#include <math.h>
#include <unistd.h>
#include <sys/stat.h>

typedef struct { char name[256]; int dir, exec; off_t size; time_t mtime; } Ent;

enum { FP_NONE, FP_NEWDIR, FP_NEWFILE, FP_RENAME, FP_DELETE, FP_GOTO };

typedef struct {
    char cwd[1024];
    Ent *e;
    int n, sel, scroll;
    char hist[32][1024];
    int nhist, hpos;
    InputBar bar;
    int hidden;
    char status[200];
    double sel_disp; int sel_init, sel_slot;              /* displayed selection row (fractional index) */
    double side_disp[8]; int side_init[8], side_slot[8];   /* sidebar place highlight fraction, by PLACES index */
} Fm;

#define SIDE_W SC(176)
#define TOOL_H SC(44)
#define HEAD_H SC(26)
#define ROW_H  SC(26)
#define FOOT_H SC(26)

static const struct { const char *label; const char *path; } PLACES[] = {
    { "Rumah", "/root" }, { "Proyek", "/root/Projects" }, { "Unduhan", "/root/Downloads" },
    { "Berkas Aplikasi", "/home/senja" },   /* rumah aplikasi Flatpak (user senja) */
    { NULL, NULL },
    { "Sistem", "/" }, { "Sementara", "/tmp" }, { "Perangkat", "/mnt" },
};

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

static void widget_snap(Window *w, int sub, double logical, double *disp, int *inited, int *slot)
{
    (void)w; (void)sub;
    *disp = logical;
    if (senja_anim_off()) { *inited = 1; return; }
    if (!*inited) return;                                  /* first draw seeds at then-logical */
    if (*slot >= 0) senja_anim_set_display(*slot, 0, logical);
}

/* Keep frames flowing while displayed != logical (independent of frame_pending). */
static void widget_dirty(Window *w, Rect r, double disp, double logical)
{
    if (fabs(disp - logical) <= 0.001) return;
    wm_window_dirty(w);
    wm_damage((Rect){ w->x + r.x, w->y + WTB(w) + r.y, r.w, r.h });
}

static void fm_sel_retarget(Window *w)
{
    Fm *f = w->data;
    if (f->sel < 0) { f->sel_disp = -1; return; }
    widget_retarget(w, 1, f->sel, &f->sel_disp, &f->sel_init, &f->sel_slot);
}

static void fm_sel_snap(Window *w)
{
    Fm *f = w->data;
    widget_snap(w, 1, f->sel < 0 ? -1 : f->sel, &f->sel_disp, &f->sel_init, &f->sel_slot);
}

static void fm_side_retarget(Window *w)
{
    Fm *f = w->data;
    for (int i = 0; i < COUNT(PLACES); i++) {
        if (!PLACES[i].label) continue;
        widget_retarget(w, 100 + i, !strcmp(f->cwd, PLACES[i].path) ? 1.0 : 0.0,
                        &f->side_disp[i], &f->side_init[i], &f->side_slot[i]);
    }
}

static int ent_cmp(const void *a, const void *b)
{
    const Ent *x = a, *y = b;
    if (x->dir != y->dir) return y->dir - x->dir;
    return strcasecmp(x->name, y->name);
}

static void fm_load(Window *w)
{
    Fm *f = w->data;
    free(f->e);
    f->e = NULL;
    f->n = 0;
    DIR *d = opendir(f->cwd);
    if (!d) { snprintf(f->status, sizeof f->status, "Tidak bisa membuka folder"); return; }
    struct dirent *de;
    int cap = 0;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (de->d_name[0] == '.' && !f->hidden) continue;
        if (f->n == cap) { cap = cap ? cap * 2 : 64; Ent *ne = realloc(f->e, sizeof(Ent) * cap); if (!ne) break; f->e = ne; }
        Ent *e = &f->e[f->n++];
        memset(e, 0, sizeof *e);
        snprintf(e->name, sizeof e->name, "%s", de->d_name);
        char p[1300];
        snprintf(p, sizeof p, "%s/%s", strcmp(f->cwd, "/") ? f->cwd : "", de->d_name);
        struct stat st;
        if (!stat(p, &st)) {
            e->dir = S_ISDIR(st.st_mode);
            e->exec = !e->dir && (st.st_mode & 0111);
            e->size = st.st_size;
            e->mtime = st.st_mtime;
        }
    }
    closedir(d);
    qsort(f->e, f->n, sizeof(Ent), ent_cmp);
    f->sel = f->n ? 0 : -1;
    fm_sel_snap(w);   /* folder change is a page change: selection pill snaps, not slides */
    f->scroll = 0;
    f->status[0] = 0;
    const char *base = strrchr(f->cwd, '/');
    base = (base && base[1]) ? base + 1 : f->cwd;
    wm_set_title(w, !strcmp(f->cwd, "/root") ? "Rumah" : base);
}

static void go(Window *w, const char *path, int record)
{
    Fm *f = w->data;
    char real[1024];
    if (!realpath(path, real)) snprintf(real, sizeof real, "%s", path);
    struct stat st;
    if (stat(real, &st) || !S_ISDIR(st.st_mode)) {
        if (!strcmp(path, "/root/Downloads")) { mkdir(path, 0755); if (stat(path, &st)) return; }
        else return;
    }
    snprintf(f->cwd, sizeof f->cwd, "%s", real);
    if (record) {
        if (f->hpos < f->nhist - 1) f->nhist = f->hpos + 1;
        if (f->nhist == 32) { memmove(f->hist[0], f->hist[1], sizeof f->hist[0] * 31); f->nhist--; }
        snprintf(f->hist[f->nhist], sizeof f->hist[0], "%s", real);
        f->hpos = f->nhist++;
    }
    fm_load(w);
    fm_side_retarget(w);
    wm_window_dirty(w);
}

static void path_of(Fm *f, int i, char *out, size_t n)
{
    snprintf(out, n, "%s/%s", strcmp(f->cwd, "/") ? f->cwd : "", f->e[i].name);
}

static void fm_open_sel(Window *w, int in_editor)
{
    Fm *f = w->data;
    if (f->sel < 0 || f->sel >= f->n) return;
    char p[1300];
    path_of(f, f->sel, p, sizeof p);
    if (f->e[f->sel].dir) go(w, p, 1);
    else if (in_editor) editor_open(p);
    else open_path(p);
}

static void human(off_t s, char *b, size_t n)
{
    if (s < 1024) snprintf(b, n, "%lld B", (long long)s);
    else if (s < 1024 * 1024) snprintf(b, n, "%.1f KB", s / 1024.0);
    else if (s < 1024LL * 1024 * 1024) snprintf(b, n, "%.1f MB", s / 1048576.0);
    else snprintf(b, n, "%.1f GB", s / 1073741824.0);
}

static int list_rows(Window *w) { return MAX((w->surf.h - TOOL_H - HEAD_H - FOOT_H - (((Fm *)w->data)->bar.active ? SC(36) : 0)) / ROW_H, 1); }

static void fm_draw(Window *w)
{
    Fm *f = w->data;
    Surface *s = &w->surf;
    fill_rect(s, 0, 0, s->w, s->h, T.bg);
    /* sidebar */
    fill_rect(s, 0, 0, SIDE_W, s->h, T.dark ? HEX(0x26262A) : HEX(0xEFEEF2));
    fill_rect(s, SIDE_W - 1, 0, 1, s->h, T.sep);
    int y = SC(12);
    text_draw_mid(s, FONT_UI_BOLD, SC(11), SC(16), y, SC(18), "Favorit", T.text2);
    y += SC(22);
    for (int i = 0; i < COUNT(PLACES); i++) {
        if (!PLACES[i].label) {
            y += SC(10);
            text_draw_mid(s, FONT_UI_BOLD, SC(11), SC(16), y, SC(18), "Lokasi", T.text2);
            y += SC(22);
            continue;
        }
        int on = !strcmp(f->cwd, PLACES[i].path);
        double slogical = on ? 1.0 : 0.0;
        double sfrac = widget_disp(w, 100 + i, slogical, &f->side_disp[i], &f->side_init[i], &f->side_slot[i]);
        sfrac = CLAMP(sfrac, 0.0, 1.0);
        if (sfrac > 0.001)
            fill_rrect(s, SC(8), y, SIDE_W - SC(16), SC(28), SC(6),
                       T.dark ? ARGB((int)lrint(60 * sfrac), 255, 255, 255) : ARGB((int)lrint(28 * sfrac), 0, 0, 0));
        widget_dirty(w, (Rect){ SC(8), y, SIDE_W - SC(16), SC(28) }, sfrac, slogical);
        draw_file_icon(s, SC(16), y + SC(6), SC(16), 1, PLACES[i].label);
        text_draw_mid(s, FONT_UI, SC(13), SC(40), y, SC(28), PLACES[i].label, T.text);
        y += SC(30);
    }

    /* toolbar */
    int x0 = SIDE_W;
    fill_rect(s, x0, 0, s->w - x0, TOOL_H, T.bg);
    int can_back = f->hpos > 0, can_fwd = f->hpos < f->nhist - 1;
    u32 on = T.text, off = ALPHA(T.text2, 110);
    int bx = x0 + SC(14), cy = TOOL_H / 2;
    draw_line(s, bx + SC(9), cy - SC(6), bx + SC(3), cy, SC(2), can_back ? on : off);
    draw_line(s, bx + SC(3), cy, bx + SC(9), cy + SC(6), SC(2), can_back ? on : off);
    bx += SC(30);
    draw_line(s, bx + SC(3), cy - SC(6), bx + SC(9), cy, SC(2), can_fwd ? on : off);
    draw_line(s, bx + SC(9), cy, bx + SC(3), cy + SC(6), SC(2), can_fwd ? on : off);
    bx += SC(30);
    text_draw_fit(s, FONT_UI_BOLD, SC(15), bx, 0, TOOL_H, s->w - bx - SC(120), f->cwd, T.text);
    Rect tb = { s->w - SC(104), SC(9), SC(90), SC(26) };
    draw_button(s, tb, "Terminal", 0);
    fill_rect(s, x0, TOOL_H - 1, s->w - x0, 1, T.sep);

    int top = TOOL_H;
    if (f->bar.active) {
        if (f->bar.purpose == FP_DELETE) {
            fill_rect(s, x0, top, s->w - x0, SC(36), T.dark ? HEX(0x3A2A2A) : HEX(0xFFF1F0));
            text_draw_mid(s, FONT_UI_BOLD, SC(13), x0 + SC(12), top, SC(36), f->bar.label, HEX(0xE5484D));
        } else inputbar_draw(&f->bar, s, (Rect){ x0, top, s->w - x0, SC(36) });
        top += f->bar.purpose == FP_DELETE ? SC(36) : inputbar_disp_h(&f->bar);
        if (top < TOOL_H + SC(36)) wm_window_dirty(w);   /* keep frames flowing while bar animates in */
    }
    /* header kolom */
    int cname = x0 + SC(16), csize = s->w - SC(250), cdate = s->w - SC(160);
    text_draw_mid(s, FONT_UI_BOLD, SC(12), cname + SC(26), top, HEAD_H, "Nama", T.text2);
    text_draw_mid(s, FONT_UI_BOLD, SC(12), csize, top, HEAD_H, "Ukuran", T.text2);
    text_draw_mid(s, FONT_UI_BOLD, SC(12), cdate, top, HEAD_H, "Diubah", T.text2);
    fill_rect(s, x0, top + HEAD_H - 1, s->w - x0, 1, T.sep);
    top += HEAD_H;

    int rows = list_rows(w);
    gfx_clip((Rect){ x0, top, s->w - x0, s->h - top - FOOT_H });
    int near_sel = -1;
    if (f->n > 0 && f->sel >= 0) {
        double sd = widget_disp(w, 1, f->sel, &f->sel_disp, &f->sel_init, &f->sel_slot);
        sd = CLAMP(sd, 0.0, (double)(f->n - 1));
        f->sel_disp = sd;
        near_sel = (int)lrint(sd);
        int pry = top + (int)((sd - f->scroll) * ROW_H);
        fill_rrect(s, x0 + SC(6), pry, s->w - x0 - SC(12), ROW_H, SC(5),
                   wm_focused() == w ? T.accent : (T.dark ? HEX(0x464649) : HEX(0xDCDCE0)));
        widget_dirty(w, (Rect){ x0, top, s->w - x0, s->h - top - FOOT_H }, sd, f->sel);
    } else {
        f->sel_disp = -1;
    }
    for (int r = 0; r < rows + 1; r++) {
        int i = f->scroll + r;
        if (i >= f->n) break;
        Ent *e = &f->e[i];
        int ry = top + r * ROW_H;
        int sel = i == near_sel;
        if (i % 2 && i != f->sel && i != near_sel)
            fill_rect(s, x0, ry, s->w - x0, ROW_H, T.dark ? ARGB(10, 255, 255, 255) : ARGB(9, 0, 0, 0));
        u32 tc = sel && wm_focused() == w ? T.sel_text : T.text;
        u32 tc2 = sel && wm_focused() == w ? ARGB(220, 255, 255, 255) : T.text2;
        draw_file_icon(s, cname, ry + SC(5), SC(16), e->dir, e->name);
        text_draw_fit(s, FONT_UI, SC(13), cname + SC(26), ry, ROW_H, csize - cname - SC(40), e->name, tc);
        char b[64];
        if (e->dir) snprintf(b, sizeof b, "\xE2\x80\x94");
        else human(e->size, b, sizeof b);
        text_draw_mid(s, FONT_UI, SC(12), csize, ry, ROW_H, b, tc2);
        struct tm tm;
        localtime_r(&e->mtime, &tm);
        strftime(b, sizeof b, "%d/%m/%Y %H.%M", &tm);
        text_draw_mid(s, FONT_UI, SC(12), cdate, ry, ROW_H, b, tc2);
    }
    gfx_noclip(s);
    if (!f->n) text_draw_center(s, FONT_UI, SC(13), (Rect){ x0, top, s->w - x0, SC(80) }, "Folder kosong", T.text2);

    /* kaki */
    int fy = s->h - FOOT_H;
    fill_rect(s, x0, fy, s->w - x0, FOOT_H, T.bg2);
    fill_rect(s, x0, fy, s->w - x0, 1, T.sep);
    char b[256];
    if (f->status[0]) snprintf(b, sizeof b, "%s", f->status);
    else snprintf(b, sizeof b, "%d item", f->n);
    text_draw_center(s, FONT_UI, SC(12), (Rect){ x0, fy, s->w - x0, FOOT_H }, b, T.text2);
}

static void ensure_sel_visible(Window *w)
{
    Fm *f = w->data;
    int rows = list_rows(w);
    if (f->sel < f->scroll) f->scroll = f->sel;
    if (f->sel >= f->scroll + rows) f->scroll = f->sel - rows + 1;
    f->scroll = MAX(f->scroll, 0);
}

static int rm_cb(const char *p, const struct stat *sb, int flag, struct FTW *ftw)
{
    (void)sb; (void)flag; (void)ftw;
    return remove(p);
}

static void select_name(Window *w, const char *name)
{
    Fm *f = w->data;
    for (int i = 0; i < f->n; i++) if (!strcmp(f->e[i].name, name)) { f->sel = i; fm_sel_retarget(w); ensure_sel_visible(w); }
}

static void bar_done(Window *w, int ok)
{
    Fm *f = w->data;
    int purpose = f->bar.purpose;
    f->bar.active = 0;
    if (!ok || purpose == FP_DELETE) { wm_window_dirty(w); return; }
    char *t = f->bar.text, p[1300], q[1300];
    if (!*t || strchr(t, '/')) { if (purpose != FP_GOTO) { wm_window_dirty(w); return; } }
    snprintf(p, sizeof p, "%s/%s", strcmp(f->cwd, "/") ? f->cwd : "", t);
    switch (purpose) {
    case FP_NEWDIR:
        if (mkdir(p, 0755)) snprintf(f->status, sizeof f->status, "Gagal membuat folder");
        else { fm_load(w); select_name(w, t); }
        break;
    case FP_NEWFILE: {
        FILE *fp = fopen(p, "a");
        if (fp) { fclose(fp); fm_load(w); select_name(w, t); editor_open(p); }
        else snprintf(f->status, sizeof f->status, "Gagal membuat berkas");
        break;
    }
    case FP_RENAME:
        if (f->sel >= 0) {
            path_of(f, f->sel, q, sizeof q);
            if (rename(q, p)) snprintf(f->status, sizeof f->status, "Gagal mengganti nama");
            else { fm_load(w); select_name(w, t); }
        }
        break;
    case FP_GOTO: go(w, t, 1); break;
    }
    wm_window_dirty(w);
}

static void fm_action(Window *w, int act)
{
    Fm *f = w->data;
    char p[1300];
    switch (act) {
    case 1001: files_open(f->cwd); return;
    case 1002: inputbar_start(&f->bar, FP_NEWDIR, "Nama folder:", "Folder Baru"); break;
    case 1003: inputbar_start(&f->bar, FP_NEWFILE, "Nama berkas:", "baru.c"); break;
    case 1004: fm_open_sel(w, 0); break;
    case 1005: fm_open_sel(w, 1); break;
    case 1006: terminal_open(f->cwd, NULL); return;
    case 1007: if (f->sel >= 0) inputbar_start(&f->bar, FP_RENAME, "Nama baru:", f->e[f->sel].name); break;
    case 1008:
        if (f->sel >= 0) {
            char l[64];
            snprintf(l, sizeof l, "Hapus \xE2\x80\x9C%.24s\xE2\x80\x9D permanen? (Y / N)", f->e[f->sel].name);
            inputbar_start(&f->bar, FP_DELETE, l, "");
        }
        break;
    case 1009: inputbar_start(&f->bar, FP_GOTO, "Pergi ke:", f->cwd); break;
    case 1010: f->hidden = !f->hidden; fm_load(w); wm_menus_changed(); break;
    case 1011: fm_load(w); break;
    case 1020: if (f->hpos > 0) { f->hpos--; go(w, f->hist[f->hpos], 0); } break;
    case 1021: if (f->hpos < f->nhist - 1) { f->hpos++; go(w, f->hist[f->hpos], 0); } break;
    case 1022: {
        snprintf(p, sizeof p, "%s", f->cwd);
        char *sl = strrchr(p, '/');
        char prev[256];
        snprintf(prev, sizeof prev, "%s", sl ? sl + 1 : "");
        if (sl == p) p[1] = 0; else if (sl) *sl = 0;
        go(w, p, 1);
        select_name(w, prev);
        break;
    }
    case 1023: go(w, "/root", 1); break;
    case 1024: go(w, "/root/Projects", 1); break;
    }
    wm_window_dirty(w);
}

static void fm_key(Window *w, Event *e)
{
    Fm *f = w->data;
    int k = e->key, cmd = is_cmd(e);
    if (f->bar.active) {
        if (f->bar.purpose == FP_DELETE) {
            if (k == KEY_Y && f->sel >= 0) {
                char p[1300];
                path_of(f, f->sel, p, sizeof p);
                int sel = f->sel;
                if (nftw(p, rm_cb, 16, FTW_DEPTH | FTW_PHYS)) snprintf(f->status, sizeof f->status, "Gagal menghapus");
                f->bar.active = 0;
                fm_load(w);
                f->sel = MIN(sel, f->n - 1);
                fm_sel_retarget(w);
            } else if (k == KEY_N || k == KEY_ESC) f->bar.active = 0;
            wm_window_dirty(w);
            return;
        }
        int r = inputbar_key(&f->bar, e);
        if (r) bar_done(w, r == 1);
        else wm_window_dirty(w);
        return;
    }
    if (cmd && (e->mods & MOD_SHIFT) && k == KEY_N) { fm_action(w, 1002); return; }
    if (cmd && k == KEY_N) { fm_action(w, 1001); return; }
    if (cmd && k == KEY_H) { fm_action(w, 1010); return; }
    if (cmd && k == KEY_L) { fm_action(w, 1009); return; }
    if (cmd && k == KEY_W) { wm_close(w, 0); return; }
    if ((cmd || (e->mods & MOD_ALT)) && k == KEY_UP) { fm_action(w, 1022); return; }
    if ((cmd || (e->mods & MOD_ALT)) && k == KEY_LEFT) { fm_action(w, 1020); return; }
    if ((cmd || (e->mods & MOD_ALT)) && k == KEY_RIGHT) { fm_action(w, 1021); return; }
    if (cmd && k == KEY_DOWN) { fm_action(w, 1004); return; }
    switch (k) {
    case KEY_UP: if (f->sel > 0) f->sel--; break;
    case KEY_DOWN: if (f->sel < f->n - 1) f->sel++; break;
    case KEY_HOME: f->sel = f->n ? 0 : -1; break;
    case KEY_END: f->sel = f->n - 1; break;
    case KEY_PAGEUP: f->sel = MAX(f->sel - list_rows(w), 0); break;
    case KEY_PAGEDOWN: f->sel = MIN(f->sel + list_rows(w), f->n - 1); break;
    case KEY_ENTER: case KEY_KPENTER: fm_action(w, 1004); return;
    case KEY_BACKSPACE: fm_action(w, 1022); return;
    case KEY_DELETE: fm_action(w, 1008); return;
    case KEY_F2: fm_action(w, 1007); return;
    case KEY_F5: fm_action(w, 1011); return;
    default:
        if (e->ch > 32 && !(e->mods & (MOD_CTRL | MOD_SUPER | MOD_ALT))) {   /* lompat ke huruf awal */
            for (int i = 1; i <= f->n; i++) {
                int j = (f->sel + i) % f->n;
                if (tolower((unsigned char)f->e[j].name[0]) == tolower(e->ch)) { f->sel = j; break; }
            }
        } else return;
    }
    fm_sel_retarget(w);
    ensure_sel_visible(w);
    wm_window_dirty(w);
}

static void fm_mouse(Window *w, Event *e, int x, int y)
{
    Fm *f = w->data;
    if (e->type == E_SCROLL) {
        f->scroll = CLAMP(f->scroll - e->dy * 3, 0, MAX(f->n - list_rows(w), 0));
        wm_window_dirty(w);
        return;
    }
    if (e->type != E_DOWN) return;
    if (x < SIDE_W) {
        int yy = SC(34);
        for (int i = 0; i < COUNT(PLACES); i++) {
            if (!PLACES[i].label) { yy += SC(32); continue; }
            if (y >= yy && y < yy + SC(30)) { go(w, PLACES[i].path, 1); return; }
            yy += SC(30);
        }
        return;
    }
    if (y < TOOL_H) {
        int bx = SIDE_W + SC(8);
        if (x >= bx && x < bx + SC(28)) fm_action(w, 1020);
        else if (x >= bx + SC(30) && x < bx + SC(58)) fm_action(w, 1021);
        else if (x >= w->surf.w - SC(104) && x < w->surf.w - SC(14)) fm_action(w, 1006);
        return;
    }
    int top = TOOL_H + HEAD_H + (f->bar.active ? SC(36) : 0);
    if (y < top || y >= w->surf.h - FOOT_H) return;
    int i = f->scroll + (y - top) / ROW_H;
    if (i >= f->n) { f->sel = -1; fm_sel_retarget(w); wm_window_dirty(w); return; }
    f->sel = i;
    fm_sel_retarget(w);
    if (e->clicks == 2 && e->button == 1) fm_open_sel(w, 0);
    if (e->button == 3) fm_open_sel(w, 1);
    wm_window_dirty(w);
}

static void fm_destroy(Window *w) { Fm *f = w->data; free(f->e); free(f); }

static void fm_tick(Window *w)
{
    /* segarkan bila isi folder berubah (mis. dari terminal) */
    Fm *f = w->data;
    static int count;
    if (++count % 3) return;
    DIR *d = opendir(f->cwd);
    if (!d) return;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (de->d_name[0] == '.' && !f->hidden) continue;
        n++;
    }
    closedir(d);
    if (n != f->n && !f->bar.active) {
        char keep[256] = "";
        if (f->sel >= 0 && f->sel < f->n) snprintf(keep, sizeof keep, "%s", f->e[f->sel].name);
        fm_load(w);
        if (keep[0]) select_name(w, keep);
        wm_window_dirty(w);
    }
}

static int fm_menus(Window *w, Menu *m, int max)
{
    Fm *f = w->data;
    if (max < 3) return 0;
    m[0] = (Menu){ "Berkas", {
        { "Jendela Baru", "Ctrl+N", 1001, 0 }, { "Folder Baru", "Ctrl+Shift+N", 1002, 0 }, { "Berkas Baru\xE2\x80\xA6", NULL, 1003, 0 },
        { NULL, NULL, 0, MI_SEP },
        { "Buka", "Enter", 1004, 0 }, { "Buka di Kode", "Klik kanan", 1005, 0 }, { "Buka Terminal di Sini", NULL, 1006, 0 },
        { NULL, NULL, 0, MI_SEP },
        { "Ganti Nama\xE2\x80\xA6", "F2", 1007, 0 }, { "Hapus", "Delete", 1008, 0 } }, 10 };
    m[1] = (Menu){ "Tampilan", { { "Tampilkan Berkas Tersembunyi", "Ctrl+H", 1010, f->hidden ? MI_CHECKED : 0 },
                                 { "Segarkan", "F5", 1011, 0 } }, 2 };
    m[2] = (Menu){ "Pergi", { { "Kembali", "Alt+Kiri", 1020, 0 }, { "Maju", "Alt+Kanan", 1021, 0 },
                              { "Folder Induk", "Backspace", 1022, 0 }, { NULL, NULL, 0, MI_SEP },
                              { "Rumah", NULL, 1023, 0 }, { "Proyek", NULL, 1024, 0 }, { "Pergi ke Folder\xE2\x80\xA6", "Ctrl+L", 1009, 0 } }, 7 };
    return 3;
}

const AppClass APP_FILES = {
    .name = "Berkas", .icon = IC_FILES,
    .draw = fm_draw, .key = fm_key, .mouse = fm_mouse, .destroy = fm_destroy,
    .tick = fm_tick, .menus = fm_menus, .action = fm_action,
};

Window *files_open(const char *dir)
{
    Fm *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    Window *w = wm_open(&APP_FILES, SC(820), SC(500));
    if (!w) { free(f); return NULL; }
    w->data = f;
    go(w, dir ? dir : "/root", 1);
    if (!f->cwd[0]) go(w, "/", 1);
    wm_focus(w);
    return w;
}
