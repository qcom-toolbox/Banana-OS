/* SPDX-License-Identifier: GPL-3.0-or-later */
/* fetchd: the web requests of the system's API (http_get, http_fetch,
 * http_save: banana_api.h) and of the browser's tabs, and the questions to
 * DNS servers of its resolve (names.c), a service of init's
 * (apps/init/fetchd.svc). The kernel passes them on in /dev/fetch
 * (net/fetchdev.h); HTTP and TLS are net/http.c and net/tls.c, the sources
 * the 32-bit kernel has in it.
 *
 * The service only starts processes: one for each app with requests, without
 * rights, whose descriptor 0 is that app's /dev/fetch/K. What a server sends
 * is read there; the process ends when its app does, or is idle for a while. */
#include <confine.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "fetchdev.h"
#include "tls.h"
#include "selftest.h"

#define NOBODY  65534
#define SELF    "/apps/fetchd/app-x86_64"
#define IDLE_MS 20000                    /* (http.c keeps a connection 15 s) */

/* ── an app's process ── */

typedef struct job {
    struct job*  next;
    uint32_t     id;
    volatile int stop;                   /* nobody waits for it any more (kport/knet.c looks at it too) */
    fetch_req_t  q;
    char        *method, *url, *agent, *type, *headers, *body;
    int          answered, yes;
    char*        text;                   /* the answer's */
    pthread_cond_t cv;
    uint8_t*     out;                    /* a frame */
} job_t;

void knet_stop_at(volatile int* flag);

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static job_t*          g_jobs;

/* a frame: head's bytes, then p's */
static int send_frame(job_t* j, uint32_t kind, const void* head, uint32_t hn, const void* p, uint32_t n) {
    if (hn > FETCH_PIECE) return -1;
    if (n > FETCH_PIECE - hn) n = FETCH_PIECE - hn;
    fetch_frame_t f = { kind, j->id, hn + n };
    memcpy(j->out, &f, sizeof(f));
    if (hn) memcpy(j->out + sizeof(f), head, hn);
    if (n) memcpy(j->out + sizeof(f) + hn, p, n);
    size_t all = sizeof(f) + hn + n;
    for (;;) {
        if (j->stop) return -1;
        ssize_t w = write(0, j->out, all);
        if (w == (ssize_t)all) return 0;
        if (w < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        j->stop = 1;
        return -1;
    }
}

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* the caller asked: 1 yes. *text: its words, good until the next question */
static int ask(job_t* j, char what, const void* p, uint32_t n, char** text) {
    pthread_mutex_lock(&g_lock);
    j->answered = 0;
    pthread_mutex_unlock(&g_lock);
    if (send_frame(j, FETCH_ASK, &what, 1, p, n)) return 0;
    long long t0 = now_ms();
    pthread_mutex_lock(&g_lock);
    while (!j->answered && !j->stop && now_ms() - t0 < 30000) {      /* (the clock may be set meanwhile: a second at a time) */
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec++;
        pthread_cond_timedwait(&j->cv, &g_lock, &until);
    }
    int yes = j->answered && j->yes;
    if (text) *text = yes ? j->text : NULL;
    pthread_mutex_unlock(&g_lock);
    return yes;
}

static const char* headers_for(void* c, const char* url) {
    char* t = NULL;
    ask(c, FETCH_ASK_HEADERS, url, (uint32_t)strlen(url), &t);
    return t;
}
static int allow_url(void* c, const char* url) { return ask(c, FETCH_ASK_URL, url, (uint32_t)strlen(url), NULL); }
static int allow_address(void* c, const char* host, uint16_t port, int family, const void* address) {
    fetch_addr_t a;
    memset(&a, 0, sizeof(a));
    a.family = family;
    a.port = port;
    memcpy(a.addr, address, family == 6 ? 16 : 4);
    snprintf(a.host, sizeof(a.host), "%s", host);
    return ask(c, FETCH_ASK_ADDRESS, &a, sizeof(a), NULL);
}
static void on_headers(void* c, const http_response_t* r, const char* raw) { send_frame(c, FETCH_HEAD, r, sizeof(*r), raw, (uint32_t)strlen(raw)); }
static void on_info(void* c, const char* m) { send_frame(c, FETCH_INFO, NULL, 0, m, (uint32_t)strlen(m)); }
static void on_request(void* c, const char* m) { send_frame(c, FETCH_SENT, NULL, 0, m, (uint32_t)strlen(m)); }
static int on_body(void* c, const uint8_t* d, uint32_t n) {
    for (uint32_t k; n; n -= k, d += k) {
        k = n < FETCH_PIECE ? n : FETCH_PIECE;
        if (send_frame(c, FETCH_DATA, NULL, 0, d, k)) return -1;
    }
    return 0;
}

static void job_free(job_t* j) {
    if (!j) return;
    free(j->body);
    free(j->text);
    free(j->out);
    pthread_cond_destroy(&j->cv);
    free(j);
}

static void job_over(job_t* j) {
    pthread_mutex_lock(&g_lock);
    for (job_t** pp = &g_jobs; *pp; pp = &(*pp)->next) if (*pp == j) { *pp = j->next; break; }
    pthread_mutex_unlock(&g_lock);
    job_free(j);
}

static void done(job_t* j, int rc, const char* err, const http_response_t* r) {
    fetch_done_t* d = calloc(1, sizeof(*d));
    if (!d) _exit(1);                                    /* (the kernel tells who waits) */
    d->rc = rc;
    snprintf(d->err, sizeof(d->err), "%s", err);
    if (r) d->resp = *r;
    send_frame(j, FETCH_DONE, d, sizeof(*d), NULL, 0);
    free(d);
}

static void* work(void* p) {
    job_t* j = p;
    char err[200] = "";
    const fetch_req_t* q = &j->q;
    http_request_t rq;
    memset(&rq, 0, sizeof(rq));
    knet_stop_at(&j->stop);
    rq.method = q->method ? j->method : NULL;
    rq.follow_redirects = q->follow;
    rq.max_redirects = q->max_redirects;
    rq.timeout_ms = q->timeout_ms;
    rq.user_agent = q->agent ? j->agent : NULL;
    if (q->has & FETCH_HAS_BODY) { rq.body = j->body + (j->q.method + j->q.url + j->q.agent + j->q.type + j->q.headers); rq.body_len = q->body_len; }
    rq.content_type = q->type ? j->type : NULL;
    rq.extra_headers = q->headers ? j->headers : NULL;
    rq.address_family = q->family;
    rq.tls_ciphers = q->ciphers;
    rq.restricted = q->restricted;
    rq.ctx = j;
    if (q->has & FETCH_HAS_HEADERS) rq.headers_for = headers_for;
    if (q->has & FETCH_HAS_URL) rq.allow_url = allow_url;
    if (q->has & FETCH_HAS_ADDRESS) rq.allow_address = allow_address;
    if (q->has & FETCH_HAS_INFO) rq.on_info = on_info;
    if (q->has & FETCH_HAS_SENT) rq.on_request = on_request;
    rq.on_headers = on_headers;
    rq.on_body = on_body;
    http_response_t* r = calloc(1, sizeof(*r));
    int rc = r ? http_fetch(j->url, &rq, r, err, sizeof(err)) : NET_ERR_NOMEM;
    done(j, rc, r ? err : "out of memory", r);
    free(r);
    job_over(j);
    return NULL;
}

/* a question to a DNS server */
static void* name_work(void* p) {
    job_t* j = p;
    dns_told_t o;
    knet_stop_at(&j->stop);
    dns_query((const dns_ask_t*)j->body, &o);
    send_frame(j, FETCH_NAMED, &o, sizeof(o), NULL, 0);
    job_over(j);
    return NULL;
}

/* n bytes of descriptor 0; its end: the app's, and so this process' */
static void take(void* p, uint32_t n) {
    char* c = p;
    while (n) {
        ssize_t k = read(0, c, n);
        if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (k <= 0) _exit(0);
        c += k;
        n -= (uint32_t)k;
    }
}

static void begin(uint32_t kind, uint32_t id, uint32_t len) {
    static pthread_attr_t at;
    static int ready;
    pthread_t t;
    fetch_req_t q;
    int name = kind == FETCH_NAME;
    if (!ready) {
        ready = 1;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 256u << 10);
    }
    memset(&q, 0, sizeof(q));
    if (name ? len != sizeof(dns_ask_t) : len < sizeof(q)) _exit(1);
    if (!name) {
        take(&q, sizeof(q));
        len -= (uint32_t)sizeof(q);
    }
    job_t* j = calloc(1, sizeof(*j));
    if (!j) _exit(1);
    j->id = id;
    j->q = q;
    j->body = malloc((size_t)len + 1);                   /* (the strings, then the body) */
    j->out = malloc(sizeof(fetch_frame_t) + FETCH_PIECE);
    if (!j->body || !j->out || (!name && ((uint64_t)q.method + q.url + q.agent + q.type + q.headers + q.body_len != len || !q.url))) _exit(1);
    take(j->body, len);
    j->body[len] = 0;
    if (name) ((dns_ask_t*)j->body)->name[sizeof(((dns_ask_t*)0)->name) - 1] = 0;
    j->method = j->body;
    j->url = j->method + q.method;
    j->agent = j->url + q.url;
    j->type = j->agent + q.agent;
    j->headers = j->type + q.type;
    pthread_cond_init(&j->cv, NULL);
    pthread_mutex_lock(&g_lock);
    j->next = g_jobs;
    g_jobs = j;
    pthread_mutex_unlock(&g_lock);
    if (pthread_create(&t, &at, name ? name_work : work, j) == 0) return;
    dns_told_t o = { NET_ERR_NOMEM, 0, 0, { 0 } };
    if (name) send_frame(j, FETCH_NAMED, &o, sizeof(o), NULL, 0);
    else done(j, NET_ERR_NOMEM, "out of memory", NULL);
    job_over(j);
}

static void told(uint32_t kind, uint32_t id, uint32_t len) {
    char* b = malloc((size_t)len + 1);
    if (!b) _exit(1);
    take(b, len);
    b[len] = 0;
    pthread_mutex_lock(&g_lock);
    for (job_t* j = g_jobs; j; j = j->next) {
        if (j->id != id) continue;
        if (kind == FETCH_CANCEL) j->stop = 1;
        else if (kind == FETCH_ANSWER && len) {
            free(j->text);
            j->yes = b[0] != 0;
            memmove(b, b + 1, len);                      /* (with its 0) */
            j->text = b;
            b = NULL;
            j->answered = 1;
        }
        pthread_cond_signal(&j->cv);
        break;
    }
    pthread_mutex_unlock(&g_lock);
    free(b);
}

static int client(void) {
    signal(SIGPIPE, SIG_IGN);
    if (geteuid() == 0) { fprintf(stderr, "fetchd: a client's process is not root's\n"); return 1; }
    tls_own_roots();
    /* what servers answer is read from here on, with the network and no file but the settings */
    static const char* const READS[] = { "r/etc", NULL };
    if (confine(CONFINE_NET, READS) != 0 && errno != ENOSYS) return 1;
    for (;;) {
        struct pollfd p = { 0, POLLIN, 0 };
        int r = poll(&p, 1, IDLE_MS);
        if (r < 0 && errno != EINTR) return 1;
        if (r == 0) {
            pthread_mutex_lock(&g_lock);
            int busy = g_jobs != NULL;
            pthread_mutex_unlock(&g_lock);
            if (!busy) return 0;                         /* (a request that comes now: another process') */
        }
        if (r <= 0) continue;
        fetch_frame_t f;
        take(&f, sizeof(f));
        if (f.kind == FETCH_GET || f.kind == FETCH_NAME) begin(f.kind, f.id, f.len);
        else told(f.kind, f.id, f.len);
    }
}

/* ── the service ── */

static void start(const char* key) {
    char path[40];
    snprintf(path, sizeof(path), "/dev/fetch/%s", key);
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(path, O_RDWR), nul = open("/dev/null", O_RDWR);
        if (fd < 0 || nul < 0) _exit(1);
        if (fd != 0) dup2(fd, 0);
        dup2(nul, 1);
        dup2(nul, 2);
        for (int i = 3; i < 64; i++) close(i);
        setsid();                                        /* (init ends the service's group with it: a download goes on) */
        if (chdir("/") != 0 || setgroups(0, NULL) || setgid(NOBODY) || setuid(NOBODY) || geteuid() == 0) _exit(1);
        char* const env[] = { "PATH=/bin", NULL };
        execle(SELF, "fetchd", "--client", (char*)NULL, env);
        _exit(127);
    }
    if (pid > 0) return;
    /* no room for it now: opened and closed, the kernel asks again */
    perror("fetchd: fork");
    int fd = open(path, O_RDWR | O_CLOEXEC);
    usleep(300000);
    if (fd >= 0) close(fd);
}

static void child_ended(int sig) { (void)sig; }           /* (poll comes back: waited for at once) */

static int g_failed;
static void report(const char* name, int ok) {
    printf(isatty(1) ? (ok ? "  \033[92mPASS\033[0m  %s\n" : "  \033[91mFAIL\033[0m  %s\n") : (ok ? "  PASS  %s\n" : "  FAIL  %s\n"), name);
    if (!ok) g_failed++;
}

/* the known answers of the ciphers and hashes above */
static int cryptotest(void) {
    long long t0 = now_ms();
    int ok = crypto_selftest(report);
    printf("%s (%lld ms)\n", ok ? "all crypto self-tests passed" : "SOME CRYPTO SELF-TESTS FAILED", now_ms() - t0);
    return !ok;
}

int main(int argc, char** argv) {
    const char* me = argc && strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argc ? argv[0] : "";
    if (!strcmp(me, "cryptotest")) return cryptotest();
    if (argc == 2 && !strcmp(argv[1], "--client")) return client();
    signal(SIGPIPE, SIG_IGN);
    struct sigaction ended = { .sa_handler = child_ended };
    sigaction(SIGCHLD, &ended, NULL);
    umask(022);
    int dev = open("/dev/fetch", O_RDWR | O_CLOEXEC);
    if (dev < 0) {
        fprintf(stderr, "fetchd: /dev/fetch: %s\n", errno == EBUSY ? "another one has it" : errno == EACCES ? "only root (service fetchd start)" : strerror(errno));
        return 1;
    }
    int fd = open("/run/fetchd.pid", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { dprintf(fd, "%d\n", (int)getpid()); close(fd); }
    for (;;) {
        char b[32];
        struct pollfd p = { dev, POLLIN, 0 };
        int st;
        while (waitpid(-1, &st, WNOHANG) > 0) { }
        if (poll(&p, 1, 5000) <= 0) continue;            /* (a child that ended just before: at most this late) */
        ssize_t n = read(dev, b, sizeof(b) - 1);
        if (n <= 0) continue;
        b[n] = 0;
        b[strcspn(b, "\n")] = 0;
        start(b);
    }
}
