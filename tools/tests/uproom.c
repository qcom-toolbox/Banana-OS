/* SPDX-License-Identifier: GPL-3.0-or-later */
/* tools/test_upage.py: kernel/upage.c on the real kernel/kheap.c - apps'
 * pages and the kernel's own blocks fill the memory, most of them go, and
 * what is left is everywhere. A big block then has to be found all the same:
 * the pages in its way move (the part of kernel/uspace.c uvm_make_room), with
 * their contents, and nothing else is touched. */
#define _GNU_SOURCE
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
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

uint64_t hmem_alloc(uint32_t n) { (void)n; return 0; }
void hmem_free(uint64_t p, uint32_t n) { (void)p; (void)n; }

#define MEM  (640u << 20)
#define NP   200000
#define NB   60000
static struct { uint8_t* p; uint64_t tag; int fixed; } g_pg[NP];
static struct { uint8_t* p; uint32_t n; } g_blk[NB];
static int g_np, g_nb, g_moves, g_calls, g_no;

static uint32_t reclaim(uint32_t need) { (void)need; return 0; }
static int mover(uint32_t need) {
    void* own[64];
    int nown = 0, cost = upage_drain_for(need, own, 64, &nown);
    g_calls++;
    if (cost < 0) g_no++;
    for (int k = 0; cost > 0 && k < g_np; k++) {
        if (!upage_draining(g_pg[k].p)) continue;
        CHECK(!g_pg[k].fixed, "a page that stays is to be moved");
        uint8_t* t = upage_alloc_beside();
        if (!t) continue;
        memcpy(t, g_pg[k].p, 4096);
        memset(g_pg[k].p, 0xEE, 4096);
        upage_free(g_pg[k].p);
        g_pg[k].p = t;
        g_moves++;
    }
    upage_drain_end();
    while (nown) kfree(own[--nown]);
    return cost >= 0;
}

static void fill(uint8_t* p, uint32_t n, uint64_t tag) { for (uint32_t i = 0; i + 8 <= n; i += 512) *(uint64_t*)(p + i) = tag + i; }
static int good(uint8_t* p, uint32_t n, uint64_t tag) { for (uint32_t i = 0; i + 8 <= n; i += 512) if (*(uint64_t*)(p + i) != tag + i) return 0; return 1; }

static void check_all(const char* when) {
    char err[160] = "";
    CHECK(!kheap_check(err, sizeof err), "%s: heap: %s", when, err);
    int bad = 0;
    for (int k = 0; k < g_np; k++) bad += !good(g_pg[k].p, 4096, g_pg[k].tag);
    for (int k = 0; k < g_nb; k++) bad += !good(g_blk[k].p, g_blk[k].n, 77u * (uint64_t)g_blk[k].n);
    CHECK(!bad, "%s: %d pages or blocks have other contents", when, bad);
    CHECK(upage_used_bytes() == (uint64_t)g_np * 4096, "%s: %llu bytes of pages, not %llu", when, (unsigned long long)upage_used_bytes(), (unsigned long long)g_np * 4096);
}

static void add_page(int fixed) {
    uint8_t* p = g_np < NP ? (fixed ? upage_alloc_fixed() : upage_alloc()) : NULL;
    if (!p) return;
    static uint64_t tag = 1000;
    fill(p, 4096, tag += 65536);
    g_pg[g_np].p = p; g_pg[g_np].tag = tag; g_pg[g_np++].fixed = fixed;
}
static void add_block(uint32_t n) {
    uint8_t* p = g_nb < NB ? kmalloc(n) : NULL;
    if (!p) return;
    fill(p, n, 77u * (uint64_t)n);
    g_blk[g_nb].p = p; g_blk[g_nb++].n = n;
}

int main(void) {
    uint8_t* mem = mmap(NULL, MEM + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT | MAP_NORESERVE, -1, 0);
    uint8_t* m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (mem == MAP_FAILED || m == MAP_FAILED) { puts("no memory below 4 GiB"); return 1; }
    uint32_t w[] = { 8 + 16 + 24 + 8, 0, 6, 16 + 24, 24, 0 };           /* (a Multiboot2 memory map: one stretch of RAM) */
    uint64_t e[] = { (uintptr_t)mem, MEM };
    uint32_t r[] = { 1, 0, 0, 8 };
    memcpy(m, w, sizeof w); memcpy(m + 24, e, sizeof e); memcpy(m + 40, r, sizeof r);
    kheap_init((uint32_t)(uintptr_t)m);
    kheap_set_reclaim(reclaim);
    kheap_set_mover(mover);
    srand(3);
    double worst = 0, sum = 0;
    int asked = 0;
    for (int round = 0; round < 12; round++) {
        /* full: mostly pages, compressed ones (blocks up to 4 KiB) between them, a few that stay */
        for (int k = 0; k < 400000 && kheap_total_bytes() - kheap_used_bytes() > (24u << 20); k++) {
            if (rand() % 4) add_page(rand() % 200 == 0);
            else add_block(64u + (uint32_t)rand() % 4033u);
        }
        check_all("full");
        /* most go: what stays is anywhere */
        int leave = g_np / (4 + round % 5);
        while (g_np > leave) { int k = rand() % g_np; upage_free(g_pg[k].p); g_pg[k] = g_pg[--g_np]; }
        int keep = g_nb / (round % 3 ? 40 : 400);
        while (g_nb > keep) { int k = rand() % g_nb; kfree(g_blk[k].p); g_blk[k] = g_blk[--g_nb]; }
        uint32_t had = kheap_largest_free();
        uint32_t sizes[] = { 132u << 10, 1u << 20, 4u << 20, 4u << 20, 8u << 20, 16u << 20 };
        void* big[6];
        for (int i = 0; i < 6; i++) {
            double t = now();
            big[i] = i & 1 ? kmalloc_aligned(sizes[i], 4096) : kmalloc(sizes[i]);
            t = now() - t;
            if (t > worst) worst = t;
            sum += t; asked++;
            CHECK(big[i] || i == 5 || (round % 3 && i > 2), "round %d: no %u KiB in one piece, with %u MiB free (the largest: %u KiB)", round,
                  sizes[i] >> 10, (kheap_total_bytes() - kheap_used_bytes()) >> 20, kheap_largest_free() >> 10);
            if (big[i]) memset(big[i], 0xDD, sizes[i]);
            check_all("a big block");
        }
        if (round < 4) printf("  %d pages (%llu MiB held), %d blocks, %u MiB free, the largest free block %u KiB before\n", g_np,
                              (unsigned long long)upage_held_bytes() >> 20, g_nb, (kheap_total_bytes() - kheap_used_bytes()) >> 20, had >> 10);
        for (int i = 0; i < 6; i++) kfree(big[i]);
        check_all("after");
    }
    printf("  %d big blocks: made room %d times (%d: none to be made), %d pages moved, %.1f ms each, %.1f at worst\n", asked, g_calls, g_no, g_moves, sum / asked, worst);
    CHECK(g_calls > 12 && g_moves > 1000, "it hardly had to move anything: the test does not test it");
    while (g_np) upage_free(g_pg[--g_np].p);
    while (g_nb) kfree(g_blk[--g_nb].p);
    kheap_drain_cpu();
    check_all("empty");
    CHECK(upage_held_bytes() == 0 && kheap_free_blocks() == 1, "not all given back: %llu held, %u free blocks", (unsigned long long)upage_held_bytes(), kheap_free_blocks());
    printf(g_fail ? "uproom: %d FAILED\n" : "uproom: all checks passed\n", g_fail);
    return g_fail != 0;
}
