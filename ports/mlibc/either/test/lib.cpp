/* SPDX-License-Identifier: BSD-2-Clause */
/* A library for either C library (../README.md) that uses what differs
 * between the two: the pthread types, semaphores, jmp_buf, errno, thread
 * variables, C++'s runtime. main.c, built with the SDK's library and with
 * mlibc, loads this same file and runs either_test(). Everything a C library
 * function fills stands between two guards, so one that writes more than the
 * type has room for is seen. */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <atomic>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>

#define GUARD 0x5AFE5AFE5AFE5AFEull
template <typename T> struct guarded {
    unsigned long long before = GUARD;
    T v;
    unsigned long long after = GUARD;
    guarded() { memset((void*)&v, 0xA5, sizeof(v)); }     /* (not zero: an init that leaves a field out shows) */
    bool whole() const { return before == GUARD && after == GUARD; }
};

static int passed, failed;
static void check(bool ok, const char* what) {
    if (ok) passed++;
    else { failed++; printf("either: FAILED: %s\n", what); }
}

/* ── mutexes, conditions, barriers... ── */
enum { THREADS = 4, ROUNDS = 50000 };
static pthread_mutex_t s_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cond = PTHREAD_COND_INITIALIZER;
static pthread_rwlock_t s_rwlock = PTHREAD_RWLOCK_INITIALIZER;
static pthread_once_t s_once = PTHREAD_ONCE_INIT;
static std::mutex s_std;
static std::recursive_mutex s_recursive;
static __thread int t_own;
static __thread char t_big[3000];
static int s_onces;
static std::atomic<int> s_made{0};

struct shared {
    guarded<pthread_mutex_t> plain, recursive, checked;
    guarded<pthread_barrier_t> barrier;
    guarded<pthread_rwlock_t> rwlock;
    guarded<pthread_cond_t> cond;
    guarded<sem_t> sem;
    pthread_key_t key;
    long n[6];
    int turn, serial, bad;
};
static shared* g;

struct made_once { made_once() { usleep(20000); s_made++; } int v = 7; };
static int once_value() { static made_once m; return m.v; }     /* (__cxa_guard) */

static void* worker(void* arg) {
    int me = (int)(long)arg;
    pthread_once(&s_once, [] { s_onces++; });
    t_own = me + 100;
    memset(t_big, me, sizeof(t_big));
    pthread_setspecific(g->key, (void*)(long)(me + 1));
    if (once_value() != 7) __sync_fetch_and_add(&g->bad, 1);
    if (pthread_barrier_wait(&g->barrier.v) == PTHREAD_BARRIER_SERIAL_THREAD) __sync_fetch_and_add(&g->serial, 1);
    for (int i = 0; i < ROUNDS; i++) {
        pthread_mutex_lock(&s_mutex); g->n[0]++; pthread_mutex_unlock(&s_mutex);
        pthread_mutex_lock(&g->plain.v); g->n[1]++; pthread_mutex_unlock(&g->plain.v);
        pthread_mutex_lock(&g->recursive.v); pthread_mutex_lock(&g->recursive.v);
        g->n[2]++;
        pthread_mutex_unlock(&g->recursive.v); pthread_mutex_unlock(&g->recursive.v);
        s_recursive.lock(); s_recursive.lock();
        g->n[3]++;
        s_recursive.unlock(); s_recursive.unlock();
        if (i % 16 == 0) {
            pthread_rwlock_wrlock(&g->rwlock.v); g->n[4]++; pthread_rwlock_unlock(&g->rwlock.v);
            pthread_rwlock_rdlock(&s_rwlock); pthread_rwlock_unlock(&s_rwlock);
        }
        std::lock_guard<std::mutex> l(s_std);
        g->n[5]++;
    }
    /* each in its turn */
    for (int i = 0; i < 200; i++) {
        pthread_mutex_lock(&g->plain.v);
        while (g->turn % THREADS != me) pthread_cond_wait(&g->cond.v, &g->plain.v);
        g->turn++;
        pthread_cond_broadcast(&g->cond.v);
        pthread_mutex_unlock(&g->plain.v);
    }
    for (size_t i = 0; i < sizeof(t_big); i++) if (t_big[i] != me) { __sync_fetch_and_add(&g->bad, 1); break; }
    if (t_own != me + 100 || pthread_getspecific(g->key) != (void*)(long)(me + 1)) __sync_fetch_and_add(&g->bad, 1);
    sem_post(&g->sem.v);
    return (void*)(long)(me * 3);
}

static void threads() {
    static shared s;
    g = &s;
    guarded<pthread_mutexattr_t> ma;
    guarded<pthread_condattr_t> ca;
    guarded<pthread_attr_t> at;
    check(!pthread_mutexattr_init(&ma.v) && !pthread_mutexattr_settype(&ma.v, PTHREAD_MUTEX_RECURSIVE), "mutexattr");
    check(!pthread_mutex_init(&s.recursive.v, &ma.v) && !pthread_mutex_init(&s.plain.v, NULL), "mutex_init");
    pthread_mutexattr_settype(&ma.v, PTHREAD_MUTEX_ERRORCHECK);
    check(!pthread_mutex_init(&s.checked.v, &ma.v), "mutex_init, errorcheck");
    pthread_mutexattr_destroy(&ma.v);
    check(!pthread_mutex_lock(&s.checked.v) && pthread_mutex_lock(&s.checked.v) == EDEADLK && !pthread_mutex_unlock(&s.checked.v),
          "an errorcheck mutex locked twice");
    check(!pthread_condattr_init(&ca.v) && !pthread_condattr_setclock(&ca.v, CLOCK_MONOTONIC) && !pthread_cond_init(&s.cond.v, &ca.v), "cond_init");
    pthread_condattr_destroy(&ca.v);
    check(!pthread_barrier_init(&s.barrier.v, NULL, THREADS) && !pthread_rwlock_init(&s.rwlock.v, NULL) && !sem_init(&s.sem.v, 0, 0) &&
          !pthread_key_create(&s.key, NULL), "barrier, rwlock, semaphore, key");
    size_t stack = 0;
    int detached = -1;
    check(!pthread_attr_init(&at.v) && !pthread_attr_setstacksize(&at.v, 512 * 1024) && !pthread_attr_setdetachstate(&at.v, PTHREAD_CREATE_JOINABLE) &&
          !pthread_attr_getstacksize(&at.v, &stack) && stack == 512 * 1024 &&
          !pthread_attr_getdetachstate(&at.v, &detached) && detached == PTHREAD_CREATE_JOINABLE, "attr");

    pthread_t t[THREADS];
    int made = 0;
    for (long i = 0; i < THREADS; i++) made += !pthread_create(&t[i], i % 2 ? NULL : &at.v, worker, (void*)i);
    pthread_attr_destroy(&at.v);
    check(made == THREADS, "pthread_create");
    long sum = 0;
    for (int i = 0; i < made; i++) { void* r = NULL; pthread_join(t[i], &r); sum += (long)r; }
    check(sum == 3 * (THREADS - 1) * THREADS / 2, "what the threads return");
    static const char* const names[] = { "a static mutex", "a mutex", "a recursive mutex", "std::recursive_mutex", "a rwlock", "std::mutex" };
    for (int i = 0; i < 6; i++) check(s.n[i] == (i == 4 ? THREADS * (ROUNDS / 16 + (ROUNDS % 16 != 0)) : (long)THREADS * ROUNDS), names[i]);
    check(s.turn == THREADS * 200, "a condition, in turns");
    check(s.serial == 1 && s_onces == 1 && s_made == 1, "one serial thread, one pthread_once, one C++ static");
    check(!s.bad, "thread variables, keys");
    int posts = 0;
    while (!sem_trywait(&s.sem.v)) posts++;
    check(posts == THREADS && errno == EAGAIN, "the semaphore's count, errno");

    /* a wait that nobody ends, on the condition's clock and on the static one's */
    timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    b = a;
    b.tv_nsec += 50000000;
    if (b.tv_nsec >= 1000000000) { b.tv_nsec -= 1000000000; b.tv_sec++; }
    pthread_mutex_lock(&s.plain.v);
    int r = pthread_cond_timedwait(&s.cond.v, &s.plain.v, &b);
    pthread_mutex_unlock(&s.plain.v);
    clock_gettime(CLOCK_MONOTONIC, &b);
    long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    check(r == ETIMEDOUT && ms >= 49 && ms < 2000, "cond_timedwait, CLOCK_MONOTONIC");
    clock_gettime(CLOCK_REALTIME, &b);
    pthread_mutex_lock(&s_mutex);
    check(pthread_cond_timedwait(&s_cond, &s_mutex, &b) == ETIMEDOUT, "cond_timedwait, a static condition");
    pthread_mutex_unlock(&s_mutex);

    pthread_mutex_destroy(&s.plain.v); pthread_mutex_destroy(&s.recursive.v); pthread_mutex_destroy(&s.checked.v);
    pthread_cond_destroy(&s.cond.v); pthread_barrier_destroy(&s.barrier.v); pthread_rwlock_destroy(&s.rwlock.v); sem_destroy(&s.sem.v);
    pthread_key_delete(s.key);
    check(s.plain.whole() && s.recursive.whole() && s.checked.whole() && s.barrier.whole() && s.rwlock.whole() && s.cond.whole() && s.sem.whole() &&
          ma.whole() && ca.whole() && at.whole(), "the types have room for what the C library writes");
}

/* ── setjmp, sigsetjmp ── */
static guarded<jmp_buf> s_jmp;
static guarded<sigjmp_buf> s_sigjmp;
__attribute__((noinline)) static void deep(int n) {
    volatile char pad[200];
    pad[n] = (char)n;
    if (n) deep(n - 1);
    else if (pad[0] == 0) longjmp(s_jmp.v, 42);
    pad[0]++;
}
static void on_usr1(int) { siglongjmp(s_sigjmp.v, 7); }

static void jumps() {
    volatile int jumped = 0;
    int r = setjmp(s_jmp.v);
    if (!r) deep(20);
    jumped = r;
    check(jumped == 42 && s_jmp.whole(), "setjmp, longjmp");

    struct sigaction sa, old;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_usr1;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, &old);
    volatile int times = 0;
    for (volatile int i = 0; i < 3; i++) {           /* (the mask comes back, or the second signal would never arrive) */
        if ((r = sigsetjmp(s_sigjmp.v, 1)) == 0) {
            raise(SIGUSR1);
            for (int k = 0; k < 100; k++) usleep(10000);
        } else if (r == 7) times = times + 1;
    }
    sigaction(SIGUSR1, &old, NULL);
    sigset_t now;
    pthread_sigmask(SIG_SETMASK, NULL, &now);
    check(times == 3 && !sigismember(&now, SIGUSR1) && s_sigjmp.whole(), "sigsetjmp, siglongjmp out of a handler, three times");
}

/* ── the C library's other corners, C++ ── */
static void rest() {
    char buf[80];
    errno = 0;
    struct stat st;
    check(stat("/no/such/file", &st) == -1 && errno == ENOENT, "errno");
    check(!strcmp(strerror_r(ENOENT, buf, sizeof(buf)), strerror(ENOENT)), "strerror_r");
    check(stat("/", &st) == 0 && S_ISDIR(st.st_mode), "stat");
    volatile double zero = 0;
    check(isnan(zero / zero) && isinf(1 / zero) && isfinite(1.5) && fpclassify(5e-324 + zero) == FP_SUBNORMAL, "isnan, isinf, fpclassify");
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(3, &set);
    CPU_SET(70, &set);
    CPU_SET(5000, &set);
    check(CPU_COUNT(&set) == 2 && CPU_ISSET(70, &set) && !CPU_ISSET(4, &set) && !CPU_ISSET(5000, &set), "CPU_SET, CPU_COUNT");
    check(!sched_getaffinity(0, sizeof(set), &set) && CPU_COUNT(&set) >= 1, "sched_getaffinity");
    std::map<std::string, int> m;
    std::unordered_map<int, std::string> u;
    std::ostringstream o;
    for (int i = 0; i < 100; i++) { m["k" + std::to_string(i)] = i; u[i * 7] = "v"; }
    o << m["k42"] << ' ' << 1.5 << ' ' << std::hex << 255 << ' ' << u.size();
    check(o.str() == "42 1.5 ff 64", "C++: map, string, ostringstream");
    std::istringstream in("12 3.25 word");
    int i = 0; double d = 0; std::string w;
    in >> i >> d >> w;
    check(i == 12 && d == 3.25 && w == "word" && (int)in.tellg() == -1, "C++: istringstream");
}

extern "C" __attribute__((visibility("default"))) int either_test(const char* who) {
    threads();
    jumps();
    rest();
    printf("either (%s): %d passed, %d failed\n", who, passed, failed);
    return failed;
}
