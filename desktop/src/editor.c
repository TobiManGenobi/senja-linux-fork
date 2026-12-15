/* editor.c - "Kode": editor kode grafis dengan syntax highlighting */
#include "sde.h"
#include <ctype.h>
#include <unistd.h>
#include <sys/stat.h>

typedef struct { char *s; int len, cap; } Line;
typedef struct { char *text; int cx, cy; } Snap;

enum { C_NORM, C_KW, C_TYPE, C_STR, C_COM, C_NUM, C_PRE, C_FUNC };
static const u32 SYN[] = { 0xE4E4EC, 0xFF7AB6, 0x6CD4FF, 0xA8E28B, 0x707792, 0xF7C873, 0xFF9E64, 0x82AAFF };
#define E_BG 0x1E1E26
#define E_GUT 0x5C5C72
#define E_CURLINE 0x272733
#define E_SEL 0x34446A

typedef struct {
    const char *name, *exts, *kw, *types, *lc, *bc0, *bc1;
    int preproc, triple, backtick;
} Lang;

static const Lang LANGS[] = {
    { "Teks Biasa", "", "", "", NULL, NULL, NULL, 0, 0, 0 },
    { "C/C++", " c h cc cpp cxx hpp hh ino ",
      " if else for while do switch case default break continue return goto sizeof typedef struct union enum static extern const volatile inline register restrict auto class public private protected virtual template typename namespace using new delete this true false nullptr NULL try catch throw operator friend override constexpr ",
      " int char short long float double void unsigned signed bool size_t ssize_t uint8_t uint16_t uint32_t uint64_t int8_t int16_t int32_t int64_t FILE string std vector map auto u8 u32 ",
      "//", "/*", "*/", 1, 0, 0 },
    { "Python", " py pyw ",
      " def class if elif else for while in not and or is return import from as with try except finally raise pass break continue lambda yield global nonlocal assert del async await True False None print self ",
      " int float str list dict set tuple bool bytes object range len type ",
      "#", NULL, NULL, 0, 1, 0 },
    { "JavaScript", " js mjs cjs ts tsx jsx json ",
      " function var let const if else for while do switch case default break continue return new delete typeof instanceof in of class extends super this import export from as async await try catch finally throw yield true false null undefined ",
      " number string boolean any void never unknown Object Array Promise Map Set interface type enum ",
      "//", "/*", "*/", 0, 0, 1 },
    { "Go", " go ",
      " break case chan const continue default defer else fallthrough for func go goto if import interface map package range return select struct switch type var true false nil iota ",
      " int int8 int16 int32 int64 uint uint8 uint16 uint32 uint64 float32 float64 string bool byte rune error any ",
      "//", "/*", "*/", 0, 0, 1 },
    { "Rust", " rs ",
      " as break const continue crate else enum extern false fn for if impl in let loop match mod move mut pub ref return self Self static struct super trait true type unsafe use where while async await dyn ",
      " i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize f32 f64 bool char str String Vec Option Result Box ",
      "//", "/*", "*/", 0, 0, 0 },
    { "Lua", " lua ",
      " and break do else elseif end false for function goto if in local nil not or repeat return then true until while ",
      " print pairs ipairs table string math io os require ",
      "--", "--[[", "]]", 0, 0, 0 },
    { "Shell", " sh bash ash profile shrc ",
      " if then else elif fi for while until do done case esac in function return exit export local readonly set unset shift break continue echo printf read cd test ",
      "", "#", NULL, NULL, 0, 0, 1 },
    { "Makefile", " mk makefile ",
      " ifeq ifneq ifdef ifndef else endif include define endef export override ",
      " PHONY CC CFLAGS LDFLAGS LDLIBS ", "#", NULL, NULL, 0, 0, 0 },
    { "Markdown", " md markdown ", "", "", NULL, NULL, NULL, 0, 0, 1 },
};
enum { L_TEXT, L_C, L_PY, L_JS, L_GO, L_RS, L_LUA, L_SH, L_MAKE, L_MD };

enum { P_NONE, P_FIND, P_GOTO, P_OPEN, P_SAVEAS, P_CLOSE, P_RUN_SAVE };
#define UNDO_MAX 200

typedef struct {
    char path[512];
    Line *ln;
    int n, cap;
    int cx, cy, want;
    int ax, ay, sel;
    int top, left;
    int modified;
    int lang, use_tabs;
    Snap undo[UNDO_MAX], redo[UNDO_MAX];
    int nundo, nredo, last_op;
    long last_undo_t;
    int last_undo_line;
    InputBar bar;
    char status[200];
    long status_t;
    int fs, cw, chh, asc, gutter;
    int dragging;
    char last_find[256];
} Ed;

/* --------------------------------------------------------------- buffer */
static void set_status(Ed *d, const char *msg);

static int line_reserve(Line *l, int n)
{
    if (n + 1 <= l->cap) return 1;
    int c = MAX(l->cap * 2, n + 16);
    char *s = realloc(l->s, c);
    if (!s) return 0;
    l->s = s;
    l->cap = c;
    return 1;
}

static int line_set(Line *l, const char *s, int n)
{
    if (!line_reserve(l, n)) return 0;
    memcpy(l->s, s, n);
    l->len = n;
    l->s[n] = 0;
    return 1;
}

static int lines_insert(Ed *d, int at, int count)
{
    if (d->n + count > d->cap) {
        int c = MAX(d->cap * 2, d->n + count + 64);
        Line *nl = realloc(d->ln, sizeof(Line) * c);
        if (!nl) return 0;
        d->ln = nl;
        d->cap = c;
    }
    memmove(&d->ln[at + count], &d->ln[at], sizeof(Line) * (d->n - at));
    for (int i = 0; i < count; i++) { d->ln[at + i] = (Line){ 0 }; line_set(&d->ln[at + i], "", 0); }
    d->n += count;
    return 1;
}

static void lines_delete(Ed *d, int at, int count)
{
    for (int i = 0; i < count; i++) free(d->ln[at + i].s);
    memmove(&d->ln[at], &d->ln[at + count], sizeof(Line) * (d->n - at - count));
    d->n -= count;
    if (d->n == 0 && !lines_insert(d, 0, 1)) set_status(d, "Memori habis");
}

static void set_text(Ed *d, const char *t)
{
    for (int i = 0; i < d->n; i++) free(d->ln[i].s);
    d->n = 0;
    const char *p = t;
    for (;;) {
        const char *nl = strchr(p, '\n');
        int len = nl ? (int)(nl - p) : (int)strlen(p);
        int l2 = len;
        if (l2 > 0 && p[l2 - 1] == '\r') l2--;
        if (!lines_insert(d, d->n, 1)) { set_status(d, "Memori habis"); break; }
        if (!line_set(&d->ln[d->n - 1], p, l2)) { set_status(d, "Memori habis"); break; }
        if (!nl) break;
        p = nl + 1;
    }
    if (d->n == 0 && !lines_insert(d, 0, 1)) { /* coba sekali lagi; gagal pun kosong, dijaga di restore/gambar */ }
}

static char *get_text(Ed *d, size_t *outlen)
{
    size_t total = 0;
    for (int i = 0; i < d->n; i++) total += d->ln[i].len + 1;
    char *t = malloc(total + 1), *p = t;
    if (!t) return NULL;
    for (int i = 0; i < d->n; i++) {
        memcpy(p, d->ln[i].s, d->ln[i].len);
        p += d->ln[i].len;
        if (i < d->n - 1) *p++ = '\n';
    }
    *p = 0;
    if (outlen) *outlen = p - t;
    return t;
}

/* --------------------------------------------------------------- kolom tampilan */
static int disp_col(Line *l, int idx)
{
    int c = 0;
    for (int i = 0; i < idx && i < l->len; i++) {
        unsigned char ch = l->s[i];
        if (ch == '\t') c = (c / 4 + 1) * 4;
        else if ((ch & 0xC0) != 0x80) c++;
    }
    return c;
}

static int idx_at_col(Line *l, int col)
{
    int c = 0, i = 0;
    while (i < l->len) {
        unsigned char ch = l->s[i];
        int nc = ch == '\t' ? (c / 4 + 1) * 4 : c + 1;
        if (nc > col) {
            if (col - c > nc - col) { i++; while (i < l->len && (l->s[i] & 0xC0) == 0x80) i++; }
            return i;
        }
        c = nc;
        i++;
        while (i < l->len && (l->s[i] & 0xC0) == 0x80) i++;
    }
    return l->len;
}

static int prev_idx(Line *l, int i) { if (i <= 0) return 0; i--; while (i > 0 && (l->s[i] & 0xC0) == 0x80) i--; return i; }
static int next_idx(Line *l, int i) { if (i >= l->len) return l->len; i++; while (i < l->len && (l->s[i] & 0xC0) == 0x80) i++; return i; }
static int is_word(int c) { return isalnum(c) || c == '_' || c >= 0x80; }

/* --------------------------------------------------------------- undo */
static void snap_free(Snap *s) { free(s->text); s->text = NULL; }

static void push_snap(Snap *arr, int *n, Snap s)
{
    if (*n == UNDO_MAX) { snap_free(&arr[0]); memmove(arr, arr + 1, sizeof(Snap) * (UNDO_MAX - 1)); (*n)--; }
    arr[(*n)++] = s;
}

static void undo_point(Ed *d, int op)
{
    if (op == 1 && d->last_op == 1) return;     /* ketikan beruntun digabung */
    if (op == 3 && d->last_op == 3 && d->nundo > 0 && d->last_undo_t > 0 && now_ms() - d->last_undo_t < 500 && d->cy == d->last_undo_line) {
        /* hapusan beruntun pada baris sama digabung: snapshot teratas adalah keadaan sebelum rentetan */
        d->last_op = op;
        d->last_undo_t = now_ms();
        for (int i = 0; i < d->nredo; i++) snap_free(&d->redo[i]);
        d->nredo = 0;
        return;
    }
    char *txt = get_text(d, NULL);
    if (!txt) { set_status(d, "Memori habis"); return; }
    d->last_op = op;
    Snap s = { txt, d->cx, d->cy };
    push_snap(d->undo, &d->nundo, s);
    d->last_undo_t = now_ms();
    d->last_undo_line = d->cy;
    for (int i = 0; i < d->nredo; i++) snap_free(&d->redo[i]);
    d->nredo = 0;
}

static void restore(Ed *d, Snap *from, int *nfrom, Snap *to, int *nto)
{
    if (!*nfrom) return;
    char *txt = get_text(d, NULL);
    if (txt) push_snap(to, nto, (Snap){ txt, d->cx, d->cy });
    else set_status(d, "Memori habis");
    Snap s = from[--(*nfrom)];
    if (s.text) set_text(d, s.text);
    d->cy = d->n ? CLAMP(s.cy, 0, d->n - 1) : 0;
    d->cx = d->n ? CLAMP(s.cx, 0, d->ln[d->cy].len) : 0;
    snap_free(&s);
    d->sel = 0;
    d->modified = 1;
    d->last_op = 0;
    d->last_undo_t = 0;
}

/* --------------------------------------------------------------- seleksi */
static void sel_range(Ed *d, int *x0, int *y0, int *x1, int *y1)
{
    if (d->ay < d->cy || (d->ay == d->cy && d->ax < d->cx)) { *x0 = d->ax; *y0 = d->ay; *x1 = d->cx; *y1 = d->cy; }
    else { *x0 = d->cx; *y0 = d->cy; *x1 = d->ax; *y1 = d->ay; }
}

static int has_sel(Ed *d) { return d->sel && (d->ax != d->cx || d->ay != d->cy); }

static char *sel_text(Ed *d, int *len)
{
    int x0, y0, x1, y1;
    sel_range(d, &x0, &y0, &x1, &y1);
    size_t total = 0;
    for (int y = y0; y <= y1; y++) total += d->ln[y].len + 1;
    char *t = malloc(total + 1), *p = t;
    if (!t) return NULL;
    for (int y = y0; y <= y1; y++) {
        int a = y == y0 ? x0 : 0, b = y == y1 ? x1 : d->ln[y].len;
        memcpy(p, d->ln[y].s + a, b - a);
        p += b - a;
        if (y != y1) *p++ = '\n';
    }
    *p = 0;
    *len = (int)(p - t);
    return t;
}

static void delete_sel(Ed *d)
{
    if (!has_sel(d)) { d->sel = 0; return; }
    int x0, y0, x1, y1;
    sel_range(d, &x0, &y0, &x1, &y1);
    Line *a = &d->ln[y0], *b = &d->ln[y1];
    int tail = b->len - x1;
    char *keep = malloc(tail + 1);
    if (!keep) { set_status(d, "Memori habis"); return; }
    memcpy(keep, b->s + x1, tail);
    if (!line_reserve(a, x0 + tail)) { free(keep); set_status(d, "Memori habis"); return; }
    memcpy(a->s + x0, keep, tail);
    a->len = x0 + tail;
    a->s[a->len] = 0;
    free(keep);
    if (y1 > y0) lines_delete(d, y0 + 1, y1 - y0);
    d->cx = x0; d->cy = y0;
    d->sel = 0;
    d->modified = 1;
}

static void insert_text(Ed *d, const char *t, int n)
{
    delete_sel(d);
    for (int i = 0; i < n;) {
        const char *nl = memchr(t + i, '\n', n - i);
        int seg = nl ? (int)(nl - (t + i)) : n - i;
        Line *l = &d->ln[d->cy];
        if (!line_reserve(l, l->len + seg)) { set_status(d, "Memori habis"); return; }
        memmove(l->s + d->cx + seg, l->s + d->cx, l->len - d->cx + 1);
        memcpy(l->s + d->cx, t + i, seg);
        l->len += seg;
        d->cx += seg;
        i += seg;
        if (nl) {
            if (!lines_insert(d, d->cy + 1, 1)) { set_status(d, "Memori habis"); return; }
            Line *cur = &d->ln[d->cy], *nx = &d->ln[d->cy + 1];
            if (!line_set(nx, cur->s + d->cx, cur->len - d->cx)) set_status(d, "Memori habis");
            cur->len = d->cx;
            cur->s[cur->len] = 0;
            d->cy++;
            d->cx = 0;
            i++;
        }
    }
    d->modified = 1;
}

/* --------------------------------------------------------------- tampilan */
static int text_rows(Window *w, Ed *d)
{
    int top = d->bar.active ? SC(36) : 0;
    return MAX((w->surf.h - top - SC(26)) / d->chh, 1);
}

static void ensure_visible(Window *w)
{
    Ed *d = w->data;
    int rows = text_rows(w, d);
    if (d->cy < d->top) d->top = d->cy;
    if (d->cy >= d->top + rows) d->top = d->cy - rows + 1;
    int cols = MAX((w->surf.w - d->gutter - SC(16)) / d->cw, 4);
    int col = disp_col(&d->ln[d->cy], d->cx);
    if (col < d->left) d->left = MAX(col - 4, 0);
    if (col >= d->left + cols) d->left = col - cols + 4;
}

static void update_title(Window *w)
{
    Ed *d = w->data;
    const char *base = d->path[0] ? (strrchr(d->path, '/') ? strrchr(d->path, '/') + 1 : d->path) : "Tanpa Judul";
    char t[300];
    snprintf(t, sizeof t, "%s%s", base, d->modified ? " \xE2\x80\x94 Diedit" : "");
    wm_set_title(w, t);
}

static void changed(Window *w)
{
    ensure_visible(w);
    update_title(w);
    wm_window_dirty(w);
}

static void set_status(Ed *d, const char *msg)
{
    snprintf(d->status, sizeof d->status, "%s", msg);
    d->status_t = now_ms();
}

static int in_list(const char *list, const char *w, int n)
{
    if (!list || !*list || n > 40) return 0;
    char needle[48];
    needle[0] = ' ';
    memcpy(needle + 1, w, n);
    needle[n + 1] = ' ';
    needle[n + 2] = 0;
    return strstr(list, needle) != NULL;
}

/* warnai satu baris; kembalikan status (1 = dalam komentar blok, 2/3 = string tiga kutip) */
static int highlight(const Lang *L, int lang, const char *s, int n, u8 *cls, int st)
{
    int i = 0;
    memset(cls, C_NORM, n);
    if (lang == L_MD) {
        if (n && s[0] == '#') { memset(cls, C_KW, n); return 0; }
        if (n > 2 && !strncmp(s, "```", 3)) { memset(cls, C_STR, n); return !st; }
        if (st) { memset(cls, C_STR, n); return st; }
        for (i = 0; i < n; i++)
            if (s[i] == '`') { int j = i + 1; while (j < n && s[j] != '`') j++; memset(cls + i, C_STR, MIN(j + 1, n) - i); i = j; }
        return 0;
    }
    if (L->preproc) {
        int k = 0;
        while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < n && s[k] == '#' && !st) {
            int j = k;
            while (j < n && !(s[j] == '/' && j + 1 < n && (s[j + 1] == '/' || s[j + 1] == '*'))) j++;
            memset(cls + k, C_PRE, j - k);
            /* string <...> atau "..." pada #include */
            for (int q = k; q < j; q++)
                if (s[q] == '<' || s[q] == '"') { char e = s[q] == '<' ? '>' : '"'; int r = q + 1; while (r < j && s[r] != e) r++; memset(cls + q, C_STR, MIN(r + 1, j) - q); q = r; }
            i = j;
        }
    }
    while (i < n) {
        if (st == 1) {
            int e = -1, bl = (int)strlen(L->bc1);
            for (int j = i; j + bl <= n; j++) if (!strncmp(s + j, L->bc1, bl)) { e = j + bl; break; }
            int end = e < 0 ? n : e;
            memset(cls + i, C_COM, end - i);
            i = end;
            if (e >= 0) st = 0;
            continue;
        }
        if (st == 2 || st == 3) {
            const char *q = st == 2 ? "\"\"\"" : "'''";
            int e = -1;
            for (int j = i; j + 3 <= n; j++) if (!strncmp(s + j, q, 3)) { e = j + 3; break; }
            int end = e < 0 ? n : e;
            memset(cls + i, C_STR, end - i);
            i = end;
            if (e >= 0) st = 0;
            continue;
        }
        char c = s[i];
        if (L->bc0 && !strncmp(s + i, L->bc0, strlen(L->bc0))) { st = 1; memset(cls + i, C_COM, strlen(L->bc0)); i += (int)strlen(L->bc0); continue; }
        if (L->lc && !strncmp(s + i, L->lc, strlen(L->lc))) {
            if (lang == L_SH && i > 0 && s[i - 1] != ' ' && s[i - 1] != '\t') { i++; continue; }
            memset(cls + i, C_COM, n - i);
            break;
        }
        if (L->triple && (!strncmp(s + i, "\"\"\"", 3) || !strncmp(s + i, "'''", 3))) {
            st = s[i] == '"' ? 2 : 3;
            memset(cls + i, C_STR, 3);
            i += 3;
            continue;
        }
        if (c == '"' || c == '\'' || (c == '`' && L->backtick)) {
            int j = i + 1;
            while (j < n && s[j] != c) { if (s[j] == '\\') j++; j++; }
            int end = MIN(j + 1, n);
            if (lang == L_RS && c == '\'' && end - i > 4) { i++; continue; }   /* lifetime 'a */
            memset(cls + i, C_STR, end - i);
            i = end;
            continue;
        }
        if (lang == L_SH && c == '$') {
            int j = i + 1;
            if (j < n && s[j] == '{') { while (j < n && s[j] != '}') j++; j++; }
            else while (j < n && (is_word((unsigned char)s[j]) || s[j] == '?' || s[j] == '@')) j++;
            memset(cls + i, C_TYPE, MIN(j, n) - i);
            i = MIN(j, n);
            continue;
        }
        if (isdigit((unsigned char)c) && (i == 0 || !is_word((unsigned char)s[i - 1]))) {
            int j = i;
            while (j < n && (isalnum((unsigned char)s[j]) || s[j] == '.' || s[j] == '_')) j++;
            memset(cls + i, C_NUM, j - i);
            i = j;
            continue;
        }
        if (is_word((unsigned char)c)) {
            int j = i;
            while (j < n && is_word((unsigned char)s[j])) j++;
            int len = j - i;
            u8 k = C_NORM;
            if (in_list(L->kw, s + i, len)) k = C_KW;
            else if (in_list(L->types, s + i, len)) k = C_TYPE;
            else {
                int q = j;
                while (q < n && s[q] == ' ') q++;
                if (q < n && s[q] == '(' && lang != L_TEXT) k = C_FUNC;
            }
            memset(cls + i, k, len);
            i = j;
            continue;
        }
        i++;
    }
    if (st == 1 && L->lc && !strcmp(L->lc, "--")) {}   /* lua: biarkan */
    return st;
}

/* pindai status multi-baris satu baris tanpa array kelas/pencarian kata kunci;
 * meniru status kembalian highlight() (1 komentar blok, 2/3 string tiga kutip, pagar kode Markdown) */
static int scan_state(const Lang *L, int lang, const char *s, int n, int st)
{
    if (lang == L_MD) {
        if (n && s[0] == '#') return 0;
        if (n > 2 && !strncmp(s, "```", 3)) return !st;
        return st;
    }
    int i = 0;
    if (L->preproc && !st) {                    /* baris preprocessor: lompat seperti highlight() */
        int k = 0;
        while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < n && s[k] == '#') {
            int j = k;
            while (j < n && !(s[j] == '/' && j + 1 < n && (s[j + 1] == '/' || s[j + 1] == '*'))) j++;
            i = j;
        }
    }
    while (i < n) {
        if (st == 1) {
            const char *q = L->bc1;
            int bl = q ? (int)strlen(q) : 0, e = -1;
            if (bl)
                for (int j = i; j + bl <= n; j++)
                    if (!strncmp(s + j, q, bl)) { e = j + bl; break; }
            i = e < 0 ? n : e;
            if (e >= 0) st = 0;
            continue;
        }
        if (st == 2 || st == 3) {
            const char *q = st == 2 ? "\"\"\"" : "'''";
            int e = -1;
            for (int j = i; j + 3 <= n; j++)
                if (!strncmp(s + j, q, 3)) { e = j + 3; break; }
            i = e < 0 ? n : e;
            if (e >= 0) st = 0;
            continue;
        }
        if (L->bc0 && i + (int)strlen(L->bc0) <= n && !strncmp(s + i, L->bc0, strlen(L->bc0))) { st = 1; i += (int)strlen(L->bc0); continue; }
        if (L->lc && i + (int)strlen(L->lc) <= n && !strncmp(s + i, L->lc, strlen(L->lc))) {
            if (lang == L_SH && i > 0 && s[i - 1] != ' ' && s[i - 1] != '\t') { i++; continue; }
            break;                              /* sisa baris adalah komentar sebaris */
        }
        if (L->triple && i + 3 <= n && (!strncmp(s + i, "\"\"\"", 3) || !strncmp(s + i, "'''", 3))) {
            st = s[i] == '"' ? 2 : 3;
            i += 3;
            continue;
        }
        char c = s[i];
        if (c == '"' || c == '\'' || (c == '`' && L->backtick)) {
            int j = i + 1;
            while (j < n && s[j] != c) { if (s[j] == '\\') j++; j++; }
            int end = MIN(j + 1, n);
            if (lang == L_RS && c == '\'' && end - i > 4) { i++; continue; }   /* lifetime 'a */
            i = end;
            continue;
        }
        i++;
    }
    return st;
}

static void ed_draw(Window *w)
{
    Ed *d = w->data;
    Surface *s = &w->surf;
    const Lang *L = &LANGS[d->lang];
    fill_rect(s, 0, 0, s->w, s->h, HEX(E_BG));
    int y0 = 0;
    if (d->bar.active) {
        Theme save = T;
        T.bg2 = HEX(0x2A2A35); T.bg = HEX(0x1A1A22); T.text = HEX(0xE4E4EC); T.text2 = HEX(0x9A9AB0); T.sep = ARGB(60, 0, 0, 0);
        if (d->bar.purpose == P_CLOSE) {
            fill_rect(s, 0, 0, s->w, SC(36), T.bg2);
            text_draw_mid(s, FONT_UI_BOLD, SC(13), SC(12), 0, SC(36), d->bar.label, HEX(0xFFD98A));
        } else inputbar_draw(&d->bar, s, (Rect){ 0, 0, s->w, SC(36) });
        T = save;
        y0 = d->bar.purpose == P_CLOSE ? SC(36) : inputbar_disp_h(&d->bar);
        if (y0 < SC(36)) wm_window_dirty(w);   /* keep frames flowing while bar animates in */

    }
    char num[16];
    snprintf(num, sizeof num, "%d", d->n);
    d->gutter = (int)strlen(num) * d->cw + SC(28);
    int rows = text_rows(w, d);
    int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    int hs = has_sel(d);
    if (hs) sel_range(d, &sx0, &sy0, &sx1, &sy1);

    /* status komentar blok di baris teratas: pindai ringan tanpa pewarnaan baris tak tampil */
    int st = 0;
    static u8 *cls;
    static int clscap;
    static u8 cls_fallback[128 * 1024];   /* cadangan bila realloc kelas gagal (visual saja) */
    for (int y = 0; y < d->top && y < d->n; y++) {
        Line *l = &d->ln[y];
        st = scan_state(L, d->lang, l->s, l->len, st);
    }
    Rect textclip = { d->gutter, y0, s->w - d->gutter, s->h - y0 - SC(26) };
    for (int r = 0; r < rows; r++) {
        int y = d->top + r;
        if (y >= d->n) break;
        Line *l = &d->ln[y];
        int py = y0 + r * d->chh;
        u8 *cbuf = cls;
        int ccap = clscap;
        if (l->len + 1 > clscap) {
            u8 *nb = realloc(cls, (size_t)l->len + 256);   /* temp: buffer lama tetap aman bila gagal */
            if (nb) { cls = nb; clscap = l->len + 256; cbuf = cls; ccap = clscap; }
            else if (!cls) { cbuf = cls_fallback; ccap = (int)sizeof cls_fallback; }
            /* gagal dengan buffer lama: cbuf/ccap tetap milik buffer lama, sorot dijepit di bawah */
        }
        st = highlight(L, d->lang, l->s, MIN(l->len, ccap), cbuf, st);
        if (y == d->cy && !hs) fill_rect(s, 0, py, s->w, d->chh, HEX(E_CURLINE));
        snprintf(num, sizeof num, "%d", y + 1);
        int nw = text_width(FONT_MONO, d->fs - S, num);
        text_draw(s, FONT_MONO, d->fs - S, d->gutter - SC(14) - nw, py + d->asc, num, y == d->cy ? HEX(0xC8C8D8) : HEX(E_GUT));
        gfx_clip(textclip);
        int col = 0;
        for (int i = 0; i < l->len;) {
            u32 cp;
            int len = utf8_decode(l->s + i, l->len - i, &cp);
            int ncol = cp == '\t' ? (col / 4 + 1) * 4 : col + 1;
            int px = d->gutter + SC(6) + (col - d->left) * d->cw;
            if (hs && ((y > sy0 || (y == sy0 && i >= sx0)) && (y < sy1 || (y == sy1 && i < sx1))))
                fill_rect(s, px, py, (ncol - col) * d->cw, d->chh, HEX(E_SEL));
            if (cp > 32 && px > -d->cw && px < s->w) {
                u8 cc = (cbuf && i < ccap) ? cbuf[i] : C_NORM;   /* di luar panjang sorot: kelas normal */
                if (cc > C_FUNC) cc = C_NORM;
                glyph_draw(s, cc == C_KW ? FONT_MONO_BOLD : FONT_MONO, d->fs, px, py + d->asc, cp, HEX(SYN[cc]));
            }
            col = ncol;
            i += len;
        }
        if (hs && y >= sy0 && y < sy1) {
            int px = d->gutter + SC(6) + (col - d->left) * d->cw;
            fill_rect(s, px, py, d->cw / 2, d->chh, HEX(E_SEL));
        }
        if (y == d->cy) {
            int px = d->gutter + SC(6) + (disp_col(l, d->cx) - d->left) * d->cw;
            fill_rect(s, px - S, py + SC(1), SC(2), d->chh - SC(2), HEX(0xF59E5B));
        }
        gfx_noclip(s);
    }
    fill_rect(s, d->gutter - SC(4), y0, 1, s->h - y0, ARGB(30, 255, 255, 255));

    /* bilah status */
    int sh = SC(26), sy = s->h - sh;
    fill_rect(s, 0, sy, s->w, sh, HEX(0x24242E));
    fill_rect(s, 0, sy, s->w, 1, ARGB(80, 0, 0, 0));
    char buf[200];
    snprintf(buf, sizeof buf, "Baris %d, Kol %d", d->cy + 1, (d->n ? disp_col(&d->ln[CLAMP(d->cy, 0, d->n - 1)], d->cx) : 0) + 1);
    text_draw_mid(s, FONT_UI, SC(12), SC(12), sy, sh, buf, HEX(0xB8B8CC));
    snprintf(buf, sizeof buf, "%s     %s     UTF-8     F5: Jalankan", L->name, d->use_tabs ? "Tab" : "Spasi: 4");
    int bw = text_width(FONT_UI, SC(12), buf);
    text_draw_mid(s, FONT_UI, SC(12), s->w - bw - SC(12), sy, sh, buf, HEX(0xB8B8CC));
    if (d->status[0] && now_ms() - d->status_t < 5000) {
        int mw = text_width(FONT_UI, SC(12), d->status);
        text_draw_mid(s, FONT_UI_BOLD, SC(12), (s->w - mw) / 2, sy, sh, d->status, HEX(0xFFD98A));
    }
}

/* --------------------------------------------------------------- berkas */
static int detect_lang(const char *path)
{
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    if (!strcasecmp(base, "Makefile") || !strcasecmp(base, "GNUmakefile")) return L_MAKE;
    if (!strcmp(base, ".profile") || !strcmp(base, ".shrc") || !strcmp(base, "profile")) return L_SH;
    const char *dot = strrchr(base, '.');
    if (!dot) {
        FILE *f = fopen(path, "r");
        char l[64] = "";
        if (f) { if (!fgets(l, sizeof l, f)) l[0] = 0; fclose(f); }
        if (!strncmp(l, "#!", 2)) return strstr(l, "python") ? L_PY : strstr(l, "lua") ? L_LUA : L_SH;
        return L_TEXT;
    }
    char ext[24];
    snprintf(ext, sizeof ext, " %s ", dot + 1);
    for (char *p = ext; *p; p++) *p = tolower((unsigned char)*p);
    for (int i = 1; i < COUNT(LANGS); i++) if (strstr(LANGS[i].exts, ext)) return i;
    return L_TEXT;
}

static int load(Window *w, const char *path)
{
    Ed *d = w->data;
    struct stat st;
    if (stat(path, &st) == 0 && !S_ISREG(st.st_mode)) { set_status(d, "Hanya berkas biasa"); return -1; }
    FILE *f = fopen(path, "rb");
    if (!f) {
        /* berkas baru */
        snprintf(d->path, sizeof d->path, "%s", path);
        set_text(d, "");
        d->lang = detect_lang(path);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 16 * 1024 * 1024) { fclose(f); set_status(d, "Berkas terlalu besar"); return -1; }
    char *buf = malloc(n + 1);
    if (!buf) { fclose(f); return -1; }
    n = (long)fread(buf, 1, n, f);
    fclose(f);
    buf[n] = 0;
    if (memchr(buf, 0, n)) { free(buf); set_status(d, "Berkas biner tidak bisa dibuka"); return -1; }
    set_text(d, buf);
    free(buf);
    snprintf(d->path, sizeof d->path, "%s", path);
    d->lang = detect_lang(path);
    d->use_tabs = d->lang == L_MAKE || d->lang == L_GO;
    d->cx = d->cy = d->top = d->left = 0;
    d->modified = 0;
    d->sel = 0;
    return 0;
}

static int save(Window *w)
{
    Ed *d = w->data;
    if (!d->path[0]) return -1;
    struct stat st;
    if (stat(d->path, &st) == 0 && !S_ISREG(st.st_mode)) { set_status(d, "Hanya berkas biasa"); return -1; }
    size_t len;
    char *t = get_text(d, &len);
    if (!t) return -1;
    FILE *f = fopen(d->path, "wb");
    if (!f) { free(t); set_status(d, "Gagal menyimpan (izin / folder tidak ada?)"); wm_window_dirty(w); return -1; }
    fwrite(t, 1, len, f);
    if (len && t[len - 1] != '\n') fputc('\n', f);
    fclose(f);
    free(t);
    d->modified = 0;
    int was = d->lang;
    d->lang = detect_lang(d->path);
    if (was != d->lang) d->use_tabs = d->lang == L_MAKE || d->lang == L_GO;
    set_status(d, "Tersimpan");
    changed(w);
    return 0;
}

static void run_file(Window *w)
{
    Ed *d = w->data;
    if (!d->path[0]) {
        inputbar_start(&d->bar, P_RUN_SAVE, "Simpan sebagai:", "/root/Projects/");
        changed(w);
        return;
    }
    if (d->modified && save(w)) return;
    char dir[512], name[256], cmd[1600];
    snprintf(dir, sizeof dir, "%s", d->path);
    char *sl = strrchr(dir, '/');
    snprintf(name, sizeof name, "%s", sl ? sl + 1 : d->path);
    if (sl) *sl = 0;
    char *dot = strrchr(name, '.');
    char stem[256];
    snprintf(stem, sizeof stem, "%.*s", dot ? (int)(dot - name) : (int)strlen(name), name);
    const char *base = name;
    switch (d->lang) {
    case L_C:
        if (dot && (!strcmp(dot, ".c")))
            snprintf(cmd, sizeof cmd, "echo '$ cc %s -o /tmp/%s && /tmp/%s'; cc -Wall '%s' -o '/tmp/%s' -lm && '/tmp/%s'", base, stem, stem, base, stem, stem);
        else snprintf(cmd, sizeof cmd, "echo 'Compiler C++ belum tersedia di edisi ini (gunakan C dengan cc/tcc).'");
        break;
    case L_PY: snprintf(cmd, sizeof cmd, "echo '$ python %s'; python '%s'", base, base); break;
    case L_LUA: snprintf(cmd, sizeof cmd, "echo '$ lua %s'; lua '%s'", base, base); break;
    case L_SH: snprintf(cmd, sizeof cmd, "echo '$ sh %s'; sh '%s'", base, base); break;
    case L_MAKE: snprintf(cmd, sizeof cmd, "echo '$ make'; make"); break;
    default: {
        struct stat st;
        if (!stat(d->path, &st) && (st.st_mode & 0111)) snprintf(cmd, sizeof cmd, "'./%s'", base);
        else {
            if (access("Makefile", F_OK) == 0) snprintf(cmd, sizeof cmd, "make");
            else { set_status(d, "Tidak tahu cara menjalankan jenis berkas ini"); wm_window_dirty(w); return; }
        }
    }
    }
    terminal_open(dir[0] ? dir : "/", cmd);
}

static void find_next(Window *w, const char *q, int from_next)
{
    Ed *d = w->data;
    int ql = (int)strlen(q);
    if (!ql) return;
    snprintf(d->last_find, sizeof d->last_find, "%s", q);
    int y = d->cy, x = d->cx + (from_next ? 1 : 0);
    for (int pass = 0; pass <= d->n; pass++) {
        Line *l = &d->ln[y];
        for (int i = MIN(x, l->len); i + ql <= l->len; i++)
            if (!strncasecmp(l->s + i, q, ql)) {
                d->ay = y; d->ax = i; d->cy = y; d->cx = i + ql; d->sel = 1;
                changed(w);
                return;
            }
        y = (y + 1) % d->n;
        x = 0;
    }
    set_status(d, "Tidak ditemukan");
    wm_window_dirty(w);
}

/* --------------------------------------------------------------- operasi baris */
static int indent_of(Line *l) { int i = 0; while (i < l->len && (l->s[i] == ' ' || l->s[i] == '\t')) i++; return i; }

static void sel_lines(Ed *d, int *a, int *b)
{
    if (has_sel(d)) {
        int x0, y0, x1, y1;
        sel_range(d, &x0, &y0, &x1, &y1);
        *a = y0;
        *b = (x1 == 0 && y1 > y0) ? y1 - 1 : y1;
    } else *a = *b = d->cy;
}

static void indent_lines(Ed *d, int dir)
{
    int a, b;
    sel_lines(d, &a, &b);
    for (int y = a; y <= b; y++) {
        Line *l = &d->ln[y];
        if (dir > 0) {
            const char *ins = d->use_tabs ? "\t" : "    ";
            int n = (int)strlen(ins);
            if (!line_reserve(l, l->len + n)) { set_status(d, "Memori habis"); continue; }
            memmove(l->s + n, l->s, l->len + 1);
            memcpy(l->s, ins, n);
            l->len += n;
            if (y == d->cy) d->cx += n;
            if (d->sel && y == d->ay) d->ax += n;
        } else {
            int n = 0;
            if (l->len && l->s[0] == '\t') n = 1;
            else while (n < 4 && n < l->len && l->s[n] == ' ') n++;
            memmove(l->s, l->s + n, l->len - n + 1);
            l->len -= n;
            if (y == d->cy) d->cx = MAX(d->cx - n, 0);
            if (d->sel && y == d->ay) d->ax = MAX(d->ax - n, 0);
        }
    }
    d->modified = 1;
}

static void toggle_comment(Ed *d)
{
    const Lang *L = &LANGS[d->lang];
    const char *lc = L->lc ? L->lc : (d->lang == L_PY || d->lang == L_SH || d->lang == L_MAKE) ? "#" : "//";
    int a, b, all = 1;
    sel_lines(d, &a, &b);
    int cl = (int)strlen(lc);
    for (int y = a; y <= b; y++) {
        Line *l = &d->ln[y];
        int k = indent_of(l);
        if (k < l->len && strncmp(l->s + k, lc, cl)) all = 0;
    }
    for (int y = a; y <= b; y++) {
        Line *l = &d->ln[y];
        int k = indent_of(l);
        if (k == l->len) continue;
        if (all) {
            int n = cl + (k + cl < l->len && l->s[k + cl] == ' ' ? 1 : 0);
            memmove(l->s + k, l->s + k + n, l->len - k - n + 1);
            l->len -= n;
            if (y == d->cy && d->cx > k) d->cx = MAX(d->cx - n, k);
        } else {
            if (!line_reserve(l, l->len + cl + 1)) { set_status(d, "Memori habis"); continue; }
            memmove(l->s + k + cl + 1, l->s + k, l->len - k + 1);
            memcpy(l->s + k, lc, cl);
            l->s[k + cl] = ' ';
            l->len += cl + 1;
            if (y == d->cy && d->cx >= k) d->cx += cl + 1;
        }
    }
    d->sel = 0;
    d->modified = 1;
}

static void move_line(Ed *d, int dir)
{
    int a, b;
    sel_lines(d, &a, &b);
    if ((dir < 0 && a == 0) || (dir > 0 && b >= d->n - 1)) return;
    if (dir < 0) { Line t = d->ln[a - 1]; memmove(&d->ln[a - 1], &d->ln[a], sizeof(Line) * (b - a + 1)); d->ln[b] = t; }
    else { Line t = d->ln[b + 1]; memmove(&d->ln[a + 1], &d->ln[a], sizeof(Line) * (b - a + 1)); d->ln[a] = t; }
    d->cy += dir;
    if (d->sel) d->ay += dir;
    d->modified = 1;
}

/* --------------------------------------------------------------- input */
static void begin_move(Ed *d, int shift)
{
    if (shift && !d->sel) { d->sel = 1; d->ax = d->cx; d->ay = d->cy; }
    if (!shift) d->sel = 0;
}

static void close_now(Window *w) { Ed *d = w->data; d->modified = 0; wm_close(w, 1); }

static void bar_done(Window *w, int ok)
{
    Ed *d = w->data;
    InputBar *b = &d->bar;
    int purpose = b->purpose;
    b->active = 0;
    if (!ok) { changed(w); return; }
    char *txt = b->text;
    switch (purpose) {
    case P_FIND: find_next(w, txt, 1); b->active = 1; break;
    case P_GOTO: {
        int ln = atoi(txt);
        if (ln > 0) { d->cy = MIN(ln, d->n) - 1; d->cx = indent_of(&d->ln[d->cy]); d->sel = 0; }
        break;
    }
    case P_OPEN:
        if (*txt) {
            struct stat st;
            if (!stat(txt, &st) && S_ISDIR(st.st_mode)) files_open(txt);
            else if (!d->modified && !d->path[0] && d->n == 1 && d->ln[0].len == 0) { load(w, txt); }
            else editor_open(txt);
        }
        break;
    case P_SAVEAS: case P_RUN_SAVE:
        if (*txt && txt[strlen(txt) - 1] != '/') {
            snprintf(d->path, sizeof d->path, "%s", txt);
            if (!save(w) && purpose == P_RUN_SAVE) run_file(w);
        }
        break;
    }
    changed(w);
}

static void ed_action(Window *w, int act)
{
    Ed *d = w->data;
    int len;
    char *t;
    switch (act) {
    case 1001: editor_open(NULL); return;
    case 1002: inputbar_start(&d->bar, P_OPEN, "Buka:", d->path[0] ? d->path : "/root/Projects/"); break;
    case 1003: if (d->path[0]) save(w); else inputbar_start(&d->bar, P_SAVEAS, "Simpan sebagai:", "/root/Projects/"); break;
    case 1004: inputbar_start(&d->bar, P_SAVEAS, "Simpan sebagai:", d->path[0] ? d->path : "/root/Projects/"); break;
    case 1005: wm_close(w, 0); return;
    case 1010: restore(d, d->undo, &d->nundo, d->redo, &d->nredo); break;
    case 1011: restore(d, d->redo, &d->nredo, d->undo, &d->nundo); break;
    case 1012: case 1013:
        if (has_sel(d)) {
            t = sel_text(d, &len);
            if (t) { clipboard_set(t, len); free(t); }
            if (act == 1012) { undo_point(d, 2); delete_sel(d); }
        } else {          /* tanpa seleksi: salin/potong satu baris */
            Line *l = &d->ln[d->cy];
            char *b = malloc(l->len + 2);
            memcpy(b, l->s, l->len);
            b[l->len] = '\n';
            clipboard_set(b, l->len + 1);
            free(b);
            if (act == 1012) { undo_point(d, 2); lines_delete(d, d->cy, 1); d->cy = MIN(d->cy, d->n - 1); d->cx = 0; d->modified = 1; }
        }
        break;
    case 1014: if (g_clipboard) { undo_point(d, 2); insert_text(d, g_clipboard, (int)strlen(g_clipboard)); } break;
    case 1015: d->sel = 1; d->ay = 0; d->ax = 0; d->cy = d->n - 1; d->cx = d->ln[d->cy].len; break;
    case 1016: inputbar_start(&d->bar, P_FIND, "Cari:", d->last_find); break;
    case 1017: inputbar_start(&d->bar, P_GOTO, "Ke baris:", ""); break;
    case 1018: undo_point(d, 2); toggle_comment(d); break;
    case 1019: undo_point(d, 2); indent_lines(d, 1); break;
    case 1020: undo_point(d, 2); indent_lines(d, -1); break;
    case 1021: {
        undo_point(d, 2);
        Line *l = &d->ln[d->cy];
        if (!lines_insert(d, d->cy + 1, 1)) { set_status(d, "Memori habis"); break; }
        if (!line_set(&d->ln[d->cy + 1], d->ln[d->cy].s, d->ln[d->cy].len)) set_status(d, "Memori habis");
        (void)l;
        d->cy++;
        d->modified = 1;
        break;
    }
    case 1022: undo_point(d, 2); lines_delete(d, d->cy, 1); d->cy = MIN(d->cy, d->n - 1); d->cx = MIN(d->cx, d->ln[d->cy].len); d->modified = 1; break;
    case 1030: run_file(w); return;
    case 1031: d->fs = MIN(d->fs + S, SC(28)); goto metrics;
    case 1032: d->fs = MAX(d->fs - S, SC(9)); goto metrics;
    case 1033: d->fs = SC(13);
    metrics:
        d->cw = glyph_advance(FONT_MONO, d->fs, 'M');
        d->chh = (d->fs * 150 + 50) / 100;
        d->asc = (d->chh - (font_ascent(FONT_MONO, d->fs) + font_descent(FONT_MONO, d->fs))) / 2 + font_ascent(FONT_MONO, d->fs);
        break;
    case 1034: if (d->path[0]) { char dir[512]; snprintf(dir, sizeof dir, "%s", d->path); char *s = strrchr(dir, '/'); if (s) *s = 0; terminal_open(dir, NULL); } return;
    }
    changed(w);
}

static void ed_key(Window *w, Event *e)
{
    Ed *d = w->data;
    int m = e->mods, k = e->key, shift = m & MOD_SHIFT, cmd = is_cmd(e);
    if (d->bar.active) {
        if (d->bar.purpose == P_CLOSE) {
            if (k == KEY_Y || k == KEY_S) { d->bar.active = 0; if (d->path[0]) { if (!save(w)) close_now(w); } else inputbar_start(&d->bar, P_SAVEAS, "Simpan sebagai:", "/root/Projects/"); }
            else if (k == KEY_N || k == KEY_T) close_now(w);
            else if (k == KEY_ESC) d->bar.active = 0;
            changed(w);
            return;
        }
        if (d->bar.purpose == P_FIND && (k == KEY_F3 || (k == KEY_ENTER && shift))) { find_next(w, d->bar.text, 1); return; }
        int r = inputbar_key(&d->bar, e);
        if (r) bar_done(w, r == 1);
        else wm_window_dirty(w);
        return;
    }
    if (k == KEY_F5 || (cmd && (k == KEY_R || k == KEY_B))) { ed_action(w, 1030); return; }
    if (k == KEY_F3) { if (d->last_find[0]) find_next(w, d->last_find, 1); return; }
    if (cmd) {
        switch (k) {
        case KEY_S: ed_action(w, shift ? 1004 : 1003); return;
        case KEY_O: ed_action(w, 1002); return;
        case KEY_N: ed_action(w, 1001); return;
        case KEY_W: ed_action(w, 1005); return;
        case KEY_Z: ed_action(w, shift ? 1011 : 1010); return;
        case KEY_Y: ed_action(w, 1011); return;
        case KEY_C: ed_action(w, 1013); return;
        case KEY_X: ed_action(w, 1012); return;
        case KEY_V: ed_action(w, 1014); return;
        case KEY_A: ed_action(w, 1015); return;
        case KEY_F: ed_action(w, 1016); return;
        case KEY_G: case KEY_L: ed_action(w, 1017); return;
        case KEY_SLASH: ed_action(w, 1018); return;
        case KEY_D: ed_action(w, 1021); return;
        case KEY_K: if (shift) { ed_action(w, 1022); return; } break;
        case KEY_RIGHTBRACE: ed_action(w, 1019); return;
        case KEY_LEFTBRACE: ed_action(w, 1020); return;
        case KEY_EQUAL: case KEY_KPPLUS: ed_action(w, 1031); return;
        case KEY_MINUS: case KEY_KPMINUS: ed_action(w, 1032); return;
        case KEY_0: ed_action(w, 1033); return;
        }
    }
    if ((m & MOD_ALT) && (k == KEY_UP || k == KEY_DOWN)) { undo_point(d, 2); move_line(d, k == KEY_UP ? -1 : 1); changed(w); return; }

    Line *l = &d->ln[d->cy];
    int rows = text_rows(w, d);
    switch (k) {
    case KEY_LEFT:
        if (has_sel(d) && !shift) { int x0, y0, x1, y1; sel_range(d, &x0, &y0, &x1, &y1); d->cx = x0; d->cy = y0; d->sel = 0; break; }
        begin_move(d, shift);
        if (d->cx > 0) {
            if (m & MOD_CTRL) { int i = d->cx; while (i > 0 && !is_word((unsigned char)l->s[i - 1])) i--; while (i > 0 && is_word((unsigned char)l->s[i - 1])) i--; d->cx = i; }
            else d->cx = prev_idx(l, d->cx);
        } else if (d->cy > 0) { d->cy--; d->cx = d->ln[d->cy].len; }
        d->want = -1;
        break;
    case KEY_RIGHT:
        if (has_sel(d) && !shift) { int x0, y0, x1, y1; sel_range(d, &x0, &y0, &x1, &y1); d->cx = x1; d->cy = y1; d->sel = 0; break; }
        begin_move(d, shift);
        if (d->cx < l->len) {
            if (m & MOD_CTRL) { int i = d->cx; while (i < l->len && !is_word((unsigned char)l->s[i])) i++; while (i < l->len && is_word((unsigned char)l->s[i])) i++; d->cx = i; }
            else d->cx = next_idx(l, d->cx);
        } else if (d->cy < d->n - 1) { d->cy++; d->cx = 0; }
        d->want = -1;
        break;
    case KEY_UP: case KEY_DOWN: case KEY_PAGEUP: case KEY_PAGEDOWN: {
        begin_move(d, shift);
        if (d->want < 0) d->want = disp_col(l, d->cx);
        int dy = k == KEY_UP ? -1 : k == KEY_DOWN ? 1 : k == KEY_PAGEUP ? -(rows - 1) : rows - 1;
        if (m & MOD_CTRL && (k == KEY_UP || k == KEY_DOWN)) { d->top = CLAMP(d->top + dy, 0, MAX(d->n - 1, 0)); wm_window_dirty(w); return; }
        int ny = CLAMP(d->cy + dy, 0, d->n - 1);
        if (ny == d->cy && dy < 0) d->cx = 0;
        else if (ny == d->cy && dy > 0) d->cx = l->len;
        else { d->cy = ny; d->cx = idx_at_col(&d->ln[ny], d->want); }
        if (k == KEY_PAGEUP || k == KEY_PAGEDOWN) d->top = CLAMP(d->top + dy, 0, MAX(d->n - rows, 0));
        changed(w);
        return;
    }
    case KEY_HOME:
        begin_move(d, shift);
        if (m & MOD_CTRL) { d->cy = 0; d->cx = 0; }
        else { int ind = indent_of(l); d->cx = d->cx == ind ? 0 : ind; }
        d->want = -1;
        break;
    case KEY_END:
        begin_move(d, shift);
        if (m & MOD_CTRL) d->cy = d->n - 1;
        d->cx = d->ln[d->cy].len;
        d->want = -1;
        break;
    case KEY_ESC: d->sel = 0; break;
    case KEY_BACKSPACE:
        undo_point(d, 3);
        if (has_sel(d)) { delete_sel(d); break; }
        if (d->cx > 0) {
            int from = prev_idx(l, d->cx);
            if (m & MOD_CTRL) { int i = d->cx; while (i > 0 && !is_word((unsigned char)l->s[i - 1])) i--; while (i > 0 && is_word((unsigned char)l->s[i - 1])) i--; from = i; }
            else if (!d->use_tabs && indent_of(l) >= d->cx && d->cx % 4 == 0 && d->cx >= 4) from = d->cx - 4;
            else if (d->cx < l->len) {      /* hapus pasangan kurung kosong: (|) */
                char a = l->s[d->cx - 1], b = l->s[d->cx];
                if ((a == '(' && b == ')') || (a == '[' && b == ']') || (a == '{' && b == '}') || (a == '"' && b == '"') || (a == '\'' && b == '\'')) {
                    memmove(l->s + d->cx, l->s + d->cx + 1, l->len - d->cx);
                    l->len--;
                }
            }
            memmove(l->s + from, l->s + d->cx, l->len - d->cx + 1);
            l->len -= d->cx - from;
            d->cx = from;
            d->modified = 1;
        } else if (d->cy > 0) {
            Line *p = &d->ln[d->cy - 1];
            int pl = p->len;
            if (!line_reserve(p, p->len + l->len)) set_status(d, "Memori habis");
            else {
                memcpy(p->s + p->len, l->s, l->len + 1);
                p->len += l->len;
                lines_delete(d, d->cy, 1);
                d->cy--;
                d->cx = pl;
                d->modified = 1;
            }
        }
        d->want = -1;
        break;
    case KEY_DELETE:
        undo_point(d, 3);
        if (has_sel(d)) { delete_sel(d); break; }
        if (d->cx < l->len) {
            int to = next_idx(l, d->cx);
            memmove(l->s + d->cx, l->s + to, l->len - to + 1);
            l->len -= to - d->cx;
            d->modified = 1;
        } else if (d->cy < d->n - 1) {
            Line *nx = &d->ln[d->cy + 1];
            if (!line_reserve(l, l->len + nx->len)) set_status(d, "Memori habis");
            else {
                memcpy(l->s + l->len, nx->s, nx->len + 1);
                l->len += nx->len;
                lines_delete(d, d->cy + 1, 1);
                d->modified = 1;
            }
        }
        break;
    case KEY_ENTER: case KEY_KPENTER: {
        undo_point(d, 2);
        delete_sel(d);
        l = &d->ln[d->cy];
        int ind = MIN(indent_of(l), d->cx);
        char pre[256];
        int pn = MIN(ind, 200);
        memcpy(pre, l->s, pn);
        char before = d->cx > 0 ? l->s[d->cx - 1] : 0, after = d->cx < l->len ? l->s[d->cx] : 0;
        int extra = before == '{' || before == '(' || before == '[' || (before == ':' && d->lang == L_PY);
        if (d->lang == L_LUA || d->lang == L_SH) {
            int k2 = d->cx;
            while (k2 > 0 && l->s[k2 - 1] == ' ') k2--;
            if ((k2 >= 2 && (!strncmp(l->s + k2 - 2, "do", 2) || !strncmp(l->s + k2 - 2, "then", 2 > k2 ? 0 : 2))) ||
                (k2 >= 4 && !strncmp(l->s + k2 - 4, "then", 4))) extra = 1;
        }
        insert_text(d, "\n", 1);
        insert_text(d, pre, pn);
        if (extra) {
            const char *ins = d->use_tabs ? "\t" : "    ";
            insert_text(d, ins, (int)strlen(ins));
            if ((before == '{' && after == '}') || (before == '(' && after == ')') || (before == '[' && after == ']')) {
                int cx = d->cx, cy = d->cy;
                insert_text(d, "\n", 1);
                insert_text(d, pre, pn);
                d->cx = cx; d->cy = cy;
            }
        }
        d->want = -1;
        break;
    }
    case KEY_TAB:
        if (has_sel(d) && d->ay != d->cy) { undo_point(d, 2); indent_lines(d, shift ? -1 : 1); break; }
        if (shift) { undo_point(d, 2); indent_lines(d, -1); break; }
        undo_point(d, 1);
        if (d->use_tabs) insert_text(d, "\t", 1);
        else { int col = disp_col(l, d->cx); insert_text(d, "    ", 4 - col % 4); }
        break;
    default:
        if (e->ch >= 32 && !(m & (MOD_CTRL | MOD_SUPER | MOD_ALT))) {
            char c = (char)e->ch;
            l = &d->ln[d->cy];
            char next = d->cx < l->len ? l->s[d->cx] : 0;
            /* lewati penutup yang sudah ada */
            if ((c == ')' || c == ']' || c == '}' || c == '"' || c == '\'') && next == c && !has_sel(d)) { d->cx++; break; }
            undo_point(d, c == ' ' ? 3 : 1);
            if (c == '}' && indent_of(l) == d->cx && d->cx >= 4 && !d->use_tabs) {
                memmove(l->s + d->cx - 4, l->s + d->cx, l->len - d->cx + 1);
                l->len -= 4;
                d->cx -= 4;
            }
            char pair = c == '(' ? ')' : c == '[' ? ']' : c == '{' ? '}' : 0;
            if ((c == '"' || c == '\'') && d->lang != L_TEXT && d->lang != L_MD) {
                char prev = d->cx > 0 ? l->s[d->cx - 1] : 0;
                if (!is_word((unsigned char)prev) && !is_word((unsigned char)next)) pair = c;
            }
            if (pair && has_sel(d)) {           /* bungkus seleksi */
                int len;
                char *t = sel_text(d, &len);
                char *b = malloc(len + 3);
                b[0] = c; memcpy(b + 1, t, len); b[len + 1] = pair;
                insert_text(d, b, len + 2);
                free(b); free(t);
                break;
            }
            if (pair && (!next || next == ' ' || next == ')' || next == ']' || next == '}' || next == ';' || next == ',')) {
                char b[2] = { c, pair };
                insert_text(d, b, 2);
                d->cx--;
            } else insert_text(d, &c, 1);
            d->want = -1;
        } else return;
    }
    if (k != KEY_TAB && !(e->ch >= 32)) d->last_op = d->last_op == 1 ? 0 : d->last_op;
    changed(w);
}

static void pos_from_xy(Window *w, int x, int y, int *cx, int *cy)
{
    Ed *d = w->data;
    int y0 = d->bar.active ? SC(36) : 0;
    *cy = CLAMP(d->top + (y - y0) / d->chh, 0, d->n - 1);
    int col = (x - d->gutter - SC(6) + d->cw / 2) / d->cw + d->left;
    *cx = idx_at_col(&d->ln[*cy], MAX(col, 0));
}

static void ed_mouse(Window *w, Event *e, int x, int y)
{
    Ed *d = w->data;
    if (e->type == E_SCROLL) {
        d->top = CLAMP(d->top - e->dy * 3, 0, MAX(d->n - 3, 0));
        wm_window_dirty(w);
        return;
    }
    int y0 = d->bar.active ? SC(36) : 0;
    if (e->type == E_DOWN && e->button == 1) {
        if (y < y0 || y >= w->surf.h - SC(26)) return;
        int cx, cy;
        pos_from_xy(w, x, y, &cx, &cy);
        if (e->mods & MOD_SHIFT) { if (!d->sel) { d->sel = 1; d->ax = d->cx; d->ay = d->cy; } }
        else { d->sel = 1; d->ax = cx; d->ay = cy; }
        d->cx = cx; d->cy = cy;
        if (x < d->gutter) { d->ax = 0; d->ay = cy; d->cx = 0; d->cy = MIN(cy + 1, d->n - 1); if (d->cy == cy) d->cx = d->ln[cy].len; }
        if (e->clicks == 2) {
            Line *l = &d->ln[cy];
            int a = cx, b = cx;
            while (a > 0 && is_word((unsigned char)l->s[a - 1])) a--;
            while (b < l->len && is_word((unsigned char)l->s[b])) b++;
            d->ax = a; d->cx = b;
        } else if (e->clicks >= 3) { d->ax = 0; d->cx = d->ln[cy].len; }
        d->dragging = 1;
        d->want = -1;
        d->last_op = 0;
        changed(w);
    } else if (e->type == E_MOTION && d->dragging) {
        int cx, cy;
        pos_from_xy(w, x, MAX(y, y0), &cx, &cy);
        if (cx != d->cx || cy != d->cy) { d->cx = cx; d->cy = cy; changed(w); }
    } else if (e->type == E_UP) {
        d->dragging = 0;
        if (!has_sel(d)) d->sel = 0;
    }
}

static int ed_cursor(Window *w, int x, int y)
{
    Ed *d = w->data;
    if (y >= w->surf.h - SC(26) || x < d->gutter) return CUR_ARROW;
    return CUR_TEXT;
}

static int ed_close(Window *w)
{
    Ed *d = w->data;
    if (!d->modified) return 1;
    const char *base = d->path[0] ? (strrchr(d->path, '/') ? strrchr(d->path, '/') + 1 : d->path) : "Tanpa Judul";
    char label[160];
    snprintf(label, sizeof label, "Simpan perubahan \xE2\x80\x9C%.20s\xE2\x80\x9D? (Y = simpan, N = buang, Esc = batal)", base);
    inputbar_start(&d->bar, P_CLOSE, label, "");
    wm_focus(w);
    changed(w);
    return 0;
}

static void ed_destroy(Window *w)
{
    Ed *d = w->data;
    for (int i = 0; i < d->n; i++) free(d->ln[i].s);
    free(d->ln);
    for (int i = 0; i < d->nundo; i++) snap_free(&d->undo[i]);
    for (int i = 0; i < d->nredo; i++) snap_free(&d->redo[i]);
    free(d);
}

static void ed_resize(Window *w) { ensure_visible(w); }
static void ed_tick(Window *w) { Ed *d = w->data; if (d->status[0] && now_ms() - d->status_t > 5000) { d->status[0] = 0; wm_window_dirty(w); } }

static int ed_menus(Window *w, Menu *m, int max)
{
    (void)w;
    if (max < 4) return 0;
    m[0] = (Menu){ "Berkas", {
        { "Baru", "Ctrl+N", 1001, 0 }, { "Buka\xE2\x80\xA6", "Ctrl+O", 1002, 0 }, { NULL, NULL, 0, MI_SEP },
        { "Simpan", "Ctrl+S", 1003, 0 }, { "Simpan Sebagai\xE2\x80\xA6", "Ctrl+Shift+S", 1004, 0 }, { NULL, NULL, 0, MI_SEP },
        { "Buka Terminal di Folder Ini", NULL, 1034, 0 }, { "Tutup", "Ctrl+W", 1005, 0 } }, 8 };
    m[1] = (Menu){ "Edit", {
        { "Urungkan", "Ctrl+Z", 1010, 0 }, { "Ulangi", "Ctrl+Y", 1011, 0 }, { NULL, NULL, 0, MI_SEP },
        { "Potong", "Ctrl+X", 1012, 0 }, { "Salin", "Ctrl+C", 1013, 0 }, { "Tempel", "Ctrl+V", 1014, 0 },
        { "Pilih Semua", "Ctrl+A", 1015, 0 }, { NULL, NULL, 0, MI_SEP },
        { "Cari\xE2\x80\xA6", "Ctrl+F", 1016, 0 }, { "Ke Baris\xE2\x80\xA6", "Ctrl+G", 1017, 0 } }, 10 };
    m[2] = (Menu){ "Kode", {
        { "Jalankan", "F5", 1030, 0 }, { NULL, NULL, 0, MI_SEP },
        { "Komentar / Batal Komentar", "Ctrl+/", 1018, 0 }, { "Tambah Indentasi", "Tab", 1019, 0 },
        { "Kurangi Indentasi", "Shift+Tab", 1020, 0 }, { "Gandakan Baris", "Ctrl+D", 1021, 0 },
        { "Hapus Baris", "Ctrl+Shift+K", 1022, 0 } }, 7 };
    m[3] = (Menu){ "Tampilan", { { "Perbesar Teks", "Ctrl+=", 1031, 0 }, { "Perkecil Teks", "Ctrl+-", 1032, 0 },
                                 { "Ukuran Normal", "Ctrl+0", 1033, 0 } }, 3 };
    return 4;
}

const AppClass APP_EDITOR = {
    .name = "Kode", .icon = IC_CODE,
    .draw = ed_draw, .key = ed_key, .mouse = ed_mouse, .resize = ed_resize, .close = ed_close,
    .destroy = ed_destroy, .tick = ed_tick, .menus = ed_menus, .action = ed_action, .cursor = ed_cursor,
};

Window *editor_open(const char *path)
{
    Ed *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->fs = SC(13);
    d->want = -1;
    d->cw = glyph_advance(FONT_MONO, d->fs, 'M');
    d->chh = (d->fs * 150 + 50) / 100;
    d->asc = (d->chh - (font_ascent(FONT_MONO, d->fs) + font_descent(FONT_MONO, d->fs))) / 2 + font_ascent(FONT_MONO, d->fs);
    Window *w = wm_open(&APP_EDITOR, 96 * d->cw + SC(60), 30 * d->chh + SC(26));
    if (!w) { free(d); return NULL; }
    w->data = d;
    w->tb_color = HEX(0x2B2A33);
    w->tb_dark = 1;
    set_text(d, "");
    if (path) load(w, path);
    update_title(w);
    wm_focus(w);
    return w;
}
