/* SPDX-License-Identifier: GPL-3.0-or-later */
/* printgui: the window that prints a document (Writer's, Sheets', Files' and
 * the others' "Print"), and without a document the printers of this computer.
 *
 *     printgui [-r] [-t TITLE] [FILE]      -r: FILE was made for this, it is removed once it is open
 *
 * What prints is lp's (../print). The network is asked in threads: the window
 * never waits for a printer. They and the window share what is below `M`. */
#include <banana.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "../office/parts.h"
#include "../print/print.h"
#include "kbnav.h"
#include "kport.h"

static pthread_mutex_t M = PTHREAD_MUTEX_INITIALIZER;
static void tell(void) { __atomic_fetch_add(&g_gen, 1, __ATOMIC_RELAXED); }          /* (from a thread: draw again) */
static int go(void* (*what)(void*), void* arg) {
    pthread_t t;
    if (pthread_create(&t, NULL, what, arg)) return -1;
    pthread_detach(t);
    return 0;
}

/* ── the printers ── */
enum { NOT_ASKED, ASKED, ANSWERED, SILENT };
typedef struct { printer_t p; int own, asked; caps_t c; char label[128], make[128], where[128], err[200]; } row_t;      /* own: added, not only found */
static row_t R[PRINTERS_MAX];
static int   NR, g_at = -1, g_picked;                                /* the one chosen; by the person */
static char  g_usual[64];
static int   g_looking, g_askers;

static int row_of(const char* uri) { for (int i = 0; i < NR; i++) if (!strcmp(R[i].p.uri, uri)) return i; return -1; }
static row_t* chosen(void) { return g_at >= 0 && g_at < NR ? &R[g_at] : NULL; }

static void* asking(void* arg) {
    (void)arg;
    for (;;) {
        char uri[sizeof(R[0].p.uri)] = "", err[200] = "";
        caps_t c;
        pthread_mutex_lock(&M);
        for (int i = 0; i < NR && !*uri; i++) if (R[i].asked == NOT_ASKED) { R[i].asked = ASKED; strcpy(uri, R[i].p.uri); }
        if (!*uri) g_askers--;
        pthread_mutex_unlock(&M);
        if (!*uri) return NULL;
        int bad = printer_ask(uri, &c, err, sizeof(err));
        pthread_mutex_lock(&M);
        int i = row_of(uri);
        if (i >= 0) {
            R[i].asked = bad ? SILENT : ANSWERED;
            strcpy(R[i].err, err);
            if (!bad) {
                R[i].c = c;
                if (c.make[0]) strcpy(R[i].make, c.make);
                if (c.where[0]) strcpy(R[i].where, c.where);
            }
        }
        pthread_mutex_unlock(&M);
        tell();
    }
}
static void ask_all(void) {
    int n = 0;
    for (int i = 0; i < NR; i++) n += R[i].asked == NOT_ASKED;
    for (n = least(n, 6); g_askers < n; g_askers++) if (go(asking, NULL)) break;
}

static void own_read(void) {             /* those that were added; what is known of them stays */
    static printers_t l;
    char at[sizeof(R[0].p.uri)] = "";
    if (chosen()) strcpy(at, chosen()->p.uri);
    printers_read(&l);
    strcpy(g_usual, l.usual);
    for (int i = 0; i < NR; i++) R[i].own = 0;
    for (int i = 0; i < l.n; i++) {
        int k = row_of(l.p[i].uri);
        if (k < 0) { if (NR == PRINTERS_MAX) break; k = NR++; memset(&R[k], 0, sizeof(R[k])); }
        R[k].p = l.p[i];
        R[k].own = 1;
        strcpy(R[k].label, l.p[i].name);
    }
    /* in the order of the lists, the others after them */
    static row_t o[PRINTERS_MAX];
    int n = 0;
    for (int i = 0; i < l.n; i++) { int k = row_of(l.p[i].uri); if (k >= 0 && R[k].own == 1) { o[n++] = R[k]; R[k].own = 2; } }
    for (int i = 0; i < NR; i++) if (!R[i].own) o[n++] = R[i];
    memcpy(R, o, sizeof(R[0]) * (size_t)n);
    NR = n;
    g_at = *at ? row_of(at) : -1;
}
static void choose_one(void) {           /* until somebody does: the usual one, or the first that answers */
    if (g_picked && chosen()) return;
    int best = -1, most_ = 0;
    for (int i = 0; i < NR; i++) {
        int v = (R[i].own && !strcasecmp(R[i].p.name, g_usual) ? 8 : 0) + (R[i].asked != SILENT ? 2 : 0) + (R[i].own ? 2 : 0) + (R[i].asked == ANSWERED ? 1 : 0);
        if (v > most_) { most_ = v; best = i; }
    }
    if (best != g_at) { g_at = best; g_gen++; }
}

static void* looking(void* arg) {
    (void)arg;
    static found_t f[PRINTERS_MAX];
    int n = mdns_printers(f, PRINTERS_MAX, 3000, getenv("PRINTERS_ASK"));
    pthread_mutex_lock(&M);
    for (int i = 0; i < n; i++) {
        int k = row_of(f[i].uri);
        if (k < 0) {
            if (NR == PRINTERS_MAX) break;
            k = NR++;
            memset(&R[k], 0, sizeof(R[k]));
            strcpy(R[k].p.uri, f[i].uri);
            printer_name(&f[i], R[k].p.name, sizeof(R[k].p.name));
            strcpy(R[k].label, f[i].name);
        }
        if (!R[k].make[0]) strcpy(R[k].make, f[i].make);
        if (!R[k].where[0]) strcpy(R[k].where, f[i].where);
    }
    g_looking = 0;
    ask_all();
    pthread_mutex_unlock(&M);
    tell();
    return NULL;
}
static void look_again(void) {
    for (int i = 0; i < NR; i++) if (R[i].asked == SILENT) R[i].asked = NOT_ASKED;
    ask_all();
    if (!g_looking) g_looking = !go(looking, NULL);
    g_gen++;
}

/* ── the document ── */
static int  g_fd = -1, g_manage;         /* g_manage: no document, the printers */
static char g_name[200], g_kind[40];
static long long g_size;
static int  g_pdf, g_jpeg;
static options_t O;
static field_t   g_pages;

static int document_take(const char* path, int once) {
    uint8_t b[16] = { 0 };
    struct stat st;
    g_fd = open(path, O_RDONLY | O_CLOEXEC);
    if (g_fd < 0 || fstat(g_fd, &st)) return -1;
    if (S_ISDIR(st.st_mode)) { errno = EISDIR; return -1; }
    if (once) unlink(path);
    g_size = st.st_size;
    ssize_t n = pread(g_fd, b, sizeof(b), 0);
    g_pdf = n >= 5 && !memcmp(b, "%PDF-", 5);
    g_jpeg = b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF;
    int pic = g_jpeg || !memcmp(b, "\x89PNG", 4) || !memcmp(b, "GIF8", 4) || !memcmp(b, "BM", 2) || (!memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WEBP", 4));
    strcpy(g_kind, g_pdf ? "PDF" : pic ? N_("Picture") : N_("Text"));
    return 0;
}

/* ── a job ── */
enum { J_NONE, J_SENDING, J_THERE, J_FAILED };
static struct { int on, id, state, test, going; printer_t p; caps_t c; options_t o; char say[320]; } J;
static int g_closed;                     /* the window is gone: what is being sent is sent to its end */

static FILE* test_page(const printer_t* p) {
    FILE* f = tmpfile();
    time_t now = time(NULL);
    char when[80];
    if (!f) return NULL;
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M", localtime(&now));
    fprintf(f, "\n\n   Banana OS\n   =========\n\n   %s\n\n   %s\n   %s\n   %s\n\n\n   ABCDEFGHIJKLMNOPQRSTUVWXYZ  abcdefghijklmnopqrstuvwxyz\n   0123456789  .,;:!?  ()[]{}  +-*/=<>  @#$%%&\n"
               "   \xC3\xA0\xC3\xA2\xC3\xA4 \xC3\xA9\xC3\xA8\xC3\xAA\xC3\xAB \xC3\xAE\xC3\xAF \xC3\xB4\xC3\xB6 \xC3\xB9\xC3\xBB\xC3\xBC \xC3\xA7 \xC3\x9F \xC5\x93 \xE2\x82\xAC\n\n\n   ", _("This printer works."), p->name, p->uri, when);
    for (int i = 0; i < 64; i++) fputs(i % 8 < 4 ? "\xE2\x96\x88" : "\xE2\x96\x91", f);
    fputs("\n", f);
    fflush(f);
    return f;
}

static void* sending(void* arg) {
    (void)arg;
    char err[320] = "";
    document_t d = { 0 };
    int id = 0, test = J.test, fd = test ? -1 : dup(g_fd), bad;
    FILE* f = test ? test_page(&J.p) : fd >= 0 ? fdopen(fd, "rb") : NULL;
    if (!f) { snprintf(err, sizeof(err), "%s", strerror(errno)); bad = 1; if (fd >= 0) close(fd); }
    else {
        bad = document_open(f, test ? "Banana OS" : g_name, &J.c, &J.o, &d, err, sizeof(err)) != 0;
        if (bad) fclose(f);
        else { bad = job_send(&J.p, &J.c, &J.o, &d, 1, &id, err, sizeof(err)) != 1; if (d.f) fclose(d.f); }
    }
    pthread_mutex_lock(&M);
    J.on = bad ? J_FAILED : J_THERE;
    J.id = id;
    J.state = 3;
    if (bad) { if (!test && !strncmp(err, g_name, strlen(g_name))) snprintf(J.say, sizeof(J.say), "%s", err); else snprintf(J.say, sizeof(J.say), "%s: %s", J.p.name, err); }
    pthread_mutex_unlock(&M);
    tell();
    for (int turn = 1, state = bad ? 9 : 3, miss = 0; state < 7 && miss < 5 && !__atomic_load_n(&g_closed, __ATOMIC_RELAXED); turn++) {
        struct timespec t = { turn < 4 ? 1 : 2, 0 };
        caps_t c;
        nanosleep(&t, NULL);
        state = job_state(&J.p, id, err, sizeof(err));
        if (state < 0) { state = 3; miss++; continue; }
        miss = 0;
        int known = turn % 3 == 0 && !printer_ask(J.p.uri, &c, err, sizeof(err));         /* (no paper, perhaps) */
        pthread_mutex_lock(&M);
        int i = known ? row_of(J.p.uri) : -1;
        if (i >= 0) { R[i].c = c; J.c = c; }
        if (state != J.state || i >= 0) { J.state = state; tell(); }
        pthread_mutex_unlock(&M);
    }
    __atomic_store_n(&J.going, 0, __ATOMIC_RELEASE);
    tell();
    return NULL;
}
static void* stopping(void* arg) {
    char err[200];
    (void)arg;
    job_cancel(&J.p, J.id, err, sizeof(err));
    return NULL;
}

/* "3", "2-5", "" all of them: 0, or -1 */
static int pages_read(int* from, int* to) {
    const char* s = g_pages.t;
    char* e;
    *from = *to = 0;
    while (*s == ' ') s++;
    if (!*s) return 0;
    long a = strtol(s, &e, 10), b = a;
    if (e == s || a < 1) return -1;
    while (*e == ' ') e++;
    if (*e == '-') { s = e + 1; b = strtol(s, &e, 10); if (e == s) b = 99999; }
    while (*e == ' ') e++;
    if (*e || b < a || b > 99999) return -1;
    *from = (int)a; *to = (int)b;
    return 0;
}

static int can_print(const row_t* r) {
    return r && r->asked == ANSWERED && !r->c.refuses && printer_prints(&r->c, g_jpeg) > 0 && !__atomic_load_n(&J.going, __ATOMIC_ACQUIRE);
}
static void print_it(int test) {
    char err[320];
    row_t* r = chosen();
    if (!can_print(r)) return;
    if (!test && pages_read(&O.from, &O.to)) { say(_("Pages: a number, or the first and the last, as 2-5"), 1); return; }
    memset(&J, 0, sizeof(J));
    J.test = test;
    J.p = r->p;
    J.c = r->c;
    if (test) J.o.copies = 1;
    else {
        J.o = O;
        if (J.o.copies > r->c.copies) J.o.copies = r->c.copies;
        if (!r->c.color) J.o.color = 0;
        if (!r->c.long_edge && !r->c.short_edge) J.o.sides = 0;
        snprintf(J.o.title, sizeof(J.o.title), "%s", g_name);
    }
    say("", 0);
    /* (one that prints is one of this computer's from then on) */
    if (!r->own && printers_add(r->p.name, r->p.uri, err, sizeof(err)) == 0) { g_picked = 1; own_read(); }
    J.on = J_SENDING;
    J.going = 1;
    if (go(sending, NULL)) { J.on = J_FAILED; J.going = 0; strcpy(J.say, _("No memory")); }
    g_gen++;
}

/* what becomes of it */
static const char* job_says(int* bad) {
    static char t[400];
    char why[120];
    *bad = 0;
    switch (J.on) {
    case J_NONE: return "";
    case J_SENDING: snprintf(t, sizeof(t), _("Sending to %s..."), J.p.name); return t;
    case J_FAILED: *bad = 1; return J.say;
    }
    if (J.state < 7 && J.c.state == 5) {
        *bad = 1;
        snprintf(t, sizeof(t), _("The printer has stopped: %s"), J.c.reasons[0] ? reason_text(J.c.reasons, why, sizeof(why)) : "?");
        return t;
    }
    switch (J.state) {
    case 5: return _("Printing...");
    case 7: return _("Cancelled.");
    case 8: *bad = 1; return _("The printer could not print it.");
    case 9: return _("Printed.");
    }
    return _("Sent, waiting for its turn.");
}

/* ── the jobs of the one chosen (the printers' window) ── */
static job_t JB[50];
static int   NJ;
static char  g_jobs_of[sizeof(R[0].p.uri)];
__attribute__((noreturn)) static void* jobs_looking(void* arg) {
    (void)arg;
    static job_t j[N(JB)];
    for (;;) {
        printer_t p = { 0 };
        char err[200];
        pthread_mutex_lock(&M);
        if (chosen() && chosen()->asked == ANSWERED) p = chosen()->p;
        pthread_mutex_unlock(&M);
        int n = p.uri[0] ? jobs_read(&p, 1, 0, j, N(JB), err, sizeof(err)) : 0;
        pthread_mutex_lock(&M);
        if (n < 0) n = 0;
        if (chosen() && !strcmp(chosen()->p.uri, p.uri) && (n != NJ || strcmp(g_jobs_of, p.uri) || memcmp(j, JB, sizeof(j[0]) * (size_t)n))) {
            memcpy(JB, j, sizeof(j[0]) * (size_t)n);
            NJ = n;
            strcpy(g_jobs_of, p.uri);
            tell();
        }
        pthread_mutex_unlock(&M);
        struct timespec t = { 2, 0 };
        nanosleep(&t, NULL);
    }
}
typedef struct { printer_t p; int id; } stop_t;
static void* job_stopping(void* arg) { char err[200]; stop_t* s = (stop_t*)arg; job_cancel(&s->p, s->id, err, sizeof(err)); free(s); return NULL; }

/* ── the window ── */
int g_quit;                              /* (parts.h) */
static int g_win, g_over, g_scroll;      /* g_over: a printer is being added by its address */
static field_t g_aname, g_auri, *g_typing;
static char g_awhy[200];
enum { H_NONE, H_ROW, H_LOOK, H_ADD, H_LESS, H_MORE, H_PAGES, H_PAPER, H_SIDES, H_COLOR, H_QUALITY, H_WAY, H_PRINT, H_CLOSE, H_STOP, H_USUAL, H_TEST, H_REMOVE, H_JOB, H_ANAME, H_AURI, H_AOK, H_ACANCEL };
typedef struct { int x, y, w, h, id, arg; } hot_t;
static hot_t   HOT[KBNAV_MAX];
static int     NHOT;
static kbnav_t g_nav;
static void hot(int x, int y, int w, int h, int id, int arg) {
    if (NHOT == KBNAV_MAX) return;
    HOT[NHOT++] = (hot_t){ x, y, w, h, id, arg };
    kbnav_add(&g_nav, x, y, w, h);
}
static const hot_t* hot_at(int x, int y) { for (int i = NHOT - 1; i >= 0; i--) if (in(x, y, HOT[i].x, HOT[i].y, HOT[i].w, HOT[i].h)) return &HOT[i]; return NULL; }
static int over(int x, int y, int w, int h) { return !ctxmenu_is_open() && in(g_mx, g_my, x, y, w, h); }

static const struct { const char *ipp, *name; } PAPERS[] = {
    { "", N_("The printer's") }, { "iso_a4_210x297mm", "A4" }, { "iso_a5_148x210mm", "A5" }, { "iso_a3_297x420mm", "A3" }, { "na_letter_8.5x11in", N_("Letter") }, { "na_legal_8.5x14in", N_("Legal") },
};
static const char* const SIDES[] = { N_("The printer's choice"), N_("One side"), N_("Both sides"), N_("Both sides, turned over at the top") };
static const char* const COLORS_[] = { N_("The printer's choice"), N_("Color"), N_("Black and white") };
static const char* const QUALITY[] = { N_("The printer's choice"), N_("Draft"), N_("Normal"), N_("Best") };
static const char* const WAYS[] = { N_("Portrait"), N_("Landscape") };

static void label(int x, int y, int w, const char* s, int bold, int px, uint32_t c) {       /* cut short with "..." */
    char t[300];
    int n = (int)strlen(s);
    if (text_w(s, bold, px) <= w) { text_at(x, y, x, y - 2, x + w, y + 30, s, bold, 0, px, c); return; }
    while (n > 0) {
        do n--; while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80);
        snprintf(t, sizeof(t), "%.*s...", least(n, 280), s);
        if (text_w(t, bold, px) <= w) break;
    }
    text_at(x, y, x, y - 2, x + w, y + 30, t, bold, 0, px, c);
}
static int button(int x, int y, const char* s, int kind, int id, int arg) {                 /* kind: 0 plain, 1 the one meant, 2 not now; its width */
    int w = most(76, text_w(s, 0, 13) + 28), lit = kind != 2 && over(x, y, w, 28);
    gfx_round_frame(x, y, w, 28, 6, kind == 1 ? (lit ? gfx_mix(C_SEL, 0xFFFFFF, 30) : C_SEL) : lit ? gfx_mix(C_FIELD, C_INK, 24) : C_FIELD, kind == 1 ? C_SEL : C_EDGE);
    text_at(x + (w - text_w(s, 0, 13)) / 2, y + (28 - text_h(13)) / 2, x, y, x + w, y + 28, s, 0, 0, 13, kind == 1 ? 0xFFFFFF : kind == 2 ? C_EDGE : C_INK);
    if (kind != 2) hot(x, y, w, 28, id, arg);
    return w;
}
static int button_w(const char* s) { return most(76, text_w(s, 0, 13) + 28); }
static void drop(int x, int y, int w, const char* s, int off_, int id) {                     /* a list that opens */
    gfx_round_frame(x, y, w, 26, 5, C_FIELD, !off_ && over(x, y, w, 26) ? C_SEL : C_EDGE);
    label(x + 9, y + (26 - text_h(13)) / 2, w - 32, s, 0, 13, off_ ? C_EDGE : C_INK);
    gfx_chevron(x + w - 14, y + 13, 0, 1, 8, off_ ? C_EDGE : C_DIM);
    if (!off_) hot(x, y, w, 26, id, 0);
}
static void printer_icon(int x, int y, uint32_t c) {                                         /* 24 x 22 */
    box(x + 6, y, x + 18, y + 6, gfx_mix(C_PAGE, c, 150));
    gfx_round_rect(x, y + 6, 24, 10, 3, c);
    box(x + 5, y + 12, x + 19, y + 21, 0xFFFFFF);
    box(x + 7, y + 15, x + 17, y + 16, 0x8A94A3);
    box(x + 7, y + 18, x + 14, y + 19, 0x8A94A3);
    box(x + 19, y + 8, x + 21, y + 10, C_PAGE);
}
static const char* state_of(const row_t* r, uint32_t* c) {
    static char t[140];
    char why[120];
    *c = C_DIM;
    if (r->asked < ANSWERED) return "...";
    if (r->asked == SILENT) { *c = C_ERR; return _("No answer"); }
    if (printer_prints(&r->c, g_jpeg) <= 0) { *c = C_ERR; return _("Not supported"); }
    if (r->c.refuses) { *c = C_ERR; return _("Takes no jobs"); }
    if (r->c.reasons[0]) {
        *c = r->c.state == 5 ? C_ERR : TC(0xE0B050);
        snprintf(t, sizeof(t), "%s", reason_text(r->c.reasons, why, sizeof(why)));
        if (t[0] >= 'a' && t[0] <= 'z') t[0] -= 32;
        return t;
    }
    if (r->c.state == 5) { *c = C_ERR; return _("Stopped"); }
    if (r->c.state == 4) return _("Printing");
    *c = 0x4CAF6A;
    return _("Ready");
}

#define ROW 46
static int g_lx, g_ly, g_lw, g_lh;       /* the list */
static void list_draw(int x, int y, int w, int h) {
    g_lx = x; g_ly = y; g_lw = w; g_lh = h;
    gfx_round_frame(x, y, w, h, 7, C_BAR, C_LINE);
    int room = h - 6, all = NR * ROW, bar = all > room ? SB : 0;
    g_scroll = most(0, least(g_scroll, all - room));
    if (!NR) {
        const char* s = g_looking ? _("Looking for printers on this network...") : _("No printer was found on this network.");
        label(x + most(10, (w - text_w(s, 0, 13)) / 2), y + h / 2 - 16, w - 20, s, 0, 13, C_DIM);
        if (!g_looking) { s = _("Is it switched on, and on the same network?"); label(x + most(10, (w - text_w(s, 0, 12)) / 2), y + h / 2 + 6, w - 20, s, 0, 12, C_DIM); }
    }
    for (int i = 0; i < NR; i++) {
        row_t* r = &R[i];
        int ry = y + 3 + i * ROW - g_scroll, rx = x + 4, rw = w - 8 - bar, lit = i == g_at;
        if (ry < y + 1 || ry + ROW > y + h - 1) continue;                /* (whole rows only) */
        if (lit) gfx_round_frame(rx, ry + 1, rw, ROW - 3, 6, gfx_mix(C_BAR, C_SEL, 84), C_SEL);
        else if (over(rx, ry, rw, ROW - 1)) gfx_round_rect(rx, ry + 1, rw, ROW - 3, 6, C_FIELD);
        printer_icon(rx + 12, ry + 11, r->asked == SILENT ? C_EDGE : C_DIM);
        uint32_t c;
        const char* s = state_of(r, &c);
        int sw = least(text_w(s, 0, 12), rw / 2), tx = rx + 48, tw = rw - 48 - sw - 24;
        label(rx + rw - 12 - sw, ry + 14, sw + 2, s, 0, 12, c);
        label(tx, ry + 6, tw, r->label, 1, 13, C_INK);
        char more[300];
        int usual = r->own && !strcasecmp(r->p.name, g_usual);
        snprintf(more, sizeof(more), "%s%s%s%s%s", usual ? _("The usual one") : "", usual ? " - " : "", r->make[0] ? r->make : r->p.uri, r->where[0] ? ", " : "", r->where);
        label(tx, ry + 24, tw, more, 0, 12, C_DIM);
        hot(rx, ry + 1, rw, ROW - 3, H_ROW, i);
    }
    if (bar) { int k = most(24, room * room / all), at = (room - k) * g_scroll / (all - room); gfx_round_rect(x + w - 9, y + 3 + at, 5, k, 2, C_EDGE); }
}
static void link_(int right, int y, const char* s, int id, int off_) {
    int w = text_w(s, 0, 12);
    label(right - w, y, w + 4, s, 0, 12, off_ ? C_DIM : over(right - w - 4, y - 3, w + 8, 20) ? C_INK : TC(0x6FA4EA));
    if (!off_) hot(right - w - 4, y - 3, w + 8, 20, id, 0);
}

static void options_draw(int y) {
    const row_t* r = chosen();
    const caps_t none = { 0 }, *c = r && r->asked == ANSWERED ? &r->c : &none;
    int half = (W - 40 - 24) / 2, x1 = 20, x2 = 20 + half + 24, lw = 0;
    const char* const L[] = { _("Copies"), _("Paper"), _("Color"), _("Pages"), _("Sides"), _("Quality"), g_pdf ? "" : _("Direction") };
    for (int i = 0; i < N(L); i++) lw = most(lw, text_w(L[i], 0, 13));
    lw = least(lw + 12, half / 2);
    for (int i = 0; i < 6; i++) label(i < 3 ? x1 : x2, y + 5 + i % 3 * 34, lw, L[i], 0, 13, C_DIM);
    int a = x1 + lw, b = x2 + lw, w = half - lw;
    char t[120];
    /* how many */
    int top = c->copies > 1 ? c->copies : 1;
    gfx_round_frame(a, y, 92, 26, 5, C_FIELD, C_EDGE);
    snprintf(t, sizeof(t), "%d", least(O.copies, top));
    text_at(a + (92 - text_w(t, 0, 13)) / 2, y + (26 - text_h(13)) / 2, a, y, a + 92, y + 26, t, 0, 0, 13, C_INK);
    for (int i = 0; i < 2; i++) {
        int bx = a + i * 64, dead = i ? O.copies >= top : O.copies <= 1;
        if (!dead && over(bx, y, 28, 26)) gfx_round_rect(bx + 1, y + 1, 26, 24, 4, gfx_mix(C_FIELD, C_INK, 30));
        box(bx + 9, y + 12, bx + 19, y + 14, dead ? C_EDGE : C_INK);
        if (i) box(bx + 13, y + 8, bx + 15, y + 18, dead ? C_EDGE : C_INK);
        if (!dead) hot(bx, y, 28, 26, i ? H_MORE : H_LESS, 0);
    }
    field_draw(&g_pages, b, y, w, 26, g_typing == &g_pages);
    if (!*g_pages.t) label(b + 9, y + (26 - text_h(13)) / 2, w - 14, g_typing == &g_pages ? "2-5" : _("All"), 0, 13, g_typing == &g_pages ? C_EDGE : C_INK);
    hot(b, y, w, 26, H_PAGES, 0);
    /* on what, and how */
    int p = 0;
    for (int i = 1; i < N(PAPERS); i++) if (!strcmp(PAPERS[i].ipp, O.paper)) p = i;
    const char* in_it = "";
    for (int i = 1; i < N(PAPERS); i++) if (!strcmp(PAPERS[i].ipp, c->paper)) in_it = PAPERS[i].name;
    if (!p && *in_it) snprintf(t, sizeof(t), "%s", in_it); else snprintf(t, sizeof(t), "%s", _(PAPERS[p].name));
    drop(a, y + 34, w, t, 0, H_PAPER);
    int two = c->long_edge || c->short_edge;
    drop(b, y + 34, w, two ? _(SIDES[O.sides]) : _(SIDES[1]), !two, H_SIDES);
    drop(a, y + 68, w, c->color ? _(COLORS_[O.color]) : _(COLORS_[2]), !c->color, H_COLOR);
    drop(b, y + 68, w, _(QUALITY[O.quality ? O.quality - 2 : 0]), 0, H_QUALITY);
    if (!g_pdf) { label(x1, y + 107, lw, L[6], 0, 13, C_DIM); drop(a, y + 102, w, _(WAYS[O.landscape]), 0, H_WAY); }
}

static void add_draw(void) {
    int w = least(440, W - 24), h = 214, x = (W - w) / 2, y = most(10, (H - h) / 3);
    NHOT = 0;
    kbnav_begin(&g_nav);
    gfx_blend_rect(0, 0, W, H, 0x000000, 90);
    gfx_soft_shadow(x, y, w, h, 10, 18, 5, 150);
    gfx_round_frame(x, y, w, h, 10, C_BAR, C_EDGE);
    label(x + 20, y + 16, w - 40, _("Add a printer by its address"), 1, 14, C_INK);
    label(x + 20, y + 40, w - 40, _("It is in the printer's menu, or on the page it prints about itself."), 0, 12, C_DIM);
    const char* const L[] = { _("Address"), _("Name") };
    field_t* const F[] = { &g_auri, &g_aname };
    int lw = most(text_w(L[0], 0, 13), text_w(L[1], 0, 13)) + 14;
    for (int i = 0; i < 2; i++) {
        int fy = y + 68 + i * 36;
        label(x + 20, fy + 5, lw, L[i], 0, 13, C_DIM);
        field_draw(F[i], x + 20 + lw, fy, w - 40 - lw, 26, g_typing == F[i]);
        if (!*F[i]->t) label(x + 29 + lw, fy + (26 - text_h(13)) / 2, w - 60 - lw, i ? _("as you like") : "192.168.1.20", 0, 13, C_EDGE);
        hot(x + 20 + lw, fy, w - 40 - lw, 26, i ? H_ANAME : H_AURI, 0);
    }
    if (*g_awhy) label(x + 20, y + 144, w - 40, g_awhy, 0, 12, C_ERR);
    int bx = x + w - 20 - button_w(_("Cancel"));
    int cancel = bx;
    bx -= 8 + button_w(_("Add"));
    button(bx, y + h - 42, _("Add"), *g_auri.t ? 1 : 2, H_AOK, 0);
    button(cancel, y + h - 42, _("Cancel"), 0, H_ACANCEL, 0);
}

static void draw(void) {
    char t[400];
    row_t* r = chosen();
    NHOT = 0;
    kbnav_begin(&g_nav);
    box(0, 0, W, H, C_PAGE);
    if (g_manage) {
        label(20, 14, W - 40, _("Printers"), 1, 17, C_INK);
        label(20, 38, W - 40, _("Those of this network are found by themselves, without a driver."), 0, 12, C_DIM);
    } else {
        label(20, 14, W - 40, g_name, 1, 17, C_INK);
        if (g_size < 1024 * 1024) snprintf(t, sizeof(t), "%s - %lld %s", _(g_kind), (g_size + 1023) / 1024, _("KB"));
        else snprintf(t, sizeof(t), "%s - %lld.%lld %s", _(g_kind), g_size >> 20, (g_size & 0xFFFFF) * 10 >> 20, _("MB"));
        label(20, 38, W - 40, t, 0, 12, C_DIM);
    }
    int low = g_manage ? 196 : g_pdf ? 196 : 230, lh = most(ROW + 6, H - 88 - low);
    label(20, 68, W / 2, g_manage ? "" : _("Printer"), 1, 12, C_DIM);
    link_(W - 20, 68, g_looking ? _("Looking...") : _("Look again"), H_LOOK, g_looking);
    list_draw(20, 88, W - 40, lh);
    int y = 88 + lh + 8, bad;
    const char* s = job_says(&bad);
    if (*g_say) { s = g_say; bad = g_say_bad; }
    if (g_manage) {
        int x = 20, mine = r && r->own && r->p.mine;
        x += button(x, y, _("Add by address..."), 0, H_ADD, 0) + 8;
        x += button(x, y, _("Test page"), can_print(r) ? 0 : 2, H_TEST, 0) + 8;
        x += button(x, y, _("Make it the usual one"), r && !(r->own && !strcasecmp(r->p.name, g_usual)) ? 0 : 2, H_USUAL, 0) + 8;
        button(x, y, _("Remove"), mine ? 0 : 2, H_REMOVE, 0);
        y += 42;
        label(20, y, W - 40, _("Your documents that are waiting there"), 1, 12, C_DIM);
        int n = r && !strcmp(g_jobs_of, r->p.uri) ? NJ : 0;
        y += 20;
        if (!n) label(20, y, W - 40, _("None"), 0, 13, C_DIM);
        for (int i = 0; i < n && y + 24 < H - 30; i++, y += 24) {
            const char* st = JB[i].state == 5 ? _("Printing") : JB[i].state == 6 ? _("Stopped") : _("Waiting");
            label(20, y, W - 230, JB[i].title, 0, 13, C_INK);
            label(W - 200, y, 90, st, 0, 12, C_DIM);
            link_(W - 20, y + 1, _("Cancel"), H_JOB, 0);
            HOT[NHOT - 1].arg = i;
        }
        if (*s) label(20, H - 24, W - 40, s, 0, 12, bad ? C_ERR : C_DIM);
    } else {
        link_(20 + text_w(_("Add by address..."), 0, 12), y - 2, _("Add by address..."), H_ADD, 0);
        options_draw(y + 26);
        int there = J.on == J_THERE, over_ = there && J.state >= 7, busy = J.on == J_SENDING || (there && !over_);
        const char* first = busy ? NULL : over_ && J.state == 9 ? NULL : _("Print");
        const char* second = over_ || there ? _("Close") : _("Cancel");
        int x = W - 20 - button_w(second);
        box(0, H - 52, W, H - 51, C_LINE);
        button(x, H - 40, second, over_ && J.state == 9 ? 1 : 0, H_CLOSE, 0);
        if (first) { x -= 8 + button_w(first); button(x, H - 40, first, can_print(r) ? 1 : 2, H_PRINT, 0); }
        if (there && !over_) { x -= 8 + button_w(_("Stop printing")); button(x, H - 40, _("Stop printing"), 0, H_STOP, 0); }
        if (!*s && r && r->asked == SILENT && r->err[0]) { s = r->err; bad = 1; }
        if (!*s && r && r->asked == ANSWERED && printer_prints(&r->c, g_jpeg) <= 0) {
            s = printer_prints(&r->c, g_jpeg) ? _("This printer takes pictures of the pages only: install MuPDF from the App Store.") : _("This printer takes no PDF: Banana OS cannot print on it.");
            bad = 1;
        }
        if (*s) label(20, H - 34, x - 32, s, 0, 12, bad ? C_ERR : C_DIM);
    }
    if (g_over) add_draw();
    kbnav_draw(&g_nav, C_SEL);
    if (ctxmenu_is_open()) ctxmenu_draw();
}

/* ── what the person does ── */
static void picked(int id, void* arg) {
    switch ((int)(intptr_t)arg) {
    case H_PAPER: strcpy(O.paper, PAPERS[id].ipp); break;
    case H_SIDES: O.sides = id; break;
    case H_COLOR: O.color = id; break;
    case H_QUALITY: O.quality = id ? id + 2 : 0; break;
    case H_WAY: O.landscape = id; break;
    }
    g_gen++;
}
static void open_list(const hot_t* h) {
    ctx_item_t it[8];
    int n = 0, now = 0;
    const row_t* r = chosen();
#define ITEM(s, i) it[n++] = (ctx_item_t){ (s), (i), (i) == now ? CTX_CHECK : 0 }
    switch (h->id) {
    case H_PAPER:
        for (int i = 1; i < N(PAPERS); i++) if (!strcmp(PAPERS[i].ipp, O.paper)) now = i;
        for (int i = 0; i < N(PAPERS); i++) ITEM(_(PAPERS[i].name), i);
        break;
    case H_SIDES: now = O.sides; for (int i = 0; i < 4; i++) if (i < 2 || (i == 2 ? r && r->c.long_edge : r && r->c.short_edge)) ITEM(_(SIDES[i]), i); break;
    case H_COLOR: now = O.color; for (int i = 0; i < 3; i++) ITEM(_(COLORS_[i]), i); break;
    case H_QUALITY: now = O.quality ? O.quality - 2 : 0; for (int i = 0; i < 4; i++) ITEM(_(QUALITY[i]), i); break;
    case H_WAY: now = O.landscape; for (int i = 0; i < 2; i++) ITEM(_(WAYS[i]), i); break;
    }
#undef ITEM
    ctxmenu_open(h->x, h->y + h->h + 2, it, n, picked, (void*)(intptr_t)h->id);
}

static void add_now(void) {
    char uri[460], name[64], err[200] = "";
    const char* a = g_auri.t;
    while (*a == ' ') a++;
    if (strstr(a, "://")) snprintf(uri, sizeof(uri), "%s", a); else snprintf(uri, sizeof(uri), strchr(a, '/') ? "ipp://%s" : "ipp://%s/ipp/print", a);
    for (size_t n = strlen(uri); n && uri[n - 1] == ' '; uri[--n] = 0) {}
    found_t f = { 0 };
    uri_t u;
    snprintf(f.name, sizeof(f.name), "%.120s", *g_aname.t ? g_aname.t : uri_parse(uri, &u) ? u.host : "printer");
    printer_name(&f, name, sizeof(name));
    if (!uri_parse(uri, &u)) snprintf(g_awhy, sizeof(g_awhy), "%s", _("This is not an address."));
    else if (printers_add(name, uri, err, sizeof(err))) snprintf(g_awhy, sizeof(g_awhy), "%s", err);
    else {
        g_over = 0;
        g_typing = NULL;
        own_read();
        g_at = row_of(uri);
        g_picked = 1;
        if (chosen()) chosen()->asked = NOT_ASKED;
        g_scroll = g_at * ROW;
        ask_all();
    }
    g_gen++;
}

static void leave(void) { g_quit = 1; }
static void do_hot(const hot_t* h) {
    char err[200];
    row_t* r = chosen();
    int id = h->id;
    g_typing = id == H_PAGES ? &g_pages : id == H_ANAME ? &g_aname : id == H_AURI ? &g_auri : NULL;
    if (g_typing) g_typing->all = 1;
    if (id != H_PRINT && id != H_TEST) *g_say = 0;
    switch (id) {
    case H_ROW: g_at = h->arg; g_picked = 1; if (J.on >= J_FAILED) J.on = J_NONE; break;
    case H_LOOK: look_again(); break;
    case H_ADD: g_over = 1; g_awhy[0] = 0; field_set(&g_aname, ""); field_set(&g_auri, ""); g_typing = &g_auri; break;
    case H_ACANCEL: g_over = 0; break;
    case H_AOK: add_now(); break;
    case H_LESS: if (O.copies > 1) O.copies--; break;
    case H_MORE: O.copies++; break;
    case H_PAPER: case H_SIDES: case H_COLOR: case H_QUALITY: case H_WAY: open_list(h); break;
    case H_PRINT: print_it(0); break;
    case H_TEST: print_it(1); break;
    case H_STOP: go(stopping, NULL); break;
    case H_CLOSE: leave(); break;
    case H_USUAL:
        if (!r) break;
        if ((!r->own && printers_add(r->p.name, r->p.uri, err, sizeof(err))) || printers_usual(r->p.name, err, sizeof(err))) say(err, 1);
        g_picked = 1;
        own_read();
        break;
    case H_REMOVE: if (r && printers_remove(r->p.name, err, sizeof(err))) say(err, 1); own_read(); break;
    case H_JOB: {
        stop_t* s = h->arg < NJ && r ? malloc(sizeof(stop_t)) : NULL;
        if (!s) break;
        s->p = r->p;
        s->id = JB[h->arg].id;
        if (go(job_stopping, s)) free(s);
        memmove(&JB[h->arg], &JB[h->arg + 1], sizeof(JB[0]) * (size_t)(NJ - h->arg - 1));
        NJ--;
        break;
    }
    }
    g_gen++;
}

static void step(int by) {               /* the arrows, in the list */
    if (!NR) return;
    g_at = g_at < 0 ? 0 : most(0, least(NR - 1, g_at + by));
    g_picked = 1;
    if (g_at * ROW < g_scroll) g_scroll = g_at * ROW;
    if ((g_at + 1) * ROW > g_scroll + g_lh - 6) g_scroll = (g_at + 1) * ROW - (g_lh - 6);
}
static void key(int k) {
    int mods = mods_of(k), code = kb(k, mods), x, y, w, h;
    g_gen++;
    if (ctxmenu_is_open()) { if (k == ' ') code = KB_ENTER; if (code) ctxmenu_key(code); return; }
    if (k == ' ' && !g_typing) code = KB_SPACE;
    if (code == KB_ESC) { if (g_over) { g_over = 0; g_typing = NULL; } else if (!g_manage) leave(); return; }
    if (g_typing && code != KB_TAB && code != KB_BACKTAB && code != KB_ENTER && code != KB_UP && code != KB_DOWN) { *g_awhy = *g_say = 0; field_key(g_typing, k); return; }
    if (code == KB_ENTER && (g_typing || !kbnav_focused(&g_nav, &x, &y, &w, &h))) { if (g_over) add_now(); else if (!g_manage) { if (J.on == J_THERE && J.state == 9) leave(); else print_it(0); } return; }
    if (k == 16 && !g_manage && !g_over) { print_it(0); return; }        /* Ctrl+P, again */
    if ((code == KB_UP || code == KB_DOWN) && !g_over) {
        const hot_t* f = kbnav_focused(&g_nav, &x, &y, &w, &h) ? hot_at(x + w / 2, y + h / 2) : NULL;
        if (!f || f->id == H_ROW) { step(code == KB_UP ? -1 : 1); if (f) { g_nav.shown = 0; } return; }
    }
    if (!code) return;
    int did = kbnav_key(&g_nav, code, &x, &y);
    if (did == 1) { const hot_t* f = hot_at(x, y); if (f) { hot_t c = *f; do_hot(&c); } }
    else if (did == 2 && kbnav_focused(&g_nav, &x, &y, &w, &h)) {
        const hot_t* f = hot_at(x + w / 2, y + h / 2);
        int id = f ? f->id : 0;
        g_typing = id == H_PAGES ? &g_pages : id == H_ANAME ? &g_aname : id == H_AURI ? &g_auri : NULL;
        if (g_typing) g_typing->all = 1;
    }
}

static void target(void) {
    W = H = 0;
    __banana->win_size(g_win, &W, &H);
    PX = __banana->win_pixels(g_win);
    kport_target(PX, W, W, H);
    g_gen++;
}

int main(int argc, char** argv) {
    int c, once = 0;
    const char* title = NULL;
    while ((c = getopt(argc, argv, "rt:")) != -1) {
        if (c == 'r') once = 1; else if (c == 't') title = optarg;
        else { fputs("usage: printgui [-r] [-t TITLE] [FILE]    (`lp` prints without a window)\n", stderr); return 1; }
    }
    g_manage = optind >= argc;
    if (!g_manage && document_take(argv[optind], once)) { fprintf(stderr, "printgui: %s: %s\n", argv[optind], strerror(errno)); return 1; }
    snprintf(g_name, sizeof(g_name), "%s", title && *title ? title : g_manage ? "" : base(argv[optind]));
    for (char* s = g_name; *s; s++) if ((unsigned char)*s < 32 || *s == 127) *s = ' ';
    O.copies = 1;
    kport_refresh();
    const char* name = g_manage ? N_("Printers") : N_("Print");
    g_win = __banana->win_open(_(name), 580, g_manage ? 500 : g_pdf ? 510 : 544);
    if (g_win < 0) { fputs("printgui: this is a window of the desktop; `lp` prints without it, `printers` lists the printers\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 520, 400);
    __banana->win_wheel(g_win);
    target();
    gfx_init();
    own_read();
    choose_one();
    look_again();
    if (g_manage) go(jobs_looking, NULL);
    uint32_t shown = 0, refreshed = __banana->ticks_ms();
    while (!g_quit) {
        banana_event_t ev;
        int any = 0;
        pthread_mutex_lock(&M);
        while (!g_quit && __banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: leave(); break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_FOCUS: g_gen++; break;
            case BANANA_EV_MOUSE_DOWN: {
                g_mx = ev.x; g_my = ev.y;
                if (ctxmenu_is_open()) { if (ev.button == 1) ctxmenu_click(ev.x, ev.y); else ctxmenu_close(); g_gen++; break; }
                if (ev.button != 1) break;
                kbnav_mouse(&g_nav);
                const hot_t* h = hot_at(ev.x, ev.y);
                g_gen++;
                if (h) { hot_t k = *h; do_hot(&k); } else g_typing = g_over ? g_typing : NULL;
                break;
            }
            case BANANA_EV_MOUSE_MOVE: {
                const hot_t *a = hot_at(g_mx, g_my), *b = hot_at(ev.x, ev.y);
                g_mx = ev.x; g_my = ev.y;
                if (ctxmenu_is_open()) ctxmenu_hover(ev.x, ev.y);
                if (a != b) g_gen++;
                break;
            }
            case BANANA_EV_WHEEL: if (!g_over && in(g_mx, g_my, g_lx, g_ly, g_lw, g_lh)) { g_scroll += ev.y * ROW; g_gen++; } break;
            case BANANA_EV_KEY: key(ev.key); break;
            }
        }
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= 1000) { refreshed = now; if (kport_refresh()) { g_gen++; __banana->win_set_title(g_win, _(name)); } }
        choose_one();
        uint32_t sig = __atomic_load_n(&g_gen, __ATOMIC_RELAXED) * 2654435761u ^ ctxmenu_signature();
        int fresh = sig != shown && !g_quit;
        if (fresh) { draw(); __banana->win_update(g_win); shown = sig; }
        pthread_mutex_unlock(&M);
        if (!fresh && !any) __banana->sleep_ms(15);
    }
    /* (what is on its way goes to its end, without the window) */
    __banana->win_close(g_win);
    __atomic_store_n(&g_closed, 1, __ATOMIC_RELAXED);
    while (J.on == J_SENDING && __atomic_load_n(&J.going, __ATOMIC_ACQUIRE)) __banana->sleep_ms(50);
    return 0;
}
