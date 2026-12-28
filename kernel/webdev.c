/* SPDX-License-Identifier: GPL-3.0-or-later */
/* webdev.h: the apps' web views and browser tabs on the 64-bit system. Here:
 * whose a view is, its picture, the requests for webhost (apps/webhost) and
 * their answers, the restricted processes and what they and webhost pass.
 * The names are those of web/browser.h, web/webview.h and web/web_worker.h,
 * which the 32-bit kernel has the engine itself behind.
 *
 * All of it runs on the boot core, in system calls: nothing else comes in
 * between two waits (kernel/task.h), so there are no locks. Memory of a
 * program's that is not checked here is only touched with everything in order:
 * a bad address ends the program there. */
#ifdef __x86_64__
#include "webdev.h"
#include "uaccess.h"
#include "app.h"
#include "fs.h"
#include "image.h"
#include "kfile.h"
#include "kheap.h"
#include "kshm.h"
#include "kstring.h"
#include "screendev.h"
#include "serial.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "users.h"
#include "../net/http.h"
#include "../web/browser.h"
#include "../web/libjs_cpu.h"
#include "../web/web_worker.h"
#include "../web/webview.h"
#include "../sdk/include/banana_web_worker.h"

#define VIEWS     32                                 /* web views: 0 .. 31 */
#define TAB0      64                                 /* tabs: 64 .. 79 */
#define TABS      16
#define HOSTS     16
#define CHANS     18                                 /* restricted processes: webhost's, and two for the kernel's pictures */
#define CHANS_WEB 16
#define QUEUE_MSGS  2048
#define QUEUE_BYTES (64u << 20)

typedef struct msg { struct msg* next; uint32_t at, len; wh_req_t h; uint8_t d[]; } msg_t;     /* len: h and d */

enum { H_FREE, H_WANTED, H_TOLD, H_OPEN };           /* wanted: the service has to start its process */
typedef struct {
    int      st, self, fast;                         /* self: a program's of its own; fast: how many died soon, one after the other */
    uint32_t uid, pid, told, since;                  /* told, since: when (since: wanted, or open) */
    msg_t   *first, *last, *reading;
    uint32_t n, bytes;                               /* in the list */
    int      reader, polls;                          /* the task that waits in read() + 1; it looked with poll() instead */
} host_t;

typedef struct {
    int      used, owner, host, w, h;
    uint32_t uid;
    int      loads;                                  /* its process has read of a page for it */
    int      told;                                   /* dead, and its app heard of it */
    uint32_t sent, seen;                             /* what goes with a[3]: the last one, the one its process spoke of last */
    int      said, news, level;                      /* WD_SAYS came; web_poll()'s next answer */
    banana_webstate_t state;
    int      known, dead;                            /* its process has read of it; dead: that one died too often */
    int      serial;
    kshm_t*  shm;                                    /* the picture: pw x ph from off */
    uint64_t off;
    int      pw, ph;
    uint8_t* note;
    uint32_t note_len;
} view_t;

typedef struct ask { struct ask* next; uint32_t id, cap, len; int host, given, rc, task; volatile int done; uint8_t* out; } ask_t;

/* a worker, and the command it works on (sdk/include/banana_web_worker.h) */
typedef struct { const uint8_t* mem; uint8_t* own; kshm_t* shm; uint64_t off; uint32_t size; } part_t;
typedef struct {
    int      serial, host, app, self_paced, starting, stopping;
    uint32_t gen;
    int      stage;                                  /* 0: nothing to do, 1: a command waits for it, 2: it has it, 3: done */
    int      asking;                                 /* 1: it asks for something, 2: webhost has that, 3: answered */
    int      host_task, task;                        /* who sleeps on g_seq */
    ww_command_t cmd;
    part_t   in, out, res;
    uint64_t out_to;                                 /* (out is a copy: where it goes) */
    uint32_t out_used, body_used, peak;
    uint8_t* body;
    ww_state_t state;
    ww_resource_t* ask;
    ww_response_t  reply;
} chan_t;

int app_fs_cred(int id, fs_cred_t* out);       /* (kernel/app.c) */

static host_t  g_host[HOSTS];
static view_t  g_view[VIEWS + TABS];
static ask_t*  g_asks;
static chan_t* g_ch[CHANS];
static volatile int g_seq[CHANS];                    /* moves with everything that happens to that worker (never freed: slept on) */
static volatile int g_came[HOSTS];                   /* ... with every request for that process */
static int      g_open, g_serial, g_libjs = 1;
static uint32_t g_id;

/* ── the queue to a process ── */

static void msg_free(host_t* h, msg_t* m) { h->n--; h->bytes -= m->len; kfree(m); }

static msg_t* queue(int host, int op, int view, int a, int b, const void* data, uint32_t len, int first) {
    host_t* h = &g_host[host];
    if (len > WH_BYTES || (op != WH_CLOSE && op != WH_BACK && (h->n >= QUEUE_MSGS || h->bytes + len > QUEUE_BYTES))) return NULL;
    msg_t* m = (msg_t*)kmalloc(sizeof(msg_t) + len);
    if (!m) return NULL;
    memset(m, 0, sizeof(*m));
    m->len = (uint32_t)sizeof(wh_req_t) + len;
    m->h.op = (uint32_t)op;
    m->h.view = view;
    m->h.a[0] = a;
    m->h.a[1] = b;
    m->h.len = len;
    if (len) memcpy(m->d, data, len);
    if (first) { m->next = h->first; h->first = m; if (!h->last) h->last = m; }
    else { if (h->last) h->last->next = m; else h->first = m; h->last = m; }
    h->n++;
    h->bytes += m->len;
    g_came[host]++;
    if (h->reader) task_wake(h->reader - 1);         /* (a tab is asked 60 times a second: nobody else need look) */
    else if (h->st != H_OPEN || h->polls) kfile_changed();
    return m;
}

/* what waits there of this view (all: 0) goes */
static void unqueue(host_t* h, int view, int all) {
    msg_t* last = NULL;
    for (msg_t** pp = &h->first; *pp;) {
        msg_t* m = *pp;
        if (!all && m->h.view != view) { last = m; pp = &m->next; continue; }
        *pp = m->next;
        for (ask_t* a = g_asks; a; a = a->next) if (m->h.id && a->id == m->h.id) { a->done = 1; task_wake(a->task); }
        msg_free(h, m);
    }
    h->last = last;
}

/* the process of a user's views: its place, or -1 (too many users) */
static int host_of(uint32_t uid, int make) {
    int at = -1;
    if (!uid) uid = UID_NOBODY;                      /* (never root's process: what a page sends ends there) */
    for (int i = 0; i < HOSTS; i++) if (g_host[i].st != H_FREE && !g_host[i].self && g_host[i].uid == uid) return i;
    for (int i = 0; make && i < HOSTS && at < 0; i++) if (g_host[i].st == H_FREE) at = i;
    if (at < 0) return -1;
    memset(&g_host[at], 0, sizeof(g_host[at]));
    g_host[at].st = H_WANTED;
    g_host[at].uid = uid;
    g_host[at].since = timer_ms();
    return at;
}

/* ── the apps' side ── */

static int slot_of(int id) { return id >= 0 && id < VIEWS ? id : id >= TAB0 && id < TAB0 + TABS ? id - TAB0 + VIEWS : -1; }
static int id_of(const view_t* v) { int s = (int)(v - g_view); return s < VIEWS ? s : s - VIEWS + TAB0; }
static int number(const view_t* v) { return id_of(v) | v->serial << 8; }          /* (webhost's: another view's that had this place is not it) */

static view_t* get(int owner, int id) {
    int s = slot_of(id);
    return s >= 0 && g_view[s].used && g_view[s].owner == owner ? &g_view[s] : NULL;
}

static int tell(view_t* v, int op, int a, int b, const void* data, uint32_t len) {
    msg_t* m = v->dead ? NULL : queue(v->host, op, number(v), a, b, data, len, 0);
    if (m) m->h.a[3] = (int32_t)++v->sent;
    return m ? 0 : -1;
}

/* a question for that process: rc, or -1; *out: its bytes and a 0 (kfree), or NULL */
static int ask(int host, int op, int view, int a0, int a1, const void* data, uint32_t len, uint32_t cap, uint32_t limit_ms, uint8_t** out, uint32_t* got) {
    ask_t a;
    memset(&a, 0, sizeof(a));
    a.rc = -1;
    a.cap = cap < WH_TEXT ? cap : WH_TEXT;
    a.host = host;
    a.task = task_current_pid();
    do a.id = ++g_id; while (!a.id);
    msg_t* m = queue(host, op, view, a0, a1, data, len, 0);
    if (!m) return -1;
    m->h.id = a.id;
    m->h.cap = a.cap;
    a.next = g_asks;
    g_asks = &a;
    for (uint32_t t0 = timer_ms(); !a.done && !app_ending() && (!limit_ms || timer_ms() - t0 < limit_ms);) {
        if (g_host[host].st != H_OPEN && timer_ms() - g_host[host].since > 20000) break;     /* (no process comes) */
        task_sleep_if(&a.done, 0, 20);
    }
    for (ask_t** pp = &g_asks; *pp; pp = &(*pp)->next) if (*pp == &a) { *pp = a.next; break; }
    if (got) *got = a.len;
    if (out) *out = a.out; else kfree(a.out);
    return a.rc;
}

/* its process can answer now (there may be none yet, or none any more) */
static int serving(const view_t* v) { return !v->dead && v->known && g_host[v->host].st == H_OPEN; }
/* ... and what it said last is how things are */
static int fresh(const view_t* v) { return serving(v) && v->said && v->seen == v->sent; }
/* ... and will not for a while */
static int no_engine(const view_t* v) { return v->dead || (g_host[v->host].st != H_OPEN && timer_ms() - g_host[v->host].since > 20000); }

static int open_view(int owner, int tab, int w, int h) {
    if (w < 16 || h < 16 || w > 4096 || h > 4096) return -1;
    fs_cred_t cred;
    if (app_fs_cred(owner, &cred) != 0) return -1;
    view_t* v = NULL;
    for (int i = tab ? VIEWS : 0; i < (tab ? VIEWS + TABS : VIEWS) && !v; i++) if (!g_view[i].used) v = &g_view[i];
    int host = v ? host_of(cred.uid, 1) : -1;
    if (host < 0) return -1;
    int serial = (v->serial + 1) & 0x3FFFFF;
    memset(v, 0, sizeof(*v));
    v->used = 1;
    v->owner = owner;
    v->host = host;
    v->uid = cred.uid;
    v->serial = serial;
    v->w = w;
    v->h = h;
    if (tell(v, WH_OPEN, w, h, NULL, 0) != 0) { v->used = 0; return -1; }
    return id_of(v);
}

static void close_view(view_t* v) {
    host_t* h = &g_host[v->host];
    int known = v->known, n = number(v);
    v->used = 0;
    kshm_put(v->shm);
    kfree(v->note);
    v->shm = NULL;
    v->note = NULL;
    if (!v->dead) {
        unqueue(h, n, 0);
        if (known) queue(v->host, WH_CLOSE, n, 0, 0, NULL, 0, 0);
    }
    if (h->st == H_WANTED && !h->first) {            /* nobody needs that process any more */
        int more = 0;
        for (int i = 0; i < VIEWS + TABS; i++) more |= g_view[i].used && g_view[i].host == v->host;
        if (!more) h->st = H_FREE;
    }
}

static void close_owner(int owner, int from, int to) {
    for (int i = from; i < to; i++) if (g_view[i].used && g_view[i].owner == owner) close_view(&g_view[i]);
}

static int load(view_t* v, int op, const void* data, uint32_t len) {
    if (v->dead) {                                   /* (asked again: another try) */
        int host = host_of(v->uid, 1);
        if (host < 0) return -1;
        v->host = host;
        v->dead = v->told = v->known = v->loads = v->said = 0;
        msg_t* m = queue(host, WH_BACK, number(v), v->w, v->h, v->note, v->note_len, 0);        /* (without a page: that comes now) */
        if (!m) { v->dead = 1; return -1; }
        m->h.a[3] = (int32_t)v->sent;
    }
    return tell(v, op, 0, 0, data, len);
}

static void size(view_t* v, int w, int h) {
    if (!v || w < 16 || h < 16 || w > 4096 || h > 4096) return;
    v->w = w;
    v->h = h;
    tell(v, WH_SIZE, w, h, NULL, 0);
}

static int poll(view_t* v) {
    if (!v) return 0;
    if (v->dead && !v->told) { v->told = 1; return BANANA_WEB_TITLE; }
    int rc = fresh(v) ? v->level : serving(v) ? ask(v->host, WH_POLL, number(v), 0, 0, NULL, 0, 0, 5000, NULL, NULL) : -1;
    if (rc < 0) return no_engine(v) ? 0 : BANANA_WEB_LOADING;
    rc |= v->news;
    v->news = 0;
    return rc;
}

/* the picture at (x, y) of a w x h buffer (clipped) */
static void draw(view_t* v, unsigned int* px, int stride, int x, int y, int w, int h) {
    if (!v || !v->shm || !px) return;
    kshm_t* s = v->shm;
    uint64_t off = v->off;
    int pw = v->pw, ph = v->ph;
    int x0 = x < 0 ? -x : 0, x1 = x + pw > w ? w - x : pw;
    if (x1 <= x0) return;
    kshm_ref(s);
    for (int r = y < 0 ? -y : 0; r < ph && y + r < h; r++)
        kshm_read(s, off + ((uint64_t)r * (uint64_t)pw + (uint64_t)x0) * 4u, px + (size_t)(y + r) * (size_t)stride + x + x0, (size_t)(x1 - x0) * 4u);
    kshm_put(s);
}

/* the address in its note, or NULL */
static const char* last_page(const view_t* v) { return v->note && v->note_len > 1 && v->note[1] ? (const char*)v->note + 1 : NULL; }

static void go(view_t* v, int delta) {
    if (!v) return;
    if (!v->dead) tell(v, WH_GO, delta, 0, NULL, 0);
    else if (!delta && last_page(v)) load(v, WH_LOAD, last_page(v), (uint32_t)strlen(last_page(v)) + 1);       /* (copied before the note can change) */
}

static int info(view_t* v, char* title, int tcap, char* url, int ucap) {
    if (!v) return -1;
    uint8_t* t = NULL;
    uint32_t n = 0;
    int rc = serving(v) ? ask(v->host, WH_INFO, number(v), 0, 0, NULL, 0, WH_TEXT, 5000, &t, &n) : -1;
    const char* first = rc >= 0 && t ? (const char*)t : !v->dead ? "" : v - g_view < VIEWS ? "Problem loading page" : "Web engine stopped";
    const char* second = rc >= 0 && t && strlen(first) + 1 < n ? first + strlen(first) + 1 : rc >= 0 ? "" : last_page(v) ? last_page(v) : "about:blank";
    if (title && tcap > 0) kstrlcpy(title, first, (size_t)tcap);
    if (url && ucap > 0) kstrlcpy(url, second, (size_t)ucap);
    kfree(t);
    return rc >= 0 ? rc : !no_engine(v);
}

/* an answer's bytes, as a string of the caller's */
static int text(int rc, uint8_t* t, char* out, uint32_t cap) {
    if (out && cap && t) kstrlcpy(out, (const char*)t, cap);
    kfree(t);
    return rc;
}

int  webview_open(int owner, int w, int h) { return open_view(owner, 0, w, h); }
void webview_close(int owner, int id) { view_t* v = get(owner, id); if (v) close_view(v); }
void webview_close_owner(int owner) { close_owner(owner, 0, VIEWS); }
int  webview_load(int owner, int id, const char* url) { view_t* v = get(owner, id); return v && url ? load(v, WH_LOAD, url, (uint32_t)strlen(url) + 1) : -1; }
void webview_resize(int owner, int id, int w, int h) { size(get(owner, id), w, h); }
int  webview_poll(int owner, int id) { return poll(get(owner, id)); }
void webview_draw(int owner, int id, unsigned int* px, int stride, int x, int y, int w, int h) { draw(get(owner, id), px, stride, x, y, w, h); }
void webview_event(int owner, int id, const banana_event_t* ev) { view_t* v = get(owner, id); if (v && ev) tell(v, WH_EVENT, 0, 0, ev, sizeof(*ev)); }
void webview_scroll(int owner, int id, int dy) { view_t* v = get(owner, id); if (v) tell(v, WH_SCROLL, dy, 0, NULL, 0); }
void webview_go(int owner, int id, int delta) { go(get(owner, id), delta); }
int  webview_info(int owner, int id, char* title, int tcap, char* url, int ucap) { return info(get(owner, id), title, tcap, url, ucap); }
int  webview_post(int owner, int id, const char* msg) { view_t* v = get(owner, id); return v && msg ? tell(v, WH_POST, 0, 0, msg, (uint32_t)strlen(msg) + 1) : -1; }

int webview_load_html(int owner, int id, const char* html, const char* base) {
    view_t* v = get(owner, id);
    if (!v || !html) return -1;
    if (!base) base = "about:blank";
    size_t n = strlen(html) + 1, k = strlen(base) + 1;
    char* b = n + k <= WH_BYTES ? (char*)kmalloc(n + k) : NULL;
    if (!b) return -1;
    memcpy(b, html, n);
    memcpy(b + n, base, k);
    int rc = load(v, WH_HTML, b, (uint32_t)(n + k));
    kfree(b);
    return rc;
}

int webview_eval(int owner, int id, const char* js, char* out, int cap) {
    view_t* v = get(owner, id);
    if (!v || !js || v->dead) return -1;
    uint8_t* t = NULL;
    uint32_t room = cap > 0 ? (uint32_t)cap : 0;
    if (out && room) out[0] = 0;
    int rc = ask(v->host, WH_EVAL, number(v), 0, 0, js, (uint32_t)strlen(js) + 1, room, 0, &t, NULL);     /* (no limit: a page may be loading) */
    return text(rc, t, out, room);
}

int webview_message(int owner, int id, char* out, int cap) {
    view_t* v = get(owner, id);
    uint8_t* t = NULL;
    if (!v || !serving(v)) return -1;
    int rc = ask(v->host, WH_MESSAGE, number(v), 0, 0, NULL, 0, cap > 0 ? (uint32_t)cap : 0, 5000, &t, NULL);
    return text(rc, t, out, cap > 0 ? (uint32_t)cap : 0);
}

/* the browser's tabs */
int  bview_is(int id) { return id >= TAB0 && id < TAB0 + TABS; }
void bview_close(int owner, int id) { webview_close(owner, id); }
void bview_close_owner(int owner) { close_owner(owner, VIEWS, VIEWS + TABS); }
int  bview_load(int owner, int id, const char* url) { return webview_load(owner, id, url); }
void bview_resize(int owner, int id, int w, int h) { webview_resize(owner, id, w, h); }
int  bview_poll(int owner, int id) { return webview_poll(owner, id); }
void bview_draw(int owner, int id, unsigned int* px, int stride, int x, int y, int w, int h) { webview_draw(owner, id, px, stride, x, y, w, h); }
void bview_event(int owner, int id, const banana_event_t* ev) { webview_event(owner, id, ev); }
void bview_scroll(int owner, int id, int dy) { webview_scroll(owner, id, dy); }
void bview_go(int owner, int id, int delta) { webview_go(owner, id, delta); }
int  bview_info(int owner, int id, char* title, int tcap, char* url, int ucap) { return webview_info(owner, id, title, tcap, url, ucap); }

int bview_ctl(int owner, int id, int op, const void* in, unsigned int len, void* out, unsigned int cap) {
    if (op == BANANA_WEBCTL_OPEN) {
        if (len < 2 * sizeof(int) || !in) return -1;
        return open_view(owner, 1, ((const int*)in)[0], ((const int*)in)[1]);
    }
    view_t* v = bview_is(id) ? get(owner, id) : NULL;
    if (!v || (len && !in)) return -1;
    uint8_t* t = NULL;
    uint32_t n = 0;
    int rc = -1;
    if (op == BANANA_WEBCTL_STATE && fresh(v)) {
        if (!out || cap < sizeof(v->state)) return -1;
        memcpy(out, &v->state, sizeof(v->state));
        return 0;
    }
    /* (what the window does while its engine starts is kept for it; what it asks has no answer yet) */
    int asks = op == BANANA_WEBCTL_STATE || op == BANANA_WEBCTL_ALERT || op == BANANA_WEBCTL_NEWTAB || op == BANANA_WEBCTL_COPY ||
               op == BANANA_WEBCTL_LINK || op == BANANA_WEBCTL_DLREQ || op == BANANA_WEBCTL_APPNAV;
    if (!asks && !serving(v)) return tell(v, WH_CTL, op, 0, in, len);
    if (serving(v)) rc = ask(v->host, WH_CTL, number(v), op, 0, in, len, out ? cap : 0, 8000, &t, &n);
    if (op == BANANA_WEBCTL_STATE) {
        banana_webstate_t* st = (banana_webstate_t*)out;
        if (!out || cap < sizeof(*st)) rc = -1;
        else if (rc == 0 && n == sizeof(*st)) memcpy(st, t, sizeof(*st));
        else {
            memset(st, 0, sizeof(*st));
            st->loading = !no_engine(v);
            st->status_err = !st->loading;
            kstrlcpy(st->status, st->loading ? "Loading..." : v->dead ? "The web engine stopped - load the page again" : "The web engine does not run (service webhost)",
                     sizeof(st->status));
            rc = 0;
        }
        kfree(t);
        return rc;
    }
    return text(rc, t, (char*)out, cap);
}

/* http_save (kernel/app.c) for the window: a download its tab handed it goes
 * with that tab's cookies, which only its own user's process has */
int bview_dl_allowed(int owner, int id, const char* url) {
    view_t* v = bview_is(id) ? get(owner, id) : NULL;
    return v && url && serving(v) && ask(v->host, WH_SAVE, number(v), 0, 0, url, (uint32_t)strlen(url) + 1, 0, 5000, NULL, NULL) == 1;
}

void bview_cookie_header(const char* url, char* out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    const fs_cred_t* c = fs_cred_current();
    int host = c ? host_of(c->uid, 0) : -1;
    uint8_t* t = NULL;
    if (host < 0 || g_host[host].st != H_OPEN) return;
    int rc = ask(host, WH_COOKIES, 0, 0, 0, url, (uint32_t)strlen(url) + 1, (uint32_t)cap, 5000, &t, NULL);
    text(rc, t, out, (uint32_t)cap);
}

/* ── which engine, the desktop's requests ── */

void web_init(void) { }
int browser_uses_libjs(void) { return g_libjs && libjs_cpu_ok(); }
int browser_use_libjs(int enabled) {
    if (enabled && fs_find_file("/apps/libjsworker/app-x86_64") < 0) return -1;
    if (enabled && !libjs_cpu_ok()) return -2;
    g_libjs = !!enabled;
    return 0;
}

/* ── the workers ── */

static void part_drop(part_t* p) {
    kshm_put(p->shm);
    kfree(p->own);
    memset(p, 0, sizeof(*p));
}

/* a block of the caller's: where it is, if that is a memory file's mapping
 * (us: NULL, the kernel's own memory); else a copy. 0, or -errno */
static int part_set(part_t* p, uspace_t* us, uint64_t at, uint32_t n, int out) {
    part_drop(p);
    if (!n) return 0;
    if (us && !(out ? app_user_rw((const void*)(uintptr_t)at, n) : app_user_ok((const void*)(uintptr_t)at, n))) return -14;
    p->size = n;
    if (!us) { p->mem = (const uint8_t*)(uintptr_t)at; return 0; }
    if ((p->shm = kshm_at(us, (uintptr_t)at, n, &p->off)) != NULL) return 0;
    if (n > WD_PLAIN) { p->size = 0; return -22; }
    p->own = (uint8_t*)kmalloc(n);
    if (!p->own) { p->size = 0; return -12; }
    if (!out) user_copy(p->own, (const void*)(uintptr_t)at, n);
    p->mem = p->own;
    return 0;
}
static int part_get(const part_t* p, uint32_t at, void* to, uint32_t n) {
    if (at > p->size || n > p->size - at) return -1;
    if (p->shm) return kshm_read(p->shm, p->off + at, to, n) == (long)n ? 0 : -1;
    if (n) memcpy(to, p->mem + at, n);
    return 0;
}
static int part_put(part_t* p, uint32_t at, const void* from, uint32_t n) {
    if (at > p->size || n > p->size - at) return -1;
    if (p->shm) return kshm_write(p->shm, p->off + at, from, n) == (long)n ? 0 : -1;
    if (n) memcpy((uint8_t*)(uintptr_t)p->mem + at, from, n);
    return 0;
}

/* a program's block about to be copied with a memory file's lock held: its pages are there */
static void touch(const uint8_t* p, uint32_t n) {
    for (uint32_t i = 0; i < n; i += 4096) (void)*(volatile const uint8_t*)(p + i);
    if (n) (void)*(volatile const uint8_t*)(p + n - 1);
}

static void moved(int slot) {
    g_seq[slot]++;
    chan_t* c = g_ch[slot];
    if (!c) return;
    if (c->host_task >= 0) task_wake(c->host_task);
    if (c->task >= 0) task_wake(c->task);
}

static void chan_free(int slot) {
    chan_t* c = g_ch[slot];
    if (c->app >= 0) app_web_kill(c->app, c->gen);
    moved(slot);
    g_ch[slot] = NULL;
    part_drop(&c->in);
    part_drop(&c->out);
    part_drop(&c->res);
    kfree(c->body);
    kfree(c->ask);
    kfree(c);
}

/* its number, or -1 with err (host: -1, the kernel's own) */
static int chan_start(int host, int kind, char* err, int ecap) {
    static const char* const PROGRAM[] = { [WD_LEGACY] = "webworker", [WD_LIBJS] = "libjsworker", [WD_MEDIA] = "webmedia", [WD_GPU] = "webgl", [WD_PROBE] = "libjsprobe" };
    char path[48];
    int slot = -1, n = 0;
    if (kind < 0 || kind > WD_PROBE) { kstrlcpy(err, "no such worker", (size_t)ecap); return -1; }
    for (int i = 0; i < CHANS; i++) {
        if (!g_ch[i]) slot = i;
        else n += g_ch[i]->host >= 0;
    }
    chan_t* c = slot < 0 || (host >= 0 && n >= CHANS_WEB) ? NULL : (chan_t*)kzalloc(sizeof(*c));
    if (!c) { kstrlcpy(err, "too many of the web engine's processes", (size_t)ecap); return -1; }
    int serial = g_serial = (g_serial + 1) & 0x3FFFFF;
    c->serial = serial;
    c->host = host;
    c->app = c->host_task = c->task = -1;
    c->self_paced = kind == WD_GPU;
    c->starting = 1;                                 /* (it may already run: app and gen not known yet) */
    g_ch[slot] = c;
    ksnprintf(path, sizeof(path), "/apps/%s/app-x86_64", PROGRAM[kind]);
    int app = kind == WD_GPU ? app_spawn_gpu_worker(path, err, ecap) : app_spawn_web_worker(path, err, ecap);
    if (!g_ch[slot] || g_ch[slot]->serial != serial) { if (app >= 0) app_web_kill(app, app_web_generation(app)); return -1; }       /* (its process ended meanwhile) */
    c->app = app;
    c->starting = 0;
    if (app < 0) { chan_free(slot); return -1; }
    c->gen = app_web_generation(app);
    return slot | c->serial << 8;
}

static int chan_slot(int host, int worker) {
    int s = worker & 0xFF;
    return worker >= 0 && s < CHANS && g_ch[s] && g_ch[s]->host == host && g_ch[s]->serial == worker >> 8 ? s : -1;
}

/* a command for it, or the answer to what it asked */
static int chan_call(int slot, uspace_t* us, const wd_work_t* w) {
    chan_t* c = g_ch[slot];
    if (c->stage == 1 || c->stage == 2) return -16;
    if (us && !app_user_ok((const void*)(uintptr_t)w->head, sizeof(c->cmd))) return -14;
    user_copy(&c->cmd, (const void*)(uintptr_t)w->head, sizeof(c->cmd));
    int rc = part_set(&c->in, us, w->in, c->cmd.length, 0);
    if (!rc) rc = part_set(&c->out, us, w->out, w->out_cap, 1);
    if (rc) return rc;
    c->out_to = w->out;
    c->out_used = c->body_used = 0;
    c->asking = 0;
    app_web_budget(c->app, c->gen, w->wall_ms, w->cpu_ms);
    c->stage = 1;
    moved(slot);
    return 0;
}
static int chan_reply(int slot, uspace_t* us, const wd_work_t* w) {
    chan_t* c = g_ch[slot];
    if (c->stage != 2 || c->asking != 2) return -16;
    if (us && !app_user_ok((const void*)(uintptr_t)w->head, sizeof(c->reply))) return -14;
    user_copy(&c->reply, (const void*)(uintptr_t)w->head, sizeof(c->reply));
    int rc = part_set(&c->res, us, w->in, c->reply.length, 0);
    if (rc) { c->reply.length = 0; c->reply.result = -1; }       /* (no memory for it: denied) */
    c->asking = 3;
    moved(slot);
    return 0;
}

/* what it did since: 1, w->event says what */
static int chan_event(int slot, uspace_t* us, wd_work_t* w) {
    chan_t* c = g_ch[slot];
    w->event = WD_NOTHING;
    uint32_t m = app_web_memory(c->app, c->gen);     /* (looked at every 20 ms: web_ioctl) */
    if (m > c->peak) c->peak = m;
    w->memory = c->peak;
    if (c->stage == 2 && c->asking == 1) {
        if (w->ask && us && app_user_rw((const void*)(uintptr_t)w->ask, sizeof(*c->ask))) user_copy((void*)(uintptr_t)w->ask, c->ask, sizeof(*c->ask));
        c->asking = 2;
        w->event = WD_ASKS;
    } else if (c->stage == 3) {
        app_web_budget(c->app, c->gen, 0, 0);
        if (w->state && us && app_user_rw((const void*)(uintptr_t)w->state, sizeof(c->state))) user_copy((void*)(uintptr_t)w->state, &c->state, sizeof(c->state));
        w->out_used = c->out_used;
        w->body_used = c->body_used;
        if (us && c->out.own && c->out_used && app_user_rw((const void*)(uintptr_t)c->out_to, c->out_used)) user_copy((void*)(uintptr_t)c->out_to, c->out.own, c->out_used);
        part_drop(&c->in);
        part_drop(&c->out);
        part_drop(&c->res);
        c->stage = 0;
        w->event = WD_DONE;
    } else if (!app_web_alive(c->app, c->gen)) w->event = WD_GONE;
    return w->event != WD_NOTHING;
}

/* the workers' system call (sdk/include/banana_web_worker.h). What they say is
 * checked where it is used; here: that it is as long as it must be, and in its place */
int web_worker_ipc(int app, uint32_t gen, int op, const void* in, uint32_t len, void* out, uint32_t cap) {
    int slot = -1, starting = 0;
    for (int i = 0; i < CHANS; i++) {
        if (!g_ch[i]) continue;
        if (g_ch[i]->starting) starting = 1;
        else if (g_ch[i]->app == app && g_ch[i]->gen == gen) slot = i;
    }
    chan_t* c = slot >= 0 ? g_ch[slot] : NULL;
    if (!c) {
        if (op != WW_WAIT || !starting) return -1;
        task_sleep_ms(2);                            /* (it was started this moment, on another core) */
        return 0;
    }
    switch (op) {
    case WW_WAIT: case WW_RESPONSE: {
        int wait = op == WW_WAIT, ready;
        if (len || cap != (wait ? sizeof(c->cmd) : sizeof(c->reply)) || (!wait && c->stage != 2)) return -1;
        /* until there is something (it would only ask again), or for a while: its limits are looked at in between */
        for (uint32_t t0 = timer_ms();;) {
            ready = wait ? c->stage == 1 : c->asking == 3;
            if (ready || (wait && c->self_paced) || timer_ms() - t0 >= (wait ? 1000u : 100u)) break;
            c->task = task_current_pid();
            task_sleep_if(&g_seq[slot], g_seq[slot], 100);
            if (g_ch[slot] != c || c->app != app || c->gen != gen) return -1;
            c->task = -1;
            if (app_ending()) return 0;
        }
        if (!ready) return 0;
        if (wait) c->stage = 2;
        if (wait) memcpy(out, &c->cmd, sizeof(c->cmd));
        else memcpy(out, &c->reply, sizeof(c->reply));
        return (int)cap;
    }
    case WW_INPUT: {
        ww_io_t h;
        if (c->stage != 2 || len != sizeof(h)) return -1;
        memcpy(&h, in, sizeof(h));
        if (h.kind > 1 || (h.kind && c->asking != 3)) return -1;
        return part_get(h.kind ? &c->res : &c->in, h.offset, out, cap) ? -1 : (int)cap;
    }
    case WW_OUTPUT: {
        ww_io_t h;
        if (c->stage != 2 || len < sizeof(h) || len > WW_CHUNK + sizeof(h)) return -1;
        memcpy(&h, in, sizeof(h));
        const uint8_t* d = (const uint8_t*)in + sizeof(h);
        uint32_t n = len - (uint32_t)sizeof(h);
        touch(d, n);
        if (h.kind == WW_RESULT) {
            if (h.offset != c->out_used || part_put(&c->out, h.offset, d, n)) return -1;
            c->out_used += n;
        } else if (h.kind == WW_NAVBODY) {
            if (h.offset != c->body_used || n > WW_POST - c->body_used) return -1;
            if (!c->body && !(c->body = (uint8_t*)kmalloc(WW_POST))) return -1;
            memcpy(c->body + c->body_used, d, n);
            c->body_used += n;
        } else return -1;
        return (int)n;
    }
    case WW_FINISH:
        if (c->stage != 2 || len != sizeof(c->state)) return -1;
        memcpy(&c->state, in, sizeof(c->state));
        c->stage = 3;
        moved(slot);
        return 0;
    case WW_RESOURCE: {
        if (c->stage != 2 || len != sizeof(ww_resource_t) || c->asking == 1 || c->asking == 2) return -1;
        if (!c->ask && !(c->ask = (ww_resource_t*)kmalloc(sizeof(ww_resource_t)))) return -1;
        memcpy(c->ask, in, sizeof(ww_resource_t));
        part_drop(&c->res);
        c->asking = 1;
        moved(slot);
        return 0;
    }
    default: return -1;
    }
}

void webdev_worker_gone(int app, uint32_t gen) {
    for (int i = 0; i < CHANS; i++) if (g_ch[i] && g_ch[i]->app == app && g_ch[i]->gen == gen) moved(i);
}

/* ── the kernel's own use of one: pictures (kernel/image.c) are decoded in a
 * restricted process, which gets nothing it asks for ── */

static int run(int slot, int op, const void* in, uint32_t len, void* out, uint32_t cap, wd_work_t* w) {
    static ww_command_t cmd;                         /* (copied at once) */
    memset(&cmd, 0, sizeof(cmd));
    cmd.version = WW_VERSION;
    cmd.op = (unsigned)op;
    cmd.length = len;
    memset(w, 0, sizeof(*w));
    w->head = (uintptr_t)&cmd;
    w->in = (uintptr_t)in;
    w->out = (uintptr_t)out;
    w->out_cap = cap;
    w->wall_ms = 120000;
    w->cpu_ms = 60000;
    if (chan_call(slot, NULL, w)) return -1;
    chan_t* c = g_ch[slot];
    for (uint32_t t0 = timer_ms(); timer_ms() - t0 < w->wall_ms + 5000;) {
        int seq = g_seq[slot];
        w->state = w->ask = 0;
        if (chan_event(slot, NULL, w)) {
            if (w->event != WD_ASKS) return w->event == WD_DONE && c->state.version == WW_VERSION ? c->state.result : -1;
            static const ww_response_t no = { .result = -1, .error = "Browser permission or resource quota denied" };
            wd_work_t r = { .head = (uintptr_t)&no };
            chan_reply(slot, NULL, &r);
            continue;
        }
        c->host_task = task_current_pid();
        task_sleep_if(&g_seq[slot], seq, 20);
        c->host_task = -1;
    }
    return -1;
}

int web_worker_decode(const uint8_t* data, uint32_t len, image_t* out, char* err, uint32_t errcap) {
    memset(out, 0, sizeof(*out));
    if (!len || len > WW_DOCUMENT) { kstrlcpy(err, "Image input exceeds the 8 MiB quota", errcap); return -1; }
    char why[120];
    int worker = chan_start(-1, WD_LEGACY, why, sizeof(why)), slot = chan_slot(-1, worker);
    if (slot < 0) { ksnprintf(err, errcap, "No isolated image worker is available (%s)", why); return -1; }
    uint8_t* px = (uint8_t*)kmalloc(WW_PIXELS * 3u);
    if (!px) { chan_free(slot); kstrlcpy(err, "Not enough memory for image output", errcap); return -1; }
    wd_work_t w;
    int dims[2] = { 0, 0 };
    int rc = run(slot, WW_INIT, NULL, 0, NULL, 0, &w);
    if (rc >= 0) rc = run(slot, WW_DECODE, data, len, px, WW_PIXELS * 3u, &w);
    else w.out_used = 0;
    if (!rc && w.body_used == sizeof(dims)) memcpy(dims, g_ch[slot]->body, sizeof(dims));
    uint64_t count = (uint64_t)(uint32_t)dims[0] * (uint32_t)dims[1];
    chan_t* c = g_ch[slot];
    int app = c->app;
    uint32_t gen = c->gen;
    chan_free(slot);
    /* (its memory is back before the next one takes its share) */
    for (uint32_t t0 = timer_ms(); app_web_alive(app, gen) && timer_ms() - t0 < 2000;) task_sleep_ms(1);
    if (rc || dims[0] <= 0 || dims[1] <= 0 || dims[0] > 8192 || dims[1] > 8192 || count > WW_PIXELS || count * 3u != w.out_used) {
        if (rc && w.out_used && w.out_used <= 128 && !px[w.out_used - 1]) kstrlcpy(err, (const char*)px, errcap);
        else kstrlcpy(err, "Image decoder rejected data or exceeded its quota", errcap);
        kfree(px);
        return -1;
    }
    uint8_t* smaller = (uint8_t*)krealloc(px, (size_t)count * 3u);
    out->rgb = smaller ? smaller : px;
    out->w = dims[0];
    out->h = dims[1];
    return 0;
}

/* ── webhost's side ── */

int webdev_open(const char* name, uint32_t pid) {
    uint32_t uid;
    if (!name) {
        if (g_open) return -16;
        g_open = 1;
        return 0;
    }
    if (!strcmp(name, "self")) {
        int at = -1, n = 0;
        for (int i = 0; i < HOSTS; i++) { if (g_host[i].st == H_FREE) at = i; else n += g_host[i].self; }
        if (at < 0 || n >= 2) return -16;
        memset(&g_host[at], 0, sizeof(g_host[at]));
        g_host[at].st = H_OPEN;
        g_host[at].self = 1;
        g_host[at].pid = pid;
        return at + 1;
    }
    int n = k_parse_u32(name, &uid);
    for (int i = 0; n && !name[n] && i < HOSTS; i++) {
        host_t* h = &g_host[i];
        if (h->st != H_TOLD || h->self || h->uid != uid) continue;
        h->st = H_OPEN;
        h->pid = pid;
        h->since = timer_ms();
        return i + 1;
    }
    return -2;
}

int webdev_holds(uint32_t pid) {
    for (int i = 0; i < HOSTS; i++) if (g_host[i].st == H_OPEN && g_host[i].pid == pid) return 1;
    return 0;
}

void webdev_close(int which) {
    if (!which) {                                    /* (the processes there are go on; the ones it was to start: the next service's) */
        g_open = 0;
        for (int i = 0; i < HOSTS; i++) if (g_host[i].st == H_TOLD) g_host[i].st = H_WANTED;
        return;
    }
    int at = which - 1;
    host_t* h = &g_host[at];
    for (int i = 0; i < CHANS; i++) if (g_ch[i] && g_ch[i]->host == at) chan_free(i);
    if (h->reading) { msg_free(h, h->reading); h->reading = NULL; }
    for (ask_t* a = g_asks; a; a = a->next) if (a->host == at && a->given) { a->done = 1; task_wake(a->task); }
    if (h->first && h->first->at) {                  /* (one it had begun to read) */
        msg_t* m = h->first;
        h->first = m->next;
        if (!h->first) h->last = NULL;
        for (ask_t* a = g_asks; a; a = a->next) if (m->h.id && a->id == m->h.id) { a->done = 1; task_wake(a->task); }
        msg_free(h, m);
    }
    int views = 0;
    for (int i = 0; i < VIEWS + TABS; i++) views += g_view[i].used && g_view[i].host == at && !g_view[i].dead;
    h->fast = views && timer_ms() - h->since < 10000 ? h->fast + 1 : 0;
    if (views && !h->self) klog("webhost: the web engine's process of user %u ended with %d views open\n", h->uid, views);
    if (h->self || h->fast >= 3) {                   /* (again and again: until a page is asked for) */
        unqueue(h, 0, 1);
        for (int i = 0; i < VIEWS + TABS; i++) if (g_view[i].used && g_view[i].host == at) g_view[i].dead = 1;
        h->st = H_FREE;
        return;
    }
    /* its views: another process has them, from what was noted of them */
    for (int i = VIEWS + TABS - 1; i >= 0; i--) {
        view_t* v = &g_view[i];
        if (!v->used || v->host != at || v->dead || !v->known) continue;
        uint32_t wait = 0;                           /* (requests the next one will read after this) */
        for (msg_t* w = h->first; w; w = w->next) wait += w->h.view == number(v) && w->h.op < WH_ASKS;
        msg_t* m = queue(at, WH_BACK, number(v), v->w, v->h, v->note, v->note_len, 1);
        if (m) { m->h.a[2] = v->loads; m->h.a[3] = (int32_t)(v->sent - wait); } else v->dead = 1;
        v->said = 0;
        v->known = v->loads = 0;
    }
    h->st = h->first ? H_WANTED : H_FREE;
    h->since = timer_ms();
    kfile_changed();
}

static int to_start(const host_t* h) { return h->st == H_WANTED || (h->st == H_TOLD && timer_ms() - h->told > 10000); }       /* (told, and no process came: again) */

int webdev_news(int which) {
    if (which) {
        g_host[which - 1].polls = 1;
        return g_host[which - 1].first != NULL;
    }
    for (int i = 0; i < HOSTS; i++) if (to_start(&g_host[i])) return 1;
    return 0;
}

long webdev_read(int which, void* out, uint32_t cap) {
    if (!which) {
        for (int i = 0; i < HOSTS; i++) {
            char w[16];
            if (!to_start(&g_host[i])) continue;
            g_host[i].st = H_TOLD;
            g_host[i].told = timer_ms();
            uint32_t n = (uint32_t)ksnprintf(w, sizeof(w), "%u\n", g_host[i].uid);
            if (n > cap) n = cap;
            user_copy(out, w, n);
            return n;
        }
        return -11;
    }
    host_t* h = &g_host[which - 1];
    msg_t* m = h->reading ? NULL : h->first;
    if (!m) return -11;
    h->first = m->next;
    if (!h->first) h->last = NULL;
    h->reading = m;                                  /* (out of the list while its bytes are copied: that may wait for a page) */
    if (!m->at) {
        for (ask_t* a = g_asks; a; a = a->next) if (m->h.id && a->id == m->h.id) a->given = 1;
        for (int i = 0; i < VIEWS + TABS; i++) {
            if (!g_view[i].used || number(&g_view[i]) != m->h.view) continue;
            if (m->h.op == WH_OPEN || m->h.op == WH_BACK) g_view[i].known = 1;
            if (m->h.op == WH_LOAD || m->h.op == WH_HTML || (m->h.op == WH_BACK && m->h.a[2])) g_view[i].loads = 1;
        }
    }
    uint32_t n = m->len - m->at < cap ? m->len - m->at : cap;
    user_copy(out, (const uint8_t*)&m->h + m->at, n);
    m->at += n;
    h->reading = NULL;
    if (m->at < m->len) { m->next = h->first; h->first = m; if (!h->last) h->last = m; }     /* the rest of it: first again */
    else msg_free(h, m);
    return n;
}

void webdev_wait(int which, uint32_t ms) {
    host_t* h = &g_host[which - 1];
    int was = g_came[which - 1], me = task_current_pid() + 1;
    if (h->first) return;
    h->polls = 0;
    h->reader = me;
    task_sleep_if(&g_came[which - 1], was, ms);
    if (h->reader == me) h->reader = 0;
}

long webdev_write(int which, const void* p, uint32_t len) {
    wh_answer_t w;
    if (!which || len < sizeof(w)) return -22;
    user_copy(&w, p, sizeof(w));
    if (w.len != len - sizeof(w) || w.len > WH_TEXT) return -22;
    uint8_t* b = (uint8_t*)kmalloc(w.len + 1);
    if (!b) return -12;
    user_copy(b, (const uint8_t*)p + sizeof(w), w.len);
    b[w.len] = 0;
    for (ask_t* a = g_asks; a; a = a->next) {
        if (a->id != w.id || a->host != which - 1 || !a->given || a->done) continue;
        if (w.len > a->cap) break;
        a->out = b;
        a->len = w.len;
        a->rc = w.rc;
        a->done = 1;
        task_wake(a->task);
        return len;
    }
    kfree(b);
    return -125;                                     /* (nobody waits for it any more) */
}

static view_t* view_of(int host, int num) {
    for (int i = 0; i < VIEWS + TABS; i++) if (g_view[i].used && g_view[i].host == host && !g_view[i].dead && number(&g_view[i]) == num) return &g_view[i];
    return NULL;
}

volatile int* webdev_seq(int which, int worker) {
    static volatile int none;
    int s = chan_slot(which - 1, worker);
    return s >= 0 ? &g_seq[s] : &none;
}

long webdev_ioctl(int which, unsigned long req, void* arg, uspace_t* us) {
    int host = which - 1, slot;
    if (host < 0) return -25;
    switch (req) {
    case WD_START: {
        wd_start_t* s = (wd_start_t*)arg;
        s->err[0] = 0;
        s->worker = chan_start(host, s->kind, s->err, sizeof(s->err));
        return s->worker < 0 ? -12 : 0;
    }
    case WD_WORK: {
        wd_work_t* w = (wd_work_t*)arg;
        if ((slot = chan_slot(host, w->worker)) < 0) return -3;
        int rc = w->give == WD_CALL ? chan_call(slot, us, w) : w->give == WD_REPLY ? chan_reply(slot, us, w) : 0;
        if (rc) return rc;
        if (chan_event(slot, us, w)) return 0;
        g_ch[slot]->host_task = task_current_pid();
        return -11;
    }
    case WD_BODY: {
        const wd_body_t* b = (const wd_body_t*)arg;
        if ((slot = chan_slot(host, b->worker)) < 0) return -3;
        if (g_ch[slot]->stage || b->len > g_ch[slot]->body_used) return -22;
        if (b->len && !app_user_rw((const void*)(uintptr_t)b->to, b->len)) return -14;
        if (b->len) user_copy((void*)(uintptr_t)b->to, g_ch[slot]->body, b->len);
        return 0;
    }
    case WD_WORKER: {
        wd_worker_t* s = (wd_worker_t*)arg;
        if ((slot = chan_slot(host, s->worker)) < 0) return -3;
        chan_t* c = g_ch[slot];
        s->alive = app_web_alive(c->app, c->gen);
        s->stop = app_web_stop_reason(c->app, c->gen);
        s->memory = app_web_memory(c->app, c->gen);
        app_web_end_note(c->app, c->gen, s->note, sizeof(s->note));
        return 0;
    }
    case WD_STOP: {
        const wd_stop_t* s = (const wd_stop_t*)arg;
        if ((slot = chan_slot(host, s->worker)) < 0) return -3;
        chan_t* c = g_ch[slot];
        if (!c->stopping) { c->stopping = 1; app_web_kill(c->app, c->gen); }
        if (s->wait_ms && app_web_alive(c->app, c->gen)) { c->host_task = task_current_pid(); return -11; }
        chan_free(slot);
        return 0;
    }
    case WD_PICTURE: {
        const wd_picture_t* p = (const wd_picture_t*)arg;
        view_t* v = view_of(host, p->view);
        uint64_t off = 0;
        if (!v) return -2;
        if (p->w < 1 || p->h < 1 || p->w > 4096 || p->h > 4096) return -22;
        kshm_t* s = kshm_at(us, (uintptr_t)p->px, (uint64_t)p->w * (uint64_t)p->h * 4u, &off);
        if (!s) return -22;
        kshm_put(v->shm);
        v->shm = s;
        v->off = off;
        v->pw = p->w;
        v->ph = p->h;
        return 0;
    }
    case WD_NOTE: {
        const wd_note_t* p = (const wd_note_t*)arg;
        view_t* v = view_of(host, p->view);
        if (!v) return -2;
        if (p->len > WH_NOTE || !app_user_ok((const void*)(uintptr_t)p->from, p->len)) return -22;
        uint8_t* b = (uint8_t*)kmalloc(p->len + 1);
        if (!b) return -12;
        user_copy(b, (const void*)(uintptr_t)p->from, p->len);
        b[p->len] = 0;
        kfree(v->note);
        v->note = b;
        v->note_len = p->len;
        return 0;
    }
    case WD_SAYS: {
        const wd_says_t* p = (const wd_says_t*)arg;
        view_t* v = view_of(host, p->view);
        if (!v) return -2;
        v->news |= p->news & (BANANA_WEB_DIRTY | BANANA_WEB_TITLE);
        v->level = p->level & WD_LEVEL;
        v->state = p->state;
        v->state.status[sizeof(v->state.status) - 1] = 0;
        v->seen = p->seen;
        v->said = 1;
        return 0;
    }
    case WD_ENGINE:
        ((wd_engine_t*)arg)->libjs = browser_uses_libjs();
        return 0;
    case WD_LOG: {
        wd_log_t* l = (wd_log_t*)arg;
        l->line[sizeof(l->line) - 1] = 0;
        for (char* s = l->line; *s; s++) if ((uint8_t)*s < 32 || *s == 127) *s = ' ';
        klog("%s\n", l->line);
        return 0;
    }
    }
    return -25;
}

/* ── the desktop's requests to the open browser (apps/browser) ─────────
 * `browser URL`, a web shortcut, a link from another app: the window that
 * is open takes them from /proc/browserreq ("req N\tURL", the last 8; N
 * counts up, URL "" just brings it up) */
#define REQ_MAX 8
static char     g_req_url[REQ_MAX][HTTP_URL_MAX];
static uint32_t g_req_n;

uint32_t browser_request(const char* url) {
    uint32_t n = ++g_req_n;
    kstrlcpy(g_req_url[n % REQ_MAX], url ? url : "", sizeof(g_req_url[0]));
    return n;
}

uint32_t browser_request_seq(void) { return g_req_n; }

void browser_req_print(char* buf, uint32_t cap) {
    uint32_t at = 0, last = g_req_n;
    buf[0] = 0;
    for (uint32_t n = last >= REQ_MAX ? last - REQ_MAX + 1 : 1; n <= last && n; n++) {
        int k = ksnprintf(buf + at, cap - at, "req %u\t%s\n", n, g_req_url[n % REQ_MAX]);
        if (k < 0 || at + (uint32_t)k >= cap) break;
        at += (uint32_t)k;
    }
    if (!last) ksnprintf(buf, cap, "req 0\t\n");
}
#endif
