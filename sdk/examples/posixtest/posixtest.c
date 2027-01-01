/* SPDX-License-Identifier: BSD-2-Clause */
/* posixtest - checks the POSIX layer apps get from the SDK, for programs
 * ported from Linux (on the way to OpenJDK): one ok / FAIL line per check,
 * the exit code is how many failed. `selftest posix` runs it.
 *
 *   posixtest          every part (or the parts named: posixtest tty bash)
 *   posixtest mmap     mmap / munmap / mprotect
 *   posixtest threads  pthreads, __thread, semaphores, clocks
 *   posixtest sockets  TCP and UDP on the loopback, poll / select, names
 *   posixtest epoll    epoll, eventfd, pipes, socket pairs, dup2
 *   posixtest signals  handlers, faults as signals, masks, pthread_kill
 *   posixtest dlopen   shared libraries (libdemo, libdemo2 next to it)
 *   posixtest files    mkdir's errors (EEXIST, ENOENT, ENOTDIR), hard links, both times
 *   posixtest memory   posix_memalign with malloc / free, from several threads
 *   posixtest proc     fork, execve, waitpid, pipes between processes, posix_spawn
 *   posixtest tty      pseudo-terminals, termios, ^C / ^Z, job control, hangup, /dev
 *   posixtest bash     GNU bash (/bin/bash, 64-bit): scripts, pipelines, and interactive on a pty
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <semaphore.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <iconv.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <signal.h>
#include <setjmp.h>
#include <ucontext.h>
#include <dlfcn.h>
#include <link.h>
#include <sys/wait.h>
#include <spawn.h>
#include <pty.h>
#include <termios.h>
#include <banana.h>
#include <uchar.h>
#include <elf.h>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <linux/version.h>
#include <fenv.h>
#include <shadow.h>

static int g_ok, g_fail;

static void check(const char* what, int ok, const char* note) {
    printf("  %s  %s%s%s\n", ok ? "ok  " : "FAIL", what, note && note[0] ? " - " : "", note ? note : "");
    if (ok) g_ok++; else g_fail++;
}

/* ── mmap ─────────────────────────────────────────────────────────── */

static int all_zero(const char* p, size_t n) {
    for (size_t i = 0; i < n; i++) if (p[i]) return 0;
    return 1;
}

#define TOUCH (4u << 20)
static char* g_area;

/* each thread fills its own 4 MiB of a fresh mapping, page by page */
static int toucher(void* arg) {
    long k = (long)arg;
    unsigned* p = (unsigned*)(g_area + (size_t)k * TOUCH);
    for (size_t i = 0; i < TOUCH / 4; i += 1024) p[i] = (unsigned)(k * 1000003u + i);
    for (size_t i = 0; i < TOUCH / 4; i += 1024) if (p[i] != (unsigned)(k * 1000003u + i)) return 1;
    return 0;
}

static void t_mmap(void) {
    printf("mmap / munmap / mprotect\n");
    int big = sizeof(void*) == 8;
    size_t reserve = big ? (1ul << 30) : (16ul << 20);
    char note[96];
    char* r = mmap(NULL, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    snprintf(note, sizeof(note), "%lu MiB at %p", (unsigned long)(reserve >> 20), (void*)r);
    check("reserve addresses (PROT_NONE)", r != MAP_FAILED, note);
    if (r == MAP_FAILED) return;

    size_t use = 8u << 20;
    check("mprotect 8 MiB of it read / write", mprotect(r, use, PROT_READ | PROT_WRITE) == 0, "");
    check("its pages read as zeros", all_zero(r, use), "");
    for (size_t i = 0; i < use; i += 4096) *(unsigned*)(r + i) = (unsigned)i * 2654435761u;
    int same = 1;
    for (size_t i = 0; i < use; i += 4096) if (*(unsigned*)(r + i) != (unsigned)i * 2654435761u) same = 0;
    check("written and read back, every page", same, "");

    /* a hole punched and mapped again (MAP_FIXED): fresh zero pages */
    char* mid = r + (2u << 20);
    memset(mid, 0xAB, 1u << 20);
    check("munmap 1 MiB in the middle", munmap(mid, 1u << 20) == 0, "");
    char* again = mmap(mid, 1u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    check("MAP_FIXED maps it again, zeroed", again == mid && all_zero(mid, 1u << 20), "");
    check("the pages around it kept their data", *(unsigned*)(r + (1u << 20)) == (1u << 20) * 2654435761u &&
          *(unsigned*)(r + (3u << 20)) == (3u << 20) * 2654435761u, "");

    if (big) {
        /* the far end of the reservation: only what is touched gets memory */
        char* end = r + reserve - (1u << 20);
        int ok = mprotect(end, 1u << 20, PROT_READ | PROT_WRITE) == 0;
        if (ok) { end[(1u << 20) - 1] = 42; ok = end[(1u << 20) - 1] == 42; }
        check("the last page of 1 GiB, touched alone", ok, "");
    }

    /* system calls given mapped memory: a file written from it, read back into it */
    int fd = open("/tmp/posixtest.dat", O_CREAT | O_TRUNC | O_RDWR);
    int io = fd >= 0 && write(fd, r, 100000) == 100000 && lseek(fd, 0, SEEK_SET) == 0;
    char* back = r + (5u << 20);
    io = io && read(fd, back, 100000) == 100000 && memcmp(back, r, 100000) == 0;
    check("write() and read() with a mapped buffer", io, "");

    /* a file mapped: its bytes, then zeros past its end */
    char* fm = fd >= 0 ? mmap(NULL, 200000, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    check("mmap a file", fm != MAP_FAILED && memcmp(fm, r, 100000) == 0 && all_zero(fm + 100000, 100000), "");
    if (fm != MAP_FAILED) munmap(fm, 200000);
    if (fd >= 0) close(fd);
    unlink("/tmp/posixtest.dat");

    /* several threads faulting pages in at once (on every core) */
    int n = banana_cpus() < 2 ? 2 : banana_cpus() > 8 ? 8 : banana_cpus();
    g_area = mmap(NULL, (size_t)n * TOUCH, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int ids[8], bad = g_area == MAP_FAILED;
    for (int k = 0; k < n && !bad; k++) ids[k] = banana_thread(toucher, (void*)(long)k);
    for (int k = 0; k < n && !bad; k++) if (ids[k] < 0 || banana_join(ids[k]) != 0) bad = 1;
    snprintf(note, sizeof(note), "%d threads, %d MiB", n, n * (int)(TOUCH >> 20));
    check("threads touching new pages at once", !bad, note);
    if (g_area != MAP_FAILED) munmap(g_area, (size_t)n * TOUCH);

    check("munmap the whole reservation", munmap(r, reserve) == 0, "");
}

/* ── threads ──────────────────────────────────────────────────────── */

static long ms_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void* ret_arg(void* a) { return (void*)((long)a * 3); }

static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static long g_count;
#define ADDS 20000

static void* adder(void* a) {
    (void)a;
    for (int i = 0; i < ADDS; i++) {
        pthread_mutex_lock(&g_m);
        g_count++;
        pthread_mutex_unlock(&g_m);
    }
    return NULL;
}

/* a bounded queue: a producer, a consumer, two condition variables */
#define QN 8
static int g_q[QN], g_qh, g_qt, g_qn;
static pthread_mutex_t g_qm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_notfull = PTHREAD_COND_INITIALIZER, g_notempty = PTHREAD_COND_INITIALIZER;
#define ITEMS 2000

static void* producer(void* a) {
    (void)a;
    for (int i = 1; i <= ITEMS; i++) {
        pthread_mutex_lock(&g_qm);
        while (g_qn == QN) pthread_cond_wait(&g_notfull, &g_qm);
        g_q[g_qt] = i; g_qt = (g_qt + 1) % QN; g_qn++;
        pthread_cond_signal(&g_notempty);
        pthread_mutex_unlock(&g_qm);
    }
    return NULL;
}

static void* consumer(void* a) {
    (void)a;
    long sum = 0;
    for (int i = 0; i < ITEMS; i++) {
        pthread_mutex_lock(&g_qm);
        while (!g_qn) pthread_cond_wait(&g_notempty, &g_qm);
        sum += g_q[g_qh]; g_qh = (g_qh + 1) % QN; g_qn--;
        pthread_cond_signal(&g_notfull);
        pthread_mutex_unlock(&g_qm);
    }
    return (void*)sum;
}

#ifdef __x86_64__
static __thread int t_var = 42;          /* (an initial value: the TLS image) */
static __thread char t_big[3000];        /* (zeroed: .tbss) */
static void* tls_user(void* a) {
    long k = (long)a;
    if (t_var != 42 || t_big[2999]) return (void*)1;
    t_var = (int)k * 7;
    t_big[2999] = (char)k;
    for (int i = 0; i < 2000; i++) { if (i % 100 == 0) sched_yield(); if (t_var != (int)k * 7) return (void*)2; }
    return t_big[2999] == (char)k ? NULL : (void*)3;
}
#endif

static pthread_key_t g_key;
static volatile int g_dtors;
static void key_dtor(void* v) { if (v == (void*)0x1234) __sync_fetch_and_add(&g_dtors, 1); }
static void* key_user(void* a) {
    (void)a;
    if (pthread_getspecific(g_key)) return (void*)1;
    pthread_setspecific(g_key, (void*)0x1234);
    return pthread_getspecific(g_key) == (void*)0x1234 ? NULL : (void*)2;
}

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static volatile int g_once_runs;
static void once_fn(void) { __sync_fetch_and_add(&g_once_runs, 1); banana_sleep(20); }
static void* once_user(void* a) { (void)a; pthread_once(&g_once, once_fn); return g_once_runs == 1 ? NULL : (void*)1; }

static volatile int g_detached_done;
static void* detached_fn(void* a) { (void)a; __sync_fetch_and_add(&g_detached_done, 1); return NULL; }

static void* deep_stack(void* a) {
    (void)a;
    volatile char big[3u << 20];                 /* 3 MiB of locals: needs the 4 MiB stack */
    big[0] = 1; big[sizeof(big) - 1] = 2;
    for (size_t i = 0; i < sizeof(big); i += 4096) big[i] = (char)i;
    pthread_attr_t at;
    size_t sz = 0;
    void* lo = NULL;
    if (pthread_getattr_np(pthread_self(), &at) == 0) pthread_attr_getstack(&at, &lo, &sz);
    char* here = (char*)&at;
    return sz >= (4u << 20) && here >= (char*)lo && here < (char*)lo + sz ? NULL : (void*)1;
}

static sem_t g_sem;
static void* sem_poster(void* a) { (void)a; for (int i = 0; i < 50; i++) { banana_sleep(1); sem_post(&g_sem); } return NULL; }

static pthread_barrier_t g_bar;
static volatile int g_bar_phase[4];
static void* bar_user(void* a) {
    long k = (long)a;
    for (int r = 0; r < 3; r++) {
        g_bar_phase[k] = r;
        pthread_barrier_wait(&g_bar);
        for (int j = 0; j < 4; j++) if (g_bar_phase[j] < r) return (void*)1;
        pthread_barrier_wait(&g_bar);
    }
    return NULL;
}

static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
static volatile int g_readers_in, g_rw_bad;
static int g_shared[2];
static void* rw_reader(void* a) {
    (void)a;
    for (int i = 0; i < 300; i++) {
        pthread_rwlock_rdlock(&g_rw);
        __sync_fetch_and_add(&g_readers_in, 1);
        if (g_shared[0] != g_shared[1]) g_rw_bad = 1;
        __sync_fetch_and_add(&g_readers_in, -1);
        pthread_rwlock_unlock(&g_rw);
    }
    return NULL;
}
static void* rw_writer(void* a) {
    (void)a;
    for (int i = 0; i < 300; i++) {
        pthread_rwlock_wrlock(&g_rw);
        if (g_readers_in) g_rw_bad = 1;
        g_shared[0]++; sched_yield(); g_shared[1]++;
        pthread_rwlock_unlock(&g_rw);
    }
    return NULL;
}

static void* errno_user(void* a) { (void)a; errno = EIO; sched_yield(); return errno == EIO ? NULL : (void*)1; }

static void t_threads(void) {
    printf("pthreads, __thread, semaphores, clocks\n");
    char note[96];
    pthread_t th[8];
    void* r;
    int ok = 1;
    for (long i = 0; i < 8; i++) if (pthread_create(&th[i], NULL, ret_arg, (void*)i)) ok = 0;
    for (long i = 0; i < 8 && ok; i++) if (pthread_join(th[i], &r) || r != (void*)(i * 3)) ok = 0;
    check("pthread_create / pthread_join, 8 threads and their results", ok, "");

    int n = banana_cpus() < 2 ? 4 : banana_cpus() * 2 > 8 ? 8 : banana_cpus() * 2;
    g_count = 0;
    for (int i = 0; i < n; i++) pthread_create(&th[i], NULL, adder, NULL);
    for (int i = 0; i < n; i++) pthread_join(th[i], NULL);
    snprintf(note, sizeof(note), "%d threads x %d: %ld", n, ADDS, g_count);
    check("a mutex: no increment lost", g_count == (long)n * ADDS, note);

    pthread_mutexattr_t ma;
    pthread_mutex_t rm, em;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&rm, &ma);
    ok = pthread_mutex_lock(&rm) == 0 && pthread_mutex_lock(&rm) == 0 && pthread_mutex_unlock(&rm) == 0 &&
         pthread_mutex_unlock(&rm) == 0 && pthread_mutex_trylock(&rm) == 0 && pthread_mutex_unlock(&rm) == 0;
    pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&em, &ma);
    ok = ok && pthread_mutex_lock(&em) == 0 && pthread_mutex_lock(&em) == EDEADLK && pthread_mutex_unlock(&em) == 0 &&
         pthread_mutex_unlock(&em) == EPERM;
    check("recursive and error-checking mutexes", ok, "");

    pthread_create(&th[0], NULL, producer, NULL);
    pthread_create(&th[1], NULL, consumer, NULL);
    pthread_join(th[0], NULL);
    pthread_join(th[1], &r);
    snprintf(note, sizeof(note), "%d items through 8 slots", ITEMS);
    check("condition variables: producer and consumer", (long)r == (long)ITEMS * (ITEMS + 1) / 2, note);

    pthread_condattr_t ca;
    pthread_cond_t cv;
    pthread_mutex_t cm = PTHREAD_MUTEX_INITIALIZER;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&cv, &ca);
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_nsec += 150 * 1000000L;
    if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
    long t0 = ms_now();
    pthread_mutex_lock(&cm);
    int rc = pthread_cond_timedwait(&cv, &cm, &until);
    pthread_mutex_unlock(&cm);
    long took = ms_now() - t0;
    snprintf(note, sizeof(note), "%ld ms for 150", took);
    check("pthread_cond_timedwait times out (CLOCK_MONOTONIC)", rc == ETIMEDOUT && took >= 140 && took < 1000, note);

    /* short timed waits end at their time, not at the kernel's 10 ms wait
     * step (Java's Thread.sleep(1) and parkNanos: 10 ms each, once) */
    /* (a wait may also end early with 0, a spurious wakeup - POSIX allows it,
     *  and callers wait again: so does this, counting them; what must not
     *  happen is ETIMEDOUT before the time asked. The shortest wait, from
     *  the call to ETIMEDOUT, is in the note) */
    t0 = ms_now();
    pthread_mutex_lock(&cm);
    int all = 1, spurious = 0;
    long long shortest_ns = -1;
    for (int i = 0; i < 100; i++) {
        struct timespec start, end;
        clock_gettime(CLOCK_MONOTONIC, &until);
        start = until;
        until.tv_nsec += 1000000L;
        if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
        int rc;
        while ((rc = pthread_cond_timedwait(&cv, &cm, &until)) == 0 && spurious < 1000) spurious++;
        clock_gettime(CLOCK_MONOTONIC, &end);
        if (rc != ETIMEDOUT) all = 0;
        long long ns = (long long)(end.tv_sec - start.tv_sec) * 1000000000ll + (end.tv_nsec - start.tv_nsec);
        if (shortest_ns < 0 || ns < shortest_ns) shortest_ns = ns;
    }
    pthread_mutex_unlock(&cm);
    took = ms_now() - t0;
    snprintf(note, sizeof(note), "%ld ms for 100 waits of 1 ms (shortest %lld us, %d spurious wakeups)",
             took, shortest_ns / 1000, spurious);
    check("1 ms timed waits take about 1 ms", all && took >= 100 && took < 700 && shortest_ns >= 1000000, note);

    /* the clocks resolve below a millisecond (Java's System.nanoTime) and
     * never go back */
    {
        struct timespec a, b;
        int finer = 0, back = 0;
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (int i = 0; i < 20000; i++) {
            clock_gettime(CLOCK_MONOTONIC, &b);
            long long d = (long long)(b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec);
            if (d < 0) back = 1;
            if (b.tv_nsec % 1000000L) finer = 1;
            a = b;
        }
        struct timeval tv1, tv2;
        gettimeofday(&tv1, NULL);
        int us = 0;
        for (int i = 0; i < 20000 && !us; i++) { gettimeofday(&tv2, NULL); if (tv2.tv_usec % 1000) us = 1; }
        snprintf(note, sizeof(note), "%s, %s, gettimeofday %s", finer ? "below 1 ms" : "whole ms only",
                 back ? "WENT BACK" : "monotonic", us ? "in microseconds" : "in whole ms");
        check("clock_gettime: nanoseconds, monotonic; gettimeofday: microseconds", finer && !back && us, note);
    }

#ifdef __x86_64__
    ok = t_var == 42 && !t_big[2999];
    for (long i = 0; i < 6; i++) pthread_create(&th[i], NULL, tls_user, (void*)(i + 1));
    for (int i = 0; i < 6; i++) { pthread_join(th[i], &r); if (r) ok = 0; }
    check("__thread variables: each thread its own, initial values", ok && t_var == 42, "");
#else
    printf("  skip  __thread variables - the 32-bit system has no thread pointer\n");
#endif

    pthread_key_create(&g_key, key_dtor);
    g_dtors = 0;
    ok = 1;
    for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, key_user, NULL);
    for (int i = 0; i < 4; i++) { pthread_join(th[i], &r); if (r) ok = 0; }
    check("keys: a value per thread, destructors at exit", ok && g_dtors == 4 && !pthread_getspecific(g_key), "");

    ok = 1;
    for (int i = 0; i < 6; i++) pthread_create(&th[i], NULL, once_user, NULL);
    for (int i = 0; i < 6; i++) { pthread_join(th[i], &r); if (r) ok = 0; }
    check("pthread_once runs once for 6 threads", ok && g_once_runs == 1, "");

    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    g_detached_done = 0;
    for (int made = 0, tries = 0; made < 150 && tries < 1000; tries++) {
        pthread_t d;
        if (pthread_create(&d, &at, detached_fn, NULL) == 0) made++;
        else banana_sleep(5);                       /* (every slot busy: wait for some to end) */
    }
    long until_ms = ms_now() + 10000;
    while (g_detached_done < 150 && ms_now() < until_ms) banana_sleep(5);
    snprintf(note, sizeof(note), "%d of 150 ran (more than the 64 threads at once)", g_detached_done);
    check("detached threads: their slots come back", g_detached_done == 150, note);

    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 4u << 20);
    r = (void*)1;
    if (pthread_create(&th[0], &at, deep_stack, NULL) == 0) pthread_join(th[0], &r);
    check("a 4 MiB stack (pthread_attr_setstacksize), 3 MiB of locals", r == NULL, "");

    sem_init(&g_sem, 0, 0);
    pthread_create(&th[0], NULL, sem_poster, NULL);
    ok = 1;
    for (int i = 0; i < 50; i++) if (sem_wait(&g_sem)) ok = 0;
    pthread_join(th[0], NULL);
    int v = -1;
    sem_getvalue(&g_sem, &v);
    check("semaphores: 50 posts, 50 waits", ok && v == 0 && sem_trywait(&g_sem) == -1 && errno == EAGAIN, "");

    pthread_barrier_init(&g_bar, NULL, 4);
    ok = 1;
    for (long i = 0; i < 4; i++) pthread_create(&th[i], NULL, bar_user, (void*)i);
    for (int i = 0; i < 4; i++) { pthread_join(th[i], &r); if (r) ok = 0; }
    check("a barrier: 4 threads, 3 rounds", ok, "");

    g_rw_bad = 0;
    for (int i = 0; i < 3; i++) pthread_create(&th[i], NULL, rw_reader, NULL);
    pthread_create(&th[3], NULL, rw_writer, NULL);
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    check("a read-write lock: readers never see a half write", !g_rw_bad && g_shared[0] == 300, "");

    errno = 0;
    pthread_create(&th[0], NULL, errno_user, NULL);
    pthread_join(th[0], &r);
    check("errno is per thread", r == NULL && errno == 0, "");

    t0 = ms_now();
    struct timespec nap = { 0, 60 * 1000000L };
    nanosleep(&nap, NULL);
    took = ms_now() - t0;
    snprintf(note, sizeof(note), "%ld ms for 60", took);
    check("nanosleep and CLOCK_MONOTONIC", took >= 55 && took < 1000, note);

    long cpus = sysconf(_SC_NPROCESSORS_ONLN), pages = sysconf(_SC_PHYS_PAGES);
    cpu_set_t set;
    sched_getaffinity(0, sizeof(set), &set);
    snprintf(note, sizeof(note), "%ld cores, %ld MiB, pid %d", cpus, pages / 256, (int)getpid());
    check("sysconf, sched_getaffinity, getpid", cpus >= 1 && pages > 1000 && CPU_COUNT(&set) == cpus && getpid() > 0, note);
}

/* ── sockets ──────────────────────────────────────────────────────── */

#define BULK 100000
static int g_lfd;
static volatile int g_echoed;

/* the server: accepts one connection and sends back all it gets */
static void* echo_server(void* a) {
    (void)a;
    struct sockaddr_in peer;
    socklen_t pl = sizeof(peer);
    int c = accept(g_lfd, (struct sockaddr*)&peer, &pl);
    if (c < 0) return (void*)1;
    if (peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) { close(c); return (void*)2; }
    char buf[4096];
    for (;;) {
        ssize_t n = recv(c, buf, sizeof(buf), 0);
        if (n <= 0) break;
        for (ssize_t o = 0; o < n; ) { ssize_t w = send(c, buf + o, (size_t)(n - o), 0); if (w <= 0) { close(c); return (void*)3; } o += w; }
        g_echoed += (int)n;
    }
    close(c);                                        /* the client sees the end */
    return NULL;
}

static void t_sockets(void) {
    printf("sockets: TCP and UDP on the loopback, poll / select, names\n");
    char note[96];
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;                                 /* any free port */

    g_lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    int ok = g_lfd >= 0 && setsockopt(g_lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) == 0 &&
             bind(g_lfd, (struct sockaddr*)&sa, sizeof(sa)) == 0 && listen(g_lfd, 8) == 0;
    socklen_t sl = sizeof(sa);
    ok = ok && getsockname(g_lfd, (struct sockaddr*)&sa, &sl) == 0 && ntohs(sa.sin_port) != 0;
    snprintf(note, sizeof(note), "port %u", ntohs(sa.sin_port));
    check("socket, bind (port 0), listen, getsockname", ok, note);
    if (!ok) return;

    pthread_t srv;
    pthread_create(&srv, NULL, echo_server, NULL);
    int c = socket(AF_INET, SOCK_STREAM, 0);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok = c >= 0 && connect(c, (struct sockaddr*)&sa, sizeof(sa)) == 0;
    check("connect to it on 127.0.0.1", ok, "");
    char* out = malloc(BULK);
    char* in = malloc(BULK);
    for (int i = 0; i < BULK; i++) out[i] = (char)(i * 7 + (i >> 9));
    /* sending and receiving at once (the echo would fill the buffers otherwise) */
    size_t sent = 0, got = 0;
    long until = ms_now() + 20000;
    while ((sent < BULK || got < BULK) && ms_now() < until && ok) {
        struct pollfd pf = { c, (short)(POLLIN | (sent < BULK ? POLLOUT : 0)), 0 };
        if (poll(&pf, 1, 1000) < 0) { ok = 0; break; }
        if ((pf.revents & POLLOUT) && sent < BULK) {
            ssize_t w = send(c, out + sent, BULK - sent > 8192 ? 8192 : BULK - sent, MSG_DONTWAIT);
            if (w > 0) sent += (size_t)w;
            else if (w < 0 && errno != EAGAIN) ok = 0;
        }
        if (pf.revents & POLLIN) {
            ssize_t r = recv(c, in + got, BULK - got, MSG_DONTWAIT);
            if (r > 0) got += (size_t)r;
            else if (r == 0 || errno != EAGAIN) ok = 0;
        }
    }
    snprintf(note, sizeof(note), "%lu bytes there and back", (unsigned long)got);
    check("send / recv / poll: an echo through the loopback", ok && got == BULK && !memcmp(in, out, BULK), note);

    char b[16];
    ok = write(c, "hello", 5) == 5 && read(c, b, 5) == 5 && !memcmp(b, "hello", 5);
    check("write() and read() on a socket", ok, "");

    ssize_t r = recv(c, b, sizeof(b), MSG_DONTWAIT);
    int e = errno;
    struct pollfd pf = { c, POLLIN, 0 };
    long t0 = ms_now();
    int pr = poll(&pf, 1, 120);
    long took = ms_now() - t0;
    snprintf(note, sizeof(note), "poll waited %ld ms for 120", took);
    check("nothing to read: EAGAIN, and poll times out", r == -1 && e == EAGAIN && pr == 0 && took >= 100, note);

    struct timeval tv = { 0, 200000 };
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    t0 = ms_now();
    r = recv(c, b, sizeof(b), 0);
    e = errno;
    took = ms_now() - t0;
    snprintf(note, sizeof(note), "%ld ms for 200", took);
    check("SO_RCVTIMEO: a blocking recv gives up", r == -1 && e == EAGAIN && took >= 180 && took < 2000, note);

    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(c, &rs);
    struct timeval zero = { 0, 0 };
    int sel = select(c + 1, &rs, NULL, NULL, &zero);
    write(c, "x", 1);
    banana_sleep(50);
    FD_ZERO(&rs);
    FD_SET(c, &rs);
    struct timeval wait1 = { 1, 0 };
    int sel2 = select(c + 1, &rs, NULL, NULL, &wait1);
    int avail = 0;
    ioctl(c, FIONREAD, &avail);
    unsigned long few[4] = { 0, 77, 77, 77 };
    few[0] = c < 32 ? 1ul << c : 0;                  /* (a set just long enough: nothing behind it changes) */
    int sel3 = select(c + 1, (fd_set*)few, NULL, NULL, &zero), nofd = dup(c);
    close(nofd);
    FD_ZERO(&rs);
    FD_SET(nofd, &rs);
    errno = 0;
    int sel4 = select(nofd + 1, &rs, NULL, NULL, &zero), sel4e = errno;
    FD_ZERO(&rs);
    if (sel2 == 1) FD_SET(c, &rs);
    check("select: a short set, a closed descriptor", c < 32 && sel3 == 1 && few[0] == 1ul << c && few[1] == 77 && few[2] == 77 && few[3] == 77 && sel4 == -1 && sel4e == EBADF, "");
    check("select and FIONREAD", sel == 0 && sel2 == 1 && FD_ISSET(c, &rs) && avail == 1 && read(c, b, 1) == 1, "");

    shutdown(c, SHUT_WR);
    close(c);
    void* sr = (void*)1;
    pthread_join(srv, &sr);
    check("the server saw the end, and closed", sr == NULL, "");
    close(g_lfd);

    /* a closed port: refused */
    int c2 = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in nowhere = sa;
    nowhere.sin_port = htons(1);
    r = connect(c2, (struct sockaddr*)&nowhere, sizeof(nowhere));
    e = errno;
    close(c2);
    check("connect to a closed port: ECONNREFUSED", r == -1 && e == ECONNREFUSED, "");

    /* UDP: two sockets on the loopback */
    int u1 = socket(AF_INET, SOCK_DGRAM, 0), u2 = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a1 = { 0 }, a2;
    a1.sin_family = AF_INET;
    a1.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sl = sizeof(a1);
    ok = u1 >= 0 && u2 >= 0 && bind(u1, (struct sockaddr*)&a1, sizeof(a1)) == 0 && getsockname(u1, (struct sockaddr*)&a1, &sl) == 0;
    a1.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok = ok && sendto(u2, "datagram!", 9, 0, (struct sockaddr*)&a1, sizeof(a1)) == 9;
    socklen_t l2 = sizeof(a2);
    char d[32] = { 0 };
    ok = ok && recvfrom(u1, d, sizeof(d), MSG_PEEK, NULL, NULL) == 9 &&
         recvfrom(u1, d, sizeof(d), 0, (struct sockaddr*)&a2, &l2) == 9 && !memcmp(d, "datagram!", 9);
    ok = ok && sendto(u1, "back", 4, 0, (struct sockaddr*)&a2, l2) == 4 && recv(u2, d, sizeof(d), 0) == 4 && !memcmp(d, "back", 4);
    check("UDP: sendto, recvfrom (MSG_PEEK too), a reply", ok, "");
    close(u1);
    close(u2);

    /* names and addresses */
    struct addrinfo hints = { 0 }, *ai = NULL;
    hints.ai_socktype = SOCK_STREAM;
    int g = getaddrinfo("localhost", "80", &hints, &ai);
    ok = g == 0 && ai && ai->ai_family == AF_INET &&
         ((struct sockaddr_in*)ai->ai_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
         ((struct sockaddr_in*)ai->ai_addr)->sin_port == htons(80);
    if (ai) freeaddrinfo(ai);
    /* this machine's own name (Java's InetAddress.getLocalHost) */
    char self[64];
    ai = NULL;
    ok = ok && gethostname(self, sizeof(self)) == 0 && getaddrinfo(self, NULL, &hints, &ai) == 0 && ai &&
         ((struct sockaddr_in*)ai->ai_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK);
    if (ai) freeaddrinfo(ai);
    unsigned char v6[16];
    char s6[64], s4[16];
    struct in_addr in4;
    ok = ok && inet_pton(AF_INET6, "fe80::1:2", v6) == 1 && inet_ntop(AF_INET6, v6, s6, sizeof(s6)) && !strcmp(s6, "fe80::1:2") &&
         inet_pton(AF_INET, "10.0.2.15", &in4) == 1 && !strcmp(inet_ntop(AF_INET, &in4, s4, sizeof(s4)), "10.0.2.15") &&
         inet_addr("1.2.3.4") == htonl(0x01020304);
    check("getaddrinfo (localhost, this host's name), inet_pton / inet_ntop (v4 and v6)", ok, "");
    /* out to the Internet, if there is a way: DNS, then HTTP over TCP */
    struct addrinfo* ex = NULL;
    if (getaddrinfo("example.com", "http", &hints, &ex) == 0 && ex) {
        int w = socket(AF_INET, SOCK_STREAM, 0);
        char resp[64] = { 0 };
        const char* req = "HEAD / HTTP/1.0\r\nHost: example.com\r\n\r\n";
        ok = w >= 0 && connect(w, ex->ai_addr, ex->ai_addrlen) == 0 && send(w, req, strlen(req), 0) == (ssize_t)strlen(req) &&
             recv(w, resp, sizeof(resp) - 1, MSG_WAITALL) > 8 && !strncmp(resp, "HTTP/1.", 7);
        char ipstr[16];
        inet_ntop(AF_INET, &((struct sockaddr_in*)ex->ai_addr)->sin_addr, ipstr, sizeof(ipstr));
        snprintf(note, sizeof(note), "example.com is %s: %.12s", ipstr, resp);
        check("DNS and an HTTP request over TCP to the Internet", ok, note);
        if (w >= 0) close(w);
        freeaddrinfo(ex);
    } else {
        printf("  skip  the Internet - example.com could not be looked up (no network?)\n");
    }
    int s6fd = socket(AF_INET6, SOCK_STREAM, 0);
    check("IPv6 sockets are refused (Java falls back to IPv4)", s6fd == -1 && errno == EAFNOSUPPORT, "");
    free(out);
    free(in);
}

/* ── epoll, eventfd, pipes, socket pairs ──────────────────────────── */

static int g_evfd;

/* wakes an epoll_wait from another thread, as Java's Selector.wakeup does */
static void* late_wake(void* a) {
    banana_sleep((int)(long)a);
    eventfd_write(g_evfd, 1);
    return NULL;
}

#define PIPE_BULK 200000
static char g_pipe_out[PIPE_BULK], g_pipe_in[PIPE_BULK];
static int g_pipe_wfd;

static void* pipe_writer(void* a) {
    (void)a;
    ssize_t w = write(g_pipe_wfd, g_pipe_out, PIPE_BULK);       /* (blocks while the pipe is full) */
    return (void*)(long)w;
}

static void t_epoll(void) {
    printf("epoll, eventfd, pipes, socket pairs\n");
    char note[96];
    eventfd_t v = 0;

    /* eventfd: a counter */
    int ev = eventfd(0, EFD_NONBLOCK);
    int ok = ev >= 0 && eventfd_write(ev, 3) == 0 && eventfd_write(ev, 4) == 0 && eventfd_read(ev, &v) == 0 && v == 7;
    ssize_t r = read(ev, &v, sizeof(v));
    int e = errno;
    struct pollfd pf = { ev, POLLIN | POLLOUT, 0 };
    int pr = poll(&pf, 1, 0);
    ok = ok && r == -1 && e == EAGAIN && pr == 1 && pf.revents == POLLOUT;
    int sem = eventfd(2, EFD_SEMAPHORE);
    ok = ok && eventfd_read(sem, &v) == 0 && v == 1 && eventfd_read(sem, &v) == 0 && v == 1;
    close(sem);
    snprintf(note, sizeof(note), "fd %d", ev);
    check("eventfd: write adds, read takes all (EFD_SEMAPHORE: one), EAGAIN when 0", ok, note);

    /* epoll over the eventfd */
    int ep = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event ee = { 0 }, out[8];
    ee.events = EPOLLIN;
    ee.data.u64 = 0x1122334455667788ull;
    ok = ep >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, ev, &ee) == 0;
    int r0 = epoll_wait(ep, out, 8, 0);
    long t0 = ms_now();
    int r1 = epoll_wait(ep, out, 8, 100);
    long took = ms_now() - t0;
    eventfd_write(ev, 1);
    int r2 = epoll_wait(ep, out, 8, 1000);
    ok = ok && r0 == 0 && r1 == 0 && took >= 90 && r2 == 1 && out[0].events == EPOLLIN && out[0].data.u64 == 0x1122334455667788ull;
    int again = epoll_wait(ep, out, 8, 0);              /* level-triggered: still there */
    eventfd_read(ev, &v);
    int gone = epoll_wait(ep, out, 8, 0);
    snprintf(note, sizeof(note), "waited %ld ms for 100", took);
    check("epoll_wait on an eventfd: times out, then sees it (level-triggered)", ok && again == 1 && gone == 0, note);

    ok = epoll_ctl(ep, EPOLL_CTL_ADD, ev, &ee) == -1 && errno == EEXIST &&
         epoll_ctl(ep, EPOLL_CTL_MOD, 1000, &ee) == -1 && errno == EBADF &&
         epoll_ctl(ep, EPOLL_CTL_DEL, 5, NULL) == -1 && (errno == ENOENT || errno == EBADF) &&
         epoll_ctl(ep, EPOLL_CTL_ADD, ep, &ee) == -1 && errno == EINVAL &&
         epoll_ctl(12345, EPOLL_CTL_ADD, ev, &ee) == -1 && errno == EBADF;
    check("epoll_ctl errors: EEXIST, EBADF, ENOENT, EINVAL", ok, "");

    /* the TCP side: a listening socket and a connection, with the eventfd */
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int l = socket(AF_INET, SOCK_STREAM, 0);
    socklen_t sl = sizeof(sa);
    ok = l >= 0 && bind(l, (struct sockaddr*)&sa, sizeof(sa)) == 0 && listen(l, 4) == 0 &&
         getsockname(l, (struct sockaddr*)&sa, &sl) == 0;
    ee.events = EPOLLIN;
    ee.data.fd = l;
    int stage = 0;
    ok = ok && epoll_ctl(ep, EPOLL_CTL_ADD, l, &ee) == 0;
    if (ok) stage++;
    int c = socket(AF_INET, SOCK_STREAM, 0);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);              /* (getsockname: 0.0.0.0) */
    ok = ok && connect(c, (struct sockaddr*)&sa, sizeof(sa)) == 0;
    if (ok) stage++;
    int n = epoll_wait(ep, out, 8, 2000);
    ok = ok && n == 1 && out[0].data.fd == l && (out[0].events & EPOLLIN);
    if (ok) stage++;
    int s = ok ? accept(l, NULL, NULL) : -1;
    ee.events = EPOLLIN | EPOLLONESHOT;
    ee.data.fd = s;
    ok = ok && s >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, s, &ee) == 0 && epoll_wait(ep, out, 8, 0) == 0;
    if (ok) stage++;
    ok = ok && send(c, "ping", 4, 0) == 4;
    if (ok) stage++;
    n = epoll_wait(ep, out, 8, 2000);
    ok = ok && n == 1 && out[0].data.fd == s && out[0].events == EPOLLIN;
    if (ok) stage++;
    int quiet = epoll_wait(ep, out, 8, 50);             /* one-shot: off until MOD */
    ee.events = EPOLLIN | EPOLLOUT;
    int back = epoll_ctl(ep, EPOLL_CTL_MOD, s, &ee) == 0 ? epoll_wait(ep, out, 8, 0) : -1;
    snprintf(note, sizeof(note), "stage %d, n %d, quiet %d, back %d, events %#x", stage, n, quiet, back, (unsigned)out[0].events);
    check("epoll over TCP: accept ready, data ready, EPOLLONESHOT, EPOLL_CTL_MOD", ok && quiet == 0 && back == 1 && out[0].events == (EPOLLIN | EPOLLOUT), note);

    /* a wakeup from another thread while it waits on sockets and the eventfd */
    char b[16];
    recv(s, b, sizeof(b), 0);
    epoll_ctl(ep, EPOLL_CTL_DEL, s, NULL);
    g_evfd = ev;
    pthread_t th;
    pthread_create(&th, NULL, late_wake, (void*)150L);
    t0 = ms_now();
    n = epoll_wait(ep, out, 8, 5000);
    took = ms_now() - t0;
    pthread_join(th, NULL);
    snprintf(note, sizeof(note), "woken after %ld ms (150)", took);
    check("epoll_wait woken by an eventfd write from another thread", n == 1 && out[0].data.u64 == 0x1122334455667788ull && took >= 140 && took < 1000, note);
    eventfd_read(ev, &v);

    /* EPOLLET, as tokio and mio use it: an always-ready descriptor (an
     * eventfd never read, a socket that can be written) is reported once,
     * then not until something changes - before, every wait returned at
     * once and such a thread spun */
    {
        int e2 = epoll_create1(0), ev2 = eventfd(0, EFD_NONBLOCK);
        struct epoll_event x = { 0 };
        x.events = EPOLLIN | EPOLLET;
        x.data.u64 = 1;
        epoll_ctl(e2, EPOLL_CTL_ADD, ev2, &x);
        eventfd_write(ev2, 1);
        int a1 = epoll_wait(e2, out, 8, 0);
        long t1 = ms_now();
        int a2 = epoll_wait(e2, out, 8, 100);            /* (unread, unchanged: it waits) */
        long w1 = ms_now() - t1;
        eventfd_write(ev2, 1);
        int a3 = epoll_wait(e2, out, 8, 0);              /* (written again: an edge) */
        snprintf(note, sizeof(note), "%d %d (waited %ld ms) %d", a1, a2, w1, a3);
        check("EPOLLET on an eventfd: once per write, not while it stays set", a1 == 1 && a2 == 0 && w1 >= 90 && a3 == 1, note);

        fcntl(c, F_SETFL, O_NONBLOCK);
        x.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET;
        x.data.u64 = 2;
        epoll_ctl(e2, EPOLL_CTL_DEL, ev2, NULL);
        epoll_ctl(e2, EPOLL_CTL_ADD, c, &x);
        int b1 = epoll_wait(e2, out, 8, 0);
        unsigned b1ev = out[0].events;
        t1 = ms_now();
        int b2 = epoll_wait(e2, out, 8, 100);            /* (still writable, nothing new) */
        long w2 = ms_now() - t1;
        send(s, "pong", 4, 0);
        int b3 = epoll_wait(e2, out, 8, 2000);
        unsigned b3ev = b3 == 1 ? out[0].events : 0;
        char tmp[16];
        while (recv(c, tmp, sizeof(tmp), 0) > 0) {}      /* (read dry: EAGAIN) */
        send(s, "more", 4, 0);
        int got_in = 0;
        for (int k = 0; k < 4 && !got_in; k++)           /* (new data after EAGAIN: reported) */
            if (epoll_wait(e2, out, 8, 2000) == 1 && (out[0].events & EPOLLIN)) got_in = 1;
        while (recv(c, tmp, sizeof(tmp), 0) > 0) {}
        epoll_wait(e2, out, 8, 100);                     /* (what the EAGAIN made new: reported) */
        t1 = ms_now();
        int q = epoll_wait(e2, out, 8, 100);
        long w3 = ms_now() - t1;
        snprintf(note, sizeof(note), "%d %#x, %d (%ld ms), %d %#x, in %d, quiet %d (%ld ms)", b1, b1ev, b2, w2, b3, b3ev, got_in, q, w3);
        check("EPOLLET on TCP: writable once, data as it comes, again after EAGAIN, quiet between",
              b1 == 1 && (b1ev & EPOLLOUT) && b2 == 0 && w2 >= 90 && b3 == 1 && (b3ev & EPOLLIN) && !(b3ev & EPOLLOUT) &&
              got_in && q == 0 && w3 >= 90, note);
        epoll_ctl(e2, EPOLL_CTL_DEL, c, NULL);
        close(ev2);
        close(e2);
    }

    /* the epoll fd itself in poll() */
    struct pollfd pe = { ep, POLLIN, 0 };
    int p0 = poll(&pe, 1, 0);
    eventfd_write(ev, 1);
    int p1 = poll(&pe, 1, 0);
    eventfd_read(ev, &v);
    check("poll() on an epoll fd: readable when one of its own is", p0 == 0 && p1 == 1 && (pe.revents & POLLIN), "");

    /* close takes a descriptor out of the set */
    close(ev);
    ok = epoll_wait(ep, out, 8, 0) == 0 && epoll_ctl(ep, EPOLL_CTL_DEL, ev, NULL) == -1;
    close(s);
    n = epoll_wait(ep, out, 8, 0);
    check("close() takes a descriptor out of the epoll set", ok && n == 0, "");

    /* pipes */
    int pp[2];
    struct stat st;
    ok = pipe(pp) == 0 && write(pp[1], "hello", 5) == 5 && fstat(pp[0], &st) == 0 && S_ISFIFO(st.st_mode);
    struct pollfd pq[2] = { { pp[0], POLLIN, 0 }, { pp[1], POLLOUT, 0 } };
    ok = ok && poll(pq, 2, 0) == 2 && read(pp[0], b, sizeof(b)) == 5 && !memcmp(b, "hello", 5);
    ok = ok && fcntl(pp[0], F_SETFL, fcntl(pp[0], F_GETFL) | O_NONBLOCK) == 0 && read(pp[0], b, 1) == -1 && errno == EAGAIN;
    check("pipe: write, poll, read, O_NONBLOCK", ok, "");

    /* 200 KB through a 64 KB pipe: the writer thread blocks, the reader drains */
    fcntl(pp[0], F_SETFL, 0);
    for (int i = 0; i < PIPE_BULK; i++) g_pipe_out[i] = (char)(i * 13 + (i >> 8));
    g_pipe_wfd = pp[1];
    pthread_t wt;
    pthread_create(&wt, NULL, pipe_writer, NULL);
    size_t got = 0;
    while (got < PIPE_BULK) {
        ssize_t k = read(pp[0], g_pipe_in + got, PIPE_BULK - got);
        if (k <= 0) break;
        got += (size_t)k;
    }
    void* wr = NULL;
    pthread_join(wt, &wr);
    snprintf(note, sizeof(note), "%lu bytes", (unsigned long)got);
    ok = got == PIPE_BULK && (long)wr == PIPE_BULK && !memcmp(g_pipe_in, g_pipe_out, PIPE_BULK);
    close(pp[1]);
    struct pollfd ph = { pp[0], POLLIN, 0 };
    ok = ok && poll(&ph, 1, 0) == 1 && (ph.revents & POLLHUP) && read(pp[0], b, 1) == 0;
    close(pp[0]);
    check("pipe: 200 KB from a blocked writer thread, then the end (POLLHUP, 0)", ok, note);

    /* a socket pair, and dup2 of one over a TCP socket (Java's preClose) */
    int sp[2];
    ok = socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0 && send(sp[0], "ab", 2, 0) == 2 && write(sp[1], "xyz", 3) == 3 &&
         recv(sp[1], b, sizeof(b), 0) == 2 && !memcmp(b, "ab", 2) && read(sp[0], b, sizeof(b)) == 3 && !memcmp(b, "xyz", 3);
    ok = ok && shutdown(sp[1], SHUT_WR) == 0 && read(sp[0], b, 1) == 0;
    close(sp[1]);
    check("socketpair: both ways, shutdown gives the other end its end", ok, "");
    int d = dup(sp[0]);
    int d2 = dup2(sp[0], c);
    ok = d >= 0 && d2 == c && recv(c, b, sizeof(b), 0) == 0 && close(c) == 0 && close(d) == 0;
    check("dup, and dup2 over a TCP socket: shut down, then closed", ok, "");
    close(sp[0]);

    /* the system's descriptors (version 25): dup2 over stdout and back,
     * close-on-exec, F_DUPFD, isatty, the access mode */
    int saved = dup(1);
    ok = pipe(pp) == 0 && saved > 2 && dup2(pp[1], 1) == 1;
    printf("to the pipe");
    fflush(stdout);
    ok = dup2(saved, 1) == 1 && close(saved) == 0 && ok;
    ok = ok && read(pp[0], b, sizeof(b)) == 11 && !memcmp(b, "to the pipe", 11);
    check("dup2 over stdout: printf into a pipe, then stdout back", ok, "");
    ok = isatty(1) && !isatty(pp[0]) && errno == ENOTTY;
    ok = ok && fcntl(pp[0], F_GETFD) == 0 && fcntl(pp[0], F_SETFD, FD_CLOEXEC) == 0 && fcntl(pp[0], F_GETFD) == FD_CLOEXEC;
    int hi = fcntl(pp[0], F_DUPFD, 100);
    ok = ok && hi >= 100 && fcntl(hi, F_GETFD) == 0 && (fcntl(pp[1], F_GETFL) & O_ACCMODE) == O_WRONLY;
    ok = ok && write(pp[1], "q", 1) == 1 && read(hi, b, 1) == 1 && b[0] == 'q';
    close(hi);
    close(pp[1]);
    ok = ok && read(pp[0], b, 1) == 0;                       /* the dup closed too: no writer */
    close(pp[0]);
    check("isatty, FD_CLOEXEC, F_DUPFD, O_WRONLY, the end once every writer closed", ok, "");
    close(l);
    close(ep);
}

/* ── signals ──────────────────────────────────────────────────────── */

static volatile int g_sig_seen, g_sig_code;
static void* volatile g_sig_addr;
static sigjmp_buf g_jb;

static void on_usr1(int sig, siginfo_t* si, void* uc) { (void)uc; g_sig_seen = sig; g_sig_code = si->si_code; }
static void on_fault_jump(int sig, siginfo_t* si, void* uc) {
    (void)uc;
    g_sig_seen = sig;
    g_sig_code = si->si_code;
    g_sig_addr = si->si_addr;
    siglongjmp(g_jb, 1);
}

#ifdef __x86_64__
/* a load the handler can skip: "mov (%rax), %eax" is 2 bytes (8b 00) */
static int load_via_rax(volatile int* p) {
    int v;
    __asm__ volatile("movl (%1), %0" : "=a"(v) : "a"(p) : "memory");
    return v;
}
static void on_fault_resume(int sig, siginfo_t* si, void* ucv) {
    ucontext_t* uc = ucv;
    g_sig_seen = sig;
    g_sig_addr = si->si_addr;
    uc->uc_mcontext.gregs[REG_RIP] += 2;            /* past the load */
    uc->uc_mcontext.gregs[REG_RAX] = 42;            /* what it "read" */
}

static volatile int g_kicked;
static void on_kick(int sig) { (void)sig; g_kicked++; }
static void* kick_target(void* a) {
    (void)a;
    long until = ms_now() + 5000;
    while (!g_kicked && ms_now() < until) sched_yield();      /* busy: the signal comes on the timer */
    int busy = g_kicked;
    struct timespec nap = { 5, 0 };
    long t0 = ms_now();
    nanosleep(&nap, NULL);                                    /* asleep: a signal wakes it */
    return (void*)(long)(busy ? (ms_now() - t0 < 3000 ? 0 : 2) : 1);
}

static char* g_alt;
static volatile int g_on_alt;
static void on_alt(int sig) {
    (void)sig;
    char here;
    g_on_alt = &here >= g_alt && &here < g_alt + 65536;
}

static int deep(int n) { volatile char pad[512]; pad[0] = (char)n; return n ? deep(n - 1) + pad[0] : 0; }
static void* overflow_thread(void* a) {
    (void)a;
    stack_t ss = { malloc(65536), 0, 65536 };
    sigaltstack(&ss, NULL);
    if (sigsetjmp(g_jb, 1)) return (void*)(long)(g_sig_seen == SIGSEGV ? 0 : 1);
    deep(1000000);                                            /* far past its 256 KiB stack */
    return (void*)2;
}
#endif

static void t_signals(void) {
    printf("signals: handlers, faults as signals, masks, pthread_kill\n");
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_usr1;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    g_sig_seen = 0;
    int ok = sigaction(SIGUSR1, &sa, NULL) == 0 && raise(SIGUSR1) == 0 && g_sig_seen == SIGUSR1 && g_sig_code == SI_TKILL;
    check("sigaction + raise: the handler ran, with its siginfo", ok, "");

    signal(SIGUSR1, SIG_IGN);
    g_sig_seen = 0;
    check("SIG_IGN: raise does nothing", raise(SIGUSR1) == 0 && !g_sig_seen, "");

#ifdef __x86_64__
    sa.sa_sigaction = on_fault_jump;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    g_sig_seen = 0;
    volatile int* volatile bad = (volatile int*)16;     /* (a variable: the compiler must not see it is bad) */
    if (!sigsetjmp(g_jb, 1)) { *bad = 1; g_sig_seen = -1; }
    char note[96];
    snprintf(note, sizeof(note), "at %p", g_sig_addr);
    check("a bad write: SIGSEGV with si_addr, out with siglongjmp", g_sig_seen == SIGSEGV && g_sig_addr == (void*)16 && (g_sig_code == SEGV_ACCERR ||
          g_sig_code == SEGV_MAPERR), note);
    sigset_t cur;
    sigprocmask(SIG_SETMASK, NULL, &cur);
    check("siglongjmp put the signal mask back", !sigismember(&cur, SIGSEGV), "");

    sa.sa_sigaction = on_fault_resume;
    sigaction(SIGSEGV, &sa, NULL);
    g_sig_seen = 0;
    int v = load_via_rax((volatile int*)24);
    check("a handler changes RIP and RAX: the code goes on", v == 42 && g_sig_seen == SIGSEGV && g_sig_addr == (void*)24, "");

    sa.sa_sigaction = on_fault_jump;
    sigaction(SIGSEGV, &sa, NULL);
    char* ro = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_sig_seen = 0;
    volatile char rd = ro[0];
    (void)rd;
    if (!sigsetjmp(g_jb, 1)) { ro[10] = 1; g_sig_seen = -1; }
    check("writing a PROT_READ page: SIGSEGV (SEGV_ACCERR)", g_sig_seen == SIGSEGV && g_sig_code == SEGV_ACCERR &&
          g_sig_addr == ro + 10, "");
    munmap(ro, 4096);

    sigaction(SIGFPE, &sa, NULL);
    g_sig_seen = 0;
    volatile int zero = 0, num = 7;
    if (!sigsetjmp(g_jb, 1)) { num = num / zero; g_sig_seen = -1; }
    check("a division by zero: SIGFPE (FPE_INTDIV)", g_sig_seen == SIGFPE && g_sig_code == FPE_INTDIV, "");

    sigaction(SIGILL, &sa, NULL);
    g_sig_seen = 0;
    if (!sigsetjmp(g_jb, 1)) { __asm__ volatile("ud2"); g_sig_seen = -1; }
    check("an invalid instruction: SIGILL", g_sig_seen == SIGILL, "");

    /* blocked: it waits; unblocked: it comes */
    sa.sa_sigaction = on_usr1;
    sigaction(SIGUSR2, &sa, NULL);
    sigset_t s, pend;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR2);
    sigprocmask(SIG_BLOCK, &s, NULL);
    g_sig_seen = 0;
    raise(SIGUSR2);
    sigpending(&pend);
    int waited = !g_sig_seen && sigismember(&pend, SIGUSR2);
    sigprocmask(SIG_UNBLOCK, &s, NULL);
    banana_sleep(1);
    check("a blocked signal waits (sigpending), unblocked it comes", waited && g_sig_seen == SIGUSR2, "");

    /* to another thread: busy (the timer delivers it), then asleep (woken) */
    signal(SIGUSR1, on_kick);
    g_kicked = 0;
    pthread_t th;
    void* r = (void*)9;
    pthread_create(&th, NULL, kick_target, NULL);
    banana_sleep(100);
    pthread_kill(th, SIGUSR1);
    banana_sleep(300);
    pthread_kill(th, SIGUSR1);
    pthread_join(th, &r);
    snprintf(note, sizeof(note), "%d delivered", g_kicked);
    check("pthread_kill: a busy thread, then a sleeping one", r == NULL && g_kicked == 2, note);

    /* a handler on its own stack */
    g_alt = malloc(65536);
    stack_t ss = { g_alt, 0, 65536 };
    sigaltstack(&ss, NULL);
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_alt;
    sa.sa_flags = SA_ONSTACK;
    sigaction(SIGUSR2, &sa, NULL);
    g_on_alt = 0;
    raise(SIGUSR2);
    check("sigaltstack: the handler runs on the alternate stack", g_on_alt == 1, "");
    ss.ss_flags = SS_DISABLE;
    sigaltstack(&ss, NULL);

    /* a stack overflow (the guard page under a thread's stack) caught */
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_fault_jump;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 << 10);
    g_sig_seen = 0;
    r = (void*)9;
    pthread_create(&th, &at, overflow_thread, NULL);
    pthread_join(th, &r);
    check("a stack overflow: SIGSEGV on the alternate stack, recovered", r == NULL, "");
    signal(SIGSEGV, SIG_DFL);
    signal(SIGFPE, SIG_DFL);
    signal(SIGILL, SIG_DFL);
#else
    printf("  skip  faults as signals, masks, pthread_kill - 64-bit only\n");
#endif
}

/* ── dlopen ───────────────────────────────────────────────────────── */

/* libdemo calls this back (it is in the app's export table) */
int posixtest_from_app(int x) { return x + 1; }

static int count_objs(struct dl_phdr_info* i, size_t size, void* data) { (void)i; (void)size; (*(int*)data)++; return 0; }

static void t_dlopen(void) {
    printf("dlopen: shared libraries\n");
    const char* bits = sizeof(void*) == 8 ? "64" : "32";
    char p2[96], p1[32], note[160];
    snprintf(p2, sizeof(p2), "/apps/posixtest/libdemo2_%s.so", bits);
    snprintf(p1, sizeof(p1), "libdemo%s.so", bits);
    void* h2 = dlopen(p2, RTLD_NOW);
    const char* e = h2 ? "" : dlerror();
    snprintf(note, sizeof(note), "%s", e ? e : "");
    check("dlopen a library that needs another (DT_NEEDED)", h2 != NULL, note);
    if (!h2) return;
    int (*twice)(int, int) = (int (*)(int, int))dlsym(h2, "demo2_twice_sum");
    check("dlsym, and a call across the two libraries", twice && twice(3, 4) == 14, "");

    void* h1 = dlopen(p1, RTLD_NOW);                  /* (loaded already: the same one) */
    int (*ran)(void) = (int (*)(void))dlsym(h1, "demo_ctor_ran");
    int* counter = (int*)dlsym(h1, "demo_counter");
    check("its constructor ran, its data is there", h1 && ran && ran() == 1 && counter && *counter == 105, "");

    int (*call_app)(int) = (int (*)(int))dlsym(h1, "demo_call_app");
    char* (*fmt)(int) = (char* (*)(int))dlsym(h1, "demo_format");
    char* s = fmt ? fmt(7) : NULL;
    snprintf(note, sizeof(note), "%s", s ? s : "(none)");
    check("the library calls the C library and the app", call_app && call_app(5) == 12 && s && !strcmp(s, "value=7 len=3"), note);
    free(s);

    Dl_info di;
    int (*add)(int, int) = (int (*)(int, int))dlsym(h1, "demo_add");
    int ok = add && dladdr((void*)add, &di) && di.dli_sname && !strcmp(di.dli_sname, "demo_add") && strstr(di.dli_fname, p1);
    int objs = 0;
    dl_iterate_phdr(count_objs, &objs);
    snprintf(note, sizeof(note), "%d objects loaded", objs);
    check("dladdr names the function, dl_iterate_phdr lists them", ok && objs >= 3, note);

    ok = dlsym(RTLD_DEFAULT, "malloc") == (void*)malloc && !dlsym(h1, "no_such_function") && dlerror() &&
         !dlopen("/no/such/library.so", RTLD_NOW) && dlerror();
    check("RTLD_DEFAULT finds the C library; missing things fail with dlerror", ok, "");
    check("dlclose", dlclose(h1) == 0 && dlclose(h2) == 0, "");
}

/* ── files ──────────────────────────────────────────────────────── */

/* mkdir's errno: Java's Files.createDirectories takes a folder that is
 * there by EEXIST, and gave up on Banana OS before it was set */
/* the time: UTC from time(), the zone's offset in localtime(), back with mktime() */
static void t_time(void) {
    time_t now = time(NULL);
    struct tm g, l;
    gmtime_r(&now, &g);
    localtime_r(&now, &l);
    long diff = (long)(timegm(&l) - now);             /* (the local fields read as UTC: now + offset) */
    char note[96];
    snprintf(note, sizeof(note), "offset %ld s, gmtoff %ld, %s", diff, l.tm_gmtoff, l.tm_zone ? l.tm_zone : "-");
    check("localtime() = UTC + tm_gmtoff", now > 1700000000 && diff == l.tm_gmtoff && diff % 900 == 0, note);
    struct tm c = l;
    check("mktime(localtime(t)) == t", mktime(&c) == now, "");
    char z[16];
    strftime(z, sizeof(z), "%z", &l);
    long a = l.tm_gmtoff < 0 ? -l.tm_gmtoff : l.tm_gmtoff;
    char want[16];
    snprintf(want, sizeof(want), "%c%02ld%02ld", l.tm_gmtoff < 0 ? '-' : '+', a / 3600, a / 60 % 60);
    check("strftime %z", !strcmp(z, want), z);
    tzset();
    check("tzset: timezone is minus the winter offset", timezone == -(l.tm_gmtoff - (l.tm_isdst ? 3600 : 0)), "");

    /* the wall clock never runs backwards (across the clock chip's seconds) */
    long long last_tv = 0, last_ts = 0;
    int back = 0;
    unsigned t0 = banana_ticks();
    while (banana_ticks() - t0 < 2500) {
        struct timeval tv;
        struct timespec ts;
        gettimeofday(&tv, NULL);
        clock_gettime(CLOCK_REALTIME, &ts);
        long long a1 = (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000, a2 = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        if (a1 < last_tv || a2 < last_ts) back++;
        last_tv = a1;
        last_ts = a2;
    }
    snprintf(note, sizeof(note), "%d steps back in 2.5 s", back);
    check("gettimeofday / CLOCK_REALTIME never go back", back == 0, note);
}

static void t_files(void) {
    const char* home = getenv("HOME");
    char dir[256], sub[300], file[300];
    snprintf(dir, sizeof(dir), "%s/posixtest-dir", home && *home ? home : "/home/banana");
    snprintf(sub, sizeof(sub), "%s/missing/deeper", dir);
    snprintf(file, sizeof(file), "%s/a-file", dir);
    rmdir(dir);
    int made = mkdir(dir, 0755) == 0;
    errno = 0;
    int again = mkdir(dir, 0755);
    check("mkdir, and again: EEXIST", made && again == -1 && errno == EEXIST, "");
    errno = 0;
    int deep = mkdir(sub, 0755);
    int e1 = errno;
    FILE* f = fopen(file, "w");
    if (f) fclose(f);
    char under[340];
    snprintf(under, sizeof(under), "%s/x", file);
    errno = 0;
    int nd = mkdir(under, 0755);
    check("mkdir with no parent: ENOENT; under a file: ENOTDIR", deep == -1 && e1 == ENOENT && nd == -1 && errno == ENOTDIR, "");
    errno = 0;
    int od = open(file, O_RDONLY | O_DIRECTORY);
    check("open(a file, O_DIRECTORY): ENOTDIR", od == -1 && errno == ENOTDIR, "");
    if (od >= 0) close(od);

    /* ftruncate / truncate shrink a file (build 247: editors save that way) */
    f = fopen(file, "w");
    if (f) { fputs("0123456789", f); fclose(f); }
    int tf = open(file, O_RDWR);
    struct stat ts1, ts2, ts3;
    char tb[16] = "";
    int t1 = tf >= 0 && ftruncate(tf, 4) == 0 && fstat(tf, &ts1) == 0 && pread(tf, tb, sizeof tb, 0) == 4;
    int t2 = tf >= 0 && ftruncate(tf, 8) == 0 && fstat(tf, &ts2) == 0;
    char tz[8] = { 1 };
    int t3 = tf >= 0 && pread(tf, tz, 8, 0) == 8 && !memcmp(tz, "0123\0\0\0\0", 8);
    if (tf >= 0) close(tf);
    int t4 = truncate(file, 2) == 0 && stat(file, &ts3) == 0 && ts3.st_size == 2;
    check("ftruncate shorter, longer (zeros); truncate", t1 && ts1.st_size == 4 && !memcmp(tb, "0123", 4) && t2 && ts2.st_size == 8 && t3 && t4, "");
    char dt[] = "/tmp/posixtest-XXXXXX";
    struct stat ds;
    char* md = mkdtemp(dt);
    check("mkdtemp makes a new folder", md && stat(md, &ds) == 0 && S_ISDIR(ds.st_mode) && rmdir(md) == 0, md ? md : strerror(errno));
    iconv_t ic = iconv_open("UTF-16LE", "UTF-8");
    char icin[] = "a\xc3\xa9", icout[8], *ip = icin, *op = icout;
    size_t il = 3, ol = sizeof icout;
    int iok = ic != (iconv_t)-1 && iconv(ic, &ip, &il, &op, &ol) == 0 && op - icout == 4 && !memcmp(icout, "a\0\xe9\0", 4);
    if (ic != (iconv_t)-1) iconv_close(ic);
    ic = iconv_open("ASCII", "UTF-8");
    ip = icin + 1; il = 2; op = icout; ol = sizeof icout;
    int ibad = ic != (iconv_t)-1 && iconv(ic, &ip, &il, &op, &ol) == (size_t)-1 && errno == EILSEQ;
    if (ic != (iconv_t)-1) iconv_close(ic);
    check("iconv: UTF-8 to UTF-16LE; to ASCII: EILSEQ", iok && ibad, "");
    struct protoent* pe = getprotobyname("tcp");
    int tcp = pe ? pe->p_proto : -1;                    /* (both answer in one static struct) */
    struct protoent* pn = getprotobynumber(17);
    check("getprotobyname / getprotobynumber", tcp == 6 && pn && !strcmp(pn->p_name, "udp"), "");

    /* hard links (API version 29): two names, one file */
    char other[340], sub2[340];
    snprintf(other, sizeof(other), "%s/b-link", dir);
    snprintf(sub2, sizeof(sub2), "%s/sub", dir);
    mkdir(sub2, 0755);
    snprintf(sub2, sizeof(sub2), "%s/sub/c-link", dir);
    f = fopen(file, "w");
    if (f) { fputs("one", f); fclose(f); }
    struct stat sa, sb;
    int l1 = link(file, other), l2 = link(other, sub2);
    int st1 = stat(file, &sa) == 0 && stat(sub2, &sb) == 0;
    char note[96];
    snprintf(note, sizeof(note), "nlink %d, ino %ld / %ld", st1 ? (int)sa.st_nlink : -1, st1 ? (long)sa.st_ino : -1L, st1 ? (long)sb.st_ino : -1L);
    check("link() twice: 3 names, the same inode", l1 == 0 && l2 == 0 && st1 && sa.st_nlink == 3 && sa.st_ino == sb.st_ino, note);
    f = fopen(other, "a");
    if (f) { fputs(" two", f); fclose(f); }
    char got[32] = "";
    f = fopen(sub2, "r");
    if (f) { if (!fgets(got, sizeof(got), f)) got[0] = 0; fclose(f); }
    check("written through one name, read through another", !strcmp(got, "one two"), got);
    int rs = rename(file, other);                       /* (two names of one file: nothing happens) */
    int un = unlink(file);
    got[0] = 0;
    f = fopen(other, "r");
    if (f) { if (!fgets(got, sizeof(got), f)) got[0] = 0; fclose(f); }
    int st2 = stat(other, &sa) == 0;
    check("rename onto its own other name, unlink one: the data stays", rs == 0 && un == 0 && st2 && sa.st_nlink == 2 && !strcmp(got, "one two"), got);
    errno = 0;
    int e_ex = link(other, sub2) == -1 && errno == EEXIST;
    errno = 0;
    int e_dir = link(dir, file) == -1 && errno == EPERM;
    errno = 0;
    int e_no = link(file, file) == -1 && errno == ENOENT;
    check("link: EEXIST, EPERM for a folder, ENOENT", e_ex && e_dir && e_no, "");

    /* the access and modification times apart (utimensat, UTIME_OMIT) */
    struct timespec ts[2] = { { 1577934245, 0 }, { 0, UTIME_OMIT } };
    int u1 = utimensat(AT_FDCWD, other, ts, 0);
    ts[0].tv_nsec = UTIME_OMIT; ts[1].tv_sec = 1609556645; ts[1].tv_nsec = 0;
    int u2 = utimensat(AT_FDCWD, other, ts, 0);
    int st3 = stat(sub2, &sa) == 0;
    snprintf(note, sizeof(note), "atime %ld, mtime %ld", st3 ? (long)sa.st_atime : -1L, st3 ? (long)sa.st_mtime : -1L);
    check("utimensat: atime and mtime each kept (all names)", u1 == 0 && u2 == 0 && st3 && sa.st_atime == 1577934245 && sa.st_mtime == 1609556645, note);
    unlink(other);
    unlink(sub2);
    snprintf(sub2, sizeof(sub2), "%s/sub", dir);
    rmdir(sub2);
    remove(file);
    rmdir(dir);
}

/* ── memory: posix_memalign next to malloc/free ───────────────────── */

#define MEM_THREADS 4
#define MEM_ROUNDS  100000

/* aligned and plain blocks mixed, kept a while and freed, from several threads at once */
static void* mem_worker(void* arg) {
    unsigned seed = (unsigned)(long)arg * 2654435761u + 1;
    void* keep[64] = { 0 };
    long bad = 0;
    for (int i = 0; i < MEM_ROUNDS; i++) {
        seed = seed * 1103515245u + 12345u;
        int k = (int)(seed >> 8) & 63;
        if (keep[k]) {
            if (*(unsigned char*)keep[k] != (unsigned char)k) bad++;
            free(keep[k]);
            keep[k] = NULL;
        }
        size_t align = (size_t)16 << ((seed >> 20) & 7);          /* 16 .. 2048 */
        void* p = NULL;
        if ((seed >> 4) & 1) { if (posix_memalign(&p, align, 24 + (seed & 255))) p = NULL; }
        else p = malloc(24 + (seed & 255));
        if (!p || ((seed >> 4) & 1 && ((uintptr_t)p & (align - 1)))) { bad++; continue; }
        *(unsigned char*)p = (unsigned char)k;
        keep[k] = p;
    }
    for (int k = 0; k < 64; k++) free(keep[k]);
    return (void*)bad;
}

static void t_memory(void) {
    printf("memory:\n");
    int ok = 1;
    for (size_t a = 32; a <= 4096; a *= 2) {
        void* p = NULL;
        if (posix_memalign(&p, a, 100) || ((uintptr_t)p & (a - 1))) { ok = 0; break; }
        memset(p, 0x5a, 100);
        free(p);
    }
    check("posix_memalign 32 .. 4096: aligned, usable, freed", ok, NULL);

    void* p = NULL;
    ok = posix_memalign(&p, 64, 50) == 0;
    if (ok) { memset(p, 7, 50); p = realloc(p, 5000); }
    ok = ok && p && ((unsigned char*)p)[0] == 7 && ((unsigned char*)p)[49] == 7;
    free(p);
    check("realloc of an aligned block keeps its bytes", ok, NULL);

    enum { N = 20000 };
    void** v = malloc(N * sizeof(void*));
    ok = v != NULL;
    for (int i = 0; ok && i < N; i++) {
        if (posix_memalign(&v[i], 32 << (i % 4), 40)) { ok = 0; break; }
        *(int*)v[i] = i;
    }
    for (int i = 0; ok && i < N; i++) {
        int j = (int)(((unsigned)i * 7919u) % N);            /* (another order than they came) */
        if (*(int*)v[j] != j) ok = 0;
        free(v[j]);
    }
    free(v);
    check("20000 aligned blocks at once, freed in another order", ok, NULL);

    pthread_t t[MEM_THREADS];
    unsigned t0 = banana_ticks();
    for (long i = 0; i < MEM_THREADS; i++) pthread_create(&t[i], NULL, mem_worker, (void*)i);
    long bad = 0;
    for (int i = 0; i < MEM_THREADS; i++) { void* r; pthread_join(t[i], &r); bad += (long)r; }
    char note[64];
    snprintf(note, sizeof(note), "%d threads x %d, %u ms", MEM_THREADS, MEM_ROUNDS, banana_ticks() - t0);
    check("aligned and plain blocks from several threads at once", bad == 0, note);
}


/* ── processes: fork, exec, wait (API version 26) ─────────────────── */

/* descriptors along a socket pair (SCM_RIGHTS) and memory files
 * (memfd_create, MAP_SHARED) - what Ladybird's processes share with */
static __attribute__((unused)) int send_fds(int s, const char* msg, const int* fds, int n) {
    char ctl[CMSG_SPACE(4 * sizeof(int))];
    struct iovec io = { (void*)msg, strlen(msg) };
    struct msghdr m;
    memset(&m, 0, sizeof(m));
    memset(ctl, 0, sizeof(ctl));
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    if (n) {
        m.msg_control = ctl;
        m.msg_controllen = CMSG_SPACE((size_t)n * sizeof(int));
        struct cmsghdr* c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN((size_t)n * sizeof(int));
        memcpy(CMSG_DATA(c), fds, (size_t)n * sizeof(int));
    }
    return (int)sendmsg(s, &m, 0);
}

/* bytes read into buf; *n: the descriptors that came (at most 4), *flags msg_flags */
static __attribute__((unused)) int recv_fds(int s, char* buf, int cap, int* fds, int* n, int* flags, int room) {
    char ctl[CMSG_SPACE(4 * sizeof(int))];
    struct iovec io = { buf, (size_t)cap };
    struct msghdr m;
    memset(&m, 0, sizeof(m));
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = ctl;
    m.msg_controllen = CMSG_LEN((size_t)room * sizeof(int));
    int r = (int)recvmsg(s, &m, 0);
    *n = 0;
    *flags = m.msg_flags;
    for (struct cmsghdr* c = CMSG_FIRSTHDR(&m); r >= 0 && c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            int k = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            memcpy(fds + *n, CMSG_DATA(c), (size_t)k * sizeof(int));
            *n += k;
        }
    return r;
}

static void t_ipc(void) {
    printf("IPC: memory files, descriptors along socket pairs\n");
#ifdef __x86_64__
    char b[64], note[96] = "";
    struct stat st;
    /* a memory file: written, read back, ftruncate'd, stat'ed */
    int mf = memfd_create("posixtest", MFD_CLOEXEC);
    int ok = mf >= 0 && write(mf, "hello", 5) == 5 && lseek(mf, 0, SEEK_SET) == 0 && read(mf, b, 8) == 5 && !memcmp(b, "hello", 5);
    ok = ok && ftruncate(mf, 3 * 4096) == 0 && fstat(mf, &st) == 0 && st.st_size == 3 * 4096 && S_ISREG(st.st_mode);
    ok = ok && (fcntl(mf, F_GETFD) & FD_CLOEXEC);
    snprintf(note, sizeof(note), "fd %d, size %lld", mf, (long long)st.st_size);
    check("memfd_create: write, read, ftruncate, fstat, close-on-exec", ok, note);
    /* two shared mappings: one's writes in the other at once */
    char* m1 = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mf, 0);
    char* m2 = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mf, 4096);
    ok = m1 != MAP_FAILED && m2 != MAP_FAILED && !memcmp(m1, "hello", 5);
    if (ok) {
        strcpy(m1 + 4096, "shared");
        ok = !strcmp(m2, "shared") && pread(mf, b, 6, 4096) == 6 && !memcmp(b, "shared", 6);
        m2[100] = 'Z';
        ok = ok && m1[4096 + 100] == 'Z';
    }
    char* past = mmap(NULL, 4096, PROT_READ, MAP_SHARED, mf, 3 * 4096);               /* past its end: addresses only (none before build 616) */
    if (past != MAP_FAILED) munmap(past, 4096);
    ok = ok && ftruncate(mf, 4096) == -1 && errno == EBUSY;                           /* (mapped: no smaller) */
    check("MAP_SHARED: two mappings of a memory file are the same pages", ok, "");
    if (m2 != MAP_FAILED) munmap(m2, 4096);

    /* a socket pair: a message with two descriptors, a plain read never mixes them in */
    int sp[2], pp[2], got[4], n = 0, fl = 0;
    ok = socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0 && pipe(pp) == 0;
    int fds2[2] = { pp[1], mf };
    ok = ok && write(sp[0], "ab", 2) == 2 && send_fds(sp[0], "cd", fds2, 2) == 2 && write(sp[0], "ef", 2) == 2;
    ok = ok && recv_fds(sp[1], b, sizeof(b), got, &n, &fl, 4) == 2 && n == 0 && !memcmp(b, "ab", 2);
    ok = ok && recv_fds(sp[1], b, sizeof(b), got, &n, &fl, 4) == 4 && n == 2 && !memcmp(b, "cdef", 4) && !(fl & MSG_CTRUNC);
    ok = ok && got[0] != pp[1] && got[1] != mf;
    ok = ok && write(got[0], "x", 1) == 1 && read(pp[0], b, 1) == 1 && b[0] == 'x';             /* the same pipe */
    ok = ok && fstat(got[1], &st) == 0 && st.st_size == 3 * 4096;                               /* the same memory file */
    char* m3 = ok ? mmap(NULL, 4096, PROT_READ, MAP_SHARED, got[1], 4096) : MAP_FAILED;
    ok = ok && m3 != MAP_FAILED && !strcmp(m3, "shared");
    if (m3 != MAP_FAILED) munmap(m3, 4096);
    if (n == 2) { close(got[0]); close(got[1]); }
    snprintf(note, sizeof(note), "%d descriptors", n);
    check("sendmsg / recvmsg SCM_RIGHTS: a pipe's end and a memory file, at their byte", ok, note);
    /* fewer asked for than came: MSG_CTRUNC; a plain read closes them */
    ok = send_fds(sp[0], "g", fds2, 2) == 1 && recv_fds(sp[1], b, sizeof(b), got, &n, &fl, 1) == 1 && n == 1 && (fl & MSG_CTRUNC);
    if (n) close(got[0]);
    ok = ok && send_fds(sp[0], "h", fds2, 2) == 1 && read(sp[1], b, 8) == 1 && b[0] == 'h';
    close(pp[1]);
    ok = ok && read(pp[0], b, 1) == 0;                     /* (every copy of the write end closed: the end) */
    close(pp[0]);
    check("SCM_RIGHTS: too little room truncates (MSG_CTRUNC), a plain read closes them", ok, "");

    /* across processes: the child makes a memory file and passes it back */
    pid_t pid = fork();
    if (pid == 0) {
        close(sp[1]);
        int cm = memfd_create("child", 0);
        if (cm < 0 || ftruncate(cm, 65536) != 0) _exit(10);
        char* cmap = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, cm, 0);
        if (cmap == MAP_FAILED) _exit(11);
        strcpy(cmap + 60000, "from the child");
        if (send_fds(sp[0], "m", &cm, 1) != 1) _exit(12);
        close(cm);                                          /* (its mapping keeps the pages) */
        char c;
        if (read(sp[0], &c, 1) != 1) _exit(13);           /* the parent has written */
        _exit(strcmp(cmap + 100, "from the parent") ? 14 : 0);
    }
    int st2 = -1;
    ok = pid > 0 && recv_fds(sp[1], b, sizeof(b), got, &n, &fl, 4) == 1 && n == 1;
    char* pm = ok ? mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, got[0], 0) : MAP_FAILED;
    ok = ok && pm != MAP_FAILED && !strcmp(pm + 60000, "from the child");
    if (pm != MAP_FAILED) strcpy(pm + 100, "from the parent");
    ok = write(sp[1], "!", 1) == 1 && ok;
    ok = pid > 0 && waitpid(pid, &st2, 0) == pid && WIFEXITED(st2) && WEXITSTATUS(st2) == 0 && ok;
    if (pm != MAP_FAILED) munmap(pm, 65536);
    if (n) close(got[0]);
    snprintf(note, sizeof(note), "child status %#x", st2);
    check("fork: a child's memory file passed back, both write the same pages", ok, note);
    /* a socket pair's end passed along another to a child, which waits on it
     * with epoll and poll and answers there: how Ladybird opens a channel
     * after startup (IPC::Transport::create_paired, async_connect_to_web_ui) */
    int ch[2] = { -1, -1 }, pr[2] = { -1, -1 };
    ok = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ch) == 0;
    pid = ok ? fork() : -1;
    if (pid == 0) {
        close(ch[0]);
        struct pollfd pf = { ch[1], POLLIN, 0 };
        if (poll(&pf, 1, 10000) != 1) _exit(20);
        char cb[16], ctl[CMSG_SPACE(4 * sizeof(int))];
        struct iovec io = { cb, sizeof(cb) };
        struct msghdr m;
        memset(&m, 0, sizeof(m));
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        m.msg_control = ctl;
        m.msg_controllen = sizeof(ctl);
        if (recvmsg(ch[1], &m, MSG_CMSG_CLOEXEC | MSG_DONTWAIT) != 1) _exit(21);
        struct cmsghdr* c = CMSG_FIRSTHDR(&m);
        if (!c || c->cmsg_type != SCM_RIGHTS || c->cmsg_len != CMSG_LEN(sizeof(int))) _exit(22);
        int t;
        memcpy(&t, CMSG_DATA(c), sizeof(int));
        if (!(fcntl(t, F_GETFD) & FD_CLOEXEC)) _exit(23);
        if (fcntl(t, F_SETFL, fcntl(t, F_GETFL) | O_NONBLOCK) != 0) _exit(24);
        /* epoll with an eventfd beside it (Ladybird's poller) */
        int ep = epoll_create1(EPOLL_CLOEXEC), ev = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        struct epoll_event e1 = { EPOLLIN, { .u64 = 1 } }, e2 = { EPOLLIN | EPOLLRDHUP, { .u64 = 2 } }, got2[4];
        if (ep < 0 || ev < 0 || epoll_ctl(ep, EPOLL_CTL_ADD, ev, &e1) || epoll_ctl(ep, EPOLL_CTL_ADD, t, &e2)) _exit(25);
        int k = epoll_wait(ep, got2, 4, 10000);
        if (k != 1 || got2[0].data.u64 != 2 || !(got2[0].events & EPOLLIN)) _exit(26);
        if (read(t, cb, sizeof(cb)) != 4 || memcmp(cb, "ping", 4)) _exit(27);
        if (write(t, "pong", 4) != 4) _exit(28);
        /* and plain poll for the next */
        pf.fd = t;
        pf.revents = 0;
        if (poll(&pf, 1, 10000) != 1 || !(pf.revents & POLLIN)) _exit(29);
        if (read(t, cb, sizeof(cb)) != 3 || memcmp(cb, "bye", 3)) _exit(30);
        _exit(0);
    }
    int pongs = 0;
    st2 = -1;
    ok = ok && pid > 0 && socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pr) == 0;
    ok = ok && send_fds(ch[0], "c", &pr[1], 1) == 1;
    if (pr[1] >= 0) close(pr[1]);                         /* (only the child's copy now) */
    ok = ok && write(pr[0], "ping", 4) == 4;
    struct pollfd pp2 = { pr[0], POLLIN, 0 };
    ok = ok && poll(&pp2, 1, 10000) == 1 && read(pr[0], b, sizeof(b)) == 4 && !memcmp(b, "pong", 4) && ++pongs;
    ok = ok && write(pr[0], "bye", 3) == 3;
    ok = pid > 0 && waitpid(pid, &st2, 0) == pid && WIFEXITED(st2) && WEXITSTATUS(st2) == 0 && ok;
    if (pr[0] >= 0) close(pr[0]);
    if (ch[0] >= 0) { close(ch[0]); close(ch[1]); }
    snprintf(note, sizeof(note), "child status %#x, %d pong", st2, pongs);
    check("a socket pair's end passed to a child: epoll, poll and both ways on it", ok, note);

    /* a large message's payload, as Ladybird's IPC sends one: a memory file
     * written and sealed, passed along, and checked by the receiver (sealed,
     * its size, no holes) before it maps it read-only */
    int pm2 = memfd_create("payload", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    int seal4 = F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW;
    ok = pm2 >= 0 && fcntl(pm2, F_GET_SEALS) == 0 && ftruncate(pm2, 10000) == 0 && pwrite(pm2, "big message", 11, 9000) == 11;
    ok = ok && fcntl(pm2, F_ADD_SEALS, seal4 | F_SEAL_SEAL) == 0 && fcntl(pm2, F_GET_SEALS) == (seal4 | F_SEAL_SEAL);
    ok = ok && write(pm2, "x", 1) == -1 && ftruncate(pm2, 20000) == -1 && errno == EPERM;   /* (the write: EIO here) */
    ok = ok && fcntl(pm2, F_ADD_SEALS, F_SEAL_GROW) == -1 && errno == EPERM;
    ok = ok && mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, pm2, 0) == MAP_FAILED;
    int sp2[2] = { -1, -1 }, got2 = -1;
    ok = ok && socketpair(AF_UNIX, SOCK_STREAM, 0, sp2) == 0 && send_fds(sp2[0], "p", &pm2, 1) == 1;
    ok = ok && recv_fds(sp2[1], b, sizeof(b), &got2, &n, &fl, 1) == 1 && n == 1;
    ok = ok && (fcntl(got2, F_GET_SEALS) & seal4) == seal4 && fstat(got2, &st) == 0 && st.st_size == 10000 && st.st_blksize == 4096;
    ok = ok && lseek(got2, 0, SEEK_HOLE) == 10000 && lseek(got2, 5, SEEK_DATA) == 5 && lseek(got2, 10000, SEEK_HOLE) == -1 && errno == ENXIO;
    char* pm3 = ok ? mmap(NULL, 10000, PROT_READ, MAP_SHARED, got2, 0) : MAP_FAILED;
    ok = ok && pm3 != MAP_FAILED && !memcmp(pm3 + 9000, "big message", 11);
    if (pm3 != MAP_FAILED) munmap(pm3, 10000);
    /* without MFD_ALLOW_SEALING: sealed against seals, as on Linux */
    int pm4 = memfd_create("plain", 0);
    ok = ok && pm4 >= 0 && fcntl(pm4, F_GET_SEALS) == F_SEAL_SEAL && fcntl(pm4, F_ADD_SEALS, F_SEAL_WRITE) == -1 && errno == EPERM;
    if (pm4 >= 0) close(pm4);
    if (got2 >= 0) close(got2);
    if (pm2 >= 0) close(pm2);
    if (sp2[0] >= 0) { close(sp2[0]); close(sp2[1]); }
    check("a large message's memory file: sealed, passed, checked (SEEK_HOLE), mapped", ok, "");
    close(sp[0]);
    close(sp[1]);
    if (m1 != MAP_FAILED) munmap(m1, 3 * 4096);
    close(mf);
#else
    check("memory files and SCM_RIGHTS are 64-bit only", 1, "");
#endif
}

/* numbers for the IPC above: socket pair round trips, with a descriptor
 * each, and 8 MiB through a pipe against a memory file both map */
static __attribute__((unused)) long long now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void t_ipcbench(void) {
#ifdef __x86_64__
    enum { ROUNDS = 1000, BIG = 8 << 20 };
    int sp[2];
    char c = 0, b[8];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp)) return;
    pid_t pid = fork();
    if (pid == 0) {                                         /* echoes bytes; with a descriptor: closes it */
        close(sp[0]);                                       /* (else the parent's close never ends it here) */
        for (;;) {
            int got[4], n = 0, fl = 0;
            int r = recv_fds(sp[1], b, 1, got, &n, &fl, 4);
            if (r <= 0) _exit(0);
            for (int i = 0; i < n; i++) close(got[i]);
            if (write(sp[1], b, 1) != 1) _exit(1);
        }
    }
    long long t0 = now_us();
    for (int i = 0; i < ROUNDS; i++) if (write(sp[0], "p", 1) != 1 || read(sp[0], &c, 1) != 1) break;
    long long t1 = now_us();
    int mf = memfd_create("bench", 0);
    for (int i = 0; i < ROUNDS; i++) if (send_fds(sp[0], "f", &mf, 1) != 1 || read(sp[0], &c, 1) != 1) break;
    long long t2 = now_us();
    printf("ipc-bench pingpong-us %lld fdpass-us %lld\n", t1 - t0, t2 - t1);
    fflush(stdout);
    close(sp[0]);
    waitpid(pid, NULL, 0);
    close(sp[1]);

    /* 8 MiB: written into a pipe and read out, against written into a mapping the reader shares */
    char* src = malloc(BIG), * dst = malloc(BIG);
    int pp[2];
    long long t3 = 0, t4 = 0, t5 = 0;
    if (src && dst && pipe(pp) == 0) {
        memset(src, 7, BIG);
        memset(dst, 0, BIG);                                /* (its pages there: the copies timed, not the faults) */
        t3 = now_us();
        pid = fork();
        if (pid == 0) {
            close(pp[0]);
            for (size_t at = 0; at < BIG;) { ssize_t w = write(pp[1], src + at, BIG - at); if (w <= 0) _exit(1); at += (size_t)w; }
            _exit(0);
        }
        close(pp[1]);
        for (size_t at = 0; at < BIG;) { ssize_t r = read(pp[0], dst + at, BIG - at); if (r <= 0) break; at += (size_t)r; }
        waitpid(pid, NULL, 0);
        close(pp[0]);
        t4 = now_us();
        printf("ipc-bench pipe8m-us %lld\n", t4 - t3);
        fflush(stdout);
        if (ftruncate(mf, BIG) == 0) {
            char* m = mmap(NULL, BIG, PROT_READ | PROT_WRITE, MAP_SHARED, mf, 0);
            pid = fork();
            if (pid == 0) {                                 /* (fork leaves the mapping with the parent: the child maps it again) */
                char* cm = mmap(NULL, BIG, PROT_READ | PROT_WRITE, MAP_SHARED, mf, 0);
                if (cm == MAP_FAILED) _exit(1);
                memcpy(cm, src, BIG);
                _exit(0);
            }
            waitpid(pid, NULL, 0);
            if (m != MAP_FAILED) { memcpy(dst, m, BIG); munmap(m, BIG); }
            t5 = now_us();
        }
    }
    close(mf);
    free(src);
    free(dst);
    printf("ipc-bench memfd8m-us %lld\n", t5 - t4);
#endif
}

#define SELF "/apps/posixtest/app-x86_64"       /* (posixtest, as the App Store installed it) */

/* posixtest run by the checks below (execve, posix_spawn) */
static int child_mode(int argc, char** argv) {
    if (!strcmp(argv[1], "child-echo")) {
        const char* v = getenv("BANANA_TEST");
        printf("%s %s %d\n", argc > 2 ? argv[2] : "?", v ? v : "none", isatty(1));
        return 0;
    }
    if (!strcmp(argv[1], "child-exit")) return argc > 2 ? atoi(argv[2]) : 0;
    if (!strcmp(argv[1], "child-fd")) {                   /* a descriptor close-on-exec closed: 0 */
        int fd = argc > 2 ? atoi(argv[2]) : -1;
        return fcntl(fd, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
    }
    return 99;
}

static void t_proc(void) {
    printf("processes: fork, exec, wait\n");
#ifdef __x86_64__
    char note[96] = "";
    int st = -1;
    pid_t me = getpid();

    pid_t pid = fork();
    if (pid == 0) _exit(42);
    pid_t w = waitpid(pid, &st, 0);
    snprintf(note, sizeof(note), "pid %d, status %#x", (int)pid, st);
    check("fork: the child exits 42, waitpid gets it", pid > 0 && pid != me && w == pid && WIFEXITED(st) && WEXITSTATUS(st) == 42, note);

    static int in_data = 1;
    volatile int on_stack = 7;
    char* in_heap = malloc(64);
    strcpy(in_heap, "parent");
    pid = fork();
    if (pid == 0) {
        int ok = in_data == 1 && on_stack == 7 && !strcmp(in_heap, "parent") && getppid() == me && getpid() != me;
        in_data = 2;
        on_stack = 8;
        strcpy(in_heap, "child");
        _exit(ok && in_data == 2 && on_stack == 8 && !strcmp(in_heap, "child") ? 0 : 1);
    }
    waitpid(pid, &st, 0);
    check("copy-on-write: the child sees the parent's memory, its own writes stay its own",
          WIFEXITED(st) && WEXITSTATUS(st) == 0 && in_data == 1 && on_stack == 7 && !strcmp(in_heap, "parent"), "");
    free(in_heap);

    int pp[2];
    pipe(pp);
    pid = fork();
    if (pid == 0) {
        close(pp[0]);
        char b[1000];
        for (int i = 0; i < 100; i++) { memset(b, 'a' + i % 26, sizeof(b)); write(pp[1], b, sizeof(b)); }
        _exit(0);
    }
    close(pp[1]);
    long total = 0;
    int same = 1;
    char b[4096];
    ssize_t n;
    while ((n = read(pp[0], b, sizeof(b))) > 0) {
        for (ssize_t i = 0; i < n; i++) if (b[i] != 'a' + (int)((total + i) / 1000) % 26) same = 0;
        total += n;
    }
    close(pp[0]);
    waitpid(pid, &st, 0);
    snprintf(note, sizeof(note), "%ld bytes", total);
    check("a pipe from the child: 100 KB in order, then the end", total == 100000 && same && WIFEXITED(st), note);

    pipe(pp);
    pid = fork();
    if (pid == 0) {
        dup2(pp[1], 1);
        close(pp[0]);
        close(pp[1]);
        char* av[] = { "posixtest", "child-echo", "hello", NULL };
        char* ev[] = { "BANANA_TEST=yes", NULL };
        execve(SELF, av, ev);
        _exit(127);
    }
    close(pp[1]);
    char out[64] = "";
    size_t got = 0;
    while (got < sizeof(out) - 1 && (n = read(pp[0], out + got, sizeof(out) - 1 - got)) > 0) got += (size_t)n;
    out[got] = 0;
    close(pp[0]);
    waitpid(pid, &st, 0);
    snprintf(note, sizeof(note), "it wrote \"%.40s\", status %#x", out, st);
    check("execve: the new program gets argv and envp, its stdout is the pipe", !strcmp(out, "hello yes 0\n") && WIFEXITED(st) && WEXITSTATUS(st) == 0, note);

    errno = 0;
    char* nav[] = { "nothing", NULL };
    int r = execve("/no/such/program", nav, environ);
    check("execve of a missing file: ENOENT, and the caller goes on", r == -1 && errno == ENOENT, "");

    pid = fork();
    if (pid == 0) for (;;) sched_yield();
    usleep(50000);
    int none = waitpid(pid, &st, WNOHANG);
    kill(pid, SIGTERM);
    w = waitpid(pid, &st, 0);
    snprintf(note, sizeof(note), "WNOHANG %d, status %#x", none, st);
    check("kill(child, SIGTERM): it ends by the signal; WNOHANG before: 0", none == 0 && w == pid && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM, note);
    errno = 0;
    check("waitpid with no child left: ECHILD", waitpid(-1, &st, 0) == -1 && errno == ECHILD, "");

    char* sav[] = { "posixtest", "child-exit", "3", NULL };
    pid = -1;
    int e = posix_spawn(&pid, SELF, NULL, NULL, sav, environ);
    w = waitpid(pid, &st, 0);
    char* bad[] = { "x", NULL };
    pid_t p2 = 0;
    int e2 = posix_spawn(&p2, "/no/such/program", NULL, NULL, bad, environ);
    snprintf(note, sizeof(note), "spawn %d, status %#x, missing: %d", e, st, e2);
    check("posix_spawn: the program's exit code; a missing one: ENOENT", e == 0 && w == pid && WIFEXITED(st) && WEXITSTATUS(st) == 3 && e2 == ENOENT, note);

    int keep = open("/tmp/pt-cloexec", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    char fdarg[16];
    snprintf(fdarg, sizeof(fdarg), "%d", keep);
    char* cav[] = { "posixtest", "child-fd", fdarg, NULL };
    e = posix_spawn(&pid, SELF, NULL, NULL, cav, environ);
    w = waitpid(pid, &st, 0);
    close(keep);
    unlink("/tmp/pt-cloexec");
    check("O_CLOEXEC: the descriptor is gone in the program exec started", keep >= 0 && e == 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0, "");

    pid = fork();
    if (pid == 0) {
        int ok = setpgid(0, 0) == 0 && getpgrp() == getpid() && getsid(0) == getsid(getppid());
        _exit(ok ? 0 : 1);
    }
    waitpid(pid, &st, 0);
    check("setpgid(0, 0) in the child: its own group, the same session", WIFEXITED(st) && WEXITSTATUS(st) == 0, "");

    /* 20 children at once, each a pipe's writer: every one is waited for */
    int fds[20];
    pid_t kids[20];
    int made = 0;
    for (int i = 0; i < 20; i++) {
        int q[2];
        if (pipe(q)) break;
        pid_t k = fork();
        if (k == 0) { close(q[0]); char c = (char)('A' + i); write(q[1], &c, 1); _exit(i); }
        close(q[1]);
        if (k < 0) { close(q[0]); break; }
        fds[made] = q[0];
        kids[made++] = k;
    }
    int good = made == 20;
    for (int i = 0; i < made; i++) {
        char c = 0;
        if (read(fds[i], &c, 1) != 1 || c != 'A' + i) good = 0;
        close(fds[i]);
        if (waitpid(kids[i], &st, 0) != kids[i] || WEXITSTATUS(st) != i) good = 0;
    }
    snprintf(note, sizeof(note), "%d made", made);
    check("20 children at once, each through its own pipe", good, note);
#else
    errno = 0;
    check("fork: not on the 32-bit system (ENOSYS)", fork() == -1 && errno == ENOSYS, "");
#endif
}

/* ── terminals: ptys, termios, job control (API version 27) ────────── */

/* all a pty's master has to say within ms (or until n bytes) */
static size_t master_drain(int m, char* out, size_t cap, int ms) {
    size_t got = 0;
    long until = ms_now() + ms;
    while (got < cap - 1 && ms_now() < until) {
        struct pollfd pf = { m, POLLIN, 0 };
        if (poll(&pf, 1, 20) <= 0) continue;
        ssize_t n = read(m, out + got, cap - 1 - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    out[got] = 0;
    return got;
}

static void t_tty(void) {
    printf("terminals: ptys, termios, job control\n");
    char note[128] = "", b[256];
    int m = -1, s = -1;
    char name[64] = "";
    int r = openpty(&m, &s, name, NULL, NULL);
    snprintf(note, sizeof(note), "%s", name);
    check("openpty: a master and its slave, both terminals", r == 0 && isatty(m) && isatty(s) && !strncmp(name, "/dev/pts/", 9)
          && !strcmp(ttyname(s), name) && !strcmp(ptsname(m), name), note);

    write(m, "hi\r", 3);
    ssize_t n = read(s, b, sizeof(b));
    size_t e = master_drain(m, b + 64, 64, 100);
    check("canonical: the line typed, \\r made \\n, echoed as hi\\r\\n", n == 3 && !memcmp(b, "hi\n", 3) && e == 4 && !memcmp(b + 64, "hi\r\n", 4), "");

    write(s, "out\n", 4);
    e = master_drain(m, b, sizeof(b), 100);
    check("output: \\n becomes \\r\\n (OPOST, ONLCR)", e == 5 && !memcmp(b, "out\r\n", 5), "");

    struct termios t, keep;
    tcgetattr(s, &keep);
    t = keep;
    cfmakeraw(&t);
    tcsetattr(s, TCSANOW, &t);
    write(m, "a\x7f\x03", 3);
    n = read(s, b, sizeof(b));
    e = master_drain(m, b + 64, 64, 50);
    check("raw (cfmakeraw): every byte as typed, no echo, no signal", n == 3 && !memcmp(b, "a\x7f\x03", 3) && e == 0, "");
    tcsetattr(s, TCSANOW, &keep);

    struct winsize ws = { 40, 100, 0, 0 }, got;
    check("the window size: TIOCSWINSZ, then TIOCGWINSZ", ioctl(m, TIOCSWINSZ, &ws) == 0 && ioctl(s, TIOCGWINSZ, &got) == 0
          && got.ws_row == 40 && got.ws_col == 100, "");
    close(s);
    close(m);

#ifdef __x86_64__
    /* a shell's way: forkpty, the child in a session of its own on the slave
     * (stdout flushed first: a child writes what it inherited unwritten too -
     * this test's own output, when it goes to a file or a pipe) */
    fflush(stdout);
    pid_t pid = forkpty(&m, NULL, NULL, NULL);
    if (pid == 0) {
        char line[64];
        int ok = getsid(0) == getpid() && tcgetpgrp(0) == getpgrp() && isatty(0) && isatty(1);
        if (!fgets(line, sizeof(line), stdin)) _exit(3);
        for (char* c = line; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
        printf("%s %s", ok ? "OK" : "BAD", line);
        fflush(stdout);
        _exit(0);
    }
    write(m, "hello\n", 6);
    e = master_drain(m, b, sizeof(b), 2000);
    int st = -1;
    waitpid(pid, &st, 0);
    snprintf(note, sizeof(note), "it showed \"%.60s\"", b);
    check("forkpty: the child's session and terminal; it reads a line, writes back", strstr(b, "OK HELLO\r\n") != NULL && WIFEXITED(st), note);
    close(m);

    /* ^C typed: SIGINT for the foreground group */
    pid = forkpty(&m, NULL, NULL, NULL);
    if (pid == 0) for (;;) sched_yield();
    usleep(50000);
    write(m, "\x03", 1);
    st = -1;
    waitpid(pid, &st, 0);
    snprintf(note, sizeof(note), "status %#x", st);
    check("^C on the terminal: the foreground process gets SIGINT", WIFSIGNALED(st) && WTERMSIG(st) == SIGINT, note);
    close(m);

    /* ^Z: it stops (WUNTRACED), SIGCONT: it goes on (WCONTINUED) */
    pid = forkpty(&m, NULL, NULL, NULL);
    if (pid == 0) for (;;) sched_yield();
    usleep(50000);
    write(m, "\x1a", 1);
    st = -1;
    pid_t w = waitpid(pid, &st, WUNTRACED);
    int stopped = w == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGTSTP;
    kill(pid, SIGCONT);
    int st2 = -1;
    w = waitpid(pid, &st2, WCONTINUED);
    int cont = w == pid && WIFCONTINUED(st2);
    kill(pid, SIGKILL);
    int st3 = -1;
    waitpid(pid, &st3, 0);
    snprintf(note, sizeof(note), "%#x, %#x, %#x", st, st2, st3);
    check("^Z stops it (WUNTRACED), SIGCONT continues it (WCONTINUED), SIGKILL ends it", stopped && cont && WIFSIGNALED(st3) && WTERMSIG(st3) == SIGKILL, note);
    close(m);

    /* a background group reading the terminal: SIGTTIN stops it */
    pid = forkpty(&m, NULL, NULL, NULL);
    if (pid == 0) {
        pid_t g = fork();
        if (g == 0) {
            setpgid(0, 0);
            char c;
            read(0, &c, 1);
            _exit(9);
        }
        setpgid(g, g);
        int gs = -1;
        waitpid(g, &gs, WUNTRACED);
        int ok = WIFSTOPPED(gs) && WSTOPSIG(gs) == SIGTTIN;
        kill(g, SIGKILL);
        waitpid(g, NULL, 0);
        _exit(ok ? 0 : 1);
    }
    st = -1;
    waitpid(pid, &st, 0);
    check("a background group reading its terminal: SIGTTIN stops it", WIFEXITED(st) && WEXITSTATUS(st) == 0, "");
    close(m);

    /* the master goes: SIGHUP for the session */
    pid = forkpty(&m, NULL, NULL, NULL);
    if (pid == 0) for (;;) sched_yield();
    usleep(50000);
    close(m);
    st = -1;
    waitpid(pid, &st, 0);
    snprintf(note, sizeof(note), "status %#x", st);
    check("the master closed: SIGHUP ends the session's process", WIFSIGNALED(st) && WTERMSIG(st) == SIGHUP, note);
#endif

    /* /dev */
    int dn = open("/dev/null", O_RDWR), dz = open("/dev/zero", O_RDONLY);
    struct stat sn;
    memset(b, 1, 8);
    int ok = dn >= 0 && dz >= 0 && write(dn, "x", 1) == 1 && read(dn, b, 8) == 0 && read(dz, b, 8) == 8 && !b[0] && !b[7]
             && stat("/dev/null", &sn) == 0 && S_ISCHR(sn.st_mode) && fstat(dn, &sn) == 0 && S_ISCHR(sn.st_mode);
    close(dn);
    close(dz);
    errno = 0;
    int nt = open("/dev/tty", O_RDWR);
    check("/dev/null, /dev/zero (read, write, stat)", ok, "");
    (void)nt;
    if (nt >= 0) close(nt);
}
#ifdef __x86_64__
/* reads the master until want shows up (or ms pass): 1 if it did */
static int pty_expect(int m, char* out, size_t cap, const char* want, int ms) {
    size_t got = 0;
    long until = ms_now() + ms;
    out[0] = 0;
    while (got < cap - 1 && ms_now() < until) {
        struct pollfd pf = { m, POLLIN, 0 };
        if (poll(&pf, 1, 20) <= 0) continue;
        ssize_t n = read(m, out + got, cap - 1 - got);
        if (n <= 0) break;
        got += (size_t)n;
        out[got] = 0;
        if (strstr(out, want)) return 1;
    }
    return 0;
}

/* runs bash with argv, stdout into a pipe: its output in out, the status */
static int bash_run(char* const* argv, char* out, size_t cap) {
    int pp[2];
    if (pipe(pp) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pp[1], 1);
        dup2(pp[1], 2);
        close(pp[0]);
        close(pp[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pp[1]);
    size_t got = 0;
    ssize_t n;
    while (got < cap - 1 && (n = read(pp[0], out + got, cap - 1 - got)) > 0) got += (size_t)n;
    out[got] = 0;
    close(pp[0]);
    int st = -1;
    waitpid(pid, &st, 0);
    return st;
}

static void pty_type(int m, const char* s) { write(m, s, strlen(s)); }
#endif

/* what ported libraries ask the C library for (Ladybird's: uchar, random,
 * mremap, getauxval, syscall, ElfW, fd_set through <sys/time.h>) */
/* a constructor: crt0 runs the program's .init_array before main */
static int g_ctor_argc = -1;
__attribute__((constructor)) static void posixtest_ctor(int argc, char** argv, char** envp) {
    (void)argv; (void)envp;
    g_ctor_argc = argc;
}

static void t_libc(void) {
    printf("libc:\n");
    /* U+1F34C: UTF-8 -> UTF-16 (a surrogate pair) -> UTF-8 */
    const char* banana = "\xf0\x9f\x8d\x8c";
    char16_t u[2] = { 0, 0 };
    mbstate_t st;
    memset(&st, 0, sizeof st);
    size_t r1 = mbrtoc16(&u[0], banana, 4, &st), r2 = mbrtoc16(&u[1], banana + 4, 0, &st);
    char back[8] = { 0 };
    mbstate_t st2;
    memset(&st2, 0, sizeof st2);
    size_t w1 = c16rtomb(back, u[0], &st2), w2 = c16rtomb(back, u[1], &st2);
    check("mbrtoc16 / c16rtomb: a character outside the BMP and back",
          r1 == 4 && r2 == (size_t)-3 && u[0] == 0xd83c && u[1] == 0xdf4c && w1 == 0 && w2 == 4 &&
          !memcmp(back, banana, 4), NULL);
    char32_t c32 = 0;
    memset(&st, 0, sizeof st);
    check("mbrtoc32", mbrtoc32(&c32, banana, 4, &st) == 4 && c32 == 0x1f34c, NULL);

    srandom(42);
    long a = random(), b = random();
    srandom(42);
    int same = random() == a && random() == b;
    char state[128];                                   /* (srandom's own size: the same numbers) */
    char* old = initstate(42, state, sizeof state);
    long c = random();
    setstate(old);
    srandom(42);
    check("random / srandom / initstate / setstate: the same seed, the same numbers",
          same && a != b && a >= 0 && a <= 0x7fffffff && old && c == a, NULL);

    char* m = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int ok = m != MAP_FAILED;
    if (ok) {
        m[0] = 5;
        char* s = mremap(m, 16384, 8192, 0);
        errno = 0;
        char* g = mremap(s, 8192, 1 << 20, MREMAP_MAYMOVE);
        ok = s == m && s[0] == 5 && g == MAP_FAILED && errno == ENOMEM;
        munmap(s, 8192);
    }
    check("mremap: shrinks where it is, does not grow (ENOMEM)", ok, NULL);

    errno = 0;
    unsigned long pg = getauxval(AT_PAGESZ);
    unsigned long hw = getauxval(AT_SYSINFO_EHDR);
    check("getauxval: the page size; no vDSO (ENOENT)", pg == 4096 && hw == 0 && errno == ENOENT, NULL);

    char* sm = (char*)syscall(SYS_mmap, 0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ok = sm != MAP_FAILED && sm != NULL;
    if (ok) { sm[8191] = 1; ok = syscall(SYS_munmap, sm, 8192) == 0; }
    errno = 0;
    sigset_t none;
    sigemptyset(&none);
    ok = ok && syscall(SYS_rt_sigprocmask, ~0, &none, NULL, 8) == -1 && errno == EINVAL;
    check("syscall(): mmap, munmap, rt_sigprocmask (EINVAL)", ok, NULL);

    check("ElfW(), the auxiliary vector and version types; <linux/version.h>",
          sizeof(ElfW(Sym)) == (sizeof(void*) == 8 ? 24 : 16) && sizeof(ElfW(Versym)) == 2 &&
          sizeof(Elf64_auxv_t) == 16 && LINUX_VERSION_CODE < KERNEL_VERSION(3, 0, 0), NULL);
    fd_set fs;                                              /* (from <sys/time.h> too) */
    FD_ZERO(&fs);
    FD_SET(3, &fs);
    check("fd_set", FD_ISSET(3, &fs) && !FD_ISSET(4, &fs), NULL);
    /* FE_DFL_ENV: back to round to nearest */
    fesetround(FE_UPWARD);
    int up = fegetround();
    fesetenv(FE_DFL_ENV);
    check("fesetenv(FE_DFL_ENV)", up == FE_UPWARD && fegetround() == FE_TONEAREST, NULL);
    errno = 0;
    check("getspnam: no shadow file (or none to read)", !getspnam("root") && (errno == ENOENT || errno == EACCES), NULL);
    check("constructors run before main, given argc", g_ctor_argc >= 1, NULL);
    {
        /* F_GETLK: no lock in the way of a write lock (SQLite asks first) */
        int lf = open("/tmp/posixtest.lock", O_RDWR | O_CREAT | O_TRUNC, 0600);
        struct flock fl = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 1 };
        int r = lf >= 0 ? fcntl(lf, F_GETLK, &fl) : -1;
        struct flock wl = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 1 };
        int w = lf >= 0 ? fcntl(lf, F_SETLK, &wl) : -1;
        if (lf >= 0) { close(lf); unlink("/tmp/posixtest.lock"); }
        check("fcntl F_GETLK: unlocked, F_SETLK locks", r == 0 && fl.l_type == F_UNLCK && w == 0, NULL);
    }
}

static void t_bash(void) {
    printf("GNU bash\n");
#ifdef __x86_64__
    if (access("/bin/bash", X_OK) != 0) {
        printf("  (no /bin/bash: skipped)\n");
        return;
    }
    char out[1024], note[160];
    char* a1[] = { "/bin/bash", "-c", "echo $((6*7)) $(echo sub) | { read a b; echo $b-$a; }; x=( p q r ); echo ${#x[@]}", NULL };
    int st = bash_run(a1, out, sizeof(out));
    snprintf(note, sizeof(note), "\"%.80s\" %#x", out, st);
    check("bash -c: a pipeline into a group, $((...)), $(...), an array", !strcmp(out, "sub-42\n3\n") && WIFEXITED(st) && !WEXITSTATUS(st), note);

    char* a2[] = { "/bin/sh", "-c", "read l < <(printf 'ps\\n'); read h <<< here; trap 'echo trap-$l-$h' EXIT; (exit 3) & wait $!; echo w$?", NULL };
    st = bash_run(a2, out, sizeof(out));
    snprintf(note, sizeof(note), "\"%.80s\" %#x", out, st);
    check("sh -c: <(...), a here-string, a background job's status, an EXIT trap", !strcmp(out, "w3\ntrap-ps-here\n") && WIFEXITED(st), note);

    /* a #! script, run by execve */
    const char* script = "#!/bin/sh\nf() { echo \"script $1 $#\"; }\nf \"$@\"\nexit 5\n";
    int fd = open("/tmp/posixtest-bash.sh", O_WRONLY | O_CREAT | O_TRUNC, 0755);
    int wrote = fd >= 0 && write(fd, script, strlen(script)) == (ssize_t)strlen(script);
    if (fd >= 0) close(fd);
    char* a3[] = { "/tmp/posixtest-bash.sh", "x y", "z", NULL };
    st = wrote ? bash_run(a3, out, sizeof(out)) : -1;
    unlink("/tmp/posixtest-bash.sh");
    snprintf(note, sizeof(note), "\"%.80s\" %#x", out, st);
    check("a #!/bin/sh script run by execve: its arguments, exit 5", !strcmp(out, "script x y 2\n") && WIFEXITED(st) && WEXITSTATUS(st) == 5, note);

    /* interactive, on a terminal: line editing, history, ^C, job control */
    int m = -1;
    struct winsize ws = { 24, 80, 0, 0 };
    pid_t pid = forkpty(&m, NULL, NULL, &ws);
    if (pid == 0) {
        char* env[] = { "PS1=PT> ", "TERM=xterm", "HOME=/home/banana", "PATH=/bin", NULL };
        char* av[] = { "bash", "--norc", "--noprofile", "-i", NULL };
        execve("/bin/bash", av, env);
        _exit(127);
    }
    char b[4096];
    int ok = pty_expect(m, b, sizeof(b), "PT> ", 5000);
    snprintf(note, sizeof(note), "\"%.100s\"", b);
    check("bash -i on a pty: its prompt (PS1 from the environment)", ok, note);
    /* (the prompt comes with what a command wrote, often in the same read:
     * each wait is for both) */
    pty_type(m, "case $- in *m*) echo jc-on;; *) echo jc-off-$-;; esac\r");
    ok = pty_expect(m, b, sizeof(b), "jc-on\r\nPT> ", 5000);
    snprintf(note, sizeof(note), "\"%.100s\"", b);
    check("bash -i: job control on ($- has m)", ok, note);

    pty_type(m, "echo in-$((2+3))\r");
    ok = pty_expect(m, b, sizeof(b), "in-5\r\nPT> ", 5000);
    pty_type(m, "echo abX\x7f" "c\r");                      /* (a backspace) */
    int edit = pty_expect(m, b, sizeof(b), "\r\nabc\r\nPT> ", 5000);
    pty_type(m, "\x1b[A\r");                                /* up: the last line again */
    int hist = pty_expect(m, b, sizeof(b), "\r\nabc\r\nPT> ", 5000);
    snprintf(note, sizeof(note), "%d %d %d \"%.100s\"", ok, edit, hist, b);
    check("bash -i: a command, a backspace, the up arrow (history)", ok && edit && hist, note);

    pty_type(m, "echo before-^C\x03");                      /* ^C: the line dropped, a new prompt */
    ok = pty_expect(m, b, sizeof(b), "PT> ", 5000);
    pty_type(m, "read v &\r");                              /* a background job reading the terminal: stopped */
    pty_expect(m, b, sizeof(b), "\r\nPT> ", 5000);
    int stopped = 0;                                        /* (once it has tried to read) */
    for (int i = 0; i < 10 && !stopped; i++) {
        pty_type(m, "jobs\r");
        stopped = pty_expect(m, b, sizeof(b), "read v\r\nPT> ", 5000) && strstr(b, "Stopped");
    }
    pty_type(m, "kill -9 %1\r");                            /* (it dies once woken: bash says so at a prompt) */
    int killed = 0;
    for (int i = 0; i < 10 && !killed; i++) {
        killed = pty_expect(m, b, sizeof(b), "Killed", 1000);
        if (!killed) pty_type(m, "\r");
    }
    snprintf(note, sizeof(note), "%d %d %d \"%.100s\"", ok, stopped, killed, b);
    check("bash -i: ^C, a background job stopped by SIGTTIN (jobs), kill %1", ok && stopped && killed, note);

    pty_type(m, "exit 7\r");
    st = -1;
    long until = ms_now() + 3000;
    pid_t w = 0;
    while ((w = waitpid(pid, &st, WNOHANG)) == 0 && ms_now() < until) {
        master_drain(m, b, sizeof(b), 20);
    }
    if (w == 0) { kill(pid, SIGKILL); waitpid(pid, &st, 0); }
    snprintf(note, sizeof(note), "status %#x", st);
    check("bash -i: exit 7", w == pid && WIFEXITED(st) && WEXITSTATUS(st) == 7, note);
    close(m);
#else
    printf("  (64-bit only: skipped)\n");
#endif
}

/* the parts asked for (posixtest tty bash): none named, all of them */
static int g_argc;
static char** g_argv;
static int want(const char* part) {
    if (g_argc < 2) return 1;
    for (int i = 1; i < g_argc; i++) if (!strcmp(g_argv[i], part)) return 1;
    return 0;
}

int main(int argc, char** argv) {
    const char* only = argc > 1 ? argv[1] : NULL;
    if (only && !strncmp(only, "child-", 6)) return child_mode(argc, argv);
    g_argc = argc;
    g_argv = argv;
    if (want("mmap")) t_mmap();
    if (want("threads")) t_threads();
    if (want("sockets")) t_sockets();
    if (want("epoll")) t_epoll();
    if (want("signals")) t_signals();
    if (want("dlopen")) t_dlopen();
    if (want("files")) t_files();
    if (want("time")) t_time();
    if (want("memory")) t_memory();
    if (want("proc")) t_proc();
    if (want("ipc")) t_ipc();
    if (g_argc > 1 && want("ipcbench")) t_ipcbench();   /* (numbers: only when asked) */
    if (want("libc")) t_libc();
    if (want("tty")) t_tty();
    if (want("bash")) t_bash();
    printf("posixtest: %d passed, %d failed\n", g_ok, g_fail);
    return g_fail;
}
