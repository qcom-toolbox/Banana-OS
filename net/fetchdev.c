/* SPDX-License-Identifier: GPL-3.0-or-later */
/* fetchdev.h: http_fetch() on the 64-bit system and dns.c's questions, and
 * the devices of the program that does them (apps/fetchd). A request is a job: what the caller
 * asked, queued for its client's process, and a ring of the frames that
 * come back, which the caller's own task empties - its callbacks run in it,
 * as when all of this was here. Callers may be on any core: g_lock has the
 * jobs' and clients' states; a ring has one writer and one reader. A
 * program's memory is never touched with the lock held (a bad address ends
 * the program there): what is being copied is marked instead. */
#ifdef __x86_64__
#include "fetchdev.h"
#include "../kernel/app.h"
#include "../kernel/kfile.h"
#include "../kernel/procfs.h"
#include "../kernel/spinlock.h"
#include "../kernel/task.h"
#include "../kernel/timer.h"
#include "../gui/gui.h"
#include "../gui/terminal.h"
#include "kheap.h"
#include "kstring.h"

#define JOBS     48
#define CLIENTS  32
#define RING     (128u << 10)
#define BODY_MAX (64u << 20)

typedef struct msg { struct msg* next; uint32_t len, at; uint8_t d[]; } msg_t;       /* a frame for the program */

enum { C_FREE, C_WANTED, C_TOLD, C_OPEN };           /* wanted: the service has to start its process */
typedef struct {
    int      st, gone;
    uint32_t key, told;                              /* told: when */
    msg_t   *first, *last;
    msg_t*   reading;                                /* out of the list while its bytes are copied */
} client_t;

enum { J_FREE, J_ASKED, J_GIVEN, J_LOST, J_ENDED };  /* lost: its process ended; ended: only the write going on has it still */
typedef struct {
    int      st, client, task, writing;
    uint32_t id, key;
    volatile int seq;                                /* moves with every frame */
    uint8_t* ring;                                   /* (and room for one frame after it: the reader's) */
    volatile uint32_t head, tail;                    /* counted, not wrapped: head - tail bytes are in it */
} job_t;

static client_t   g_cl[CLIENTS];
static job_t      g_job[JOBS];
static uint32_t   g_id;
static int        g_open;
static spinlock_t g_lock = SPINLOCK_INIT;

static void msgs_free(msg_t* m) { while (m) { msg_t* n = m->next; kfree(m); m = n; } }

/* (the lock held) */
static void queue(client_t* c, msg_t* m) {
    m->next = NULL;
    if (c->last) c->last->next = m; else c->first = m;
    c->last = m;
}
static msg_t* unqueue(client_t* c) {
    msg_t* m = c->first;
    if (m && !(c->first = m->next)) c->last = NULL;
    return m;
}

static msg_t* message(uint32_t kind, uint32_t id, uint32_t len) {
    msg_t* m = (msg_t*)kmalloc(sizeof(msg_t) + sizeof(fetch_frame_t) + len);
    if (!m) return NULL;
    m->next = NULL;
    m->at = 0;
    m->len = (uint32_t)sizeof(fetch_frame_t) + len;
    *(fetch_frame_t*)m->d = (fetch_frame_t){ kind, id, len };
    return m;
}
static uint8_t* body_of(msg_t* m) { return m->d + sizeof(fetch_frame_t); }
static int asks(const msg_t* m) { uint32_t k = ((const fetch_frame_t*)m->d)->kind; return k == FETCH_GET || k == FETCH_NAME; }

/* ── the caller's side ── */

/* the job over: its process told if it is still at it */
static void job_end(job_t* j, int tell) {
    msg_t *m = tell ? message(FETCH_CANCEL, j->id, 0) : NULL, *gone = NULL;
    uintptr_t f = spin_lock_irq(&g_lock);
    client_t* c = &g_cl[j->client];
    uint8_t* ring = NULL;
    if (m && j->st == J_GIVEN && c->st == C_OPEN) { queue(c, m); m = NULL; }
    else if (j->st == J_ASKED)                       /* not read yet: it never is */
        for (msg_t **pp = &c->first, *prev = NULL; *pp; prev = *pp, pp = &(*pp)->next)
            if (((fetch_frame_t*)(*pp)->d)->id == j->id) {
                gone = *pp;
                *pp = gone->next;
                if (c->last == gone) c->last = prev;
                break;
            }
    if (j->writing) j->st = J_ENDED;
    else { ring = j->ring; j->ring = NULL; j->st = J_FREE; }
    spin_unlock_irq(&g_lock, f);
    kfree(m);
    kfree(gone);
    kfree(ring);
    kfile_changed();                                 /* (it may be waiting for room) */
}

void fetchdev_client_gone(uint32_t key) {
    int any = 0;
    for (int i = 0; i < JOBS; i++)
        if (g_job[i].st != J_FREE && g_job[i].st != J_ENDED && g_job[i].key == key) job_end(&g_job[i], 0);
    msg_t* left = NULL;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (int i = 0; i < CLIENTS && !any; i++) {
        client_t* c = &g_cl[i];
        if (c->st == C_FREE || c->key != key || c->gone) continue;
        any = 1;
        left = c->first;
        c->first = c->last = NULL;
        c->gone = 1;                                 /* its process reads the end */
        if (c->st == C_WANTED) c->st = C_FREE;
    }
    spin_unlock_irq(&g_lock, f);
    msgs_free(left);
    if (any) kfile_changed();
}

/* a job for this client, its request queued: its place, or -1 (no room now) */
static int job_start(uint32_t key, msg_t* m, uint8_t* ring) {
    int at = -1, c = -1;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (int i = 0; i < JOBS && at < 0; i++) if (g_job[i].st == J_FREE) at = i;
    for (int i = 0; i < CLIENTS && c < 0; i++) if (g_cl[i].st != C_FREE && g_cl[i].key == key && !g_cl[i].gone) c = i;
    for (int i = 0; at >= 0 && g_open && i < CLIENTS && c < 0; i++)
        if (g_cl[i].st == C_FREE) {
            c = i;
            memset(&g_cl[i], 0, sizeof(g_cl[i]));
            g_cl[i].st = C_WANTED;
            g_cl[i].key = key;
        }
    if (at >= 0 && c >= 0 && (g_open || g_cl[c].st == C_OPEN)) {
        job_t* j = &g_job[at];
        memset(j, 0, sizeof(*j));
        j->st = J_ASKED;
        j->client = c;
        j->key = key;
        j->task = task_current_pid();
        j->ring = ring;
        do j->id = ++g_id; while (!j->id);
        ((fetch_frame_t*)m->d)->id = j->id;
        queue(&g_cl[c], m);
    } else at = -1;
    spin_unlock_irq(&g_lock, f);
    if (at >= 0) kfile_changed();
    return at;
}

/* 20 ms, or until *seq moves, the desktop going on (as net_wait); 1: stop
 * (Ctrl+C, or the app ends) */
static int nap(volatile int* seq, int was) {
    int vt = terminal_vt_get_active();
    if (app_ending() || net_interrupted()) return 1;
    gui_poll();
    terminal_vt_set_active(vt);
    task_sleep_if(seq, was, 20);
    terminal_vt_set_active(vt);
    return 0;
}

static void ring_out(const job_t* j, uint32_t at, void* to, uint32_t n) {
    uint32_t o = at % RING, k = RING - o < n ? RING - o : n;
    memcpy(to, j->ring + o, k);
    memcpy((uint8_t*)to + k, j->ring, n - k);
}

static uint32_t with0(const char* s) { return s ? (uint32_t)strlen(s) + 1 : 0; }

static void answer(job_t* j, int yes, const char* text) {
    uint32_t n = text ? (uint32_t)strlen(text) : 0;
    msg_t* m = message(FETCH_ANSWER, j->id, 1 + n);
    if (!m) return;                                  /* (it gives up by itself) */
    body_of(m)[0] = (uint8_t)yes;
    if (n) memcpy(body_of(m) + 1, text, n);
    uintptr_t f = spin_lock_irq(&g_lock);
    client_t* c = &g_cl[j->client];
    if (j->st == J_GIVEN && c->st == C_OPEN) { queue(c, m); m = NULL; }
    spin_unlock_irq(&g_lock, f);
    kfree(m);
    kfile_changed();
}

static void ends(http_response_t* r) {
#define END(x) r->x[sizeof(r->x) - 1] = 0
    END(reason); END(content_type); END(location); END(final_url); END(tls_cipher);
#undef END
}

/* a frame that came (not data): its bytes and a 0. 1: it was the last one */
static int came(job_t* j, const http_request_t* rq, http_response_t* resp, uint32_t kind, const uint8_t* b, uint32_t n, int* rc, char* err, uint32_t errlen) {
    switch (kind) {
    case FETCH_HEAD:
        if (n < sizeof(*resp)) break;
        memcpy(resp, b, sizeof(*resp));
        ends(resp);
        if (rq->on_headers) rq->on_headers(rq->ctx, resp, (const char*)b + sizeof(*resp));
        break;
    case FETCH_INFO: if (rq->on_info) rq->on_info(rq->ctx, (const char*)b); break;
    case FETCH_SENT: if (rq->on_request) rq->on_request(rq->ctx, (const char*)b); break;
    case FETCH_ASK: {
        const char* h = NULL;
        int yes = 0;
        if (n && b[0] == FETCH_ASK_HEADERS && rq->headers_for) { h = rq->headers_for(rq->ctx, (const char*)b + 1); yes = h != NULL; }
        else if (n && b[0] == FETCH_ASK_URL && rq->allow_url) yes = rq->allow_url(rq->ctx, (const char*)b + 1) != 0;
        else if (n == 1 + sizeof(fetch_addr_t) && b[0] == FETCH_ASK_ADDRESS && rq->allow_address) {
            fetch_addr_t a;
            memcpy(&a, b + 1, sizeof(a));
            a.host[sizeof(a.host) - 1] = 0;
            yes = rq->allow_address(rq->ctx, a.host, (uint16_t)a.port, a.family, a.addr) != 0;
        }
        answer(j, yes, h);
        break;
    }
    case FETCH_DONE: {
        const fetch_done_t* d = (const fetch_done_t*)b;
        if (n < sizeof(*d)) { *rc = NET_ERR_PROTO; return 1; }
        *rc = d->rc;
        memcpy(resp, &d->resp, sizeof(*resp));
        ends(resp);
        kstrlcpy(err, d->err, errlen < sizeof(d->err) ? errlen : sizeof(d->err));
        return 1;
    }
    default: break;
    }
    return 0;
}

/* a request on its way to this client's process; NULL: err says why, m and ring are freed */
static job_t* job_new(uint32_t key, msg_t* m, uint8_t* ring, int* rc, char* err, uint32_t errlen) {
    static volatile int never;
    uint32_t t0 = timer_ms();
    int at;
    if (!m || !ring) {
        kfree(m);
        kfree(ring);
        ksnprintf(err, errlen, "out of memory");
        *rc = NET_ERR_NOMEM;
        return NULL;
    }
    while ((at = job_start(key, m, ring)) < 0) {
        /* (as the computer starts, init may not have come to it) */
        uint32_t limit = g_open ? 20000u : timer_ms() < 60000 ? 10000u : 1500u;
        int stop = nap(&never, 0);
        if (!stop && timer_ms() - t0 < limit) continue;
        kfree(m);
        kfree(ring);
        ksnprintf(err, errlen, "%s", stop ? "interrupted" : g_open ? "too many requests at once" : "the program for web requests does not run (service fetchd)");
        *rc = stop ? NET_ERR_INTR : NET_ERR_NOTREADY;
        return NULL;
    }
    return &g_job[at];
}

/* the next frame: *h, its bytes in b and a 0; NET_OK, or an error (err says which).
 * quiet: how long nothing may come */
static int job_next(job_t* j, fetch_frame_t* h, uint8_t* b, uint32_t quiet, char* err, uint32_t errlen) {
    uint32_t t0 = timer_ms();
    for (;;) {
        int seq = j->seq;
        __sync_synchronize();
        if (j->head - j->tail >= sizeof(*h)) break;  /* (whole frames only: fetchdev_write) */
        if (j->st == J_LOST) { ksnprintf(err, errlen, "the program for web requests stopped"); return NET_ERR_PROTO; }
        if (timer_ms() - t0 > (j->st == J_ASKED ? 15000u : quiet)) { ksnprintf(err, errlen, "the program for web requests does not answer (service fetchd)"); return NET_ERR_NOTREADY; }
        if (nap(&j->seq, seq)) { ksnprintf(err, errlen, "interrupted"); return NET_ERR_INTR; }
    }
    ring_out(j, j->tail, h, sizeof(*h));
    uint32_t from = j->tail + (uint32_t)sizeof(*h), used = j->head - j->tail;
    ring_out(j, from, b, h->len);
    b[h->len] = 0;
    __sync_synchronize();
    j->tail = from + h->len;
    if (used + sizeof(*h) + FETCH_PIECE > RING) kfile_changed();        /* (its process may wait for room) */
    return NET_OK;
}

/* a question to a DNS server (net/dns.c) */
void fetchdev_name(const dns_ask_t* a, dns_told_t* o) {
    char err[128];
    fetch_frame_t h;
    memset(o, 0, sizeof(*o));
    msg_t* m = message(FETCH_NAME, 0, sizeof(*a));
    uint8_t* ring = (uint8_t*)kmalloc(RING + FETCH_PIECE + 1);
    if (m) memcpy(body_of(m), a, sizeof(*a));
    job_t* j = job_new(FETCH_NAMES, m, ring, &o->rc, err, sizeof(err));
    if (!j) return;
    int rc, over = 0;
    while ((rc = job_next(j, &h, ring + RING, a->timeout_ms + 5000, err, sizeof(err))) == NET_OK && !over)
        if (h.kind == FETCH_NAMED && h.len == sizeof(*o)) { memcpy(o, ring + RING, sizeof(*o)); over = 1; break; }
    if (rc != NET_OK) o->rc = rc;
    job_end(j, !over);
}

int http_fetch(const char* url, const http_request_t* rq, http_response_t* resp, char* err, uint32_t errlen) {
    memset(resp, 0, sizeof(*resp));
    err[0] = 0;
    fetch_req_t q;
    memset(&q, 0, sizeof(q));
    q.follow = rq->follow_redirects;
    q.max_redirects = rq->max_redirects;
    q.family = rq->address_family;
    q.ciphers = rq->tls_ciphers;
    q.restricted = rq->restricted;
    q.timeout_ms = rq->timeout_ms;
    q.has = (rq->headers_for ? FETCH_HAS_HEADERS : 0) | (rq->allow_url ? FETCH_HAS_URL : 0) | (rq->allow_address ? FETCH_HAS_ADDRESS : 0) |
            (rq->on_info ? FETCH_HAS_INFO : 0) | (rq->on_request ? FETCH_HAS_SENT : 0) | (rq->body ? FETCH_HAS_BODY : 0);
    q.body_len = rq->body ? rq->body_len : 0;
    q.method = with0(rq->method);
    q.url = with0(url);
    q.agent = with0(rq->user_agent);
    q.type = with0(rq->content_type);
    q.headers = with0(rq->extra_headers);
    uint32_t strs = q.method + q.url + q.agent + q.type + q.headers;
    msg_t* m = q.body_len <= BODY_MAX ? message(FETCH_GET, 0, (uint32_t)sizeof(q) + strs + q.body_len) : NULL;
    uint8_t* ring = (uint8_t*)kmalloc(RING + FETCH_PIECE + 1);
    uint8_t *w = m ? body_of(m) : NULL, *b = ring + RING;
    if (w) {
#define PUT(p, n) do { if (n) memcpy(w, (p), (n)); w += (n); } while (0)
    PUT(&q, sizeof(q));
    PUT(rq->method, q.method);
    PUT(url, q.url);
    PUT(rq->user_agent, q.agent);
    PUT(rq->content_type, q.type);
    PUT(rq->extra_headers, q.headers);
    PUT(rq->body, q.body_len);
#undef PUT
    }
    int rc = NET_ERR_NOTREADY, over = 0;
    job_t* j = job_new(rq->restricted ? FETCH_RESTRICTED : (uint32_t)app_current_pid(), m, ring, &rc, err, errlen);
    if (!j) return rc;
    /* (the program has its own limits: this one is for one that does nothing any more) */
    uint32_t quiet = 60000 + 10 * (rq->timeout_ms ? rq->timeout_ms : 20000);
    while (!over) {
        fetch_frame_t h;
        if ((rc = job_next(j, &h, b, quiet, err, errlen)) != NET_OK) break;
        if (h.kind == FETCH_DATA) {
            resp->body_bytes += h.len;
            if (rq->on_body && rq->on_body(rq->ctx, b, h.len) < 0) { ksnprintf(err, errlen, "transfer aborted"); rc = NET_ERR_INTR; break; }
            if (rq->on_progress) rq->on_progress(rq->ctx, resp->body_bytes, resp->content_length);
        } else if (came(j, rq, resp, h.kind, b, h.len, &rc, err, errlen)) over = 1;
    }
    job_end(j, !over);
    return rc;
}

/* ── the program's side ── */

int fetchdev_open(const char* name) {
    int r = -2;
    uintptr_t f = spin_lock_irq(&g_lock);
    if (!name) {
        r = g_open ? -16 : 0;
        g_open = 1;
    } else {
        uint32_t key;
        int n = k_parse_u32(name, &key);
        for (int i = 0; n && !name[n] && i < CLIENTS && r < 0; i++)
            if (g_cl[i].st == C_TOLD && g_cl[i].key == key) { g_cl[i].st = C_OPEN; r = i + 1; }
    }
    spin_unlock_irq(&g_lock, f);
    return r;
}

/* (the lock held) the jobs of a client whose process ended; asked: also those it had not read */
static void lose(int c, int asked) {
    for (int i = 0; i < JOBS; i++) {
        job_t* j = &g_job[i];
        if (j->client != c || !(j->st == J_GIVEN || (asked && j->st == J_ASKED))) continue;
        j->st = J_LOST;
        j->seq++;
        task_wake(j->task);
    }
}

/* (the lock held) all of its messages, added to left */
static msg_t* empty(client_t* c, msg_t* left) {
    for (msg_t* m; (m = unqueue(c)) != NULL;) { m->next = left; left = m; }
    return left;
}

void fetchdev_close(int which) {
    msg_t* left = NULL;
    void* rings[JOBS];
    int nr = 0;
    uintptr_t f = spin_lock_irq(&g_lock);
    if (!which) {
        /* the service stopped: what no process has yet fails; those there are
         * finish what they have, or go now if they have nothing */
        g_open = 0;
        for (int i = 0; i < CLIENTS; i++) {
            if (g_cl[i].st == C_OPEN) {
                int busy = 0;
                for (int k = 0; k < JOBS && !busy; k++) busy = g_job[k].client == i && (g_job[k].st == J_ASKED || g_job[k].st == J_GIVEN);
                if (!busy) g_cl[i].gone = 1;
            }
            if (g_cl[i].st != C_WANTED && g_cl[i].st != C_TOLD) continue;
            lose(i, 1);
            left = empty(&g_cl[i], left);
            g_cl[i].st = C_FREE;
        }
    } else {
        client_t* c = &g_cl[which - 1];
        lose(which - 1, 0);
        for (int i = 0; i < JOBS; i++) {             /* (a write it ended in) */
            job_t* j = &g_job[i];
            if (j->client != which - 1 || !j->writing) continue;
            j->writing = 0;
            if (j->st == J_ENDED) { rings[nr++] = j->ring; j->ring = NULL; j->st = J_FREE; }
        }
        if (c->reading) { c->reading->next = left; left = c->reading; c->reading = NULL; }
        /* requests that came as it ended: for another process */
        msg_t *keep = NULL, *last = NULL;
        for (msg_t* m; (m = unqueue(c)) != NULL;) {
            int again = asks(m) && !m->at && !c->gone && g_open;
            m->next = again ? NULL : left;
            if (!again) left = m;
            else { if (last) last->next = m; else keep = m; last = m; }
        }
        c->first = keep;
        c->last = last;
        c->st = keep ? C_WANTED : C_FREE;
        if (!keep) lose(which - 1, 1);
    }
    spin_unlock_irq(&g_lock, f);
    msgs_free(left);
    while (nr) kfree(rings[--nr]);
    kfile_changed();
}

int fetchdev_news(int which) {
    if (which) return g_cl[which - 1].first != NULL || g_cl[which - 1].gone;
    for (int i = 0; i < CLIENTS; i++)
        if (g_cl[i].st == C_WANTED || (g_cl[i].st == C_TOLD && timer_ms() - g_cl[i].told > 10000)) return 1;
    return 0;
}

long fetchdev_read(int which, void* out, uint32_t cap) {
    if (!which) {
        char w[16];
        int n = 0;
        uintptr_t f = spin_lock_irq(&g_lock);
        for (int i = 0; i < CLIENTS && !n; i++) {
            client_t* c = &g_cl[i];
            if (c->st != C_WANTED && !(c->st == C_TOLD && timer_ms() - c->told > 10000)) continue;   /* (told, and no process came: again) */
            if (c->gone) { c->st = C_FREE; continue; }                                               /* (gone: nothing in it) */
            c->st = C_TOLD;
            c->told = timer_ms();
            n = ksnprintf(w, sizeof(w), "%u\n", c->key);
        }
        spin_unlock_irq(&g_lock, f);
        if (!n) return -11;
        if ((uint32_t)n > cap) n = (int)cap;
        memcpy(out, w, (size_t)n);
        return n;
    }
    client_t* c = &g_cl[which - 1];
    uintptr_t f = spin_lock_irq(&g_lock);
    int gone = c->gone, busy = c->reading != NULL;
    msg_t* m = busy ? NULL : unqueue(c);
    if (m) {
        fetch_frame_t* h = (fetch_frame_t*)m->d;
        if (!m->at && asks(m))
            for (int i = 0; i < JOBS; i++) if (g_job[i].st == J_ASKED && g_job[i].id == h->id) g_job[i].st = J_GIVEN;
        c->reading = m;
    }
    spin_unlock_irq(&g_lock, f);
    if (!m) return gone && !busy ? 0 : -11;
    uint32_t n = m->len - m->at < cap ? m->len - m->at : cap;
    memcpy(out, m->d + m->at, n);
    f = spin_lock_irq(&g_lock);
    m->at += n;
    c->reading = NULL;
    if (m->at < m->len && !c->gone) {                /* the rest of it: first again */
        m->next = c->first;
        c->first = m;
        if (!c->last) c->last = m;
        m = NULL;
    }
    spin_unlock_irq(&g_lock, f);
    kfree(m);
    return n;
}

long fetchdev_write(int which, const void* p, uint32_t len) {
    fetch_frame_t h;
    if (!which || len < sizeof(h)) return -22;
    memcpy(&h, p, sizeof(h));
    if (h.len != len - sizeof(h) || h.len > FETCH_PIECE) return -22;
    job_t* j = NULL;
    uintptr_t f = spin_lock_irq(&g_lock);
    for (int i = 0; i < JOBS && !j; i++) if (g_job[i].st == J_GIVEN && g_job[i].id == h.id && g_job[i].client == which - 1) j = &g_job[i];
    int full = j && (j->writing || j->head - j->tail + len > RING);
    if (j && !full) j->writing = 1;
    spin_unlock_irq(&g_lock, f);
    if (!j) return -125;
    if (full) return -11;
    uint32_t o = j->head % RING, k = RING - o < len ? RING - o : len;
    /* (its own header, not the program's: that memory could have changed since) */
    uint8_t* r = j->ring;
    memcpy(r + o, p, k);
    memcpy(r, (const uint8_t*)p + k, len - k);
    for (uint32_t i = 0; i < sizeof(h); i++) r[(o + i) % RING] = ((const uint8_t*)&h)[i];
    f = spin_lock_irq(&g_lock);
    j->writing = 0;
    int ended = j->st == J_ENDED;
    if (ended) { j->ring = NULL; j->st = J_FREE; }
    else {
        __sync_synchronize();
        j->head += len;
        j->seq++;
        task_wake(j->task);
    }
    spin_unlock_irq(&g_lock, f);
    if (ended) kfree(r);
    return ended ? -125 : (long)len;
}
#endif
