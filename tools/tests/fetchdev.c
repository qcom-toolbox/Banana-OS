/* SPDX-License-Identifier: GPL-3.0-or-later */
/* net/fetchdev.c on the host (tools/test_fetchdev.py): callers, the service
 * and its processes are threads. What each caller gets is checked byte by
 * byte while requests are stopped, apps end, and processes die in the middle. */
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "fetchcall.h"

/* ── the kernel around it ── */
static _Atomic long g_blocks;
void* kmalloc(size_t n) { g_blocks++; return malloc(n ? n : 1); }
void  kfree(void* p) { if (p) g_blocks--; free(p); }
int   ksnprintf(char* b, size_t n, const char* f, ...) { va_list ap; va_start(ap, f); int r = vsnprintf(b, n, f, ap); va_end(ap); return r; }
size_t kstrlcpy(char* d, const char* s, size_t n) { return (size_t)snprintf(d, n, "%s", s); }
int   k_parse_u32(const char* s, uint32_t* v) { int i = 0; *v = 0; while (s[i] >= '0' && s[i] <= '9') *v = *v * 10 + (uint32_t)(s[i++] - '0'); return i; }
uint32_t timer_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return 100000u + (uint32_t)(t.tv_sec % 100000 * 1000 + t.tv_nsec / 1000000); }
static _Thread_local int t_app;
static _Thread_local volatile int t_ending;
int  app_current_pid(void) { return t_app; }
int  app_ending(void) { return t_ending; }
int  net_interrupted(void) { return 0; }
int  task_current_pid(void) { return 1; }
void task_wake(int pid) { (void)pid; }
void task_sleep_if(volatile int* a, int was, uint32_t ms) { (void)ms; if (*a == was) usleep(100); }
void gui_poll(void) { }
int  terminal_vt_get_active(void) { return 0; }
void terminal_vt_set_active(int v) { (void)v; }
void kfile_changed(void) { }

/* ── the program ── */
static uint8_t pattern(uint32_t seed, uint32_t i) { return (uint8_t)(seed * 31 + i * 7 + (i >> 9)); }

typedef struct { int which; _Atomic int dead, jobs; } proc_t;
typedef struct { proc_t* p; uint32_t id; int name; char url[64]; uint32_t body_len; uint8_t sum; _Atomic int answered; int yes; char text[64]; } pjob_t;
static pjob_t* g_pj[4096];
static pthread_mutex_t g_pl = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_down;                              /* no service for now */
static _Atomic int g_procs_n;

static int put(pjob_t* j, uint32_t kind, const void* d, uint32_t n) {
    uint8_t* b = malloc(sizeof(fetch_frame_t) + n);
    *(fetch_frame_t*)b = (fetch_frame_t){ kind, j->id, n };
    if (n) memcpy(b + sizeof(fetch_frame_t), d, n);
    long r;
    while ((r = fetchdev_write(j->p->which, b, (uint32_t)sizeof(fetch_frame_t) + n)) == -11) { if (j->p->dead) break; usleep(50); }
    free(b);
    assert(r == (long)(sizeof(fetch_frame_t) + n) || r == -125 || r == -11);
    return r < 0;
}

static void p_over(pjob_t* j) {
    pthread_mutex_lock(&g_pl);
    for (int i = 0; i < 4096; i++) if (g_pj[i] == j) g_pj[i] = NULL;
    pthread_mutex_unlock(&g_pl);
    j->p->jobs--;
    free(j);
}

static void* p_work(void* a) {
    pjob_t* j = a;
    uint32_t n = 0, seed = 0, die = 0;
    static const char raw[] = "HTTP/1.1 200 OK\n";
    if (j->name) {                                      /* a question: "N/S/D" too, its answer from S */
        dns_told_t o = { NET_OK, 0, 0, { 0 } };
        sscanf(j->url, "%u/%u/%u", &n, &seed, &die);
        usleep(seed % 2000);
        if (die) j->p->dead = 1;
        o.ip = seed * 7;
        o.ttl = n;
        if (!j->p->dead) put(j, FETCH_NAMED, &o, sizeof(o));
        p_over(j);
        return NULL;
    }
    uint8_t* b = malloc(FETCH_PIECE);
    http_response_t* r = calloc(1, sizeof(*r));
    fetch_done_t* d = calloc(1, sizeof(*d));
    sscanf(j->url, "%u/%u/%u", &n, &seed, &die);
    int stop = 0;
    if (seed % 3 == 0) {                                /* asks first */
        char q[64];
        q[0] = FETCH_ASK_HEADERS;
        strcpy(q + 1, j->url);
        stop = put(j, FETCH_ASK, q, (uint32_t)strlen(q));
        while (!stop && !j->answered && !j->p->dead) usleep(50);
        if (!stop && !j->p->dead) assert(j->yes && !strcmp(j->text + 2, j->url));
    }
    r->status = 200;
    r->content_length = (int32_t)n;
    memcpy(b, r, sizeof(*r));
    memcpy(b + sizeof(*r), raw, sizeof(raw) - 1);
    if (!stop) stop = put(j, FETCH_HEAD, b, (uint32_t)(sizeof(*r) + sizeof(raw) - 1));
    uint32_t step = seed % 5 == 0 ? FETCH_PIECE : 1 + seed % 20000;
    for (uint32_t i = 0; i < n && !stop; ) {
        uint32_t k = n - i < step ? n - i : step;
        for (uint32_t x = 0; x < k; x++) b[x] = pattern(seed, i + x);
        stop = put(j, FETCH_DATA, b, k);
        i += k;
        if (die && i > n / 2) j->p->dead = 1;
        if (j->p->dead) stop = 1;
    }
    if (n == 999) while (!stop && !j->p->dead) { usleep(1000); uint8_t z = 0; stop = put(j, FETCH_INFO, &z, 1); }   /* never ends */
    if (!stop) {
        d->rc = NET_OK;
        d->resp = *r;
        d->resp.body_bytes = n + j->sum;
        put(j, FETCH_DONE, d, sizeof(*d));
    }
    p_over(j);
    free(b); free(r); free(d);
    return NULL;
}

/* n bytes (0: the end) */
static int take(proc_t* p, void* o, uint32_t n) {
    uint8_t* c = o;
    while (n) {
        long r = fetchdev_read(p->which, c, n > 3000 ? 3000 : n);
        if (r == 0 || p->dead) return 0;
        if (r == -11) { usleep(50); continue; }
        assert(r > 0 && (uint32_t)r <= n);
        c += r;
        n -= (uint32_t)r;
    }
    return 1;
}

static void* p_main(void* a) {
    proc_t* p = a;
    uint32_t idle = timer_ms();
    pthread_t t;
    while (!p->dead) {
        fetch_frame_t f;
        if (!fetchdev_news(p->which)) {
            if (p->jobs) idle = timer_ms();
            if (timer_ms() - idle > 30) break;          /* (often: the end of an idle one against a new request) */
            usleep(50);
            continue;
        }
        if (!take(p, &f, sizeof(f))) break;
        uint8_t* b = malloc(f.len + 1);
        if (!take(p, b, f.len)) { free(b); break; }
        b[f.len] = 0;
        if (f.kind == FETCH_GET || f.kind == FETCH_NAME) {
            fetch_req_t q;
            memset(&q, 0, sizeof(q));
            if (f.kind == FETCH_NAME) assert(f.len == sizeof(dns_ask_t));
            else memcpy(&q, b, sizeof(q));
            if (f.kind == FETCH_GET) assert(sizeof(q) + q.method + q.url + q.agent + q.type + q.headers + q.body_len == f.len);
            pjob_t* j = calloc(1, sizeof(*j));
            j->p = p;
            j->id = f.id;
            j->name = f.kind == FETCH_NAME;
            snprintf(j->url, sizeof(j->url), "%s", j->name ? ((dns_ask_t*)b)->name : (char*)b + sizeof(q) + q.method);
            for (uint32_t i = 0; i < q.body_len; i++) j->sum ^= b[f.len - q.body_len + i];
            pthread_mutex_lock(&g_pl);
            for (int i = 0; i < 4096; i++) if (!g_pj[i]) { g_pj[i] = j; break; }
            pthread_mutex_unlock(&g_pl);
            p->jobs++;
            pthread_create(&t, NULL, p_work, j);
            pthread_detach(t);
        } else if (f.kind == FETCH_ANSWER) {
            pthread_mutex_lock(&g_pl);
            for (int i = 0; i < 4096; i++) if (g_pj[i] && g_pj[i]->id == f.id) { g_pj[i]->yes = b[0]; snprintf(g_pj[i]->text, 64, "%s", (char*)b + 1); g_pj[i]->answered = 1; }
            pthread_mutex_unlock(&g_pl);
        } else assert(f.kind == FETCH_CANCEL);
        free(b);
    }
    /* it ends: its threads with it, then its descriptor closes */
    p->dead = 1;
    while (p->jobs) usleep(50);
    fetchdev_close(p->which);
    free(p);
    g_procs_n--;
    return NULL;
}

static _Atomic int g_over;
static void* service(void* a) {
    (void)a;
    pthread_t t;
    assert(fetchdev_open(NULL) == 0);
    assert(fetchdev_open(NULL) == -16);
    while (!g_over) {
        if (g_down) { fetchdev_close(0); while (g_down) usleep(100); assert(fetchdev_open(NULL) == 0); }
        char k[16];
        if (!fetchdev_news(0)) { usleep(50); continue; }
        long n = fetchdev_read(0, k, sizeof(k) - 1);
        if (n == -11) continue;
        assert(n > 1 && k[n - 1] == '\n');
        k[n - 1] = 0;
        int w = fetchdev_open(k);
        if (w < 0) continue;                            /* (its app ended meanwhile) */
        assert(w > 0);
        proc_t* p = calloc(1, sizeof(*p));
        p->which = w;
        g_procs_n++;
        pthread_create(&t, NULL, p_main, p);
        pthread_detach(t);
    }
    fetchdev_close(0);
    return NULL;
}

/* ── the callers ── */
typedef struct { uint32_t seed, n, got, stop_at; int bad, heads; } call_t;
static const char* c_headers(void* c, const char* url) { static _Thread_local char h[80]; (void)c; snprintf(h, sizeof(h), "X:%s", url); return h; }
static void c_head(void* c, const http_response_t* r, const char* raw) { ((call_t*)c)->heads += r->status == 200 && !strcmp(raw, "HTTP/1.1 200 OK\n"); }
static int c_body(void* c, const uint8_t* d, uint32_t n) {
    call_t* k = c;
    for (uint32_t i = 0; i < n; i++) if (d[i] != pattern(k->seed, k->got + i)) k->bad = 1;
    k->got += n;
    return k->stop_at && k->got >= k->stop_at ? -1 : 0;
}

/* the same as http_fetch(), with the request as a file (/dev/fetch/new), as apps/webhost/fetch.c has it */
static void f_answer(void* at, int yes, const char* text) {
    uint8_t b[sizeof(fetch_frame_t) + 256];
    uint32_t n = 1 + (text ? (uint32_t)strlen(text) : 0);
    *(fetch_frame_t*)b = (fetch_frame_t){ FETCH_ANSWER, 0, n };
    b[sizeof(fetch_frame_t)] = (uint8_t)yes;
    if (text) memcpy(b + sizeof(fetch_frame_t) + 1, text, n - 1);
    long r = fetchdev_write(*(int*)at, b, (uint32_t)sizeof(fetch_frame_t) + n);
    assert(r > 0 || r == -125);
}
static int file_fetch(const char* url, const http_request_t* rq, http_response_t* resp, char* err, uint32_t errlen) {
    fetch_req_t q;
    uint32_t n = fetchcall_size(url, rq, &q);
    static _Thread_local uint8_t b[sizeof(fetch_frame_t) + FETCH_PIECE + 1];
    int which = fetchdev_call((uint32_t)t_app), rc = NET_ERR_PROTO, over = 0;
    if (which < 0) { snprintf(err, errlen, "too many: stopped"); return rc; }
    fetch_frame_t* f = (fetch_frame_t*)b;
    *f = (fetch_frame_t){ FETCH_GET, 0, n };
    fetchcall_put(b + sizeof(*f), url, rq, &q);
    assert(fetchdev_read(which, b, sizeof(b)) == -22);          /* (nothing asked yet) */
    long r;
    while ((r = fetchdev_write(which, b, (uint32_t)sizeof(*f) + n)) == -11) usleep(100);
    if (r < 0) { snprintf(err, errlen, r == -111 ? "does not run" : "%ld", r); fetchdev_close(which); return NET_ERR_NOTREADY; }
    while (!over) {
        r = fetchdev_read(which, b, sizeof(b) - 1);
        if (r == -11) { usleep(50); continue; }
        if (r < 0) { snprintf(err, errlen, "its process stopped"); break; }
        assert(r >= (long)sizeof(*f) && f->len == r - (long)sizeof(*f));
        b[r] = 0;
        if (f->kind == FETCH_DATA) { if (rq->on_body(rq->ctx, b + sizeof(*f), f->len) < 0) { rc = NET_ERR_INTR; break; } }
        else over = fetchcall_came(rq, resp, f->kind, b + sizeof(*f), f->len, &rc, err, errlen, f_answer, &which);
    }
    if (over) assert(fetchdev_read(which, b, sizeof(b)) == 0);
    fetchdev_close(which);
    return rc;
}

static _Atomic int g_files, g_names, g_ok, g_stopped, g_lost, g_none;
static int g_rounds, g_restart;

static void* app(void* a) {
    unsigned s = (unsigned)(uintptr_t)a;
    static _Atomic int pids = 100;
    t_app = (int)(uintptr_t)a % 4 ? ++pids : 0;         /* (some are the kernel's own: one process for them) */
    for (int r = 0; r < g_rounds; r++) {
        call_t c = { 0, 0, 0, 0, 0, 0 };
        char url[64], err[128], body[300];
        int what = rand_r(&s) % 20;
        c.seed = (uint32_t)rand_r(&s) % 100000;
        c.n = what == 0 ? 0 : what == 1 ? 999 : (uint32_t)rand_r(&s) % (what < 5 ? 3000000 : 60000) + 1000;
        if (what == 1) c.stop_at = 1;
        if (what == 2) c.stop_at = c.n / 2;
        snprintf(url, sizeof(url), "%u/%u/%d", c.n, c.seed, what == 3);
        if (rand_r(&s) % 4 == 0) {
            dns_ask_t a = { 1, 0, 5000, 0, { 0 }, "" };
            dns_told_t o;
            snprintf(a.name, sizeof(a.name), "%u/%u/%d", c.n, c.seed, what == 3);
            fetchdev_name(&a, &o);
            if (o.rc == NET_OK && (o.ip != c.seed * 7 || o.ttl != c.n)) { printf("FAIL %s: another one's answer\n", a.name); exit(1); }
            if (o.rc == NET_OK) g_names++;
            else if (o.rc != NET_ERR_PROTO && !(g_restart && o.rc == NET_ERR_NOTREADY)) { printf("FAIL %s: %d\n", a.name, o.rc); exit(1); }
        }
        http_request_t q;
        http_response_t resp;
        memset(&q, 0, sizeof(q));
        q.ctx = &c;
        q.on_body = c_body;
        q.on_headers = c_head;
        q.headers_for = c_headers;
        q.restricted = what == 6;
        uint8_t sum = 0;
        if (what > 14) {
            q.body = body;
            q.body_len = (uint32_t)rand_r(&s) % 300;
            for (uint32_t i = 0; i < q.body_len; i++) sum ^= (uint8_t)(body[i] = (char)rand_r(&s));
        }
        int file = t_app && rand_r(&s) % 3 == 0;
        int rc = (file ? file_fetch : http_fetch)(url, &q, &resp, err, sizeof(err));
        g_files += file && rc == NET_OK;
        if (c.bad) { printf("FAIL wrong bytes: %s\n", url); exit(1); }
        if (rc == NET_OK) {
            if (c.got != c.n || c.heads != 1 || resp.body_bytes != c.n + sum || c.stop_at) { printf("FAIL %s: %u bytes, %d heads, %u\n", url, c.got, c.heads, resp.body_bytes); exit(1); }
            g_ok++;
        } else if (rc == NET_ERR_INTR) { if (!c.stop_at) { printf("FAIL %s: %s\n", url, err); exit(1); } g_stopped++; }
        else if (strstr(err, "stopped")) g_lost++;      /* (another request of the app's killed its process) */
        else if (g_restart && strstr(err, "does not run")) g_none++;
        else { printf("FAIL %s: %d %s\n", url, rc, err); exit(1); }
        if (t_app && rand_r(&s) % 8 == 0) { fetchdev_client_gone((uint32_t)t_app); t_app = ++pids; }        /* it ended; another one */
    }
    if (t_app) fetchdev_client_gone((uint32_t)t_app);
    return NULL;
}

int main(int argc, char** argv) {
    int n = argc > 1 ? atoi(argv[1]) : 12;
    g_rounds = argc > 2 ? atoi(argv[2]) : 150;
    g_restart = argc > 3;
    pthread_t sv, t[64];
    char junk[64] = "x";
    http_request_t q;
    http_response_t resp;
    char err[128];
    memset(&q, 0, sizeof(q));
    assert(fetchdev_write(0, junk, 64) == -22);
    assert(fetchdev_read(0, junk, 64) == -11);
    assert(fetchdev_open("7") == -2 && fetchdev_open("") == -2 && fetchdev_open("x") == -2);
    uint32_t t0 = timer_ms();
    assert(http_fetch("1/1/0", &q, &resp, err, sizeof(err)) == NET_ERR_NOTREADY && strstr(err, "does not run"));
    assert(timer_ms() - t0 < 3000 && g_blocks == 0);
    pthread_create(&sv, NULL, service, NULL);
    for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, app, (void*)(uintptr_t)(i + 1));
    if (g_restart) for (int i = 0; i < 20; i++) { usleep(100000); g_down = 1; usleep(20000); g_down = 0; }
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
    for (int i = 0; i < 2000 && g_procs_n; i++) usleep(1000);
    g_over = 1;
    pthread_join(sv, NULL);
    printf("%s %d names, %d whole (%d as files), %d stopped, %d lost with their process, %d without the service; %ld blocks left\n",
           g_blocks == 0 && g_procs_n == 0 && g_ok > n * g_rounds / 2 && g_files > n * g_rounds / 10 && g_names > n * g_rounds / 8 ? "PASS" : "FAIL", g_names, g_ok, g_files, g_stopped, g_lost, g_none, (long)g_blocks);
    return g_blocks != 0 || g_procs_n != 0 || g_ok <= n * g_rounds / 2 || g_files <= n * g_rounds / 10 || g_names <= n * g_rounds / 8;
}
