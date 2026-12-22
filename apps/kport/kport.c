/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kport: what gui/gfx.c, kbnav.c, ctxmenu.c and i18n.c called in the
 * kernel, for a ring-3 app (kport.h). */
#include <banana.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include "kport.h"
#include "types.h"
#include "kstring.h"
#include "kheap.h"
#include "fb.h"
#include "font.h"
#include "theme.h"
#include "i18n.h"

/* ── strings, memory, time ── */
size_t kstrlcpy(char* d, const char* s, size_t n) {
    size_t l = strlen(s);
    if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(d, s, c); d[c] = 0; }
    return l;
}
size_t kstrlcat(char* d, const char* s, size_t n) {
    size_t a = strlen(d);
    if (a >= n) return a + strlen(s);
    return a + kstrlcpy(d + a, s, n - a);
}
void memset32(uint32_t* d, uint32_t v, size_t n) { while (n--) *d++ = v; }
int k_isdigit(int c) { return c >= '0' && c <= '9'; }
int k_isspace(int c) { return c == ' ' || (c >= 9 && c <= 13); }
int k_tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int k_parse_u32(const char* s, uint32_t* out) {
    int i = 0;
    uint32_t v = 0;
    while (k_isdigit((unsigned char)s[i])) v = v * 10u + (uint32_t)(s[i++] - '0');
    if (out) *out = v;
    return i;
}
int kvsnprintf(char* b, size_t n, const char* f, __builtin_va_list ap) { return vsnprintf(b, n, f, ap); }
int ksnprintf(char* b, size_t n, const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    int r = vsnprintf(b, n, f, ap);
    va_end(ap);
    return r;
}
void* kmalloc(size_t n) { return malloc(n ? n : 1); }
void* kzalloc(size_t n) { return calloc(1, n ? n : 1); }
void* krealloc(void* p, size_t n) { return realloc(p, n); }
void  kfree(void* p) { free(p); }
uint32_t timer_ms(void) { return __banana->ticks_ms(); }

/* ── the screen: the window ── */
static uint32_t* g_px;
static int g_stride, g_w, g_h;
static fb_info_t g_fi;

void kport_target(uint32_t* px, int stride, int w, int h) {
    g_px = px; g_stride = stride; g_w = w; g_h = h;
    g_fi.width = (uint32_t)w; g_fi.height = (uint32_t)h; g_fi.pitch = (uint32_t)stride * 4u;
    g_fi.bpp = 32; g_fi.type = 1; g_fi.addr = (uintptr_t)px;
}
int fb_available(void) { return 1; }
const fb_info_t* fb_info(void) { return &g_fi; }
uint32_t* fb_target(int* stride, int* w, int* h) {
    if (stride) *stride = g_stride;
    if (w) *w = g_w;
    if (h) *h = g_h;
    return g_px;
}
void fb_putpixel(int x, int y, uint32_t c) {
    if (g_px && x >= 0 && y >= 0 && x < g_w && y < g_h) g_px[(size_t)y * (size_t)g_stride + (size_t)x] = c;
}
void fb_fill_rect(int x, int y, int w, int h, uint32_t c) {
    if (!g_px) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_w) w = g_w - x;
    if (y + h > g_h) h = g_h - y;
    if (w <= 0 || h <= 0) return;
    for (int r = 0; r < h; r++) {
        uint32_t* p = g_px + (size_t)(y + r) * (size_t)g_stride + (size_t)x;
        for (int i = 0; i < w; i++) p[i] = c;
    }
}

/* ── fonts: the app API's (each a system call) ── */
static int g_ui_face = FONT_MONO, g_doc_face = -1;
int font_ui(void) { return g_ui_face; }
int font_doc(void) { return g_doc_face; }
int font_available(int face) { return face >= 0 && face != FONT_UI ? face < FONT_FACES || face < 16 : 1; }
void font_metrics(int face, int px, int* a, int* d, int* lh) {
    int aa = 0, dd = 0, ll = 0;
    __banana->font_metrics(face, px, &aa, &dd, &ll);
    if (a) *a = aa;
    if (d) *d = dd;
    if (lh) *lh = ll;
}
/* (the API takes NUL-ended text: n bytes copied) */
static const char* nstr(const char* s, uint32_t n, char* buf, int cap, char** big) {
    *big = NULL;
    if (s[n] == 0) return s;
    char* b = buf;
    if ((int)n >= cap) { b = *big = (char*)malloc(n + 1); if (!b) return ""; }
    memcpy(b, s, n);
    b[n] = 0;
    return b;
}
int font_text_width(int face, int px, const char* s, uint32_t n) {
    if (!s || !n) return 0;
    char buf[256], *big;
    const char* t = nstr(s, n, buf, sizeof(buf), &big);
    int w = __banana->font_width(face, px, t);
    free(big);
    return w;
}
uint32_t font_fit(int face, int px, const char* s, uint32_t n, int max_w) {
    if (font_text_width(face, px, s, n) <= max_w) return n;
    uint32_t lo = 0, hi = n;                       /* whole characters: lo fits, hi does not */
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        while (mid > lo && ((unsigned char)s[mid] & 0xC0) == 0x80) mid--;
        if (mid == lo) { mid = (lo + hi) / 2; while (mid < hi && ((unsigned char)s[mid] & 0xC0) == 0x80) mid++; if (mid == hi) break; }
        if (font_text_width(face, px, s, mid) <= max_w) lo = mid; else hi = mid;
    }
    return lo;
}
int font_draw(uint32_t* buf, int stride, int cx0, int cy0, int cx1, int cy1,
              int face, int px, int x, int y, const char* s, uint32_t n, uint32_t color, int italic) {
    (void)italic;
    /* the clip inside the window's buffer: the kernel checks that the
     * sub-buffer (stride x rows, from its first pixel) is the app's memory */
    if (buf == g_px) {
        if (cx0 < 0) cx0 = 0;
        if (cy0 < 0) cy0 = 0;
        if (cx1 > g_w) cx1 = g_w;
        if (cy1 > g_h) cy1 = g_h;
        if (cy1 == g_h && cx0 > 0) cx0 = 0;     /* (its last row would run past the end by cx0) */
    }
    if (!buf || !s || !n || cx1 <= cx0 || cy1 <= cy0) return x;
    char tb[256], *big;
    const char* t = nstr(s, n, tb, sizeof(tb), &big);
    int a = 0;
    __banana->font_metrics(face, px, &a, NULL, NULL);
    /* the API: (x, y) the line's top-left, in a w x h buffer - the clip
     * rectangle as that buffer */
    int r = __banana->font_draw(buf + (size_t)cy0 * (size_t)stride + (size_t)cx0, stride, cx1 - cx0, cy1 - cy0,
                                x - cx0, y - a - cy0, face, px, t, color) + cx0;
    free(big);
    return r;
}
uint32_t utf8_next(const char** sp, const char* end) {
    const unsigned char* s = (const unsigned char*)*sp;
    if ((const char*)s >= end) return 0;
    uint32_t c = *s++;
    int more = c < 0x80 ? 0 : c >= 0xF0 && c < 0xF8 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
    if (more < 0) { *sp = (const char*)s; return 0xFFFD; }
    if (more) c &= 0x3Fu >> more;
    for (int i = 0; i < more; i++) {
        if ((const char*)s >= end || (*s & 0xC0) != 0x80) { *sp = (const char*)s; return 0xFFFD; }
        c = c << 6 | (*s++ & 0x3F);
    }
    *sp = (const char*)s;
    return c;
}

/* ── /proc/sysload ── */
static char* g_text;
static int   g_nl;
static char** g_ln;

int kport_lines(void) { return g_nl; }
const char* kport_line(int i) { return i >= 0 && i < g_nl ? g_ln[i] : NULL; }
const char* kport_find(const char* kind, int i) {
    size_t k = strlen(kind);
    for (int j = 0; j < g_nl; j++)
        if (!strncmp(g_ln[j], kind, k) && g_ln[j][k] == ' ' && i-- == 0) return g_ln[j] + k + 1;
    return NULL;
}

/* ── the theme: gui/theme.c's mapping, with the current theme's colours ── */
static const uint32_t DARK[TH_SHADES] = { 0x000000, 0x10141C, 0x1B212B, 0x303740, 0x505E74, 0x9AA6B6, 0xE8EEF6, 0xFFFFFF };
#define DARK_ACCENT 0x3A78D8u
static uint32_t g_shade[TH_SHADES], g_accent = DARK_ACCENT, g_tgen;
static int      g_on, g_anchor_l[TH_SHADES], g_acc_l;

static int lum(uint32_t c) { return (int)((((c >> 16) & 255) * 299 + ((c >> 8) & 255) * 587 + (c & 255) * 114) / 1000); }
static uint32_t mix(uint32_t a, uint32_t b, int t) {
    if (t < 0) t = 0;
    if (t > 256) t = 256;
    uint32_t r = (((a >> 16) & 255) * (uint32_t)(256 - t) + ((b >> 16) & 255) * (uint32_t)t) >> 8;
    uint32_t g = (((a >> 8) & 255) * (uint32_t)(256 - t) + ((b >> 8) & 255) * (uint32_t)t) >> 8;
    uint32_t c = ((a & 255) * (uint32_t)(256 - t) + (b & 255) * (uint32_t)t) >> 8;
    return r << 16 | g << 8 | c;
}
static uint32_t map_color(uint32_t c, int light_design) {
    int r = (int)((c >> 16) & 255), g = (int)((c >> 8) & 255), b = (int)(c & 255);
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int chroma = mx - mn, l = lum(c);
    if (chroma >= 70) {
        if (b == mx && b - r >= 60) {
            int d = l - g_acc_l;
            return d >= 0 ? mix(g_accent, 0xFFFFFF, d * 256 / (256 - g_acc_l)) : mix(g_accent, 0x000000, -d * 256 / g_acc_l);
        }
        return c;
    }
    if (light_design) {
        static const int LL[7] = { 255, 248, 229, 211, 109, 30, 0 };
        static const int LS[7] = { TH_BASE, TH_SURFACE, TH_RAISED, TH_LINE, TH_DIM, TH_TEXT, TH_BRIGHT };
        for (int i = 0; i < 6; i++) {
            int a = LL[i], z = LL[i + 1];
            if (l >= z || i == 5) {
                if (l >= a) return g_shade[LS[i]];
                return mix(g_shade[LS[i]], g_shade[LS[i + 1]], (a - l) * 256 / (a - z));
            }
        }
        return g_shade[TH_TEXT];
    }
    for (int i = 0; i < TH_SHADES - 1; i++) {
        int a = g_anchor_l[i], z = g_anchor_l[i + 1];
        if (l <= z || i == TH_SHADES - 2) {
            if (l <= a) return g_shade[i];
            return mix(g_shade[i], g_shade[i + 1], (l - a) * 256 / (z - a ? z - a : 1));
        }
    }
    return g_shade[TH_TEXT];
}
#define CACHE 1024
static uint32_t g_ck[CACHE], g_cv[CACHE];
static uint8_t  g_cu[CACHE];
static uint32_t lookup(uint32_t c, int light) {
    c &= 0xFFFFFFu;
    if (light) c |= 1u << 24;
    uint32_t h = (c * 2654435761u) >> 22 & (CACHE - 1);
    for (int k = 0; k < 16; k++, h = (h + 1) & (CACHE - 1)) {
        if (g_cu[h] && g_ck[h] == c) return g_cv[h];
        if (!g_cu[h]) { uint32_t v = map_color(c & 0xFFFFFFu, light); g_ck[h] = c; g_cv[h] = v; g_cu[h] = 1; return v; }
    }
    return map_color(c & 0xFFFFFFu, light);
}
uint32_t theme_color(uint32_t c) { return g_on ? lookup(c, 0) : c; }
uint32_t theme_color_light(uint32_t c) { return g_on ? lookup(c, 1) : c; }
uint32_t theme_generation(void) { return g_tgen; }

/* ── the language: gui/i18n.c (compiled in), its one call to the settings ── */
void settings_set(const char* key, const char* value) { (void)key; (void)value; }
int  settings_get(const char* key, char* out, int cap) { (void)key; (void)out; (void)cap; return 0; }

int kport_refresh(void) {
    int fd = open("/proc/sysload", O_RDONLY);
    if (fd < 0) return 0;
    size_t cap = 16384, n = 0;
    char* t = (char*)malloc(cap);
    for (;;) {
        if (!t) { close(fd); return 0; }
        if (n + 4096 > cap) { cap *= 2; char* nt = (char*)realloc(t, cap); if (!nt) { free(t); close(fd); return 0; } t = nt; }
        ssize_t r = read(fd, t + n, cap - n - 1);
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fd);
    t[n] = 0;
    int nl = 0;
    for (size_t i = 0; i < n; i++) if (t[i] == '\n') nl++;
    char** ln = (char**)malloc(sizeof(char*) * (size_t)(nl + 1));
    if (!ln) { free(t); return 0; }
    nl = 0;
    for (char* p = t; *p;) {
        char* e = strchr(p, '\n');
        if (e) *e = 0;
        ln[nl++] = p;
        if (!e) break;
        p = e + 1;
    }
    free(g_text); free(g_ln);
    g_text = t; g_ln = ln; g_nl = nl;

    int changed = 0;
    const char* th = kport_find("theme", 0);
    if (th) {
        unsigned gen = 0, acc = 0, s[TH_SHADES] = { 0 };
        int light = 0;
        if (sscanf(th, "%u %d %x %x %x %x %x %x %x %x %x", &gen, &light, &acc, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &s[6], &s[7]) == 11 &&
            gen != g_tgen) {
            g_tgen = gen;
            g_accent = acc;
            int same = acc == DARK_ACCENT;
            for (int i = 0; i < TH_SHADES; i++) { g_shade[i] = s[i]; if (s[i] != DARK[i]) same = 0; }
            g_on = !same;
            for (int i = 0; i < TH_SHADES; i++) g_anchor_l[i] = lum(DARK[i]);
            g_acc_l = lum(DARK_ACCENT);
            memset(g_cu, 0, sizeof(g_cu));
            changed = 1;
        }
    }
    const char* lg = kport_find("lang", 0);
    if (lg) {
        unsigned gen;
        char code[8];
        if (sscanf(lg, "%u %7s", &gen, code) == 2 && strcmp(code, i18n_lang())) { i18n_use(code); changed = 1; }
    }
    const char* fo = kport_find("font", 0);
    if (fo) {
        int ui, doc;
        if (sscanf(fo, "%d %d", &ui, &doc) == 2 && (ui != g_ui_face || doc != g_doc_face)) { g_ui_face = ui; g_doc_face = doc; changed = 1; }
    }
    return changed;
}

static int kcmd_raw(const char* line) { return __banana->kcmd ? __banana->kcmd(line) : -1; }

/* argv[0] in dir cwd; its output and its errors come to fd */
static pid_t start(char* const argv[], const char* cwd, int* fd) {
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) return -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    posix_spawn_file_actions_adddup2(&fa, p[1], 2);
    if (cwd) posix_spawn_file_actions_addchdir_np(&fa, cwd);
    pid_t pid = -1;
    if (posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ) != 0) pid = -1;
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);
    if (pid < 0) close(p[0]);
    *fd = p[0];
    return pid;
}

static int status_of(pid_t pid) {
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

int kport_run(char* const argv[], const char* cwd, void (*line)(void* ctx, const char* s), void* ctx) {
    int fd, n = 0;
    pid_t pid = start(argv, cwd, &fd);
    if (pid < 0) return -1;
    char b[1024];
    ssize_t r;
    while ((r = read(fd, b + n, sizeof(b) - 1 - (size_t)n)) > 0 || (r < 0 && errno == EINTR)) {
        if (r < 0) continue;
        n += (int)r;
        b[n] = 0;
        char* s = b;
        for (char* nl; (nl = strchr(s, '\n')); s = nl + 1) { *nl = 0; if (line) line(ctx, s); }
        n -= (int)(s - b);
        memmove(b, s, (size_t)n);
        if (n == (int)sizeof(b) - 1) { b[n] = 0; if (line) line(ctx, b); n = 0; }     /* (a very long line: in pieces) */
    }
    b[n] = 0;
    if (n && line) line(ctx, b);
    close(fd);
    return status_of(pid);
}

#ifdef __x86_64__
/* a command line's words ("..." and '...' as in the shell), in buf */
static int words(char* buf, char** argv, int max) {
    int argc = 0;
    for (char* p = buf; argc < max - 1; ) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        char* o = argv[argc++] = p;
        for (char q = 0; *p && (q || (*p != ' ' && *p != '\t')); p++) {
            if (q ? *p == q : *p == '"' || *p == '\'') q = q ? 0 : *p;
            else *o++ = *p;
        }
        if (*p) p++;
        *o = 0;
    }
    argv[argc] = NULL;
    return argc;
}

/* is this command a program of its own? The system's are links to kcmd in
 * /bin (apps/kcmd), or in no folder at all (sysinstall) */
static int is_program(const char* name) {
    char path[80], to[128];
    if (strchr(name, '/') || snprintf(path, sizeof(path), "/bin/%s", name) >= (int)sizeof(path)) return 0;
    ssize_t n = readlink(path, to, sizeof(to) - 1);
    if (n < 0) return access(path, X_OK) == 0;
    to[n] = 0;
    return !strstr(to, "/kcmd/");
}

/* an order of the desktop's (kernel/deskctl.h: deskctl, sysconf, settings...):
 * given to it here, no program started. -2: it is not one */
static int as_order(const char* line, char* out, int cap) {
    int fd = open("/proc/deskctl", O_WRONLY);
    if (fd < 0) return -2;
    ssize_t w = write(fd, line, strlen(line));
    int e = errno, n = 0;
    close(fd);
    if (w < 0 && e == EINVAL) return -2;
    if (out && cap > 0 && (fd = open("/proc/deskctl", O_RDONLY)) >= 0) {
        for (ssize_t r; n < cap - 1 && (r = read(fd, out + n, (size_t)(cap - 1 - n))) > 0; ) n += (int)r;
        out[n] = 0;
        close(fd);
    }
    return w >= 0 ? 0 : e == EPERM ? 126 : -1;
}

/* -2: not a program, the system runs it */
static int as_program(const char* line, char* out, int cap) {
    int o = as_order(line, out, cap);
    if (o != -2) return o;
    char buf[1024], *argv[32];
    snprintf(buf, sizeof(buf), "%s", line);
    if (!words(buf, argv, 32) || !is_program(argv[0])) return -2;
    int fd, n = 0;
    pid_t pid = start(argv, NULL, &fd);
    if (pid < 0) return -1;
    char skip[256];
    ssize_t r;
    for (;;) {
        int room = out ? cap - 1 - n : 0;
        r = room > 0 ? read(fd, out + n, (size_t)room) : read(fd, skip, sizeof(skip));   /* (read to its end: it never waits for us) */
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        if (room > 0) n += (int)r;
    }
    if (out && cap > 0) out[n] = 0;
    close(fd);
    return status_of(pid);
}
#else
static int as_program(const char* line, char* out, int cap) { (void)line; (void)out; (void)cap; return -2; }
#endif

int kport_cmd(const char* fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    int st = as_program(line, NULL, 0);
    return st == -2 ? kcmd_raw(line) : st;
}

/* the same, its output kept (at most cap - 1 bytes, NUL-ended): the
 * command writes to this app's standard output, so for its length that is
 * a pipe read here (a command's report is a few lines: the pipe holds it) */
int kport_cmd_out(char* out, int cap, const char* fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (out && cap) out[0] = 0;
    int st = as_program(line, out, cap);
    if (st != -2) return st;
    if (!__banana->kcmd) return -1;
    int p[2];
    if (pipe(p) != 0) return kcmd_raw(line);
    fflush(stdout);
    int saved = dup(1);
    dup2(p[1], 1);
    st = kcmd_raw(line);
    dup2(saved, 1);
    close(saved);
    close(p[1]);
    int n = 0;
    if (out && cap > 1) {
        ssize_t r;
        while (n < cap - 1 && (r = read(p[0], out + n, (size_t)(cap - 1 - n))) > 0) n += (int)r;
        out[n] = 0;
    }
    close(p[0]);
    return st;
}
