/* SPDX-License-Identifier: BSD-2-Clause */
/* systest - the app half of `selftest` (a Banana OS shell command): each
 * mode is one check, and the exit code is the result (0 = it worked).
 *
 *   systest ring           0 if the app runs in user mode (ring 3)
 *   systest mem N [high]   allocates N MiB in 4 MiB pieces, fills and checks
 *                          every byte; with "high", every piece must lie above
 *                          4 GiB (the RAM the 64-bit kernel gives apps first)
 *   systest threads N      N threads at once, each one's result checked
 *   systest files N        N files open at once, written and read back
 *   systest cores          a thread per core calling malloc / free and a lock
 *                          over and over; exit code 100 + the cores it saw
 *   systest idle MS        waits MS milliseconds (for many apps at once)
 *   systest swap N MS      maps N MiB, fills every page (zeros, text, noise),
 *                          waits MS ms (selftest compresses it meanwhile:
 *                          kernel/zswap.c) and checks every byte again
 *   systest tlb            a thread per core maps, marks, write-protects and
 *                          unmaps pages of its own over and over: a fresh
 *                          page must read zero; exit code 100 + the cores seen
 *   systest pipe [MIB]     a thread writes MIB MiB (32) into a pipe, another
 *                          reads it, every byte checked; then 1 MiB in odd
 *                          small writes; then a ping-pong of one byte; prints
 *                          MB/s, the cores they used, the round trip
 *   systest pipes [N [MIB]]  N pipes at once (2), MIB MiB (16) through each,
 *                          a writer and a reader thread per pipe, every byte
 *                          checked: KB/s over all of them (one pipe's lock
 *                          against the others: kernel/kfile.c)
 *   systest calls [MS]     a thread per core makes the cheapest system call
 *                          (cpu_count) for MS ms (2000): calls a second in
 *                          all - what every call costs every core (kernel
 *                          data two cores write on one cache line)
 *   systest spin [MS]      a busy thread per core for MS ms (2000), no calls:
 *                          the work done, task switches and trips to the
 *                          first core per second (/proc/stat); with "join"
 *                          the main thread waits for them for ever (Ctrl+C)
 *   systest affinity       a thread allowed one core at a time: it stays there
 *   systest forkrace [N]   forks N times (100) while other threads read, write
 *                          and allocate: every thread sees what the others
 *                          wrote, no write is lost, no child waits for ever
 *   systest fsstat [MS]    a thread per core lists a folder and looks up its
 *                          files for MS ms (2000): lookups a second
 *   systest fdcalls [MS]   a thread per core: sigaction, pipe, write, fd_info,
 *                          dup, dup2, fcntl, fstat, close for MS ms (2000): calls a second
 *   systest smt [MS]       a busy thread per physical core: how often two share
 *                          one core's hyperthreads while another core is empty
 *   systest tcp [MIB]      MIB MiB through a loopback TCP connection, read with
 *                          recv() then read(): MB/s
 *   systest fetch IP PORT [MIB]  MIB MiB down from and up to a pattern server
 *                          (tools/tcp_pattern_server.py) through the network card
 *   systest wakelat [N [BUSY]]  how long a woken thread takes to run (N wakes,
 *                          BUSY spinning threads): median, 99%, longest
 *   systest hogN TEST...   TEST while a thread kept on core N spins (hog0:
 *                          does the work need core 0? hog1: the control)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <banana.h>
#include <sys/mman.h>
#include <stdint.h>
#include "banana_api.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>

static unsigned xs(unsigned* x) {
    *x ^= *x << 13; *x ^= *x >> 17; *x ^= *x << 5;
    return *x;
}

static int t_ring(void) {
#if defined(__x86_64__) || defined(__i386__)
    unsigned short cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    printf("code segment %#x: ring %d\n", cs, cs & 3);
    return (cs & 3) == 3 ? 0 : 1;
#else
    return 1;
#endif
}

#define PIECE (4u << 20)

/* Include ordinary page-sized blocks and aligned blocks: free/realloc must
 * never inspect bytes before an ordinary allocation's mapping. */
static int t_allocators(void) {
    static const size_t sizes[] = { 16, 32, 4096, 8192, 2u << 20 };
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        unsigned char* p = malloc(sizes[i]);
        if (!p) return 1;
        memset(p, 0x5A, sizes[i]);
        unsigned char* q = realloc(p, sizes[i] + 4096);
        if (!q) { free(p); return 1; }
        for (size_t k = 0; k < sizes[i]; k++)
            if (q[k] != 0x5A) { free(q); return 1; }
        free(q);
    }
    for (size_t align = 32; align <= 8192; align *= 2) {
        void* p;
        if (posix_memalign(&p, align, 257) || ((unsigned long)p & (align - 1))) return 1;
        memset(p, 0xA5, 257);
        /* Failed realloc must leave the old allocation available to free. */
        void* failed = realloc(p, (size_t)-1 / 2);
        if (failed) { free(failed); return 1; }
        unsigned char* q = realloc(p, 8193);
        if (!q) { free(p); return 1; }
        for (int k = 0; k < 257; k++)
            if (q[k] != 0xA5) { free(q); return 1; }
        free(q);
        if (posix_memalign(&p, align, 257)) return 1;
        free(p);
    }
    printf("ordinary and aligned malloc/realloc/free: ok\n");
    return 0;
}

static int t_mem(int mib, int high) {
    if (t_allocators()) return 4;
    int n = mib / 4 ? mib / 4 : 1;
    unsigned char** p = calloc((size_t)n, sizeof(*p));
    if (!p) return 1;
    int rc = 0, low = 0;
    for (int i = 0; i < n && !rc; i++) {
        p[i] = malloc(PIECE);
        if (!p[i]) { printf("piece %d: out of memory\n", i); rc = 1; break; }
        if (!((unsigned long long)(unsigned long)p[i] >> 32)) low++;     /* below 4 GiB */
        unsigned x = 1234u + (unsigned)i;
        for (unsigned k = 0; k < PIECE; k++) p[i][k] = (unsigned char)xs(&x);
    }
    for (int i = 0; i < n && !rc; i++) {
        unsigned x = 1234u + (unsigned)i;
        for (unsigned k = 0; k < PIECE; k++)
            if (p[i][k] != (unsigned char)xs(&x)) { printf("piece %d: byte %u changed\n", i, k); rc = 2; break; }
    }
    printf("%d MiB in %d pieces, %d of them below 4 GiB\n", n * 4, n, low);
    for (int i = 0; i < n; i++) free(p[i]);
    free(p);
    printf("all %d pieces freed\n", n);
    if (!rc && high && low) rc = 3;
    return rc;
}

static int worker(void* arg) {
    long id = (long)arg;
    unsigned x = (unsigned)id * 7919u + 1, sum = 0;
    for (int i = 0; i < 20000; i++) sum += xs(&x) & 0xFF;
    return (int)(sum % 1000) + (int)id * 1000;
}

static int return_value(void* arg) { return (int)(long)arg; }

static int t_threads(int n) {
    static const int values[] = { 0, 1, -1, 0x7FFFFFFF, (-0x7FFFFFFF - 1) };
    int bad = 0;
    for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        int id = banana_thread(return_value, (void*)(long)values[i]);
        int got = id > 0 ? banana_join(id) : 0;
        if (id <= 0 || got != values[i]) {
            printf("return-value check: got %d, wanted %d (thread %d)\n", got, values[i], id);
            bad++;
        }
    }
    int* ids = calloc((size_t)n, sizeof(int));
    if (!ids) return 1;
    int started = 0;
    for (int i = 0; i < n; i++) {
        ids[i] = banana_thread(worker, (void*)(long)i);
        if (ids[i] > 0) started++;
    }
    for (int i = 0; i < n; i++) {
        if (ids[i] <= 0) continue;
        int got = banana_join(ids[i]);
        unsigned x = (unsigned)i * 7919u + 1, sum = 0;
        for (int k = 0; k < 20000; k++) sum += xs(&x) & 0xFF;
        int want = (int)(sum % 1000) + i * 1000;
        if (got != want) {
            if (bad < 4) printf("thread %d: returned %d, wanted %d\n", i, got, want);
            bad++;
        }
    }
    printf("%d of %d threads started, %d wrong results\n", started, n, bad);
    free(ids);
    return started == n && !bad ? 0 : 1;
}

static int t_files(int n) {
    FILE** f = calloc((size_t)n, sizeof(FILE*));
    if (!f) return 1;
    char name[64];
    int opened = 0, bad = 0;
    for (int i = 0; i < n; i++) {
        snprintf(name, sizeof(name), "/tmp/systest-%d.txt", i);
        f[i] = fopen(name, "w");
        if (f[i]) { opened++; fprintf(f[i], "file %d\n", i); }
    }
    for (int i = 0; i < n; i++) if (f[i]) fclose(f[i]);
    for (int i = 0; i < n; i++) {
        char want[32], got[32] = "";
        snprintf(name, sizeof(name), "/tmp/systest-%d.txt", i);
        snprintf(want, sizeof(want), "file %d\n", i);
        FILE* r = fopen(name, "r");
        if (!r || !fgets(got, sizeof(got), r) || strcmp(got, want)) bad++;
        if (r) fclose(r);
        remove(name);
    }
    printf("%d of %d files open at once, %d read back wrong\n", opened, n, bad);
    free(f);
    return opened == n && !bad ? 0 : 1;
}

/* ── cores ── */
static banana_mutex_t g_lock = BANANA_MUTEX_INIT;
static volatile int g_total;
static volatile unsigned long long g_seen;          /* bit n: a thread ran on core n (its APIC id) */

static int core_id(void) {
#if defined(__x86_64__) || defined(__i386__)
    unsigned a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    return (int)(b >> 24);
#else
    return 0;
#endif
}

#define ROUNDS 20000
static unsigned g_cores_t0;

static void core_seen(void) {
    int id = core_id();
    if (id >= 0 && id < 64) __sync_fetch_and_or(&g_seen, 1ull << id);
}

static int core_worker(void* arg) {
    (void)arg;
    int bad = 0;
    for (int i = 0; i < ROUNDS; i++) {
        size_t n = 16 + (size_t)(i % 64) * 24;
        unsigned char* b = malloc(n);
        if (!b) return 1;
        memset(b, i & 0xFF, n);
        if (b[0] != (i & 0xFF) || b[n - 1] != (i & 0xFF)) bad = 1;
        free(b);
        if (i % 1024 == 0) {
            void* aligned;
            if (posix_memalign(&aligned, 4096, 257)) return 1;
            memset(aligned, 0x5A, 257);
            unsigned char* grown = realloc(aligned, 8193);
            if (!grown) { free(aligned); return 1; }
            for (int k = 0; k < 257; k++) if (grown[k] != 0x5A) bad = 1;
            free(grown);
        }
        banana_lock(&g_lock);
        g_total++;
        banana_unlock(&g_lock);
        if (i % 1000 == 0) core_seen();
    }
    /* (all of that takes 4 ms on a fast processor, less than the system needs
     * to see that the threads are worth another core each) */
    while (banana_ticks() - g_cores_t0 < 150) {
        free(malloc(64));
        core_seen();
    }
    return bad;
}

static int t_cores(void) {
    int n = banana_cpus();
    if (n < 2) n = 2;
    if (n > 16) n = 16;
    int ids[16], bad = 0;
    unsigned t0 = g_cores_t0 = banana_ticks();
    for (int i = 0; i < n; i++) ids[i] = banana_thread(core_worker, NULL);
    for (int i = 0; i < n; i++) {
        int got = ids[i] > 0 ? banana_join(ids[i]) : -1;
        if (got != 0) { printf("core worker %d: returned %d (want 0)\n", i, got); bad = 1; }
    }
    int cores = 0;
    for (int k = 0; k < 64; k++) if (g_seen & (1ull << k)) cores++;
    printf("%d threads x %d malloc/free + lock: total %d (want %d), on %d core%s, %u ms\n",
           n, ROUNDS, g_total, n * ROUNDS, cores, cores == 1 ? "" : "s", banana_ticks() - t0);
    if (bad || g_total != n * ROUNDS) return 1;
    return 100 + cores;
}

/* pool: what sdk/lib/gl.c does every frame - each worker is handed its
 * band through a semaphore of its own and the main thread waits until all
 * are done, POOL_ROUNDS times; every band must be done once per round.
 * Then timed waits by a thread on another core: each must time out, not
 * early and not much late. Prints the rounds a second and where the bands
 * ran (a wait sleeps on its own core: few on the first one). */
#define POOL_ROUNDS 400
#define POOL_MAX 16
static banana_sem_t g_pstart[POOL_MAX], g_pdone, g_pnever;
static volatile int g_pstop, g_pcore0, g_pbands;
static volatile unsigned g_pwork[POOL_MAX];
static volatile unsigned g_psink;

static int pool_worker(void* arg) {
    long k = (long)arg;
    for (;;) {
        banana_sem_wait(&g_pstart[k]);
        if (g_pstop) { banana_sem_post(&g_pdone); return 0; }
        unsigned x = (unsigned)k;
        for (int i = 0; i < 100000; i++) x = x * 1103515245u + 12345u;     /* (a band's work) */
        g_psink += x;
        g_pwork[k]++;
        int c = core_id();
        if (c < 64) __sync_fetch_and_or(&g_seen, 1ull << c);
        if (c == 0) __sync_fetch_and_add(&g_pcore0, 1);
        __sync_fetch_and_add(&g_pbands, 1);
        banana_sem_post(&g_pdone);
    }
}

static volatile unsigned g_tw_worst, g_tw_early;
static int timed_waiter(void* arg) {
    (void)arg;
    unsigned t = banana_ticks();
    while (banana_ticks() - t < 30) g_psink++;            /* (busy: a free core takes it) */
    for (int i = 0; i < 10; i++) {
        unsigned a = banana_ticks();
        int r = banana_sem_timedwait(&g_pnever, 20);
        unsigned took = banana_ticks() - a;
        if (r != 1 || took < 19) g_tw_early++;
        if (took > g_tw_worst) g_tw_worst = took;
    }
    return 0;
}

static int t_pool(void) {
    int n = banana_cpus();
    if (n < 2) n = 2;
    if (n > POOL_MAX) n = POOL_MAX;
    g_seen = 0;
    banana_sem_init(&g_pdone, 0);
    banana_sem_init(&g_pnever, 0);
    for (int k = 0; k < n; k++) { banana_sem_init(&g_pstart[k], 0); g_pwork[k] = 0; }
    for (int k = 0; k < n; k++) if (banana_thread(pool_worker, (void*)(long)k) < 0) { printf("pool: no thread\n"); return 1; }
    unsigned t0 = banana_ticks();
    for (int r = 0; r < POOL_ROUNDS; r++) {
        for (int k = 0; k < n; k++) banana_sem_post(&g_pstart[k]);
        for (int k = 0; k < n; k++) banana_sem_wait(&g_pdone);
    }
    unsigned ms = banana_ticks() - t0;
    g_pstop = 1;
    for (int k = 0; k < n; k++) banana_sem_post(&g_pstart[k]);
    for (int k = 0; k < n; k++) banana_sem_wait(&g_pdone);
    int bad = 0;
    for (int k = 0; k < n; k++)
        if (g_pwork[k] != POOL_ROUNDS) { printf("pool: worker %d did %u bands (want %d)\n", k, g_pwork[k], POOL_ROUNDS); bad = 1; }
    int cores = 0;
    for (int k = 0; k < 64; k++) if (g_seen & (1ull << k)) cores++;
    printf("pool: %d workers x %d rounds in %u ms (%u rounds/s), on %d core%s, %d%% of the bands on the first core\n",
           n, POOL_ROUNDS, ms, ms ? POOL_ROUNDS * 1000u / ms : 0, cores, cores == 1 ? "" : "s",
           g_pbands ? g_pcore0 * 100 / g_pbands : 0);
    int id = banana_thread(timed_waiter, NULL);
    if (id <= 0 || banana_join(id) != 0) { printf("pool: the timed-wait thread failed\n"); return 1; }
    printf("pool: 10 timed waits of 20 ms: %u ended early or not by the timeout, the longest %u ms\n", g_tw_early, g_tw_worst);
    if (g_tw_early || g_tw_worst > 120) bad = 1;
    return bad;
}

/* tlb: each thread has two pages at addresses of its own, mapped again
 * (MAP_FIXED, or after munmap) every round - fresh pages, which must read
 * zero - marked, made read-only and writable again; now and then it sleeps
 * (task switches, other cores: what their TLBs keep, kernel/tlb.c). A
 * fresh page showing the last round's mark was read through a translation
 * some core should have forgotten. */
#define TLB_ROUNDS 3000
static unsigned char* g_tlb_area;

static int tlb_worker(void* arg) {
    long id = (long)arg;
    unsigned char* p = g_tlb_area + id * 2 * 4096;
    for (int r = 0; r < TLB_ROUNDS; r++) {
        if (r & 1) munmap(p, 2 * 4096);
        if (mmap(p, 2 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != p) return 2;
        if (p[0] || p[4096] || p[4095]) {
            printf("thread %ld, round %d: a fresh page reads %u / %u (the last round's mark)\n", id, r, p[0], p[4096]);
            return 3;
        }
        unsigned char mark = (unsigned char)(r % 255 + 1);
        p[0] = p[4096] = mark;
        if (mprotect(p, 2 * 4096, PROT_READ) || p[0] != mark) return 4;
        if (mprotect(p, 2 * 4096, PROT_READ | PROT_WRITE)) return 4;
        p[4095] = mark;
        if (r % 50 == 0) {
            int c = core_id();
            if (c < 64) __sync_fetch_and_or(&g_seen, 1ull << c);
            banana_sleep(1);
        }
    }
    return 0;
}

static int t_tlb(void) {
    int n = banana_cpus();
    if (n < 2) n = 2;
    if (n > 16) n = 16;
    g_tlb_area = mmap(NULL, (size_t)n * 2 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_tlb_area == MAP_FAILED) { printf("tlb: mmap failed\n"); return 1; }
    unsigned t0 = banana_ticks();
    int ids[16], bad = 0;
    g_seen = 0;
    for (int i = 0; i < n; i++) ids[i] = banana_thread(tlb_worker, (void*)(long)i);
    for (int i = 0; i < n; i++) {
        int got = ids[i] > 0 ? banana_join(ids[i]) : -1;
        if (got != 0) { printf("tlb thread %d: returned %d (want 0)\n", i, got); bad = 1; }
    }
    munmap(g_tlb_area, (size_t)n * 2 * 4096);
    int cores = 0;
    for (int k = 0; k < 64; k++) if (g_seen & (1ull << k)) cores++;
    printf("%d threads x %d rounds of mmap / mprotect / munmap: %s, on %d core%s, %u ms\n",
           n, TLB_ROUNDS, bad ? "FAILED" : "every fresh page zero", cores, cores == 1 ? "" : "s", banana_ticks() - t0);
    return bad ? 1 : 100 + cores;
}

/* page i of the swap test: zeros (1 in 4), text (compresses), or noise (1 in 8: does not) */
static void swap_page(unsigned char* p, unsigned i) {
    if (i % 4 == 0) { memset(p, 0, 4096); return; }
    if (i % 8 == 3) {
        unsigned x = i * 2654435761u + 1;
        for (int k = 0; k < 4096; k++) p[k] = (unsigned char)xs(&x);
        return;
    }
    int n = 0;
    while (n < 4096) n += snprintf((char*)p + n, 4096 - n, "page %u of the swap test, line %d. ", i, n / 40);
}

static int t_swap(int mib, int wait) {
    size_t len = (size_t)mib << 20;
    unsigned char* m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) { printf("swap: mmap of %d MiB failed\n", mib); return 1; }
    unsigned pages = (unsigned)(len / 4096);
    for (unsigned i = 0; i < pages; i++) swap_page(m + (size_t)i * 4096, i);
    printf("swap: %u pages written, waiting %d ms\n", pages, wait);
    banana_sleep((unsigned)wait);
    static unsigned char want[4096];
    unsigned bad = 0;
    for (unsigned i = 0; i < pages; i++) {
        swap_page(want, i);
        if (memcmp(m + (size_t)i * 4096, want, 4096)) bad++;
    }
    munmap(m, len);
    printf("swap: %u pages read back, %u wrong\n", pages, bad);
    return bad ? 1 : 0;
}

/* Keep actual user-mode work live across a kernel S3 cycle. The shell owns
 * unique ready/stop/result paths; a monotonic timeout also ends the helper. */
static volatile int pm_running,pm_started,pm_bad;
static int pm_worker(void* arg) {
    unsigned id=(unsigned)(uintptr_t)arg,n=0;
    volatile unsigned marker[128];
    for(unsigned i=0;i<128;i++)marker[i]=0x53330000u^(id<<12)^i;
    double initial=1.25+id,value=initial;
    __sync_add_and_fetch(&pm_started,1);
    while(__atomic_load_n(&pm_running,__ATOMIC_ACQUIRE)) {
        value+=0.5;n++;
        if(n==1000000) {
            if(value!=initial+n*0.5)__atomic_store_n(&pm_bad,1,__ATOMIC_RELEASE);
            value=initial;n=0;
        }
    }
    if(value!=initial+n*0.5)return 1;
    for(unsigned i=0;i<128;i++)if(marker[i]!=(0x53330000u^(id<<12)^i))return 1;
    return 0;
}
static int t_suspend(const char* path) {
    char ready[96],stop[96];snprintf(ready,sizeof(ready),"%s.ready",path);snprintf(stop,sizeof(stop),"%s.stop",path);
    int ids[8],n=banana_cpus();if(n<2)n=2;if(n>8)n=8;
    __atomic_store_n(&pm_running,1,__ATOMIC_RELEASE);unsigned start=banana_ticks();int bad=0;
    for(int i=0;i<n;i++){ids[i]=banana_thread(pm_worker,(void*)(uintptr_t)i);if(ids[i]<=0)bad=1;}
    while(__atomic_load_n(&pm_started,__ATOMIC_ACQUIRE)<n && banana_ticks()-start<2000)banana_sleep(10);
    if(__atomic_load_n(&pm_started,__ATOMIC_ACQUIRE)!=n)bad=1;
    FILE* f=fopen(ready,"w");if(f){fputs(bad?"failed":"ready",f);fclose(f);}else bad=1;
    while(banana_ticks()-start<10000) {
        f=fopen(stop,"r");if(f){fclose(f);break;}banana_sleep(10);
    }
    __atomic_store_n(&pm_running,0,__ATOMIC_RELEASE);
    for(int i=0;i<n;i++)if(ids[i]<=0 || banana_join(ids[i]))bad=1;
    bad|=__atomic_load_n(&pm_bad,__ATOMIC_ACQUIRE);
    f=fopen(path,"w");if(f){fputs(bad?"failed":"ok",f);fclose(f);}else bad=1;
    return bad;
}

/* A serialized stream of clock reads from migrating user threads. Short
 * bursts followed by sleep can finish before a user-mode timer interrupt
 * ever offloads a thread. Start together and keep user work runnable long
 * enough to exercise the AP scheduler, without changing its policy. */
#define CLOCK_THREADS 8
#define CLOCK_READS 20000u
#define CLOCK_MIN_MS 250u
static banana_mutex_t clock_lock = BANANA_MUTEX_INIT;
static unsigned clock_last,clock_begin;
static volatile int clock_ready,clock_go;
static unsigned clock_reads[CLOCK_THREADS];
static volatile unsigned long long clock_seen;
static unsigned clock_sample(int* bad,int track_core) {
    banana_lock(&clock_lock);
    int cpu=track_core?core_id():-1;
    unsigned now=banana_ticks();
    if((int)(now-clock_last)<0)*bad=1;
    clock_last=now;
    if(cpu>=0 && cpu<64 && core_id()==cpu)clock_seen|=1ull<<cpu;
    banana_unlock(&clock_lock);
    return now;
}
static int clock_worker(void* arg) {
    unsigned index=(unsigned)(uintptr_t)arg,noise=index+1,reads=0;
    int bad=0;
    __atomic_add_fetch(&clock_ready,1,__ATOMIC_RELEASE);
    while(!__atomic_load_n(&clock_go,__ATOMIC_ACQUIRE))banana_yield();
    unsigned now,start=banana_ticks();
    /* A real user-mode compute interval, sampled between batches. A
     * syscall-heavy loop alone can take every tick inside the kernel and
     * never reach app_preempt, even if it runs for hundreds of ms. */
    do {
        for(int j=0;j<250000;j++)xs(&noise);
        __asm__ volatile("" : "+r"(noise));
        now=clock_sample(&bad,1);reads++;
    } while((unsigned)(now-start)<50);
    do {
        now=clock_sample(&bad,!(reads%64));reads++;
    } while(reads<CLOCK_READS || (unsigned)(now-clock_begin)<CLOCK_MIN_MS);
    clock_reads[index]=reads;
    return bad;
}
static int t_clock(void) {
    int n=banana_cpus();if(n<2)n=2;if(n>CLOCK_THREADS)n=CLOCK_THREADS;
    int ids[CLOCK_THREADS],bad=0;unsigned total=0;
    for(int i=0;i<n;i++){ids[i]=banana_thread(clock_worker,(void*)(uintptr_t)i);if(ids[i]<=0)bad=1;}
    unsigned wait=banana_ticks();
    while(__atomic_load_n(&clock_ready,__ATOMIC_ACQUIRE)<n && banana_ticks()-wait<2000)banana_sleep(1);
    if(__atomic_load_n(&clock_ready,__ATOMIC_ACQUIRE)!=n)bad=1;
    clock_last=clock_begin=banana_ticks();
    __atomic_store_n(&clock_go,1,__ATOMIC_RELEASE);
    for(int i=0;i<n;i++)if(ids[i]>0 && banana_join(ids[i]))bad=1;
    for(int i=0;i<n;i++){total+=clock_reads[i];if(clock_reads[i]<CLOCK_READS)bad=1;}
    unsigned elapsed=banana_ticks()-clock_begin;int cores=0;
    for(int i=0;i<64;i++)if(clock_seen&(1ull<<i))cores++;
    printf("clock: %d threads, %u serialized reads, %d cores, %u ms; %s\n",n,total,cores,elapsed,bad?"clock check failed":"monotonic");
    return bad?1:100+cores;
}

/* ── malloc: the app's heap (sdk/lib/malloc.c) against the kernel's allocator ── */
extern const banana_api_t* __banana;
int __malloc_heap(void);

#define MB_SLOTS 256
#define MB_ROUNDS 200000

/* MB_ROUNDS malloc / free pairs over a window of live blocks (16 B .. 1 KiB),
 * through the heap (kernel = 0) or the kernel's allocator (1): milliseconds */
static unsigned bench(int kernel, unsigned seed) {
    void* live[MB_SLOTS] = { 0 };
    unsigned x = seed, t0 = banana_ticks();
    for (int i = 0; i < MB_ROUNDS; i++) {
        unsigned k = xs(&x) % MB_SLOTS;
        if (live[k]) { if (kernel) __banana->free(live[k]); else free(live[k]); }
        size_t n = 16 + xs(&x) % 1008;
        live[k] = kernel ? __banana->malloc(n) : malloc(n);
        if (live[k]) ((char*)live[k])[0] = 1;
    }
    for (int k = 0; k < MB_SLOTS; k++) if (live[k]) { if (kernel) __banana->free(live[k]); else free(live[k]); }
    return banana_ticks() - t0;
}

static volatile int g_mb_kernel;
static int bench_worker(void* arg) { return (int)bench(g_mb_kernel, 77u + (unsigned)(long)arg); }

/* all cores at once: the slowest thread's time */
static unsigned bench_all(int kernel, int n) {
    g_mb_kernel = kernel;
    int ids[16];
    unsigned worst = 0;
    for (int i = 0; i < n; i++) ids[i] = banana_thread(bench_worker, (void*)(long)i);
    for (int i = 0; i < n; i++) if (ids[i] > 0) { unsigned t = (unsigned)banana_join(ids[i]); if (t > worst) worst = t; }
    return worst;
}

static int t_malloc(void) {
    /* first: every byte of random blocks survives, realloc keeps data, alignment holds */
    int bad = 0;
    unsigned x = 4242;
    static unsigned char* blk[512];
    static size_t len[512];
    for (int i = 0; i < 50000 && !bad; i++) {
        int k = (int)(xs(&x) % 512);
        if (blk[k]) {
            for (size_t j = 0; j < len[k]; j++) if (blk[k][j] != (unsigned char)(k + j)) { bad = 1; break; }
            if (xs(&x) % 3 == 0) {
                size_t n = xs(&x) % 70000 + 1;
                unsigned char* q = realloc(blk[k], n);
                if (!q) { bad = 2; break; }
                for (size_t j = len[k] < n ? len[k] : n; j < n; j++) q[j] = (unsigned char)(k + j);
                blk[k] = q; len[k] = n;
                continue;
            }
            free(blk[k]);
            blk[k] = NULL;
        } else {
            len[k] = xs(&x) % (xs(&x) % 8 ? 600 : 70000) + 1;
            blk[k] = malloc(len[k]);
            if (!blk[k]) { bad = 2; break; }
            for (size_t j = 0; j < len[k]; j++) blk[k][j] = (unsigned char)(k + j);
        }
    }
    for (int k = 0; k < 512; k++) { free(blk[k]); blk[k] = NULL; }
    for (size_t a = 16; a <= 65536 && !bad; a *= 2) {
        void* p = NULL;
        if (posix_memalign(&p, a, 1000) || ((unsigned long)p % a)) bad = 3;
        free(p);
    }
    if (bad) { printf("malloc: %s\n", bad == 1 ? "a block changed" : bad == 2 ? "out of memory" : "a block was not aligned"); return 1; }

    /* then: how fast */
    int heap = __malloc_heap();
    int n = banana_cpus();
    if (n < 2) n = 2;
    if (n > 16) n = 16;
    unsigned h1 = bench(0, 1), k1 = bench(1, 1);
    unsigned hn = bench_all(0, n), kn = bench_all(1, n);
    unsigned s1 = h1 ? k1 / h1 : k1, sn = hn ? kn / hn : kn;
    printf("malloc: %s; %d malloc + free each: 1 thread %u ms (kernel's allocator %u ms), %d threads %u ms (kernel's %u ms)\n",
           heap ? "the app's own heap" : "the kernel's allocator (32-bit)", MB_ROUNDS, h1, k1, n, hn, kn);
    unsigned speed = s1 < sn ? s1 : sn;
    if (speed > 150) speed = 150;
    return 100 + (int)speed;                            /* (selftest: 100 + how many times faster) */
}

/* ── AVX: the YMM registers survive task switches, and a new thread finds
 * none of another's in them ─────────────────────────────────────────── */
#ifdef __x86_64__
static int avx_usable(void) {
    unsigned a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!((c >> 27) & 1) || !((c >> 28) & 1)) return 0;   /* OSXSAVE (the system turned it on), AVX */
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return (lo & 6) == 6;                                 /* SSE and AVX state saved by the system */
}

/* fills YMM0-15 from in (16 x 32 bytes), spins `spins` times touching only
 * a counter, then writes them back to out: a task switch that loses any
 * part of a YMM register shows in out */
static void ymm_hold(const unsigned char* in, unsigned char* out, unsigned long spins) {
    __asm__ volatile(
        "vmovdqu   0(%0), %%ymm0\n vmovdqu  32(%0), %%ymm1\n vmovdqu  64(%0), %%ymm2\n vmovdqu  96(%0), %%ymm3\n"
        "vmovdqu 128(%0), %%ymm4\n vmovdqu 160(%0), %%ymm5\n vmovdqu 192(%0), %%ymm6\n vmovdqu 224(%0), %%ymm7\n"
        "vmovdqu 256(%0), %%ymm8\n vmovdqu 288(%0), %%ymm9\n vmovdqu 320(%0), %%ymm10\n vmovdqu 352(%0), %%ymm11\n"
        "vmovdqu 384(%0), %%ymm12\n vmovdqu 416(%0), %%ymm13\n vmovdqu 448(%0), %%ymm14\n vmovdqu 480(%0), %%ymm15\n"
        "1: dec %2\n jnz 1b\n"
        "vmovdqu %%ymm0,   0(%1)\n vmovdqu %%ymm1,  32(%1)\n vmovdqu %%ymm2,  64(%1)\n vmovdqu %%ymm3,  96(%1)\n"
        "vmovdqu %%ymm4, 128(%1)\n vmovdqu %%ymm5, 160(%1)\n vmovdqu %%ymm6, 192(%1)\n vmovdqu %%ymm7, 224(%1)\n"
        "vmovdqu %%ymm8, 256(%1)\n vmovdqu %%ymm9, 288(%1)\n vmovdqu %%ymm10, 320(%1)\n vmovdqu %%ymm11, 352(%1)\n"
        "vmovdqu %%ymm12, 384(%1)\n vmovdqu %%ymm13, 416(%1)\n vmovdqu %%ymm14, 448(%1)\n vmovdqu %%ymm15, 480(%1)\n"
        "vzeroupper\n"
        : "+r"(in), "+r"(out), "+r"(spins)
        :
        : "memory", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
          "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
}

static volatile int g_avx_bad, g_avx_leak;

static int avx_worker(void* arg) {
    unsigned char in[512], out[512];
    unsigned x = 0xA5000000u + (unsigned)(long)arg * 7919u;
    for (int round = 0; round < 6; round++) {
        for (int i = 0; i < 512; i++) in[i] = (unsigned char)xs(&x);
        ymm_hold(in, out, 30000000ul);                    /* long enough to be switched out many times */
        if (memcmp(in, out, 512)) __sync_fetch_and_add(&g_avx_bad, 1);
    }
    return 0;
}

/* a new thread: are the upper halves of its YMM registers clean? */
static int avx_fresh(void* arg) {
    (void)arg;
    unsigned char up[16 * 16];
    __asm__ volatile(
        "vextractf128 $1, %%ymm0,   0(%0)\n vextractf128 $1, %%ymm1,  16(%0)\n vextractf128 $1, %%ymm2,  32(%0)\n"
        "vextractf128 $1, %%ymm3,  48(%0)\n vextractf128 $1, %%ymm4,  64(%0)\n vextractf128 $1, %%ymm5,  80(%0)\n"
        "vextractf128 $1, %%ymm6,  96(%0)\n vextractf128 $1, %%ymm7, 112(%0)\n vextractf128 $1, %%ymm8, 128(%0)\n"
        "vextractf128 $1, %%ymm9, 144(%0)\n vextractf128 $1, %%ymm10, 160(%0)\n vextractf128 $1, %%ymm11, 176(%0)\n"
        "vextractf128 $1, %%ymm12, 192(%0)\n vextractf128 $1, %%ymm13, 208(%0)\n vextractf128 $1, %%ymm14, 224(%0)\n"
        "vextractf128 $1, %%ymm15, 240(%0)\n"
        :: "r"(up) : "memory");
    for (int i = 0; i < 256; i++) if (up[i]) { __sync_fetch_and_add(&g_avx_leak, 1); break; }
    return 0;
}

static int t_avx(void) {
    if (!avx_usable()) { printf("avx: not usable here (no AVX, or the system did not turn it on)\n"); return 2; }
    int n = banana_cpus() * 2;
    if (n < 4) n = 4;
    if (n > 16) n = 16;
    int ids[16];
    unsigned t0 = banana_ticks();
    for (int i = 0; i < n; i++) ids[i] = banana_thread(avx_worker, (void*)(long)i);
    for (int i = 0; i < n; i++) if (ids[i] > 0) banana_join(ids[i]);
    unsigned ms = banana_ticks() - t0;
    for (int i = 0; i < n; i++) ids[i] = banana_thread(avx_fresh, NULL);
    for (int i = 0; i < n; i++) if (ids[i] > 0) banana_join(ids[i]);
    printf("avx: %d threads x 6 rounds holding YMM0-15 (%u ms): %d changed; %d new threads, %d found old AVX state\n",
           n, ms, g_avx_bad, n, g_avx_leak);
    return g_avx_bad ? 1 : g_avx_leak ? 3 : 0;
}
#else
static int t_avx(void) { printf("avx: the 32-bit build does not check it\n"); return 2; }
#endif

/* ── system calls: the syscall entry (stubs "mov r10, rcx; mov eax, slot;
 * syscall; ret") against int 0x80, which stays for comparison ─────────── */
#ifdef __x86_64__
#define SC_CALLS 200000

/* a call through the table keeps rbx and r12-r15 (callee-saved): a
 * function of its own in assembly (its registers are all in use - inline
 * asm would leave the compiler none). 1 if they came back */
int systest_sc_saved(void* fn);
__asm__(
    ".text\n"
    "systest_sc_saved:\n"
    "    push %rbx\n push %r12\n push %r13\n push %r14\n push %r15\n"   /* (5 + the return address: rsp 16-aligned) */
    "    mov $0x1111111111111111, %rbx\n mov $0x1212121212121212, %r12\n mov $0x1313131313131313, %r13\n"
    "    mov $0x1414141414141414, %r14\n mov $0x1515151515151515, %r15\n"
    "    call *%rdi\n"
    "    xor %eax, %eax\n"
    "    mov $0x1111111111111111, %rcx\n cmp %rcx, %rbx\n jne 1f\n"
    "    mov $0x1212121212121212, %rcx\n cmp %rcx, %r12\n jne 1f\n"
    "    mov $0x1313131313131313, %rcx\n cmp %rcx, %r13\n jne 1f\n"
    "    mov $0x1414141414141414, %rcx\n cmp %rcx, %r14\n jne 1f\n"
    "    mov $0x1515151515151515, %rcx\n cmp %rcx, %r15\n jne 1f\n"
    "    mov $1, %eax\n"
    "1:  pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbx\n"
    "    ret\n");

static int sc_saved(void) { return systest_sc_saved((void*)__banana->ticks_ms); }

/* draw_text: 9 arguments - the 4th (h) in r10 now, 3 on the stack */
static int sc_args(void) {
    static unsigned px[16 * 8];
    for (int i = 0; i < 16 * 8; i++) px[i] = 0x123456;
    __banana->draw_text(px, 16, 16, 5, 0, 0, "A", 0xFFFFFF, 0);    /* h = 5: rows 5..7 stay */
    const unsigned char* g = __banana->font8x8 + 'A' * 8;  /* (128 glyphs of 8 rows, bit 0 leftmost) */
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            unsigned want = y >= 5 ? 0x123456u : ((g[y] >> x) & 1) ? 0xFFFFFFu : 0u;
            if (px[y * 16 + x] != want) return 0;
        }
    return 1;
}

static int t_syscall(void) {
    int ok_saved = sc_saved(), ok_args = sc_args();
    unsigned slot = (unsigned)(__builtin_offsetof(banana_api_t, cpu_count) / sizeof(void*));
    unsigned t0 = banana_ticks();
    /* Measure entry overhead with a cheap query. ticks_ms now reads an
     * independent hardware clock, whose MMIO cost would hide the entry. */
    for (int i = 0; i < SC_CALLS; i++) (void)__banana->cpu_count();
    unsigned t_sc = banana_ticks() - t0;
    t0 = banana_ticks();
    for (int i = 0; i < SC_CALLS; i++) {
        unsigned long rax = slot;
        __asm__ volatile("int $0x80" : "+a"(rax) :: "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory");
    }
    unsigned t_int = banana_ticks() - t0;
    unsigned ratio10 = t_sc ? (t_int * 10u + t_sc / 2) / t_sc : 99u;   /* (tenths) */
    printf("syscall: registers kept %s, 9-argument call %s; %d cpu_count calls: stubs %u ms, int 0x80 %u ms (%u.%ux)\n",
           ok_saved ? "yes" : "NO", ok_args ? "right" : "WRONG", SC_CALLS, t_sc, t_int, ratio10 / 10, ratio10 % 10);
    if (!ok_saved || !ok_args) return 1;
    if (ratio10 > 155) ratio10 = 155;
    return 100 + (int)ratio10;                          /* (selftest: 100 + tenths of how much faster) */
}
#else
static int t_syscall(void) { printf("syscall: the 32-bit build has no system call entry to check\n"); return 2; }
#endif

/* pipe: one thread writes, one reads, through a pipe (kernel/kfile.c; on
 * another core, kernel/app.c pipe_here) */
#define PIPE_CHUNK 4096
static int g_pfd[2];
static volatile unsigned long long g_pseen_w, g_pseen_r;
static volatile unsigned g_pbad;
static unsigned long g_ptotal, g_pstep;

static unsigned char pipe_byte(unsigned long i) { return (unsigned char)(i * 7u + (i >> 12)); }

static int pipe_writer(void* arg) {
    (void)arg;
    unsigned char* b = (unsigned char*)malloc(PIPE_CHUNK);     /* (a thread's malloc: maybe the mapped region) */
    if (!b) return 1;
    unsigned long at = 0;
    while (at < g_ptotal) {
        unsigned long n = g_ptotal - at < g_pstep ? g_ptotal - at : g_pstep;
        for (unsigned long i = 0; i < n; i++) b[i] = pipe_byte(at + i);
        unsigned long put = 0;
        while (put < n) {
            long r = __banana->write(g_pfd[1], b + put, n - put);
            if (r <= 0) { g_pbad = 1; free(b); return 1; }
            put += (unsigned long)r;
        }
        at += n;
        int c = core_id();
        if (c < 64) __sync_fetch_and_or(&g_pseen_w, 1ull << c);
    }
    free(b);
    __banana->close(g_pfd[1]);
    return 0;
}

static int pipe_pass(unsigned long total, unsigned long step, const char* what) {
    g_ptotal = total; g_pstep = step; g_pseen_w = g_pseen_r = 0; g_pbad = 0;
    if (__banana->fd_pipe(g_pfd, 0) != 0) { printf("pipe: no pipe\n"); return 1; }
    unsigned char rb[PIPE_CHUNK];                                /* (this thread's stack) */
    unsigned t0 = banana_ticks();
    int id = banana_thread(pipe_writer, NULL);
    if (id <= 0) { printf("pipe: no thread\n"); return 1; }
    unsigned long got = 0, reads = 0;
    int bad = 0;
    for (;;) {
        long r = __banana->read(g_pfd[0], rb, sizeof(rb));
        if (r < 0) { printf("pipe: read failed (%ld) after %lu bytes\n", r, got); bad = 1; break; }
        if (r == 0) break;
        for (long i = 0; i < r; i++)
            if (rb[i] != pipe_byte(got + (unsigned long)i)) { if (!bad) printf("pipe: byte %lu wrong\n", got + (unsigned long)i); bad = 1; break; }
        got += (unsigned long)r;
        reads++;
        int c = core_id();
        if (c < 64) __sync_fetch_and_or(&g_pseen_r, 1ull << c);
    }
    unsigned ms = banana_ticks() - t0;
    if (banana_join(id) != 0 || g_pbad) { printf("pipe: the writer failed\n"); bad = 1; }
    __banana->close(g_pfd[0]);
    if (got != total) { printf("pipe: %lu of %lu bytes arrived\n", got, total); bad = 1; }
    int cw = 0, cr = 0;
    for (int k = 0; k < 64; k++) { cw += (g_pseen_w >> k) & 1; cr += (g_pseen_r >> k) & 1; }
    printf("pipe: %s: %lu KiB in %u ms (%lu KB/s), %lu reads; writer on %d core%s, reader on %d core%s%s\n",
           what, total >> 10, ms, ms ? (unsigned long)((unsigned long long)total / ms) : 0, reads,
           cw, cw == 1 ? "" : "s", cr, cr == 1 ? "" : "s",
           ((g_pseen_w | g_pseen_r) & 1ull) ? "" : " (none on the first)");
    return bad;
}

/* ping-pong: one byte there and back through two pipes, PONG_ROUNDS times -
 * each side waits for the other every time (a wake each, not a stream) */
#define PONG_ROUNDS 2000
static int g_pa[2], g_pb[2];

static int pong_thread(void* arg) {
    (void)arg;
    unsigned char c;
    for (int i = 0; i < PONG_ROUNDS; i++) {
        if (__banana->read(g_pa[0], &c, 1) != 1) return 1;
        c++;
        if (__banana->write(g_pb[1], &c, 1) != 1) return 1;
    }
    return 0;
}

static int pipe_pong(void) {
    if (__banana->fd_pipe(g_pa, 0) != 0) { printf("pipe: no pipe\n"); return 1; }
    if (__banana->fd_pipe(g_pb, 0) != 0) { printf("pipe: no pipe\n"); return 1; }
    int id = banana_thread(pong_thread, NULL);
    if (id <= 0) { printf("pipe: no thread\n"); return 1; }
    unsigned char c = 0;
    int bad = 0;
    unsigned t0 = banana_ticks();
    for (int i = 0; i < PONG_ROUNDS; i++) {
        unsigned char want = (unsigned char)(c + 1);
        if (__banana->write(g_pa[1], &c, 1) != 1 || __banana->read(g_pb[0], &c, 1) != 1 || c != want) {
            printf("pipe: ping-pong round %d went wrong\n", i);
            bad = 1;
            break;
        }
    }
    unsigned ms = banana_ticks() - t0;
    __banana->close(g_pa[1]);
    if (banana_join(id) != 0 && !bad) { printf("pipe: the ping-pong thread failed\n"); bad = 1; }
    __banana->close(g_pa[0]); __banana->close(g_pb[0]); __banana->close(g_pb[1]);
    printf("pipe: ping-pong: %d round trips of one byte in %u ms (%u us each)\n", PONG_ROUNDS, ms, ms * 1000u / PONG_ROUNDS);
    return bad;
}

/* spin: one busy thread per core for MS ms, making no system calls at all:
 * the work done, and how often those threads were taken off their cores
 * (/proc/stat: ctxt, every task switch; ap_home, sent to the first core by
 * its tick - for nothing, unless it had a signal or a kill for them) */
#define SPIN_MAX 16
static volatile int g_spin_stop;
static volatile unsigned long g_spin_work[SPIN_MAX];
static volatile unsigned g_spin_sink;

static int spin_worker(void* arg) {
    long id = (long)arg;
    unsigned x = (unsigned)id + 1;
    while (!g_spin_stop) {
        for (int i = 0; i < 4096; i++) x = x * 1103515245u + 12345u;
        g_spin_work[id]++;
    }
    g_spin_sink += x;
    return 0;
}

static unsigned long long proc_stat(const char* key) {
    FILE* f = fopen("/proc/stat", "r");
    if (!f) return 0;
    char line[256];
    size_t kl = strlen(key);
    unsigned long long v = 0;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, kl) && line[kl] == ' ') { v = strtoull(line + kl + 1, NULL, 10); break; }
    fclose(f);
    return v;
}

static int t_spin(int ms, int join) {
    int n = banana_cpus();
    if (n < 1) n = 1;
    if (n > SPIN_MAX) n = SPIN_MAX;
    int ids[SPIN_MAX];
    g_spin_stop = 0;
    for (int k = 0; k < n; k++) {
        g_spin_work[k] = 0;
        ids[k] = banana_thread(spin_worker, (void*)(long)k);
        if (ids[k] <= 0) { printf("spin: no thread\n"); g_spin_stop = 1; return 1; }
    }
    /* "join": the main thread waits for a thread that never ends - only
     * Ctrl+C (or a kill) stops it (a Ctrl+C test: nothing of the app sleeps
     * on the first core then) */
    if (join) { banana_join(ids[0]); return 1; }
    banana_sleep(200);                      /* (they spread over the cores) */
    unsigned long w0[SPIN_MAX], w1[SPIN_MAX];
    unsigned long long c0 = proc_stat("ctxt"), h0 = proc_stat("ap_home");
    unsigned t0 = banana_ticks();
    for (int k = 0; k < n; k++) w0[k] = g_spin_work[k];
    banana_sleep((unsigned)ms);
    for (int k = 0; k < n; k++) w1[k] = g_spin_work[k];
    unsigned t = banana_ticks() - t0;
    unsigned long long c1 = proc_stat("ctxt"), h1 = proc_stat("ap_home");
    g_spin_stop = 1;
    int bad = 0;
    for (int k = 0; k < n; k++) if (banana_join(ids[k]) != 0) bad = 1;
    unsigned long long work = 0;
    unsigned long least = ~0ul;
    for (int k = 0; k < n; k++) { unsigned long d = w1[k] - w0[k]; work += d; if (d < least) least = d; }
    if (!t) t = 1;
    printf("spin: %d threads for %u ms: %llu rounds/s (the slowest thread %lu/s), %llu task switches/s, %llu sent to the first core/s\n",
           n, t, work * 1000ull / t, (unsigned long)(least * 1000ull / t),
           (c1 - c0) * 1000ull / t, (h1 - h0) * 1000ull / t);
    if (!least) { printf("spin: a thread did nothing\n"); bad = 1; }
    return bad;
}

/* affinity: a thread allowed one core at a time (sched_affinity): the
 * mask reads back as set, and while it holds, every sample of the core
 * running its code (cpuid's APIC id) is the same one - a different one
 * for each core; then every core again. (The thread keeps what it saw;
 * the main thread prints it) */
#define AFF_MAX 64
static volatile int g_aff_bad, g_aff_done;
static char g_aff_err[160];
static unsigned long g_aff_samples[AFF_MAX], g_aff_off[AFF_MAX];
static int g_aff_seen[AFF_MAX];

static int aff_worker(void* arg) {
    int n = (int)(long)arg;
    unsigned long long all = n >= 64 ? ~0ull : (1ull << n) - 1;
    for (int c = 0; c < n; c++) {
        unsigned long long m = 1ull << c, got = 0;
        if (__banana->sched_affinity(-1, 1, &m) != 0) { snprintf(g_aff_err, sizeof g_aff_err, "core %d: setting it failed", c); g_aff_bad = 1; return 1; }
        if (__banana->sched_affinity(-1, 0, &got) != 0 || got != m) {
            snprintf(g_aff_err, sizeof g_aff_err, "core %d: reads back %llx", c, got); g_aff_bad = 1; return 1;
        }
        unsigned t0 = banana_ticks();
        while (banana_ticks() - t0 < 60) for (volatile int i = 0; i < 20000; i++) {}   /* (its next turn takes it there) */
        unsigned long samples = 0, off = 0;
        int id = core_id();
        t0 = banana_ticks();
        while (banana_ticks() - t0 < 200) {
            for (volatile int i = 0; i < 20000; i++) {}
            samples++;
            if (core_id() != id) off++;
        }
        g_aff_seen[c] = id; g_aff_samples[c] = samples; g_aff_off[c] = off;
        g_aff_done = c + 1;
    }
    unsigned long long m = all, got = 0;
    if (__banana->sched_affinity(-1, 1, &m) != 0 || __banana->sched_affinity(-1, 0, &got) != 0 || got != all) {
        snprintf(g_aff_err, sizeof g_aff_err, "every core again: reads back %llx", got); g_aff_bad = 1;
    }
    unsigned long long none = 0;
    if (__banana->sched_affinity(-1, 1, &none) != -22) { snprintf(g_aff_err, sizeof g_aff_err, "an empty mask was taken"); g_aff_bad = 1; }
    return 0;
}

static int t_affinity(void) {
    if (!BANANA_HAS(__banana, sched_affinity)) { printf("affinity: the kernel has no sched_affinity\n"); return 1; }
    int n = banana_cpus();
    if (n > AFF_MAX) n = AFF_MAX;
    g_aff_bad = 0; g_aff_done = 0; g_aff_err[0] = 0;
    int id = banana_thread(aff_worker, (void*)(long)n);
    if (id <= 0) { printf("affinity: no thread\n"); return 1; }
    if (banana_join(id) != 0) g_aff_bad = 1;
    int bad = g_aff_bad;
    for (int c = 0; c < g_aff_done; c++) {
        printf("affinity: core %d only: %lu samples, %lu on another core\n", c, g_aff_samples[c], g_aff_off[c]);
        if (g_aff_off[c] || !g_aff_samples[c]) bad = 1;
        for (int k = 0; k < c; k++)
            if (g_aff_seen[k] == g_aff_seen[c]) { printf("affinity: cores %d and %d ran on the same one\n", k, c); bad = 1; }
    }
    if (g_aff_done < n) bad = 1;
    if (g_aff_err[0]) printf("affinity: %s\n", g_aff_err);
    printf("affinity: %d of %d cores, %s\n", g_aff_done, n, bad ? "FAILED" : "each one kept its thread");
    return bad;
}

/* fsstat: a thread per core lists a folder of FS_FILES files and looks up
 * each one (readdir and stat), over and over for MS ms: lookups a second
 * and the cores they ran on (fs/fs.c fs_stat_now: on the app's core;
 * before, every one on the first core) */
#define FS_FILES 40
#define FS_THR 16
static const char* g_fsdir = "/tmp/systest-fsstat";
static volatile int g_fsstop, g_fsbad;
static volatile unsigned long g_fsn[FS_THR];
static volatile unsigned long long g_fsseen;

static int fs_worker(void* arg) {
    long id = (long)arg;
    char path[160];
    banana_dirent_t e;
    banana_ustat_t u;
    while (!g_fsstop) {
        int k;
        for (k = 0; !g_fsstop; k++) {
            if (__banana->readdir(g_fsdir, k, &e) != 0) break;
            snprintf(path, sizeof path, "%s/%s", g_fsdir, e.name);
            if (__banana->fs_ustat(path, 1, &u) != 0 || u.size != 5) g_fsbad = 1;
            g_fsn[id] += 2;
        }
        if (!g_fsstop && k != FS_FILES) g_fsbad = 2;
        int c = core_id();
        if (c < 64) __sync_fetch_and_or(&g_fsseen, 1ull << c);
    }
    return 0;
}

static int t_fsstat(int ms) {
    char path[160];
    __banana->mkdir(g_fsdir);
    for (int i = 0; i < FS_FILES; i++) {
        snprintf(path, sizeof path, "%s/file%02d", g_fsdir, i);
        FILE* f = fopen(path, "w");
        if (!f) { printf("fsstat: cannot make %s\n", path); return 1; }
        fputs("hello", f);
        fclose(f);
    }
    int n = banana_cpus();
    if (n < 1) n = 1;
    if (n > FS_THR) n = FS_THR;
    int ids[FS_THR];
    g_fsstop = 0; g_fsbad = 0; g_fsseen = 0;
    for (int k = 0; k < n; k++) { g_fsn[k] = 0; ids[k] = banana_thread(fs_worker, (void*)(long)k); }
    unsigned t0 = banana_ticks();
    banana_sleep((unsigned)ms);
    unsigned long total = 0;
    for (int k = 0; k < n; k++) total += g_fsn[k];
    unsigned t = banana_ticks() - t0;
    g_fsstop = 1;
    for (int k = 0; k < n; k++) if (ids[k] > 0) banana_join(ids[k]);
    for (int i = 0; i < FS_FILES; i++) { snprintf(path, sizeof path, "%s/file%02d", g_fsdir, i); __banana->remove(path); }
    __banana->remove(g_fsdir);
    int cores = 0;
    for (int k = 0; k < 64; k++) if (g_fsseen & (1ull << k)) cores++;
    if (!t) t = 1;
    printf("fsstat: %d threads for %u ms: %lu lookups/s (readdir + stat of %d files), on %d core%s%s\n",
           n, t, (unsigned long)(total * 1000ull / t), FS_FILES, cores, cores == 1 ? "" : "s",
           g_fsbad ? " - WRONG ANSWERS" : "");
    if (g_fsbad) printf("fsstat: a lookup gave a wrong answer (%d)\n", g_fsbad);
    return g_fsbad || !total;
}

/* fdcalls: a thread per core, for MS ms: sigaction, a pipe, a write, the
 * ends' fd_info, a dup and the closes - calls a second, the cores they ran
 * on, every answer checked and no descriptor left over (kernel/app.c
 * call_here: on the app's core; before, every one on the first core) */
#define FC_THR 16
static volatile int g_fcstop, g_fcbad, g_fcfile = -1;
static volatile unsigned long g_fcn[FC_THR];
static volatile unsigned long long g_fcseen;

static int fc_worker(void* arg) {
    long id = (long)arg;
    banana_fdinfo_t in;
    while (!g_fcstop) {
        int fds[2];
        if (__banana->sig_action(10, (int)(g_fcn[id] & 1), 0) != 0) { g_fcbad = 1; break; }   /* SIGUSR1: ignored, default */
        if (__banana->fd_pipe(fds, 0) != 0) { g_fcbad = 2; break; }
        if (__banana->write(fds[1], "hello", 5) != 5) g_fcbad = 3;
        if (__banana->fd_info(fds[0], &in) != 0 || in.type != BANANA_FD_PIPE || in.size != 5 || in.flags != 0) g_fcbad = 4;
        unsigned long long rid = in.id;
        if (__banana->fd_info(fds[1], &in) != 0 || in.type != BANANA_FD_PIPE || in.flags != 1 || in.id == rid) g_fcbad = 5;
        int d = __banana->fd_dup(fds[0], 0, 0);
        if (d < 0 || __banana->fd_info(d, &in) != 0 || in.id != rid) g_fcbad = 6;
        /* fcntl: non-blocking on the write end, close-on-exec on the copy */
        if (__banana->fd_fcntl(fds[1], 4, 0x800) != 0 || __banana->fd_fcntl(fds[1], 3, 0) != (1 | 0x800)) g_fcbad = 9;
        if (d >= 0 && (__banana->fd_fcntl(d, 2, 1) != 0 || __banana->fd_fcntl(d, 1, 0) != 1)) g_fcbad = 10;
        /* dup2 onto a number of its own, twice: the second replaces the first */
        int t = 200 + (int)id;
        if (__banana->fd_dup(fds[0], t, BANANA_DUP_TO) != t || __banana->fd_dup(fds[1], t, BANANA_DUP_TO) != t) g_fcbad = 11;
        unsigned long long wid = 0;
        if (__banana->fd_info(fds[1], &in) == 0) wid = in.id;
        if (__banana->fd_info(t, &in) != 0 || in.id != wid || in.cloexec) g_fcbad = 12;
        if (__banana->close(t) != 0) g_fcbad = 13;
        /* fstat of a file every thread has open (5 bytes, a regular file) */
        banana_ustat_t us;
        if (__banana->fs_fdstat(g_fcfile, &us) != 0 || us.size != 5 || (us.mode & 0170000) != 0100000) g_fcbad = 14;
        if (__banana->close(fds[1]) != 0 || __banana->close(fds[0]) != 0 || (d >= 0 && __banana->close(d) != 0)) g_fcbad = 7;
        g_fcn[id] += 20;
        int c = core_id();
        if (c < 64) __sync_fetch_and_or(&g_fcseen, 1ull << c);
    }
    return 0;
}

static int t_fdcalls(int ms) {
    int probe[2];
    if (__banana->fd_pipe(probe, 0) != 0) { printf("fdcalls: no pipe\n"); return 1; }
    __banana->close(probe[0]); __banana->close(probe[1]);
    const char* fpath = "/tmp/systest-fdcalls";
    FILE* ff = fopen(fpath, "w");
    if (!ff) { printf("fdcalls: cannot make %s\n", fpath); return 1; }
    fputs("hello", ff);
    fclose(ff);
    g_fcfile = __banana->open(fpath, BANANA_O_READ);
    if (g_fcfile < 0) { printf("fdcalls: cannot open %s\n", fpath); return 1; }
    int n = banana_cpus();
    if (n < 1) n = 1;
    if (n > FC_THR) n = FC_THR;
    int ids[FC_THR];
    g_fcstop = 0; g_fcbad = 0; g_fcseen = 0;
    for (int k = 0; k < n; k++) { g_fcn[k] = 0; ids[k] = banana_thread(fc_worker, (void*)(long)k); }
    unsigned t0 = banana_ticks();
    banana_sleep((unsigned)ms);
    unsigned long total = 0;
    for (int k = 0; k < n; k++) total += g_fcn[k];
    unsigned t = banana_ticks() - t0;
    g_fcstop = 1;
    for (int k = 0; k < n; k++) if (ids[k] > 0) banana_join(ids[k]);
    __banana->sig_action(10, 0, 0);
    __banana->close(g_fcfile);
    __banana->remove(fpath);
    /* every descriptor given back: the next pipe gets the same numbers */
    int again[2];
    int leak = __banana->fd_pipe(again, 0) != 0 || again[0] != probe[0] || again[1] != probe[1];
    if (!leak) { __banana->close(again[0]); __banana->close(again[1]); }
    int cores = 0;
    for (int k = 0; k < 64; k++) if (g_fcseen & (1ull << k)) cores++;
    if (!t) t = 1;
    printf("fdcalls: %d threads for %u ms: %lu calls/s (sigaction, pipe, write, fd_info, dup, dup2, fcntl, fstat, close), on %d core%s%s%s\n",
           n, t, (unsigned long)(total * 1000ull / t), cores, cores == 1 ? "" : "s",
           g_fcbad ? " - WRONG ANSWERS" : "", leak ? " - DESCRIPTORS LEFT OVER" : "");
    if (g_fcbad) printf("fdcalls: a call gave a wrong answer (%d)\n", g_fcbad);
    return g_fcbad || leak || !total;
}

/* calls: a thread per core, the cheapest call over and over (each
 * thread's count on a cache line of its own) */
static volatile int g_clstop;
static struct { volatile unsigned long n; char pad[56]; } g_cln[FC_THR] __attribute__((aligned(64)));
static volatile unsigned long long g_clseen;

static int cl_worker(void* arg) {
    long id = (long)arg;
    unsigned long n = 0;
    while (!g_clstop) {
        for (int i = 0; i < 64; i++) (void)__banana->cpu_count();
        n += 64;
        g_cln[id].n = n;
        int c = core_id();
        if (c < 64 && !(g_clseen & (1ull << c))) __sync_fetch_and_or(&g_clseen, 1ull << c);
    }
    return 0;
}

static int t_calls(int ms) {
    int n = banana_cpus();
    if (n < 1) n = 1;
    if (n > FC_THR) n = FC_THR;
    int ids[FC_THR];
    g_clstop = 0; g_clseen = 0;
    for (int k = 0; k < n; k++) { g_cln[k].n = 0; ids[k] = banana_thread(cl_worker, (void*)(long)k); }
    banana_sleep(50);                                     /* (all of them started) */
    unsigned long n0[FC_THR];
    for (int k = 0; k < n; k++) n0[k] = g_cln[k].n;
    unsigned t0 = banana_ticks();
    banana_sleep((unsigned)ms);
    unsigned t = banana_ticks() - t0;
    unsigned long total = 0;
    for (int k = 0; k < n; k++) total += g_cln[k].n - n0[k];
    g_clstop = 1;
    for (int k = 0; k < n; k++) if (ids[k] > 0) banana_join(ids[k]);
    int cores = 0;
    for (int k = 0; k < 64; k++) if (g_clseen & (1ull << k)) cores++;
    if (!t) t = 1;
    printf("calls: %d threads for %u ms: %lu calls/s (cpu_count), on %d core%s\n",
           n, t, (unsigned long)(total * 1000ull / t), cores, cores == 1 ? "" : "s");
    return !total;
}

/* smt: one busy thread per whole physical core (not the first one's: the
 * kernel's), for MS ms; every 20 ms, where they are: a sample is "doubled"
 * when two share a physical core (its two hyperthreads) while another one
 * has none. /proc/cpuinfo gives each APIC id's package and core. */
#define SMT_MAX 64
static volatile int g_smtstop;
static volatile int g_smtat[SMT_MAX];
static volatile unsigned long g_smtn[SMT_MAX];

static int smt_worker(void* arg) {
    long id = (long)arg;
    while (!g_smtstop) {
        g_smtat[id] = core_id();
        for (volatile int k = 0; k < 2000; k++) {}
        g_smtn[id]++;
    }
    return 0;
}

static int t_smt(int ms) {
    /* APIC id -> physical core number (package, core) */
    static int phys_of[256];
    int pkg[SMT_MAX], cor[SMT_MAX], nphys = 0, first_phys = -1;
    for (int i = 0; i < 256; i++) phys_of[i] = -1;
    FILE* f = fopen("/proc/cpuinfo", "r");
    if (!f) { printf("smt: no /proc/cpuinfo\n"); return 1; }
    char line[256];
    int cp = -1, cc = -1, ca = -1, proc = -1, threads = 0;
    while (fgets(line, sizeof line, f)) {
        int v;
        if (sscanf(line, "processor : %d", &v) == 1) { proc = v; cp = cc = ca = -1; }
        else if (sscanf(line, "physical id : %d", &v) == 1) cp = v;
        else if (sscanf(line, "core id : %d", &v) == 1) cc = v;
        else if (sscanf(line, "apicid : %d", &v) == 1) ca = v;
        if (proc >= 0 && cp >= 0 && cc >= 0 && ca >= 0 && ca < 256) {
            int k;
            for (k = 0; k < nphys; k++) if (pkg[k] == cp && cor[k] == cc) break;
            if (k == nphys && nphys < SMT_MAX) { pkg[k] = cp; cor[k] = cc; nphys++; }
            phys_of[ca] = k;
            if (proc == 0) first_phys = k;
            threads++;
            proc = -1;
        }
    }
    fclose(f);
    int want = nphys - 1;                       /* (the first core's physical core: the kernel's) */
    if (threads <= nphys || want < 2) {
        printf("smt: %d processors on %d physical cores - no hyperthreads to share, nothing to check\n", threads, nphys);
        return 0;
    }
    if (want > SMT_MAX) want = SMT_MAX;
    int ids[SMT_MAX];
    g_smtstop = 0;
    for (int k = 0; k < want; k++) { g_smtat[k] = -1; g_smtn[k] = 0; ids[k] = banana_thread(smt_worker, (void*)(long)k); }
    banana_sleep(300);                          /* (placed first) */
    int samples = 0, doubled = 0;
    unsigned t0 = banana_ticks();
    while ((int)(banana_ticks() - t0) < ms) {
        int on[SMT_MAX] = { 0 };
        int ok = 1;
        for (int k = 0; k < want; k++) {
            int a = g_smtat[k];
            int p = a >= 0 && a < 256 ? phys_of[a] : -1;
            if (p < 0) { ok = 0; break; }
            on[p]++;
        }
        if (ok) {
            int two = 0, none = 0;
            for (int p = 0; p < nphys; p++) {
                if (p == first_phys) continue;
                if (on[p] >= 2) two = 1;
                if (!on[p]) none = 1;
            }
            samples++;
            if (two && none) doubled++;
        }
        banana_sleep(20);
    }
    g_smtstop = 1;
    unsigned long total = 0;
    for (int k = 0; k < want; k++) { if (ids[k] > 0) banana_join(ids[k]); total += g_smtn[k]; }
    printf("smt: %d threads on %d physical cores of 2+ threads (%d processors): %d of %d samples with two on one core and another core empty (%d%%), %lu rounds/s\n",
           want, nphys, threads, doubled, samples, samples ? doubled * 100 / samples : 0,
           (unsigned long)(total * 1000ull / (unsigned)(ms > 0 ? ms + 300 : 1)));
    return 0;
}

/* tcp: MIB MiB through a loopback TCP connection (127.0.0.1), written in
 * 16 KiB pieces by one thread, read by another with recv() (or read());
 * MB/s. The bytes are checked: byte i is (i * 7) & 255. */
#define TCP_PORT 47391
#define TCP_PIECE 16384
static volatile unsigned long g_tcpn;
static volatile int g_tcpgo, g_tcperr;

static int tcp_writer(void* arg) {
    (void)arg;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(TCP_PORT);
    a.sin_addr.s_addr = htonl(0x7f000001);
    if (fd < 0 || connect(fd, (struct sockaddr*)&a, sizeof a) < 0) { g_tcperr = 1; g_tcpgo = 1; if (fd >= 0) close(fd); return 1; }
    g_tcpgo = 1;
    static unsigned char b[TCP_PIECE];
    unsigned long off = 0;
    while (off < g_tcpn) {
        unsigned long n = g_tcpn - off < TCP_PIECE ? g_tcpn - off : TCP_PIECE;
        for (unsigned long i = 0; i < n; i++) b[i] = (unsigned char)((off + i) * 7);
        unsigned long put = 0;
        while (put < n) {
            long w = write(fd, b + put, n - put);
            if (w <= 0) { g_tcperr = 2; close(fd); return 1; }
            put += (unsigned long)w;
        }
        off += n;
    }
    close(fd);
    return 0;
}

/* fetch: TCP through the network card, both ways. A server (IP PORT, e.g.
 * tools/tcp_pattern_server.py on the host: 10.0.2.2 in QEMU) is asked for
 * MIB MiB ("GET n": bytes (i * 7) & 255) and sent as much ("PUT n": it
 * checks them and answers "OK n"). The bytes are checked here too. From
 * another core the socket calls run there (net/netlock.h) and their frames
 * wait for netd: this is the test of that way out. */
static int fetch_conn(const char* ip, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = inet_addr(ip);
    if (fd < 0 || connect(fd, (struct sockaddr*)&a, sizeof a) < 0) { if (fd >= 0) close(fd); return -1; }
    return fd;
}

/* httpget URL THREADS ROUNDS: as a game launcher downloads (issue 52) -
 * THREADS threads, each fetching URL whole ROUNDS times with
 * banana_http_fetch (the kernel's HTTP client, up to 16 MiB an answer) */
static const char* g_hg_url;
static int g_hg_rounds;
static volatile unsigned long g_hg_bytes;
static volatile int g_hg_fail;
static banana_mutex_t g_hg_lock = BANANA_MUTEX_INIT;
static int hg_thread(void* arg) {
    (void)arg;
    for (int r = 0; r < g_hg_rounds; r++) {
        banana_http_req_t rq;
        banana_http_resp_t rs;
        memset(&rq, 0, sizeof(rq));
        rq.url = g_hg_url;
        rq.timeout_ms = 30000;
        if (banana_http_fetch(&rq, &rs) != 0) {
            banana_lock(&g_hg_lock); g_hg_fail++; banana_unlock(&g_hg_lock);
            printf("httpget: %s\n", rs.err);
            continue;
        }
        banana_lock(&g_hg_lock); g_hg_bytes += rs.len; banana_unlock(&g_hg_lock);
        free(rs.data);
    }
    return 0;
}
static int t_httpget(const char* url, int threads, int rounds) {
    g_hg_url = url;
    g_hg_rounds = rounds;
    int ids[32];
    if (threads > 32) threads = 32;
    unsigned t0 = banana_ticks();
    for (int i = 0; i < threads; i++) ids[i] = banana_thread(hg_thread, NULL);
    for (int i = 0; i < threads; i++) if (ids[i] > 0) banana_join(ids[i]);
    unsigned ms = banana_ticks() - t0;
    printf("httpget: %d threads x %d: %lu MB in %u ms, %d failed\n", threads, rounds, g_hg_bytes >> 20, ms, g_hg_fail);
    return g_hg_fail ? 1 : 0;
}

/* parks SECS [WAITERS [HOGS]]: as Amethyst's threads (issue 53) - WAITERS
 * threads in banana_cond_timedwait with short timeouts on a few shared
 * conditions, signalled and broadcast at random by the others, with HOGS
 * threads that only compute (every core busy: the boot core takes queued
 * threads too). Checks every wait came back with its lock held. */
#define PK_CONDS 4
static banana_mutex_t g_pk_lock[PK_CONDS];
static banana_cond_t g_pk_cond[PK_CONDS];
static volatile int g_pk_stop;
static volatile unsigned long g_pk_waits, g_pk_sigs;
static volatile int g_pk_bad;
static int pk_waiter(void* arg) {
    unsigned s = (unsigned)(unsigned long)arg * 2654435761u + 1;
    unsigned long n = 0, sg = 0;
    while (!g_pk_stop) {
        s = s * 1103515245u + 12345u;
        int c = (s >> 8) % PK_CONDS;
        banana_lock(&g_pk_lock[c]);
        if ((s >> 16) & 1) {
            banana_cond_timedwait(&g_pk_cond[c], &g_pk_lock[c], 1 + (s >> 20) % 20);
            n++;
        } else if ((s >> 17) & 1) { banana_cond_signal(&g_pk_cond[c]); sg++; }
        else { banana_cond_broadcast(&g_pk_cond[c]); sg++; }
        if (!banana_trylock(&g_pk_lock[c])) { /* (held: trylock must fail) */ }
        else { g_pk_bad++; banana_unlock(&g_pk_lock[c]); }
        banana_unlock(&g_pk_lock[c]);
        if (!((s >> 24) & 15)) banana_sleep(1 + (s >> 28));
    }
    __sync_fetch_and_add(&g_pk_waits, n);
    __sync_fetch_and_add(&g_pk_sigs, sg);
    return 0;
}
static int pk_hog(void* arg) {
    (void)arg;
    volatile unsigned long x = 0;
    while (!g_pk_stop) for (int i = 0; i < 100000; i++) x += i;
    return 0;
}
static int t_parks(int secs, int waiters, int hogs) {
    int ids[64], n = 0;
    for (int i = 0; i < PK_CONDS; i++) { banana_mutex_t m = BANANA_MUTEX_INIT; banana_cond_t c = BANANA_COND_INIT; g_pk_lock[i] = m; g_pk_cond[i] = c; }
    for (int i = 0; i < waiters && n < 64; i++) ids[n++] = banana_thread(pk_waiter, (void*)(unsigned long)(i + 1));
    for (int i = 0; i < hogs && n < 64; i++) ids[n++] = banana_thread(pk_hog, NULL);
    unsigned t0 = banana_ticks();
    while (banana_ticks() - t0 < (unsigned)secs * 1000u) banana_sleep(500);
    g_pk_stop = 1;
    for (int i = 0; i < PK_CONDS; i++) banana_cond_broadcast(&g_pk_cond[i]);
    for (int i = 0; i < n; i++) if (ids[i] > 0) banana_join(ids[i]);
    printf("parks: %d s, %d waiters, %d hogs: %lu waits, %lu signals, %d bad\n", secs, waiters, hogs, g_pk_waits, g_pk_sigs, g_pk_bad);
    return g_pk_bad ? 1 : 0;
}

static int t_fetch(const char* ip, int port, int mib) {
    unsigned long n = (unsigned long)mib << 20;
    static unsigned char b[TCP_PIECE];
    char req[64];
    int bad = 0;
    /* down */
    int fd = fetch_conn(ip, port);
    if (fd < 0) { printf("fetch: cannot connect to %s:%d\n", ip, port); return 1; }
    int k = snprintf(req, sizeof req, "GET %lu\n", n);
    if (write(fd, req, (size_t)k) != k) { printf("fetch: request not sent\n"); close(fd); return 1; }
    unsigned long got = 0;
    unsigned t0 = banana_ticks();
    for (;;) {
        long r = read(fd, b, TCP_PIECE);
        if (r <= 0) break;
        for (long i = 0; i < r && !bad; i++) if (b[i] != (unsigned char)((got + (unsigned long)i) * 7)) bad = 1;
        got += (unsigned long)r;
    }
    unsigned ms = banana_ticks() - t0;
    close(fd);
    printf("fetch: down %lu of %lu bytes in %u ms: %lu.%02lu MB/s%s\n", got, n, ms,
           ms ? got / 1000 / ms : 0, ms ? (got * 100 / 1000 / ms) % 100 : 0, bad ? ", WRONG BYTES" : "");
    if (got != n) bad = 1;
    /* up */
    fd = fetch_conn(ip, port);
    if (fd < 0) { printf("fetch: cannot connect to %s:%d\n", ip, port); return 1; }
    k = snprintf(req, sizeof req, "PUT %lu\n", n);
    if (write(fd, req, (size_t)k) != k) { printf("fetch: request not sent\n"); close(fd); return 1; }
    unsigned long off = 0;
    t0 = banana_ticks();
    while (off < n) {
        unsigned long m = n - off < TCP_PIECE ? n - off : TCP_PIECE;
        for (unsigned long i = 0; i < m; i++) b[i] = (unsigned char)((off + i) * 7);
        unsigned long put = 0;
        while (put < m) {
            long w = write(fd, b + put, m - put);
            if (w <= 0) break;
            put += (unsigned long)w;
        }
        if (put < m) break;
        off += m;
    }
    char ans[64] = { 0 };
    long r = read(fd, ans, sizeof ans - 1);
    ms = banana_ticks() - t0;
    close(fd);
    if (r < 0) r = 0;
    ans[r] = 0;
    char* nl = strchr(ans, '\n');
    if (nl) *nl = 0;
    char want[64];
    snprintf(want, sizeof want, "OK %lu", n);
    int ok = off == n && !strcmp(ans, want);
    printf("fetch: up %lu of %lu bytes in %u ms: %lu.%02lu MB/s, the server: %s\n", off, n, ms,
           ms ? off / 1000 / ms : 0, ms ? (off * 100 / 1000 / ms) % 100 : 0, ans[0] ? ans : "(nothing)");
    return bad || !ok;
}

static int tcp_pass(int mib, int use_read) {
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(TCP_PORT);
    a.sin_addr.s_addr = htonl(0x7f000001);
    if (ls < 0 || bind(ls, (struct sockaddr*)&a, sizeof a) < 0 || listen(ls, 1) < 0) {
        printf("tcp: cannot listen on 127.0.0.1:%d\n", TCP_PORT);
        if (ls >= 0) close(ls);
        return 1;
    }
    g_tcpn = (unsigned long)mib << 20;
    g_tcpgo = g_tcperr = 0;
    int th = banana_thread(tcp_writer, 0);
    int fd = accept(ls, NULL, NULL);
    close(ls);
    if (fd < 0) { printf("tcp: accept failed\n"); if (th > 0) banana_join(th); return 1; }
    static unsigned char b[TCP_PIECE];
    unsigned long got = 0, calls = 0;
    int bad = 0;
    unsigned t0 = banana_ticks();
    while (got < g_tcpn) {
        long r = use_read ? read(fd, b, TCP_PIECE) : recv(fd, b, TCP_PIECE, 0);
        if (r <= 0) break;
        for (long i = 0; i < r; i++) if (b[i] != (unsigned char)((got + (unsigned long)i) * 7)) { bad = 1; break; }
        got += (unsigned long)r;
        calls++;
        if (bad) break;
    }
    unsigned ms = banana_ticks() - t0;
    close(fd);
    if (th > 0) banana_join(th);
    if (ms == 0) ms = 1;
    printf("tcp: %d MiB through 127.0.0.1 with %s in %u ms: %lu.%02lu MB/s, %lu calls (%lu bytes each)%s%s\n",
           mib, use_read ? "read()" : "recv()", ms, got / 1000ul / ms, got / 10ul / ms % 100, calls, calls ? got / calls : 0,
           bad ? " - WRONG BYTES" : "", got < g_tcpn || g_tcperr ? " - SHORT" : "");
    return bad || got < g_tcpn || g_tcperr;
}

static int t_tcp(int mib) {
    int bad = tcp_pass(mib, 0);
    bad |= tcp_pass(mib, 1);
    return bad;
}

/* wakelat: how long a woken thread takes to run. A waker stamps the time
 * (uptime_ns) and wakes a sleeper (wait/wake), which reads the clock as
 * soon as it runs; N rounds, a short pause between, while BUSY threads
 * spin on the other cores (0: idle cores). Median, 99th percentile and
 * longest, microseconds. */
#define WL_MAX 4000
static volatile int g_wlword, g_wlstop, g_wlready;
static volatile unsigned long long g_wlstamp;
static unsigned g_wlus[WL_MAX];
static int g_wln;

static unsigned long long wl_now(void) { unsigned long long t = 0; __banana->uptime_ns(&t); return t; }

static int wl_sleeper(void* arg) {
    (void)arg;
    for (int i = 0; i < g_wln; i++) {
        int seen = g_wlword;
        g_wlready = 1;
        while (g_wlword == seen) __banana->wait(&g_wlword, seen, 1000);
        unsigned long long d = wl_now() - g_wlstamp;
        g_wlus[i] = (unsigned)(d / 1000ull);
    }
    return 0;
}

static int wl_busy(void* arg) {
    (void)arg;
    while (!g_wlstop) for (volatile int k = 0; k < 1000; k++) {}
    return 0;
}

static int wl_cmp(const void* a, const void* b) {
    unsigned x = *(const unsigned*)a, y = *(const unsigned*)b;
    return x < y ? -1 : x > y;
}

static int t_wakelat(int n, int busy) {
    if (!BANANA_HAS(__banana, uptime_ns)) { printf("wakelat: no uptime_ns\n"); return 1; }
    if (n <= 0 || n > WL_MAX) n = 2000;
    if (busy < 0) busy = 0;
    if (busy > 64) busy = 64;
    g_wln = n;
    g_wlstop = 0;
    int ids[64];
    for (int k = 0; k < busy; k++) ids[k] = banana_thread(wl_busy, 0);
    banana_sleep(100);
    int sl = banana_thread(wl_sleeper, 0);
    for (int i = 0; i < n; i++) {
        while (!g_wlready) for (volatile int k = 0; k < 50; k++) {}
        g_wlready = 0;
        for (volatile int k = 0; k < 2000; k++) {}       /* (asleep by now, mostly) */
        g_wlstamp = wl_now();
        __sync_fetch_and_add(&g_wlword, 1);
        __banana->wake(&g_wlword, 1);
        if (i % 64 == 63) banana_sleep(1);
    }
    banana_join(sl);
    g_wlstop = 1;
    for (int k = 0; k < busy; k++) if (ids[k] > 0) banana_join(ids[k]);
    qsort(g_wlus, (size_t)n, sizeof g_wlus[0], wl_cmp);
    printf("wakelat: %d wakes, %d busy threads: median %u us, 99%% under %u us, longest %u us\n",
           n, busy, g_wlus[n / 2], g_wlus[n * 99 / 100], g_wlus[n - 1]);
    return 0;
}

/* pipes: N pipes at once, a writer and a reader each */
#define PP_MAX 8
static int g_ppfd[PP_MAX][2];
static volatile unsigned g_ppbad;
static unsigned long g_pptotal;
static unsigned long long g_ppseen;

static int pp_writer(void* arg) {
    int k = (int)(long)arg;
    unsigned char* b = (unsigned char*)malloc(PIPE_CHUNK);
    if (!b) { g_ppbad = 1; return 1; }
    for (unsigned long at = 0; at < g_pptotal;) {
        unsigned long n = g_pptotal - at < PIPE_CHUNK ? g_pptotal - at : PIPE_CHUNK;
        for (unsigned long i = 0; i < n; i++) b[i] = pipe_byte(at + i + (unsigned long)k);
        for (unsigned long put = 0; put < n;) {
            long r = __banana->write(g_ppfd[k][1], b + put, n - put);
            if (r <= 0) { g_ppbad = 1; free(b); return 1; }
            put += (unsigned long)r;
        }
        at += n;
        int c = core_id();
        if (c < 64) __sync_fetch_and_or(&g_ppseen, 1ull << c);
    }
    free(b);
    __banana->close(g_ppfd[k][1]);
    return 0;
}

static int pp_reader(void* arg) {
    int k = (int)(long)arg;
    unsigned char* b = (unsigned char*)malloc(PIPE_CHUNK);
    if (!b) { g_ppbad = 1; return 1; }
    unsigned long got = 0;
    for (;;) {
        long r = __banana->read(g_ppfd[k][0], b, PIPE_CHUNK);
        if (r < 0) { g_ppbad = 1; break; }
        if (r == 0) break;
        for (long i = 0; i < r; i++)
            if (b[i] != pipe_byte(got + (unsigned long)i + (unsigned long)k)) { g_ppbad = 1; break; }
        got += (unsigned long)r;
        int c = core_id();
        if (c < 64) __sync_fetch_and_or(&g_ppseen, 1ull << c);
    }
    free(b);
    __banana->close(g_ppfd[k][0]);
    if (got != g_pptotal) g_ppbad = 1;
    return 0;
}

static int t_pipes(int n, int mib) {
    if (n > PP_MAX) n = PP_MAX;
    g_pptotal = (unsigned long)mib << 20; g_ppbad = 0; g_ppseen = 0;
    for (int k = 0; k < n; k++)
        if (__banana->fd_pipe(g_ppfd[k], 0) != 0) { printf("pipes: no pipe\n"); return 1; }
    int ids[2 * PP_MAX];
    unsigned t0 = banana_ticks();
    for (int k = 0; k < n; k++) {
        ids[2 * k] = banana_thread(pp_writer, (void*)(long)k);
        ids[2 * k + 1] = banana_thread(pp_reader, (void*)(long)k);
    }
    int bad = 0;
    for (int k = 0; k < 2 * n; k++) {
        if (ids[k] <= 0) { bad = 1; continue; }
        if (banana_join(ids[k]) != 0) bad = 1;
    }
    unsigned ms = banana_ticks() - t0;
    if (g_ppbad) { printf("pipes: a byte went wrong or missing\n"); bad = 1; }
    int cores = 0;
    for (int k = 0; k < 64; k++) cores += (g_ppseen >> k) & 1;
    unsigned long long all = (unsigned long long)g_pptotal * (unsigned)n;
    printf("pipes: %d pipes, %lu KiB each in %u ms: %lu KB/s in all, on %d core%s\n", n, g_pptotal >> 10, ms,
           ms ? (unsigned long)(all / ms) : 0ul, cores, cores == 1 ? "" : "s");
    return bad;
}

static int t_pipe(int mib) {
    int bad = pipe_pass((unsigned long)mib << 20, PIPE_CHUNK, "4 KiB writes");
    bad |= pipe_pass(1ul << 20, 100, "100-byte writes");
    bad |= pipe_pong();
    return bad;
}

/* hogN: TEST (any of the others) while a thread kept on core N
 * (sched_affinity) spins the whole time. hog0: does app work on the other
 * cores still need core 0? hog1 is the control - the same lost core, not
 * the boot one. Then the hog's rounds a second: it ran there. */
static volatile int g_hog_stop, g_hog_on, g_hog_core;
static volatile unsigned long g_hog_n;
static int hog_worker(void* arg) {
    (void)arg;
    unsigned long long m = 1ull << g_hog_core;
    if (__banana->sched_affinity(-1, 1, &m) != 0) { g_hog_on = -1; return 1; }
    g_hog_on = 1;
    while (!g_hog_stop) { for (volatile int k = 0; k < 1000; k++) {} g_hog_n++; }
    return 0;
}

/* no-execute (64-bit kernel, a processor with NX): code bytes put in data
 * must not run - "stack" and "data" stop the app (139) - while memory
 * mapped with PROT_EXEC ("exec") or made so with mprotect ("mprotect") runs
 * them: 0. (Where they did run anyway: 2.) "code" and "const": its own code
 * and constants are not written - stopped (139), 2 if they were */
static const unsigned char k_ret42[] = { 0xB8, 42, 0, 0, 0, 0xC3 };   /* mov eax, 42; ret */
static int t_nx(const char* how) {
    typedef int (*fn_t)(void);
    if (!strcmp(how, "stack")) {
        volatile unsigned char buf[16];
        memcpy((void*)buf, k_ret42, sizeof(k_ret42));
        return ((fn_t)(uintptr_t)buf)() == 42 ? 2 : 3;
    }
    if (!strcmp(how, "code") || !strcmp(how, "const")) {
        volatile unsigned char* at = how[2] == 'd' ? (volatile unsigned char*)(uintptr_t)&t_pipe : (volatile unsigned char*)k_ret42;
        *at = (unsigned char)(*at + 1);
        return 2;
    }
    if (!strcmp(how, "malloc") || !strcmp(how, "mallocx")) {           /* the SDK's malloc */
        unsigned char* b = aligned_alloc(4096, 8192);
        if (!b) return 4;
        memcpy(b, k_ret42, sizeof(k_ret42));
        if (how[6] == 'x' && mprotect(b, 4096, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 5;
        int r = ((fn_t)(uintptr_t)b)();
        if (how[6] == 'x') mprotect(b, 4096, PROT_READ | PROT_WRITE);
        free(b);
        return how[6] == 'x' ? (r == 42 ? 0 : 6) : (r == 42 ? 2 : 3);
    }
    if (!strcmp(how, "umem") || !strcmp(how, "umemx")) {               /* the system's malloc: ordinary memory */
        unsigned char* raw = __banana->malloc(3 * 4096);
        if (!raw) return 4;
        unsigned char* b = (unsigned char*)(((uintptr_t)raw + 4095) & ~(uintptr_t)4095);
        memcpy(b, k_ret42, sizeof(k_ret42));
        if (how[4] == 'x' && __banana->vm_protect(b, 4096, BANANA_PROT_READ | BANANA_PROT_WRITE | BANANA_PROT_EXEC) != 0) return 5;
        int r = ((fn_t)(uintptr_t)b)();
        if (how[4] == 'x') __banana->vm_protect(b, 4096, BANANA_PROT_READ | BANANA_PROT_WRITE);
        __banana->free(raw);
        return how[4] == 'x' ? (r == 42 ? 0 : 6) : (r == 42 ? 2 : 3);
    }
    int exec = !strcmp(how, "exec");
    unsigned char* m = mmap(NULL, 4096, PROT_READ | PROT_WRITE | (exec ? PROT_EXEC : 0), MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return 4;
    memcpy(m, k_ret42, sizeof(k_ret42));
    if (!strcmp(how, "mprotect") && mprotect(m, 4096, PROT_READ | PROT_EXEC) != 0) return 5;
    int r = ((fn_t)(uintptr_t)m)();
    munmap(m, 4096);
    if (!strcmp(how, "data")) return r == 42 ? 2 : 3;
    return r == 42 ? 0 : 6;
}

/* fdrace (issue 54): threads on the other cores make and close pipes over
 * and over (a pipe's close runs where it is made: call_here), while this
 * thread asks the boot core about the same descriptor numbers - poll(),
 * seek() (home: they looked a descriptor up). A lookup that took its
 * reference outside the descriptor lock held a description another core
 * had just freed: the kernel spun for ever on a freed pipe's lock
 * (interrupts off: the whole system stopped), or crashed. Passes when
 * the time is up with every call answered and nothing left over. */
static volatile int g_frstop;
static struct { volatile unsigned long n; char pad[56]; } g_frn[FC_THR] __attribute__((aligned(64)));

static int fr_worker(void* arg) {
    long id = (long)arg;
    unsigned long n = 0;
    while (!g_frstop) {
        int fds[2];
        if (__banana->fd_pipe(fds, 0) != 0) { banana_sleep(1); continue; }
        (void)__banana->write(fds[1], "x", 1);
        __banana->close(fds[0]);
        __banana->close(fds[1]);
        g_frn[id].n = ++n;
    }
    return 0;
}

static int t_fdrace(int ms) {
    int probe[2];
    if (__banana->fd_pipe(probe, 0) != 0) { printf("fdrace: no pipe\n"); return 1; }
    __banana->close(probe[0]); __banana->close(probe[1]);
    int n = banana_cpus() - 1;
    if (n < 1) n = 1;
    if (n > FC_THR) n = FC_THR;
    int ids[FC_THR];
    g_frstop = 0;
    for (int k = 0; k < n; k++) { g_frn[k].n = 0; ids[k] = banana_thread(fr_worker, (void*)(long)k); }
    typedef struct { int fd; short events, revents; } pfd_t;
    enum { NFD = 2 * FC_THR };
    pfd_t pf[NFD];
    unsigned long looks = 0;
    unsigned t0 = banana_ticks();
    while (banana_ticks() - t0 < (unsigned)ms) {
        for (int i = 0; i < NFD; i++) { pf[i].fd = probe[0] + i; pf[i].events = 1 | 4; pf[i].revents = 0; }
        (void)__banana->poll(pf, NFD, 0);
        for (int i = 0; i < NFD; i++) (void)__banana->seek(probe[0] + i, 0, BANANA_SEEK_CUR);
        looks += NFD * 2;
    }
    unsigned t = banana_ticks() - t0;
    g_frstop = 1;
    unsigned long made = 0;
    for (int k = 0; k < n; k++) { if (ids[k] > 0) banana_join(ids[k]); made += g_frn[k].n; }
    int again[2];
    int leak = __banana->fd_pipe(again, 0) != 0 || again[0] != probe[0] || again[1] != probe[1];
    if (!leak) { __banana->close(again[0]); __banana->close(again[1]); }
    if (!t) t = 1;
    printf("fdrace: %d threads for %u ms: %lu pipes/s made and closed, %lu lookups/s from the boot core%s\n",
           n, t, (unsigned long)(made * 1000ull / t), (unsigned long)(looks * 1000ull / t), leak ? " - DESCRIPTORS LEFT OVER" : "");
    return leak || !made || !looks;
}

/* forkrace: what fork() shares is copied at the next write - by one thread,
 * while others use the page on other cores. (They went on reading the old
 * page; and what they wrote while fork() was at work could be lost.) */
#ifdef __x86_64__
#define FK_PAGES 64
#define FK_THR   3
static volatile unsigned g_fk_x[1024] __attribute__((aligned(4096)));
static volatile unsigned* g_fk_y;                /* (a page fork() copies for nobody) */
static volatile unsigned g_fk_mem[FK_PAGES][1024] __attribute__((aligned(4096)));
static volatile int g_fk_stop, g_fk_lost, g_fk_old;

static int fk_reader(void* arg) {
    (void)arg;
    while (!g_fk_stop) {
        unsigned y = g_fk_y[0], x = g_fk_x[0];   /* (x is written first) */
        if ((int)(x - y) < 0) g_fk_old++;
        g_fk_y[16] = y;
    }
    return 0;
}

static int fk_writer(void* arg) {
    int me = (int)(long)arg * 64;
    unsigned last[FK_PAGES] = { 0 };
    for (unsigned n = 1; !g_fk_stop; n++)
        for (int p = 0; p < FK_PAGES; p++) {
            if (g_fk_mem[p][me] != last[p]) __atomic_fetch_add(&g_fk_lost, 1, __ATOMIC_RELAXED);
            g_fk_mem[p][me] = last[p] = n;
        }
    return 0;
}

static int fk_alloc(void* arg) {
    void* live[64] = { 0 };
    unsigned x = 99u + (unsigned)(long)arg;
    while (!g_fk_stop) {
        unsigned k = xs(&x) % 64;
        free(live[k]);
        live[k] = malloc(16 + xs(&x) % 40000);
        if (live[k]) *(char*)live[k] = 1;
    }
    for (int k = 0; k < 64; k++) free(live[k]);
    return 0;
}

static int t_forkrace(int n) {
    int ids[FK_THR], hung = 0, bad = 0, st;
    unsigned t0 = banana_ticks();
    /* a child that keeps the pages shared, a write, and a thread that waits to see it */
    g_fk_y = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if ((void*)g_fk_y == MAP_FAILED) { printf("forkrace: no shared page\n"); return 1; }
    g_fk_stop = 0;
    ids[0] = banana_thread(fk_reader, 0);
    for (int i = 1; i <= n; i++) {
        int kid = fork();
        if (!kid) for (;;) banana_sleep(1000);
        if (kid < 0) { bad++; break; }
        g_fk_x[0] = (unsigned)i;
        g_fk_y[0] = (unsigned)i;
        unsigned w = banana_ticks();
        while (g_fk_y[16] != (unsigned)i && banana_ticks() - w < 500) { }
        kill(kid, SIGKILL);
        waitpid(kid, &st, 0);
    }
    g_fk_stop = 1;
    if (ids[0] > 0) banana_join(ids[0]);
    /* threads that write all the time */
    g_fk_stop = 0;
    for (int k = 0; k < FK_THR; k++) ids[k] = banana_thread(fk_writer, (void*)(long)k);
    for (int i = 0; i < n; i++) {
        int kid = fork();
        if (!kid) { banana_sleep(1); _exit(0); }
        if (kid < 0) { bad++; break; }
        waitpid(kid, &st, 0);
    }
    g_fk_stop = 1;
    for (int k = 0; k < FK_THR; k++) if (ids[k] > 0) banana_join(ids[k]);
    /* threads that allocate all the time: the child can, too */
    g_fk_stop = 0;
    for (int k = 0; k < FK_THR; k++) ids[k] = banana_thread(fk_alloc, (void*)(long)k);
    for (int i = 0; i < n && !hung; i++) {
        int kid = fork();
        if (!kid) {
            for (int k = 0; k < 60; k++) { void* p = malloc(16 + (size_t)k * 600); if (!p) _exit(2); free(p); }
            _exit(0);
        }
        if (kid < 0) { bad++; break; }
        unsigned w = banana_ticks();
        int got;
        while (!(got = waitpid(kid, &st, WNOHANG)) && banana_ticks() - w < 10000) banana_sleep(1);
        if (!got) { hung++; kill(kid, SIGKILL); waitpid(kid, &st, 0); }
        else if (st) bad++;
    }
    g_fk_stop = 1;
    for (int k = 0; k < FK_THR; k++) if (ids[k] > 0) banana_join(ids[k]);
    printf("forkrace: %d forks with threads at work, %u ms: %d times an old page read, %d writes lost, %d children hung, %d failed\n",
           3 * n, banana_ticks() - t0, g_fk_old, g_fk_lost, hung, bad);
    return g_fk_old || g_fk_lost || hung || bad;
}
#endif

int main(int argc, char** argv) {
    const char* m = argc > 1 ? argv[1] : "";
    int a = argc > 2 ? atoi(argv[2]) : 0;
    if (!strncmp(m, "hog", 3) && m[3] >= '0' && m[3] <= '9' && argc > 2) {
        g_hog_core = atoi(m + 3) & 63;
        if (!BANANA_HAS(__banana, sched_affinity) || !BANANA_HAS(__banana, uptime_ns)) { printf("hog: the kernel has no sched_affinity\n"); return 1; }
        g_hog_stop = 0; g_hog_on = 0; g_hog_n = 0;
        int h = banana_thread(hog_worker, 0);
        while (!g_hog_on) banana_sleep(1);
        if (g_hog_on < 0) { banana_join(h); printf("hog%d: no such core\n", g_hog_core); return 1; }
        unsigned long long t0 = wl_now();
        unsigned long n0 = g_hog_n;
        int rc = main(argc - 1, argv + 1);
        unsigned long n = g_hog_n - n0;
        unsigned long long ms = (wl_now() - t0) / 1000000ull;
        g_hog_stop = 1;
        banana_join(h);
        printf("hog%d: a thread kept on core %d spun meanwhile: %lu rounds/s for %llu ms\n", g_hog_core, g_hog_core, ms ? (unsigned long)(n * 1000ull / ms) : 0ul, ms);
        return rc;
    }
    if (!strcmp(m, "ring")) return t_ring();
    if (!strcmp(m, "nx") && argc > 2) return t_nx(argv[2]);
    if (!strcmp(m, "parks")) return t_parks(argc > 2 ? atoi(argv[2]) : 30, argc > 3 ? atoi(argv[3]) : 12, argc > 4 ? atoi(argv[4]) : 4);
    if (!strcmp(m, "httpget") && argc > 2) return t_httpget(argv[2], argc > 3 ? atoi(argv[3]) : 4, argc > 4 ? atoi(argv[4]) : 4);
    /* the kernel's memory (its code at 1 MiB): reading it, or giving it to a
     * system call to read, must stop the app (139) - it never gets to 0 */
    if (!strcmp(m, "kread")) { printf("%d\n", *(volatile int*)0x100000); return 0; }
    if (!strcmp(m, "kptr")) { write(1, (const void*)0x100000, 16); return 0; }
    if (!strcmp(m, "mem")) return t_mem(a > 0 ? a : 64, argc > 3 && !strcmp(argv[3], "high"));
    if (!strcmp(m, "threads")) return t_threads(a > 0 ? a : 8);
    if (!strcmp(m, "files")) return t_files(a > 0 ? a : 8);
    if (!strcmp(m, "cores")) return t_cores();
    if (!strcmp(m, "pool")) return t_pool();
    if (!strcmp(m, "clock")) return t_clock();
    if (!strcmp(m, "suspend") && argc>2) return t_suspend(argv[2]);
    if (!strcmp(m, "idle")) { banana_sleep(a > 0 ? (unsigned)a : 1000); return 0; }
    if (!strcmp(m, "swap")) return t_swap(a > 0 ? a : 32, argc > 3 ? atoi(argv[3]) : 3000);
    if (!strcmp(m, "malloc")) return t_malloc();
    if (!strcmp(m, "avx")) return t_avx();
    if (!strcmp(m, "syscall")) return t_syscall();
    if (!strcmp(m, "tlb")) return t_tlb();
    if (!strcmp(m, "pipe")) return t_pipe(a > 0 ? a : 32);
    if (!strcmp(m, "pipes")) return t_pipes(a > 0 ? a : 2, argc > 3 && atoi(argv[3]) > 0 ? atoi(argv[3]) : 16);
    if (!strcmp(m, "affinity")) return t_affinity();
#ifdef __x86_64__
    if (!strcmp(m, "forkrace")) return t_forkrace(a > 0 ? a : 100);
#endif
    if (!strcmp(m, "fsstat")) return t_fsstat(a > 0 ? a : 2000);
    if (!strcmp(m, "fdcalls")) return t_fdcalls(a > 0 ? a : 2000);
    if (!strcmp(m, "fdrace")) return t_fdrace(a > 0 ? a : 5000);
    if (!strcmp(m, "calls")) return t_calls(a > 0 ? a : 2000);
    if (!strcmp(m, "smt")) return t_smt(a > 0 ? a : 3000);
    if (!strcmp(m, "tcp")) return t_tcp(a > 0 ? a : 16);
    if (!strcmp(m, "fetch") && argc > 3) return t_fetch(argv[2], atoi(argv[3]), argc > 4 && atoi(argv[4]) > 0 ? atoi(argv[4]) : 16);
    if (!strcmp(m, "wakelat")) return t_wakelat(a > 0 ? a : 2000, argc > 3 ? atoi(argv[3]) : 0);
    if (!strcmp(m, "spin")) return t_spin(a > 0 ? a : 2000, argc > 3 && !strcmp(argv[3], "join"));
    printf("usage: systest ring | parks [SECS [WAITERS [HOGS]]] | httpget URL [THREADS [ROUNDS]] | kread | kptr | mem N [high] | threads N | files N | cores | clock | suspend PATH | idle MS | swap N MS | malloc | avx | syscall | tlb | pool | pipe [MIB] | pipes [N [MIB]] | spin [MS [join]] | affinity | forkrace [N] | fsstat [MS] | fdcalls [MS] | fdrace [MS] | calls [MS] | smt [MS] | tcp [MIB] | fetch IP PORT [MIB] | wakelat [N [BUSY]] | hogN TEST...\n"
           "(the app half of the shell's `selftest`)\n");
    return 1;
}
