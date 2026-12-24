/* SPDX-License-Identifier: GPL-3.0-or-later */
/* webhost: what web/browser.c, webview.c, media.c and remote_page.c call of
 * the kernel (its tasks, memory, restricted processes, sound, log), here
 * over threads and /dev/webhost/UID (kernel/webdev.h). */
#include <banana.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "host.h"
#include "app.h"
#include "audio.h"
#include "fs.h"
#include "kheap.h"
#include "kstring.h"
#include "rtc.h"
#include "serial.h"
#include "task.h"
#include "timer.h"
#include "../../web/browser.h"
#include "../../web/webhost.h"
#include "../../web/webview.h"

/* ── one thread at a time ── */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_news;
static _Thread_local int t_held;

void host_lock(void) { pthread_mutex_lock(&g_lock); t_held = 1; }
void host_unlock(void) { views_say(); t_held = 0; pthread_mutex_unlock(&g_lock); }
void host_news(void) { pthread_cond_broadcast(&g_news); }

static void cache_trim(uint32_t now);
void task_sleep_ms(uint32_t ms) {
    cache_trim(timer_ms());
    if (ms < 5) {
        struct timespec t = { 0, (long)ms * 1000000 };
        host_unlock();
        nanosleep(&t, NULL);
        host_lock();
        return;
    }
    struct timespec until;                               /* (or until there is something new) */
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += ms / 1000;
    until.tv_nsec += (long)(ms % 1000) * 1000000;
    if (until.tv_nsec >= 1000000000) { until.tv_nsec -= 1000000000; until.tv_sec++; }
    views_say();
    t_held = 0;
    pthread_cond_timedwait(&g_news, &g_lock, &until);
    t_held = 1;
}
void task_maybe_yield(void) { host_unlock(); sched_yield(); host_lock(); }
int task_current_pid(void) {
    static int last;
    static _Thread_local int me;
    if (!me) me = __sync_add_and_fetch(&last, 1);
    return me;
}

static void* thread(void* entry) {
    host_lock();
    ((void (*)(void))entry)();
    host_unlock();
    return NULL;
}
int task_create_stack(const char* name, void (*entry)(void), uint32_t stack) {
    pthread_attr_t at;
    pthread_t t;
    (void)name;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, stack < 65536 ? 65536 : stack);
    return pthread_create(&t, &at, thread, (void*)entry) ? -1 : 1;
}

/* a thread's way back after a crash (kernel/task.h, kernel/appcall64.asm) */
__asm__(".text\n.globl kjmp_set\nkjmp_set:\n"
        "mov %rbx,(%rdi)\nmov %rbp,8(%rdi)\nmov %r12,16(%rdi)\nmov %r13,24(%rdi)\nmov %r14,32(%rdi)\nmov %r15,40(%rdi)\n"
        "lea 8(%rsp),%rdx\nmov %rdx,48(%rdi)\nmov (%rsp),%rdx\nmov %rdx,56(%rdi)\nxor %eax,%eax\nret\n"
        ".globl kjmp_jump\nkjmp_jump:\n"
        "mov %esi,%eax\nmov (%rdi),%rbx\nmov 8(%rdi),%rbp\nmov 16(%rdi),%r12\nmov 24(%rdi),%r13\nmov 32(%rdi),%r14\nmov 40(%rdi),%r15\n"
        "mov 48(%rdi),%rsp\njmp *56(%rdi)\n");
static _Thread_local kjmp_buf_t* t_recover;
static _Thread_local char t_crash[96];
void task_set_recover(kjmp_buf_t* b) { t_recover = b; }
const char* task_crash_msg(void) { return t_crash; }

static void crashed(int sig, siginfo_t* si, void* uc) {
    (void)uc;
    kjmp_buf_t* b = t_recover;
    if (!b || !t_held) { signal(sig, SIG_DFL); return; }  /* (again, and then this process ends) */
    t_recover = NULL;
    snprintf(t_crash, sizeof(t_crash), "%s at %p", sig == SIGILL ? "invalid opcode" : sig == SIGFPE ? "divide error" : "bad memory access", si->si_addr);
    klog("webhost: crashed - %s - recovered\n", t_crash);
    kjmp_jump(b, 1);
}

/* ── memory: big blocks are memory files, which the kernel and the workers
 * use where they are (WD_WORK, WD_PICTURE) ── */

#define BIG     WD_PLAIN
#define BLOCKS  512
#define CACHED  4                                        /* blocks kept for the next one: a page's picture, a video's */
typedef struct { uint8_t* p; size_t size; int used; uint32_t freed; } block_t;
static block_t g_block[BLOCKS];
static pthread_mutex_t g_block_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_ncached;

static void* big_alloc(size_t n) {
    size_t size = (n + 4095) & ~(size_t)4095;
    void* p = NULL;
    pthread_mutex_lock(&g_block_lock);
    for (int i = 0; i < BLOCKS && g_ncached; i++) {
        block_t* b = &g_block[i];
        if (!b->p || b->used || b->size < size || b->size / 2 > size) continue;
        b->used = 1;
        g_ncached--;
        pthread_mutex_unlock(&g_block_lock);
        return b->p;
    }
    int fd = memfd_create("webhost", MFD_CLOEXEC);
    if (fd >= 0 && ftruncate(fd, (off_t)size) == 0) p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (fd >= 0) close(fd);
    if (p == MAP_FAILED) p = NULL;
    for (int i = 0; p && i < BLOCKS; i++)
        if (!g_block[i].p) { g_block[i] = (block_t){ p, size, 1, 0 }; pthread_mutex_unlock(&g_block_lock); return p; }
    if (p) munmap(p, size);
    pthread_mutex_unlock(&g_block_lock);
    return NULL;
}
/* the block at p, with the lock held; NULL: malloc's */
static block_t* big_find(const void* p) {
    if ((uintptr_t)p & 4095) return NULL;
    for (int i = 0; i < BLOCKS; i++) if (g_block[i].p == p) return &g_block[i];
    return NULL;
}
static void cache_trim(uint32_t now) {
    if (!g_ncached) return;
    pthread_mutex_lock(&g_block_lock);
    for (int i = 0; i < BLOCKS; i++) {
        block_t* b = &g_block[i];
        if (!b->p || b->used || now - b->freed < 3000) continue;
        munmap(b->p, b->size);
        b->p = NULL;
        g_ncached--;
    }
    pthread_mutex_unlock(&g_block_lock);
}

void* kmalloc(size_t n) { return n > BIG ? big_alloc(n) : malloc(n ? n : 1); }
void* kzalloc(size_t n) {
    if (n <= BIG) return calloc(1, n ? n : 1);
    void* p = big_alloc(n);
    if (p) memset(p, 0, n);
    return p;
}
void kfree(void* p) {
    if (!p) return;
    pthread_mutex_lock(&g_block_lock);
    block_t* b = big_find(p);
    if (b && b->size <= (32u << 20) && g_ncached < CACHED) {
        b->used = 0;
        b->freed = timer_ms();
        g_ncached++;
    } else if (b) {
        munmap(b->p, b->size);
        b->p = NULL;
    }
    pthread_mutex_unlock(&g_block_lock);
    if (!b) free(p);
}
void* krealloc(void* p, size_t n) {
    if (!p) return kmalloc(n);
    pthread_mutex_lock(&g_block_lock);
    block_t* b = big_find(p);
    size_t had = b ? b->size : 0;
    pthread_mutex_unlock(&g_block_lock);
    if (!b && n <= BIG) return realloc(p, n);
    if (b && n <= had && n > had / 2) return p;
    if (!b) {                                            /* (malloc's grows to n, and moves then) */
        void* m = realloc(p, n);
        if (!m) return NULL;
        p = m;
        had = n;
    }
    void* q = kmalloc(n);
    if (!q) return NULL;
    memcpy(q, p, had < n ? had : n);
    kfree(p);
    return q;
}
uint32_t kheap_total_bytes(void) { return 1u << 30; }        /* (a page's limit is its process', in the kernel) */

void webhost_wake(void) { host_news(); }
void* webhost_pixels(uint32_t bytes) { return big_alloc(bytes); }

/* ── the device ── */

int host_ioctl(unsigned long req, void* arg) { return ioctl(0, req, arg) < 0 ? -errno : 0; }

int webhost_work(wd_work_t* w) {
    host_unlock();
    int rc = host_ioctl(WD_WORK, w);
    host_lock();
    return rc;
}
int webhost_body(int worker, void* to, uint32_t len) {
    wd_body_t b = { worker, len, (uintptr_t)to };
    return host_ioctl(WD_BODY, &b);
}
int webhost_uses_libjs(void) {
    wd_engine_t e = { 0 };
    return host_ioctl(WD_ENGINE, &e) == 0 && e.libjs;
}

static int spawn(const char* path, char* err, int ecap) {
    static const struct { const char* path; int kind; } KIND[] = {
        { "/apps/webworker/app-x86_64", WD_LEGACY }, { "/apps/libjsworker/app-x86_64", WD_LIBJS },
        { "/apps/webmedia/app-x86_64", WD_MEDIA },   { "/apps/webgl/app-x86_64", WD_GPU }, { "/apps/libjsprobe/app-x86_64", WD_PROBE },
    };
    wd_start_t s;
    memset(&s, 0, sizeof(s));
    s.kind = -1;
    for (unsigned i = 0; i < sizeof(KIND) / sizeof(KIND[0]); i++) if (!strcmp(path, KIND[i].path)) s.kind = KIND[i].kind;
    host_unlock();
    int rc = host_ioctl(WD_START, &s);
    host_lock();
    s.err[sizeof(s.err) - 1] = 0;
    if (rc < 0 && ecap > 0) kstrlcpy(err, s.err[0] ? s.err : strerror(-rc), (size_t)ecap);
    return rc < 0 ? -1 : s.worker;
}
int app_spawn_web_worker(const char* path, char* err, int ecap) { return spawn(path, err, ecap); }
int app_spawn_gpu_worker(const char* path, char* err, int ecap) { return spawn(path, err, ecap); }
/* (the number the kernel gave says which one it is: another has another) */
uint32_t app_web_generation(int id) { (void)id; return 0; }
static int look(int id, wd_worker_t* s) {
    memset(s, 0, sizeof(*s));
    s->worker = id;
    return host_ioctl(WD_WORKER, s);
}
int app_web_alive(int id, uint32_t gen) { wd_worker_t s; (void)gen; return id >= 0 && look(id, &s) == 0 && s.alive; }
int app_web_stop_reason(int id, uint32_t gen) { wd_worker_t s; (void)gen; return look(id, &s) == 0 ? s.stop : 0; }
void app_web_end_note(int id, uint32_t gen, char* out, int cap) {
    wd_worker_t s;
    (void)gen;
    if (cap <= 0) return;
    out[0] = 0;
    if (look(id, &s) == 0) { s.note[sizeof(s.note) - 1] = 0; kstrlcpy(out, s.note, (size_t)cap); }
}
/* (ended when this returns: its memory is there for the next one) */
int app_web_kill(int id, uint32_t gen) {
    wd_stop_t s = { id, 2000 };
    (void)gen;
    if (id < 0) return -1;
    host_unlock();
    int rc = host_ioctl(WD_STOP, &s);
    host_lock();
    return rc;
}

/* ── the views ── */

view_t g_views[VIEWS];
view_t* view_local(int local) {
    for (int i = 0; i < VIEWS; i++) if (g_views[i].used && g_views[i].local == local) return &g_views[i];
    return NULL;
}
void webhost_picture(int view, const uint32_t* px, int w, int h) {
    view_t* v = view_local(view);
    wd_picture_t p = { v ? v->number : -1, w, h, 0, (uintptr_t)px };
    int rc = v ? host_ioctl(WD_PICTURE, &p) : 0;
    if (rc && rc != -ENOENT) klog("webhost: a view's picture: %s\n", strerror(-rc));
}
void views_say(void) {
    static wd_says_t said[VIEWS];
    for (int i = 0; i < VIEWS; i++) {
        const view_t* v = &g_views[i];
        if (!v->used) { said[i].view = -1; continue; }
        wd_says_t s;
        memset(&s, 0, sizeof(s));
        int tab = WH_IS_TAB(v->number), f = tab ? bview_poll(0, v->local) : webview_poll(0, v->local);
        s.view = v->number;
        s.seen = v->seen;
        s.level = f & WD_LEVEL;
        if (tab) bview_ctl(0, v->local, BANANA_WEBCTL_STATE, NULL, 0, &s.state, sizeof(s.state));
        if (!(f & ~WD_LEVEL) && !memcmp(&s, &said[i], sizeof(s))) continue;
        said[i] = s;
        s.news = f & ~WD_LEVEL;
        host_ioctl(WD_SAYS, &s);
    }
}
/* the note: '1' shown, '0' not, and the address */
void webhost_note(int view, const char* url, int shown) {
    view_t* v = view_local(view);
    if (!v || (v->note && (v->note[0] == '1') == !!shown && !strcmp(v->note + 1, url))) return;
    size_t n = strlen(url) + 2;
    char* s = malloc(n);
    if (!s || n > WH_NOTE) { free(s); return; }
    s[0] = shown ? '1' : '0';
    memcpy(s + 1, url, n - 1);
    free(v->note);
    v->note = s;
    wd_note_t o = { v->number, (uint32_t)n, (uintptr_t)s };
    host_ioctl(WD_NOTE, &o);
}

/* ── the rest ── */

int app_fs_cred(int id, fs_cred_t* out) {                 /* (every file is opened as the user this runs as) */
    (void)id;
    memset(out, 0, sizeof(*out));
    out->uid = getuid();
    out->gid = getgid();
    return 0;
}
void klog(const char* fmt, ...) {
    wd_log_t l;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(l.line, sizeof(l.line), fmt, ap);
    va_end(ap);
    size_t n = strlen(l.line);
    if (n && l.line[n - 1] == '\n') l.line[n - 1] = 0;
    host_ioctl(WD_LOG, &l);
}
int audio_play(const void* pcm, uint32_t bytes, int rate, int channels, int bits) {
    host_unlock();                                       /* (it waits while the queue is full) */
    int rc = __banana->audio_play(pcm, bytes, rate, channels, bits);
    host_lock();
    return rc;
}
int      audio_busy(void) { return __banana->audio_busy(); }
uint32_t audio_queued_ms(void) { return __banana->audio_queued_ms(); }
void     audio_stop(void) { __banana->audio_stop(); }
uint32_t rtc_now_utc(void) { time_t t = time(NULL); return t > 0 ? (uint32_t)t : 0; }
void rtc_split_time(uint32_t t, rtc_datetime_t* o) {
    time_t at = t;
    struct tm tm;
    gmtime_r(&at, &tm);
    memset(o, 0, sizeof(*o));
    o->year = (uint16_t)(tm.tm_year + 1900);
    o->month = (uint8_t)(tm.tm_mon + 1);
    o->day = (uint8_t)tm.tm_mday;
    o->hour = (uint8_t)tm.tm_hour;
    o->minute = (uint8_t)tm.tm_min;
    o->second = (uint8_t)tm.tm_sec;
}

void host_init(void) {
    static const int SIG[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE };
    pthread_condattr_t at;
    pthread_condattr_init(&at);
    pthread_condattr_setclock(&at, CLOCK_MONOTONIC);
    pthread_cond_init(&g_news, &at);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crashed;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;               /* (it does not return: nothing may stay blocked) */
    for (unsigned i = 0; i < sizeof(SIG) / sizeof(SIG[0]); i++) sigaction(SIG[i], &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}
