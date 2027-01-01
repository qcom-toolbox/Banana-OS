/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A PDF as pictures of its pages, for the printers that take no PDF: PWG
 * Raster (PWG 5102.4, every IPP Everywhere printer) and Apple's URF (every
 * AirPrint one). MuPDF's mutool draws the pages (ports/mupdf). */
#include "print.h"
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#define SIDE_MOST 20000                  /* pixels: 33 inches at 600 dpi */

static const char* mutool(void) {
    const char* m = getenv("PRINT_MUTOOL");
    if (!m) m = "/bin/mutool";
    return access(m, X_OK) ? NULL : m;
}
int raster_can(const caps_t* c) { return (c->formats & F_PWG && c->pwg.colors) || (c->formats & F_URF && c->urf.colors) ? mutool() ? 1 : -1 : 0; }

/* the resolution for this quality: the one meant, else the next finer, else the finest there is */
static int dpi_of(const raster_t* r, int quality) {
    int want = quality == 5 ? 600 : 300, best = 0;
    for (int i = 0; i < r->n; i++) if (r->dpi[i] == want) return want;
    for (int i = 0; i < r->n; i++) {
        int d = r->dpi[i];
        if (!best || (best < want ? d > best : d >= want && d < best)) best = d;
    }
    return best ? best : want;
}

/* ── the pages, one after the other, as mutool writes them (PGM, PPM) ── */
static int number(FILE* f) {
    int c, n = 0, some = 0;
    while ((c = getc(f)) == ' ' || c == '\n' || c == '\r' || c == '\t') {}
    for (; c >= '0' && c <= '9' && n < 1000000; c = getc(f)) { n = n * 10 + c - '0'; some = 1; }
    return some ? n : -1;                                            /* (and the one space after it is taken) */
}
/* 1 a page, 0 no more, -1 that is not one */
static int page_read(FILE* f, int n, int* w, int* h, uint8_t** px) {
    int c = getc(f);
    *px = NULL;
    if (c == EOF) return 0;
    if (c != 'P' || getc(f) != (n == 1 ? '5' : '6')) return -1;
    *w = number(f); *h = number(f);
    if (number(f) != 255 || *w < 1 || *h < 1 || *w > SIDE_MOST || *h > SIDE_MOST) return -1;
    size_t all = (size_t)*w * (size_t)*h * (size_t)n;
    *px = (uint8_t*)malloc(all);
    if (*px && fread(*px, 1, all, f) == all) return 1;
    free(*px);
    *px = NULL;
    return -1;
}

/* ── on the sheet ── */
/* page (w x h) in the middle of a sheet (W x H): turned when only that way up
 * it has the sheet's shape, made smaller when it is larger */
static uint8_t* sheet_of(const uint8_t* p, int w, int h, int n, int W, int H) {
    uint8_t* s = (uint8_t*)malloc((size_t)W * (size_t)H * (size_t)n);
    if (!s) return NULL;
    memset(s, 255, (size_t)W * (size_t)H * (size_t)n);
    int turn = (w > h) != (W > H) && w != h, pw = turn ? h : w, ph = turn ? w : h;
    int tw = pw, th = ph;
    if (pw > W + 2 || ph > H + 2) {
        if ((long long)pw * H > (long long)ph * W) { tw = W; th = (int)((long long)ph * W / pw); }
        else { th = H; tw = (int)((long long)pw * H / ph); }
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
    }
    int x0 = (W - tw) / 2, y0 = (H - th) / 2;                        /* (a pixel or two too wide: cut on both sides) */
    for (int y = 0; y < th; y++) {
        int Y = y + y0;
        if (Y < 0 || Y >= H) continue;
        int v0 = (int)((long long)y * ph / th), v1 = (int)((long long)(y + 1) * ph / th);
        for (int x = 0; x < tw; x++) {
            int X = x + x0;
            if (X < 0 || X >= W) continue;
            uint8_t* d = s + ((size_t)Y * (size_t)W + (size_t)X) * (size_t)n;
            int u0 = (int)((long long)x * pw / tw), u1 = (int)((long long)(x + 1) * pw / tw);
            unsigned sum[3] = { 0, 0, 0 }, k = 0;
            for (int v = v0; v < v1 || v == v0; v++) for (int u = u0; u < u1 || u == u0; u++, k++) {
                /* (turned: to the left, as everybody binds a sheet) */
                int sx = turn ? w - 1 - v : u, sy = turn ? u : v;
                const uint8_t* q = p + ((size_t)sy * (size_t)w + (size_t)sx) * (size_t)n;
                for (int i = 0; i < n; i++) sum[i] += q[i];
            }
            for (int i = 0; i < n; i++) d[i] = (uint8_t)((sum[i] + k / 2) / k);
        }
    }
    return s;
}
/* the back of a sheet, for printers whose paper comes back mirrored or upside down */
static void mirror(uint8_t* s, int W, int H, int n, int across, int along) {
    size_t line = (size_t)W * (size_t)n;
    if (along) for (int y = 0; y < H / 2; y++) {
        uint8_t *a = s + (size_t)y * line, *b = s + (size_t)(H - 1 - y) * line;
        for (size_t i = 0; i < line; i++) { uint8_t t = a[i]; a[i] = b[i]; b[i] = t; }
    }
    if (across) for (int y = 0; y < H; y++) {
        uint8_t* l = s + (size_t)y * line;
        for (int a = 0, b = W - 1; a < b; a++, b--) for (int i = 0; i < n; i++) { uint8_t t = l[a * n + i]; l[a * n + i] = l[b * n + i]; l[b * n + i] = t; }
    }
}

/* ── the lines, packed (the same in both) ── */
static void line_put(FILE* f, const uint8_t* l, int W, int n) {
    for (int x = 0; x < W; ) {
        int k = 1;
#define SAME(a, b) (!memcmp(l + (size_t)(a) * (size_t)n, l + (size_t)(b) * (size_t)n, (size_t)n))
        while (x + k < W && k < 128 && SAME(x, x + k)) k++;
        if (k > 1 || x + 1 == W) { putc(k - 1, f); fwrite(l + (size_t)x * (size_t)n, (size_t)n, 1, f); x += k; continue; }
        while (x + k < W && k < 128 && !(x + k + 1 < W && SAME(x + k, x + k + 1))) k++;
        if (k == 1) putc(0, f); else putc(257 - k, f);
        fwrite(l + (size_t)x * (size_t)n, (size_t)n, (size_t)k, f);
        x += k;
#undef SAME
    }
}
static void lines_put(FILE* f, const uint8_t* s, int W, int H, int n) {
    size_t line = (size_t)W * (size_t)n;
    for (int y = 0; y < H; ) {
        int k = 1;
        while (y + k < H && k < 256 && !memcmp(s + (size_t)y * line, s + (size_t)(y + k) * line, line)) k++;
        putc(k - 1, f);
        line_put(f, s + (size_t)y * line, W, n);
        y += k;
    }
}
static void put32(uint8_t* h, int at, uint32_t v) { h[at] = (uint8_t)(v >> 24); h[at + 1] = (uint8_t)(v >> 16); h[at + 2] = (uint8_t)(v >> 8); h[at + 3] = (uint8_t)v; }

typedef struct { int W, H, n, dpi, duplex, tumble, quality, across, along; const char* paper; } sheet_t;
static void pwg_page(FILE* f, const sheet_t* g) {
    static uint8_t h[1796];
    memset(h, 0, sizeof(h));
    strcpy((char*)h, "PwgRaster");
    put32(h, 272, (uint32_t)g->duplex);
    put32(h, 276, (uint32_t)g->dpi); put32(h, 280, (uint32_t)g->dpi);
    put32(h, 340, 1);                                                /* copies: the job says how many */
    put32(h, 352, (uint32_t)(g->W * 72LL / g->dpi)); put32(h, 356, (uint32_t)(g->H * 72LL / g->dpi));
    put32(h, 368, (uint32_t)g->tumble);
    put32(h, 372, (uint32_t)g->W); put32(h, 376, (uint32_t)g->H);
    put32(h, 384, 8); put32(h, 388, (uint32_t)g->n * 8); put32(h, 392, (uint32_t)(g->W * g->n));
    put32(h, 400, g->n == 1 ? 18 : 19);                              /* sGray, sRGB */
    put32(h, 420, (uint32_t)g->n);
    put32(h, 456, g->across ? 0xFFFFFFFFu : 1); put32(h, 460, g->along ? 0xFFFFFFFFu : 1);
    put32(h, 472, (uint32_t)g->W); put32(h, 476, (uint32_t)g->H);
    put32(h, 484, (uint32_t)g->quality);
    snprintf((char*)h + 1732, 64, "%s", g->paper);
    fwrite(h, sizeof(h), 1, f);
}
static void urf_page(FILE* f, const sheet_t* g) {
    uint8_t h[32] = { 0 };
    h[0] = (uint8_t)(g->n * 8);
    h[1] = g->n == 1 ? 0 : 1;
    h[2] = g->duplex ? g->tumble ? 2 : 3 : 1;
    h[3] = (uint8_t)(g->quality ? g->quality : 4);
    put32(h, 12, (uint32_t)g->W); put32(h, 16, (uint32_t)g->H); put32(h, 20, (uint32_t)g->dpi);
    fwrite(h, sizeof(h), 1, f);
}

static FILE* drawn(const char* pdf, const options_t* o, int dpi, int gray, pid_t* pid) {
    char res[16], pages[32], *a[24];
    int n = 0, p[2];
    posix_spawn_file_actions_t fa;
    snprintf(res, sizeof(res), "%d", dpi);
    if (o->from) snprintf(pages, sizeof(pages), o->to >= 99999 ? "%d-N" : "%d-%d", o->from, o->to); else strcpy(pages, "1-N");
    const char* m = mutool();
    if (!m || pipe(p)) return NULL;
#ifdef __BANANA_OS__
    /* the document is a stranger's as often as not: mutool gets this one file and nothing else */
    static const char CONFINE[] = "/bin/confine";
    if (!access(CONFINE, X_OK)) {
        a[n++] = (char*)"confine"; a[n++] = (char*)"-x"; a[n++] = (char*)m; a[n++] = (char*)"-r"; a[n++] = (char*)pdf; a[n++] = (char*)m;
        m = CONFINE;
    }
#endif
    if (!n) a[n++] = (char*)"mutool";
    a[n++] = (char*)"draw"; a[n++] = (char*)"-q"; a[n++] = (char*)"-F"; a[n++] = (char*)(gray ? "pgm" : "ppm");
    a[n++] = (char*)"-c"; a[n++] = (char*)(gray ? "gray" : "rgb"); a[n++] = (char*)"-r"; a[n++] = res; a[n++] = (char*)"-o"; a[n++] = (char*)"-"; a[n++] = (char*)pdf; a[n++] = pages; a[n] = NULL;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    posix_spawn_file_actions_addclose(&fa, p[0]);
    if (p[1] != 1) posix_spawn_file_actions_addclose(&fa, p[1]);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    int bad = posix_spawn(pid, m, &fa, NULL, a, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);
    FILE* f = bad ? NULL : fdopen(p[0], "rb");
    if (!f) close(p[0]);
    return f;
}

/* d: a PDF, which becomes what this printer takes; 0, or -1 and why (d is as it was) */
int raster_make(document_t* d, const caps_t* c, const options_t* o, char* err, size_t cap) {
    int pwg = c->formats & F_PWG && c->pwg.colors, w, h, pages = 0, rc = -1;
    const raster_t* r = pwg ? &c->pwg : &c->urf;
    int gray = !(r->colors & 2) || (r->colors & 1 && (o->color == 2 || !c->color));
    const char* paper = o->paper[0] ? o->paper : c->paper[0] ? c->paper : "iso_a4_210x297mm";
    sheet_t g = { .n = gray ? 1 : 3, .dpi = dpi_of(r, o->quality), .quality = o->quality, .paper = paper, .duplex = o->sides > 1, .tumble = o->sides == 3 };
    paper_hmm(paper, &w, &h);
    g.W = (int)((long long)w * g.dpi / 2540); g.H = (int)((long long)h * g.dpi / 2540);       /* (as CUPS counts them) */
    if (g.W > SIDE_MOST || g.H > SIDE_MOST) { snprintf(err, cap, _("this paper is too large")); return -1; }
    /* (mutool wants a file with a name) */
    char name[] = "/tmp/lp-XXXXXX";
    int fd = mkstemp(name);
    FILE *t = fd < 0 ? NULL : fdopen(fd, "wb"), *out = tmpfile();
    static char k[65536];
    size_t m;
    int bad = !t || !out;
    rewind(d->f);
    while (!bad && (m = fread(k, 1, sizeof(k), d->f)) > 0) bad = fwrite(k, 1, m, t) != m;
    if (t ? fclose(t) != 0 : fd >= 0 && close(fd) != 0) bad = 1;
    if (bad) snprintf(err, cap, _("no room in /tmp"));
    else {
        pid_t pid = -1;
        FILE* in = drawn(name, o, g.dpi, gray, &pid);
        uint8_t* p = NULL;
        int pw, ph, got = -1, status = -1;
        if (pwg) fwrite("RaS2", 4, 1, out); else fwrite("UNIRAST\0\0\0\0\0", 12, 1, out);
        while (in && (got = page_read(in, g.n, &pw, &ph, &p)) == 1) {
            uint8_t* s = sheet_of(p, pw, ph, g.n, g.W, g.H);
            free(p);
            if (!s) { got = -2; break; }
            int back = g.duplex && pages & 1;
            g.across = back && ((r->back == 1 && g.tumble) || (r->back == 2 && !g.tumble) || (r->back == 3 && g.tumble));
            g.along = back && ((r->back == 1 && !g.tumble) || (r->back == 2 && !g.tumble) || (r->back == 3 && g.tumble));
            mirror(s, g.W, g.H, g.n, g.across, g.along);
            if (pwg) pwg_page(out, &g); else urf_page(out, &g);
            lines_put(out, s, g.W, g.H, g.n);
            free(s);
            pages++;
        }
        if (in) fclose(in);
        if (in) while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        if (got == -2) snprintf(err, cap, _("no memory"));
        else if (got || !pages || status) snprintf(err, cap, _("the document could not be read"));
        else {
            uint8_t b[4];
            put32(b, 0, (uint32_t)pages);
            if (!pwg && (fseeko(out, 8, SEEK_SET) || fwrite(b, 4, 1, out) != 1 || fseeko(out, 0, SEEK_END))) bad = 1;
            long long size = ftello(out);
            if (bad || ferror(out) || fflush(out) || size < 0) snprintf(err, cap, _("no room in /tmp"));
            else {
                fclose(d->f);
                d->f = out;
                d->size = size;
                d->drawn = 1;
                d->type = pwg ? "image/pwg-raster" : "image/urf";
                rewind(out);
                out = NULL;
                rc = 0;
            }
        }
    }
    if (out) fclose(out);
    if (fd >= 0) unlink(name);
    return rc;
}
