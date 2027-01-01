/* SPDX-License-Identifier: GPL-3.0-or-later */
/* For tools/test_sysfuzz_vm.py: system calls with arguments nobody meant.
 * `sysfuzz SEED ROUNDS CALLS AT_ONCE`: each round is a process (some with more
 * threads) that makes up to CALLS calls, its arguments nearly right: sizes that
 * end at the last mapped byte, files of every kind, structures of made-up
 * numbers; in one round of ten also pointers to nowhere and to the kernel.
 * A round may be stopped for it. The system must go on. Everything in round N
 * comes from SEED + N: `sysfuzz SEED+N 1 CALLS 1` is that round again.
 * No library: gcc -static -nostdlib. sysfuzz_spec.h, made by the test from
 * kernel/app.c: each call's number, arguments and name. */
#include <stdint.h>
#include "sysfuzz_spec.h"                          /* static const struct { short n; const char* args; const char* name; } SPEC[] */
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

__asm__(".section .note.banana,\"a\",@note\n.balign 4\n.long 7\n.long 4\n.long 1\n.asciz \"Banana\"\n.balign 4\n.long 2\n.text\n"
        ".globl _start\n_start:\n mov %rsp, %rdi\n and $-16, %rsp\n call start\n"
        /* long raw(long number, const long a[12]): the 7th on are where a C call has them, over an address to return to */
        "raw:\n push %rbp\n mov %rsp, %rbp\n push %rbx\n push %rbx\n mov %rsi, %rbx\n"
        " pushq 88(%rbx)\n pushq 80(%rbx)\n pushq 72(%rbx)\n pushq 64(%rbx)\n pushq 56(%rbx)\n pushq 48(%rbx)\n pushq $0\n"
        " mov %rdi, %rax\n mov (%rbx), %rdi\n mov 8(%rbx), %rsi\n mov 16(%rbx), %rdx\n mov 24(%rbx), %r10\n mov 32(%rbx), %r8\n mov 40(%rbx), %r9\n"
        " syscall\n lea -16(%rbp), %rsp\n pop %rbx\n pop %rbx\n pop %rbp\n ret\n");
long raw(long n, const long* a);
static long call(long n, long a, long b, long c, long d) { long v[12] = { a, b, c, d }; return raw(n, v); }
enum { EXIT = 4, WRITE = 5, OPEN = 16, TICKS = 27, SLEEP = 28, THREAD = 49, MAP = 98, UNMAP = 99, SOCK = 106, PIPE = 132, PAIR = 133, DUP = 134, FORK = 137, WAIT = 139, SETSID = 142, KILL = 143, MEMFD = 185 };

void* memset(void* p, int c, unsigned long n) { for (unsigned long i = 0; i < n; i++) ((volatile char*)p)[i] = (char)c; return p; }
void* memcpy(void* p, const void* q, unsigned long n) { for (unsigned long i = 0; i < n; i++) ((volatile char*)p)[i] = ((const char*)q)[i]; return p; }
static int same(const char* a, const char* b) { while (*a && *a == *b) a++, b++; return *a == *b; }

static void say(const char* s, long v, const char* after) {
    char b[200];
    int n = 0;
    for (; *s && n < 120; s++) b[n++] = *s;
    char d[24];
    int k = 0;
    unsigned long u = v < 0 ? -(unsigned long)v : (unsigned long)v;
    if (v < 0) b[n++] = '-';
    do d[k++] = (char)('0' + u % 10); while (u /= 10);
    while (k) b[n++] = d[--k];
    for (; *after && n < 199; after++) b[n++] = *after;
    call(WRITE, 1, (long)b, n, 0);
}
static long number(const char* s) { long v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + *s++ - '0'; return v; }

/* ── what arguments are made of ── */

typedef struct { uint64_t r; int bad; long in[64]; } fuzz_t;   /* bad: of 1000 pointers; in: what structures are made in */
static char* g_end;                                            /* the last byte mapped is before it */
static char g_long[6000];
static int g_threads;

static uint64_t rnd(fuzz_t* f) { f->r ^= f->r >> 12; f->r ^= f->r << 25; f->r ^= f->r >> 27; return f->r * 2685821657736338717ull; }
static unsigned below(fuzz_t* f, unsigned n) { return (unsigned)(rnd(f) >> 33) % n; }

static long size(fuzz_t* f) {
    static const int S[] = { 0, 1, 2, 3, 4, 7, 8, 12, 16, 24, 32, 63, 64, 100, 128, 255, 256, 512, 1000, 4095, 4096, 4097, 8192, 65535, 65536 };
    return S[below(f, COUNT(S))];
}
static long num(fuzz_t* f) {
    static const long BIG[] = { -2147483647L - 1, 2147483647, 4294967295, 4294967296, -9223372036854775807L - 1, 9223372036854775807L, 0x7FFFFFFFFFFFF000, -4096, 0x80000000, 1000000 };
    switch (below(f, 14)) {
    case 0: case 1: case 2: case 3: return below(f, 8);
    case 4: case 5: return 3 + below(f, 24);                    /* a file that is open, maybe */
    case 6: return below(f, 256);
    case 7: return -1;
    case 8: return 1L << below(f, 63);
    case 9: return (1L << below(f, 63)) - 1;
    case 10: return BIG[below(f, COUNT(BIG))];
    case 11: return (long)(g_end - 4096 * (1 + below(f, 8)));  /* a page of ours */
    case 12: return (long)(uint32_t)rnd(f);
    default: return -(long)below(f, 200);
    }
}
static long nowhere(fuzz_t* f) {
    static const unsigned long P[] = { 0, 1, 8, 4096, 0x100000, 0x7FFFFFFFF000, 0x7FFFFFFFFFFF, 0x800000000000, 0xFFFF800000000000, 0xFFFFFFFF80000000, 0xFFFFFFFFFFFFF000, 0xFFFFFFFFFFFFFFFF, 0xFEE00000, 0xB8000 };
    return below(f, 4) ? (long)P[below(f, COUNT(P))] : below(f, 2) ? (long)rnd(f) : (long)g_end - (long)below(f, 9);
}
static int badly(fuzz_t* f) { return f->bad && (int)below(f, 1000) < f->bad; }

static long words(fuzz_t* f) {                                  /* a structure: numbers, some of them pointers */
    int packed = (int)below(f, 2);
    for (unsigned i = 0; i < COUNT(f->in); i++) {
        long v = num(f);
        if (!below(f, 5)) v = (long)(g_end - size(f) % 32768);
        f->in[i] = packed ? (v & 0xFFFF) | (num(f) << 32) : v;
    }
    return (long)f->in;
}
static long name(fuzz_t* f) {
    static const char* const N[] = {
        "a", "b", "a/b", "dir", "dir/x", "dir/../a", "./a", "../fuzz/a", "link", "fifo", "", ".", "..", "/", "//", "/..", "nothing/here", "a/", "/tmp", "/dev/null", "/dev/zero", "/dev/full",
        "/dev/random", "/dev/tty", "/dev/ptmx", "/dev/pts/0", "/dev/fb0", "/dev/input", "/dev/shm/a", "/proc", "/proc/self", "/proc/self/fd/3", "/proc/self/fd/9", "/proc/self/maps", "/proc/self/mem", "/proc/self/exe",
        "/proc/1/maps", "/proc/meminfo", "/proc/syscalls", "/proc/sysload", "/proc/sysinfo", "/proc/sys/kernel/banana_abi", "/proc/hw/ctl", "/proc/clock", "/etc/passwd", "/etc/shadow", "/etc/doas.conf", "/system", "/bin/true",
        "\xC3\x28\xFF\xFE", "a\nb", "127.0.0.1", "10.0.2.2", "localhost", "http://10.0.2.2:9/", "http://[::1]/", "data:,x", "%s%n%x", "1", "builtin:", "true", "user", "text/plain", "GET" };
    if (badly(f)) return nowhere(f);
    unsigned k = below(f, COUNT(N) + 3);
    if (k == COUNT(N)) return (long)(g_long + below(f, sizeof(g_long)));
    if (k == COUNT(N) + 1) return (long)(g_long + sizeof(g_long) - 1 - 255 - below(f, 3));       /* a name as long as one may be, about */
    return k == COUNT(N) + 2 ? (long)(g_end - 1 - below(f, 64)) : (long)N[k];                        /* (up to the last byte: a 0) */
}

static int worker(void* seed);

static void run(fuzz_t* f, long calls) {
    static const char* const NOT[] = { "exit", "getchar", "trygetchar", "readline", "clear_screen", "set_cursor", "set_color" };   /* (the terminal's) */
    int child = -1;
    for (long i = 0; i < calls && child; i++) {
        unsigned k = below(f, COUNT(SPEC));
        const char* who = SPEC[k].name;
        int no = 0;
        for (unsigned j = 0; j < COUNT(NOT); j++) no |= same(who, NOT[j]);
        if (no && !(same(who, "exit") && !below(f, 20))) continue;
        long a[12];
        long next = -1;
        int j = 0;
        for (const char* s = SPEC[k].args; j < 12; j++) {
            char c = *s ? *s++ : 'i';
            if (c == 'i') { a[j] = next >= 0 && below(f, 12) ? next : num(f); next = -1; }
            else if (c == 's') a[j] = name(f);
            else if (badly(f)) { a[j] = nowhere(f); next = size(f); }
            else if (c == 'b' || c == 'C' || c == 'R' || c == 'B') { next = size(f); a[j] = (long)(g_end - next); }
            else a[j] = words(f);
        }
        if (same(who, "sleep_ms")) a[0] &= 7;
        else if (same(who, "proc_kill")) { static const int P[] = { 0, 1, 999999, 2147483647 }; a[0] = P[below(f, 4)]; if (!a[0] && below(f, 4)) a[1] = 0; }   /* (1: init, which must not mind) */
        else if ((same(who, "thread_create") || same(who, "thread_start")) && below(f, 4)) {
            if (__atomic_add_fetch(&g_threads, 1, __ATOMIC_RELAXED) > 12) continue;
            a[0] = (long)worker; a[1] = (long)(rnd(f) | 1);
        }
        long r = raw(SPEC[k].n, a);
        if (same(who, "proc_fork") && !r) child = 4;             /* the child: a few more, then it ends */
        if (child > 0) child--;
    }
    if (child == 0) call(EXIT, 0, 0, 0, 0);
}
static int worker(void* seed) {
    fuzz_t f = { .r = (uint64_t)seed };
    f.bad = below(&f, 10) ? 0 : 60;
    run(&f, 60);
    return 0;
}

static void round_(long seed, long calls) {
    fuzz_t f = { .r = ((uint64_t)seed + 1) * 0x9E3779B97F4A7C15ull | 1 };
    for (int i = 0; i < 4; i++) rnd(&f);
    f.bad = below(&f, 10) ? 0 : 60;
    call(SETSID, 0, 0, 0, 0);
    long z = call(OPEN, (long)"/dev/null", 3, 0, 0);
    for (int i = 0; i < 3; i++) call(DUP, z, i, 0, 0);
    char* m = (char*)call(MAP, 0, 65 * 4096, 3, 0);
    if (!m) call(EXIT, 9, 0, 0, 0);
    g_end = m + 64 * 4096;
    call(UNMAP, (long)g_end, 4096, 0, 0);
    for (long i = 0; i < 64 * 4096 - 64; i += 8) *(uint64_t*)(m + i) = rnd(&f);
    for (unsigned i = 0; i < sizeof(g_long) - 1; i++) g_long[i] = i % 97 == 96 ? '/' : 'a';
    int fds[2];                                                  /* files of every kind: 3 and on */
    call(OPEN, (long)"a", 1 | 2 | 4, 0, 0);
    call(OPEN, (long)".", 1, 0, 0);
    call(PIPE, (long)fds, 0, 0, 0);
    call(PAIR, (long)fds, 0, 0, 0);
    call(MEMFD, (long)"m", 0, 0, 0);
    for (int i = 0; i < 4; i++) call(SOCK, 2 + 8 * (i & 1), 1 + (i >> 1), 0, 0);      /* IPv4 and 6, streams and datagrams */
    call(SOCK, 1, 1, 0, 0);
    call(OPEN, (long)"/dev/ptmx", 3, 0, 0);
    call(OPEN, (long)"/proc/meminfo", 1, 0, 0);
    for (unsigned n = below(&f, 10) < 3 ? 2 : 0; n; n--) { g_threads++; call(THREAD, (long)worker, (long)(rnd(&f) | 1), 0, 0); }
    run(&f, calls);
    call(EXIT, 0, 0, 0, 0);
}

/* A thread on a stack the program cannot write to - only to be read, or gone
 * before the thread starts: the program is stopped for it, as for its own
 * write there, and the system goes on. */
static void bad_stacks(void) {
    short start = 0;
    for (unsigned k = 0; k < COUNT(SPEC); k++) if (same(SPEC[k].name, "thread_start")) start = SPEC[k].n;
    long stopped = 0, other = 0;
    for (long i = 0; i < 40; i++) {
        long p = call(FORK, 0, 0, 0, 0);
        if (!p) {
            long a[12] = { (long)worker, 3, call(MAP, 0, 65536, i % 4 ? 3 : 1, 0), 65536 };
            long r = raw(start, a);
            if (i % 4) call(UNMAP, a[2], 65536, 0, 0);
            call(SLEEP, r > 0 ? 2000 : 1, 0, 0, 0);
            call(EXIT, 0, 0, 0, 0);
        }
        int status = 0;
        call(WAIT, p, (long)&status, 0, 0);
        if ((status & 0x7F) == 11) stopped++; else other++;
    }
    say("sysfuzz: stacks: ", stopped, " stopped"); say(", ", other, " not\n");
    call(EXIT, 0, 0, 0, 0);
}

#define MOST 8
__attribute__((used)) void start(long* sp) {
    long argc = sp[0];
    char** argv = (char**)(sp + 1);
    if (argc == 2 && same(argv[1], "stacks")) bad_stacks();
    if (argc < 5) { say("usage: sysfuzz SEED ROUNDS CALLS AT_ONCE ", 0, "\n"); call(EXIT, 2, 0, 0, 0); }
    long seed = number(argv[1]), rounds = number(argv[2]), calls = number(argv[3]), at_once = number(argv[4]), next = 0, left = rounds, ended = 0, stopped = 0, late = 0;
    struct { long pid, seed, since; int asked; } slot[MOST];
    memset(slot, 0, sizeof(slot));
    if (at_once < 1 || at_once > MOST) at_once = MOST;
    while (left) {
        int idle = 1;
        for (int i = 0; i < at_once; i++) {
            if (!slot[i].pid && next < rounds) {
                if (next % 100 == 0) say("sysfuzz: from seed ", seed + next, "\n");
                long p = call(FORK, 0, 0, 0, 0);
                if (!p) round_(seed + next, calls);
                if (p < 0) { say("sysfuzz: no process: ", p, "\n"); call(SLEEP, 100, 0, 0, 0); continue; }
                slot[i].pid = p; slot[i].seed = seed + next++; slot[i].since = (uint32_t)call(TICKS, 0, 0, 0, 0); slot[i].asked = 0;
                idle = 0;
            }
            if (!slot[i].pid) continue;
            int status = 0;
            long r = call(WAIT, slot[i].pid, (long)&status, 1, 0), now = (uint32_t)call(TICKS, 0, 0, 0, 0);
            if (r == slot[i].pid && ((status & 0x7F) || (status & 0xFF00) == status)) {
                if (status & 0x7F) stopped++; else ended++;
                call(KILL, -slot[i].pid, 9, 0, 0);              /* what it left behind */
                slot[i].pid = 0; left--; idle = 0;
            } else if (now - slot[i].since > 500 && !slot[i].asked) {       /* it waits for something: enough */
                call(KILL, -slot[i].pid, 9, 0, 0); call(KILL, slot[i].pid, 9, 0, 0);
                slot[i].asked = 1; late++;
            } else if (now - slot[i].since > 20000 && slot[i].asked == 1) {
                say("sysfuzz: NOT ENDED by SIGKILL: seed ", slot[i].seed, ""); say(" process ", slot[i].pid, "\n");
                slot[i].asked = 2;
            } else if (now - slot[i].since > 40000) { slot[i].pid = 0; left--; }
        }
        if (idle) call(SLEEP, 1, 0, 0, 0);
    }
    say("sysfuzz: done: ", ended, " ended"); say(", ", stopped, " stopped"); say(" (", late, " of them waited too long)\n");
    call(EXIT, 0, 0, 0, 0);
}
