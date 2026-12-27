/* SPDX-License-Identifier: GPL-3.0-or-later */
/* tools/test_upage.py: kernel/upage.c against a model of it - pages given,
 * shared, taken back in any order, from 2 MiB blocks and small pieces - then
 * its speed with many blocks in use */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include "kheap.h"
#include "upage.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { if (g_fail++ < 10) { printf("  FAIL  "); printf(__VA_ARGS__); printf("\n"); } } } while (0)

/* the kernel's heap and high memory, for upage.c */
static uint8_t* g_mem;                       /* from an address that is a multiple of 2 MiB */
#define MEM (3ull << 30)
static uint64_t g_heap_at = 4096 * 3, g_high_at = MEM / 2;
static int g_mode, g_blocks, g_live;         /* 0: high memory; 1: the heap, 2 MiB; 2: the heap in pieces */
static void* g_freed[1 << 16]; static size_t g_freed_n[1 << 16]; static int g_nfreed;
uint32_t kheap_total_bytes(void) { return 3u << 30; }
uint32_t kheap_used_bytes(void) { return 0; }
void* kzalloc(size_t n) { return calloc(1, n); }
void* kmalloc(size_t n) { return malloc(n); }
int kheap_reach(void* at, uint32_t need, int (*cost)(void* p), void** own, int max, int* nown, uintptr_t* lo, uintptr_t* hi) {
    (void)at; (void)need; (void)cost; (void)own; (void)max; (void)nown; (void)lo; (void)hi;
    return -1;                               /* (that part: tools/tests/uproom.c) */
}
#define BLOCK(pages) ((pages + 1u) * 4096u - KHEAP_HEADER)
static uint32_t g_sz[(MEM / 4096)];          /* a block's size, for kfree */
void* kmalloc_aligned(size_t n, size_t al) {
    if (g_mode == 0 || (g_mode == 2 && n > BLOCK(64))) return NULL;
    if (g_mode == 2 && n == BLOCK(64) && rand() % 2) return NULL;
    for (int i = 0; i < g_nfreed; i++) if (g_freed_n[i] == n) { void* p = g_freed[i]; g_freed[i] = g_freed[--g_nfreed]; g_freed_n[i] = g_freed_n[g_nfreed]; g_live++; return p; }
    uint64_t at = (g_heap_at + al - 1) & ~(uint64_t)(al - 1);
    if (at + n > MEM / 2) return NULL;
    g_heap_at = at + n + 4096u * (uint64_t)(rand() % 3);
    g_live++; g_blocks++;
    g_sz[at / 4096] = (uint32_t)n;
    return g_mem + at;
}
void kfree(void* p) {
    if ((uint8_t*)p < g_mem || (uint8_t*)p >= g_mem + MEM) { free(p); return; }
    g_freed[g_nfreed] = p; g_freed_n[g_nfreed++] = g_sz[((uint8_t*)p - g_mem) / 4096]; g_live--;
}
uint64_t hmem_alloc(uint32_t n) {
    (void)n;
    if (g_mode || g_high_at + (2u << 20) > MEM) return 0;
    uint64_t p = (uint64_t)(uintptr_t)g_mem + g_high_at; g_high_at += 2u << 20; g_live++;
    return p;
}
static int g_high_freed;
void hmem_free(uint64_t p, uint32_t n) { (void)p; (void)n; g_high_freed++; g_live--; }

#define N 200000
static void* g_pg[N]; static uint16_t g_ref[N]; static int g_n;
static uint8_t g_have[MEM / 4096];
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }

static void give(int reserve) {
    void* p = reserve ? upage_alloc_reserve() : upage_alloc();
    if (!p || g_n == N) { if (p) upage_free(p); return; }
    uint64_t i = (uint64_t)((uint8_t*)p - g_mem) / 4096;
    CHECK(((uintptr_t)p & 4095) == 0 && i < MEM / 4096, "a page outside of the memory: %p", p);
    CHECK(!g_have[i], "a page given twice: %p", p);
    g_have[i] = 1; g_ref[g_n] = 0; g_pg[g_n++] = p;
}
static void take(int k) {
    void* p = g_pg[k];
    upage_free(p);
    if (g_ref[k]) { g_ref[k]--; return; }
    g_have[((uint8_t*)p - g_mem) / 4096] = 0;
    g_pg[k] = g_pg[--g_n]; g_ref[k] = g_ref[g_n];
}

/* kernel/uspace.c uvm_compact's part: every page that may move does, each user of a shared one by itself */
static void compact(int* chunks) {
    static void* at[N][4];                   /* where each user of a page has it (the first 4: the others as the last) */
    for (int k = 0; k < g_n; k++) { memset(g_pg[k], 0, 8); *(uint64_t*)g_pg[k] = (uint64_t)k * 1000003u + 7; }
    *chunks = (int)upage_drain();
    for (int u = 0; u < 4; u++)
        for (int k = 0; k < g_n; k++) {
            if (u > g_ref[k] || g_ref[k] > 3) continue;
            void* p = g_pg[k];
            at[k][u] = p;
            if (!g_ref[k] && upage_draining(p) && rand() % 8) {
                void* t = upage_alloc_beside();
                if (t) { memcpy(t, p, 4096); upage_free(p); at[k][0] = t; }
            } else if (g_ref[k] || rand() % 2) {
                void* t = upage_move(p, !g_ref[k]);
                if (t) { CHECK(!u || t == at[k][0] || at[k][0] == p, "a shared page went to two places"); upage_free(p); at[k][u] = t; }
            }
        }
    upage_drain_end();
    /* (one user moved, another did not - no page for the copy then: two pages with the same) */
    memset(g_have, 0, sizeof g_have);
    int n = g_n;
    for (int k = 0; k < n; k++) {
        if (g_ref[k] > 3) { g_have[((uint8_t*)g_pg[k] - g_mem) / 4096] = 1; continue; }
        int here = 0, users = g_ref[k] + 1;
        void* a = at[k][0]; void* b = NULL;
        for (int u = 0; u < users; u++) {
            CHECK(*(uint64_t*)at[k][u] == (uint64_t)k * 1000003u + 7, "page %d has another's content", k);
            if (at[k][u] == a) here++; else { CHECK(!b || b == at[k][u], "in three places"); b = at[k][u]; }
        }
        g_pg[k] = a; g_ref[k] = (uint16_t)(here - 1);
        CHECK(!g_have[((uint8_t*)a - g_mem) / 4096], "two pages in one place"); g_have[((uint8_t*)a - g_mem) / 4096] = 1;
        if (b && g_n < N) { g_pg[g_n] = b; g_ref[g_n++] = (uint16_t)(users - here - 1); CHECK(!g_have[((uint8_t*)b - g_mem) / 4096], "two pages in one place"); g_have[((uint8_t*)b - g_mem) / 4096] = 1; }
    }
    for (int k = 0; k < g_n; k++) CHECK(upage_refs(g_pg[k]) == 1u + g_ref[k], "references after the move: %u, not %u", upage_refs(g_pg[k]), 1u + g_ref[k]);
    CHECK(upage_used_bytes() == (uint64_t)g_n * 4096, "used after the move: %llu, not %llu", (unsigned long long)upage_used_bytes(), (unsigned long long)g_n * 4096);
}

int main(void) {
    uint8_t* m = mmap(0, MEM + (2u << 20), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) { puts("no memory"); return 1; }
    g_mem = (uint8_t*)(((uintptr_t)m + (2u << 20) - 1) & ~(uintptr_t)((2u << 20) - 1));
    srand(1);
    for (g_mode = 0; g_mode < 3; g_mode++) {
        for (int round = 0; round < 40; round++) {
            int up = rand() % 2 || !g_n;
            for (int i = 0; i < 20000; i++) {
                if (rand() % 100 < (up ? 60 : 35) || !g_n) give(rand() % 8 == 0);
                else if (rand() % 6 == 0) {
                    int k = rand() % g_n;
                    CHECK(upage_ref(g_pg[k]) == 0, "a page that is in use could not be shared"); g_ref[k]++;
                } else take(rand() % g_n);
            }
            uint64_t want = (uint64_t)g_n * 4096;
            CHECK(upage_used_bytes() == want, "used: %llu, not %llu", (unsigned long long)upage_used_bytes(), (unsigned long long)want);
            CHECK(upage_held_bytes() >= want, "held less than used");
            if (round % 4 == 3) { int c; compact(&c); }
            for (int i = 0; i < 2000 && g_n; i++) { int k = rand() % g_n; CHECK(upage_refs(g_pg[k]) == 1u + g_ref[k], "references: %u, not %u", upage_refs(g_pg[k]), 1u + g_ref[k]); }
        }
        upage_free(g_mem + 4096);                                /* (not given out: ignored) */
        upage_free((void*)16);
        CHECK(upage_refs((void*)16) == 0 && upage_ref((void*)16) == -1, "an address of nobody's has references");
        while (g_n) take(rand() % g_n);
        CHECK(upage_used_bytes() == 0 && upage_held_bytes() == 0 && g_live == 0, "not all given back: %llu held, %d blocks", (unsigned long long)upage_held_bytes(), g_live);
        printf("  %s: ok so far (%d failures)\n", g_mode == 0 ? "high memory" : g_mode == 1 ? "the heap" : "the heap in pieces", g_fail);
    }
    /* a few pages in each of many blocks: together after it, the blocks back
     * - with some that cannot move, which are together from the start */
    for (g_mode = 0; g_mode < 2; g_mode++) {
        static void* stay[1000];
        int ns = 0;
        for (int i = 0; g_n < 100000; i++) {
            int was = g_n;
            give(0);
            if (g_n == was) break;
            if (i % 100 == 0 && ns < 1000) stay[ns++] = upage_alloc_fixed();
        }
        while (g_n > 5000) take(rand() % g_n);
        for (int i = 0; i < ns; i++) { uint64_t at = (uint64_t)((uint8_t*)stay[i] - g_mem) / 4096; CHECK(stay[i] && !g_have[at], "a page given twice"); g_have[at] = 1; g_pg[g_n] = stay[i]; g_ref[g_n++] = 0; }
        uint64_t before = upage_held_bytes();
        int c, all = 0;
        for (int i = 0; i < 8; i++) { compact(&c); all += c; }
        printf("  %d pages in %llu MB: in %llu MB after the move (%d blocks emptied)\n", g_n, (unsigned long long)before >> 20, (unsigned long long)upage_held_bytes() >> 20, all);
        CHECK(upage_held_bytes() < 40ull << 20, "still spread out");
        while (g_n) take(g_n - 1);
        CHECK(upage_held_bytes() == 0, "not all given back after a move");
    }
    /* as fast with 1000 blocks in use as with 4 */
    double t[2];
    for (int b = 0; b < 2; b++) {
        int pages = b ? 190000 : 2000;
        g_mode = 2; g_heap_at = 4096 * 3; g_nfreed = 0;
        while (g_n < pages) { int was = g_n; give(1); if (g_n == was) break; }
        double t0 = now();
        for (int i = 0; i < 400000; i++) { void* p = g_pg[(uint32_t)i * 7919u % (uint32_t)g_n]; upage_ref(p); upage_free(p); }
        t[b] = (now() - t0) / 400000;
        printf("  %d pages in use: %.0f ns to share one and take it back\n", g_n, t[b]);
        while (g_n) take(g_n - 1);
    }
    CHECK(t[1] < t[0] * 20 + 400, "much slower with more memory in use");
    printf(g_fail ? "upage: %d FAILED\n" : "upage: all checks passed\n", g_fail);
    return g_fail != 0;
}
