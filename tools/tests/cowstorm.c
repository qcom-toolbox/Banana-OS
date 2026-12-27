/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cowstorm PROCS SECONDS: programs that go on writing to their memory while children made of them
 * read it, write to it, end or become another program - and while others leave memory in pieces,
 * which the system then moves together. Each page says who wrote it and how often: a page that
 * is an older one, or another's, is seen at once. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { PAGES = 384, HOG = 16384 };
static uint32_t x;
static uint32_t rnd(void) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static uint64_t bss[PAGES / 2][512] __attribute__((aligned(4096)));
static uint64_t (*heap)[512];
static uint32_t ver[PAGES], who;
static uint64_t* page(uint32_t i) { return i < PAGES / 2 ? bss[i] : heap[i - PAGES / 2]; }
static uint64_t says(uint32_t i) { return (uint64_t)who << 48 | (uint64_t)i << 32 | ver[i]; }

static int look(uint32_t i, const char* when) {
    volatile uint64_t* p = page(i);
    for (uint32_t k = 0; k < 512; k += 73)
        if (p[k] != says(i)) {
            uint64_t a = p[k], b = p[k];
            printf("cowstorm %x: WRONG %s: page %u word %u is %llx, then %llx, not %llx\n", who, when, i, k, (unsigned long long)a, (unsigned long long)b, (unsigned long long)says(i));
            return 1;
        }
    return 0;
}

static int put(uint32_t i, const char* when) {
    volatile uint64_t* p = page(i);
    uint64_t v;
    ver[i]++;
    v = says(i);
    for (uint32_t k = 0; k < 512; k += 73) {
        p[k] = v;
        if (p[k] != v) { printf("cowstorm %x: WRONG at once, %s: page %u word %u is %llx, not %llx\n", who, when, i, k, (unsigned long long)p[k], (unsigned long long)v); return 1; }
    }
    return 0;
}

static int child(char* self) {
    int n = (int)(rnd() % 40);
    for (int k = 0; k < n; k++) {
        uint32_t i = rnd() % PAGES;
        if (look(i, "in a child") || (rnd() & 1 && (put(i, "in a child") || look(i, "in a child, written")))) return 9;
    }
    if (rnd() & 1) { execl(self, self, "end", (char*)0); return 8; }
    return 0;
}

static int work(int me, double end, char* self) {
    unsigned long n = 0, forks = 0;
    int kids = 0, st, bad = 0;
    who = (uint32_t)me; x = 2463534242u + (uint32_t)me * 7919u;
    heap = mmap(0, PAGES / 2 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (uint32_t i = 0; i < PAGES; i++) put(i, "first");
    while (now() < end && !bad) {
        for (int k = 0; k < 64 && !bad; k++, n++) {
            uint32_t i = rnd() % PAGES;
            bad = rnd() & 1 ? put(i, "after a fork") : look(i, "later");
        }
        if (kids < 3) {
            pid_t p = fork();
            if (p == 0) { x += (uint32_t)n + 1; _exit(child(self)); }
            if (p > 0) { kids++; forks++; }
        }
        while (kids && waitpid(-1, &st, kids >= 3 ? 0 : WNOHANG) > 0) { kids--; if (st) { printf("cowstorm %x: a child ended with %x\n", who, st); bad = 1; } }
    }
    while (wait(&st) > 0) if (st) { printf("cowstorm %x: a child ended with %x\n", who, st); bad = 1; }
    for (uint32_t i = 0; i < PAGES && !bad; i++) bad = look(i, "at the end");
    printf("cowstorm %x: %s, %lu writes and looks, %lu forks\n", who, bad ? "BAD" : "ok", n, forks);
    return bad ? 3 : 0;
}

/* memory in pieces: much of it, then all given back but a page here and there */
static int hog(int me, double end) {
    x = 88172645u + (uint32_t)me * 104729u;
    while (now() < end) {
        uint32_t* m = mmap(0, HOG * 4096ul, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) { usleep(10000); continue; }
        for (uint32_t i = 0; i < HOG; i++) m[i * 1024ul] = i ^ x;
        uint32_t key = x;
        for (uint32_t i = 0; i < HOG; i += 64) munmap(m + (i + 1) * 1024ul, 63 * 4096);
        usleep(200000 + rnd() % 400000);
        for (uint32_t i = 0; i < HOG; i += 64) if (m[i * 1024ul] != (i ^ key)) { printf("cowstorm hog: WRONG page %u: %x\n", i, m[i * 1024ul]); return 3; }
        munmap(m, HOG * 4096ul);
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "end")) return 0;
    int procs = argc > 1 ? atoi(argv[1]) : 4, secs = argc > 2 ? atoi(argv[2]) : 60, st, ok = 0, bad = 0;
    double end = now() + secs;
    setvbuf(stdout, 0, _IOLBF, 0);
    for (int i = 0; i < procs; i++) if (fork() == 0) _exit(work(i + 1, end, argv[0]));
    for (int i = 0; i < 2; i++) if (fork() == 0) _exit(hog(i, end));
    while (wait(&st) > 0) if (st) bad++; else ok++;
    printf("cowstorm-done %d ok, %d not\n", ok, bad);
    return bad != 0;
}
