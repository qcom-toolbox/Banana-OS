/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kernel/filelock.c on the build computer: what it answers, and the same as
 * this computer's own fcntl() for thousands of random locks. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <unistd.h>
#include <errno.h>
#define TYPES_H
#define KHEAP_H
#define KFILE_H
#define SPINLOCK_H
#define FS_H
#include <stdint.h>
static int g_fail_alloc, g_live, g_changed;
static void* kmalloc(size_t n) { if (g_fail_alloc) return NULL; g_live++; return malloc(n); }
static void kfree(void* p) { if (p) g_live--; free(p); }
typedef struct { int held; } spinlock_t;
static uintptr_t spin_lock_irq(spinlock_t* l) { if (l->held) abort(); l->held = 1; return 7; }
static void spin_unlock_irq(spinlock_t* l, uintptr_t f) { if (!l->held || f != 7) abort(); l->held = 0; }
static int fs_same_file(int a, int b) { return a == b || (a / 100 == 5 && b / 100 == 5); }     /* (500..599: one file's names) */
static void kfile_changed(void) { g_changed++; }
#include "../../kernel/filelock.c"

static int bad;
#define CHECK(c) do { if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static int me[4];
static flk_t whole(int who, int file, int excl) { return (flk_t){ 0, excl, file, &me[who], 0, 0, FLK_END }; }
static flk_t part(int pid, int file, int excl, uint64_t from, uint64_t to) { return (flk_t){ 1, excl, file, (void*)(uintptr_t)pid, pid, from, to }; }

static void flocks(void) {
    int by = -1;
    flk_t a = whole(0, 1, 0), b = whole(1, 1, 0), c = whole(2, 1, 1), d = whole(2, 2, 1);
    CHECK(flk_set(&a, &by) == 0 && flk_set(&b, &by) == 0 && flk_count() == 2);
    CHECK(flk_set(&c, &by) == -11 && by == 0);
    CHECK(flk_set(&d, &by) == 0);                                  /* (another file) */
    flk_t r = part(9, 1, 1, 0, FLK_END);
    CHECK(flk_set(&r, &by) == 0);                                  /* (another kind) */
    flk_drop(&me[0], FLK_ANY);
    CHECK(flk_set(&c, &by) == -11);
    int ch = g_changed;
    flk_clear(&b);
    CHECK(g_changed > ch && flk_set(&c, &by) == 0 && flk_set(&a, &by) == -11);
    CHECK(flk_set(&c, &by) == 0 && flk_count() == 3);              /* (once more: one) */
    flk_drop(&me[2], 1);
    CHECK(flk_count() == 2 && flk_set(&a, &by) == 0);
    flk_t l = whole(1, 501, 1), m = whole(2, 502, 1);
    CHECK(flk_set(&l, &by) == 0 && flk_set(&m, &by) == -11);       /* (two names of one file) */
    flk_drop(&me[0], FLK_ANY); flk_drop(&me[1], FLK_ANY); flk_drop(&me[2], FLK_ANY); flk_drop((void*)9, FLK_ANY);
    CHECK(flk_count() == 0 && g_live == 0);
}

static void ranges(void) {
    int by = 0;
    flk_t got, a = part(10, 1, 1, 0, 99), hole = part(10, 1, 0, 40, 49), b = part(11, 1, 0, 45, 60);
    CHECK(flk_set(&a, &by) == 0);
    CHECK(flk_find(&b, &got) && got.pid == 10 && got.from == 0 && got.to == 99 && got.excl);
    flk_clear(&hole);
    CHECK(flk_count() == 2 && flk_find(&b, &got) && got.from == 50 && got.to == 99);
    CHECK(flk_set(&b, &by) == -11 && by == 10);
    b.to = 49;
    CHECK(flk_set(&b, &by) == 0 && flk_count() == 3);
    CHECK(flk_set(&hole, &by) == 0 && flk_count() == 4);           /* (shared with the other's) */
    hole.excl = 1;
    CHECK(flk_set(&hole, &by) == -11 && by == 11);
    flk_drop((void*)11, 1);
    CHECK(flk_set(&hole, &by) == 0 && flk_count() == 1);           /* (whole again) */
    CHECK(flk_find(&b, &got) && got.from == 0 && got.to == 99);
    g_fail_alloc = 1;
    CHECK(flk_set(&b, &by) == -12);
    flk_clear(&hole);                                              /* (no memory: all of it goes, nothing is kept by mistake) */
    g_fail_alloc = 0;
    CHECK(flk_count() == 0 && g_live == 0);
    for (int i = 0; i < 20000; i += 2) {
        flk_t x = part(12, 3, 1, (uint64_t)i, (uint64_t)i);
        int rc = flk_set(&x, &by);
        if (rc) { CHECK(rc == -37 && flk_count() <= MAX_LOCKS && flk_count() >= MAX_LOCKS - 2); break; }
    }
    flk_drop((void*)12, FLK_ANY);
    CHECK(flk_count() == 0 && g_live == 0);
}

static void circles(void) {
    flk_waits(1, 2); flk_waits(2, 3);
    CHECK(flk_circle(3, 1) && !flk_circle(4, 1) && !flk_circle(3, 0) && flk_circle(5, 5));
    flk_waits(2, 0);
    CHECK(!flk_circle(3, 1));
    flk_waits(1, 0);
    for (int i = 100; i < 200; i++) flk_waits(i, i + 1);           /* (too many: no harm) */
    for (int i = 100; i < 200; i++) flk_waits(i, 0);
    for (int i = 0; i < 64; i++) CHECK(!g_wait[i].pid);
}

/* open descriptions of one file here (F_OFD_SETLK), and the same asked there */
static void as_here(unsigned seed) {
    enum { N = 4, LEN = 24 };
    int fd[N], by, n = 0, no = 0;
    char path[] = "/tmp/filelock-XXXXXX";
    int t = mkstemp(path);
    for (int i = 0; i < N; i++) fd[i] = open(path, O_RDWR);
    unlink(path); close(t);
    srand(seed);
    for (int k = 0; k < 6000; k++) {
        int w = rand() % N, type = rand() % 3;
        long from = rand() % LEN, len = rand() % 8;
        struct flock l = { .l_type = (short)(type == 0 ? F_RDLCK : type == 1 ? F_WRLCK : F_UNLCK), .l_whence = SEEK_SET, .l_start = from, .l_len = len };
        flk_t x = { 1, type == 1, 1, &me[w], 0, (uint64_t)from, len ? (uint64_t)(from + len - 1) : FLK_END };
        int here = fcntl(fd[w], F_OFD_SETLK, &l) ? -errno : 0, there = 0;
        if (type == 2) flk_clear(&x); else there = flk_set(&x, &by);
        if (here != there) { CHECK(here == there); break; }
        n++; no += here != 0;
        /* and what is where: asked for each byte by a stranger */
        if (k % 16) continue;
        int s = open("/proc/self/fd", O_RDONLY); close(s);
        for (long b = 0; b < LEN + 10; b++) for (int e = 0; e < 2; e++) for (int i = 0; i < N; i++) {
            struct flock q = { .l_type = (short)(e ? F_WRLCK : F_RDLCK), .l_whence = SEEK_SET, .l_start = b, .l_len = 1 };
            flk_t y = { 1, e, 1, &me[i], 0, (uint64_t)b, (uint64_t)b }, g;
            if (fcntl(fd[i], F_OFD_GETLK, &q)) { CHECK(!"F_OFD_GETLK"); return; }
            int f = flk_find(&y, &g);
            if (f != (q.l_type != F_UNLCK)) { CHECK(!"another answer than here"); return; }
        }
    }
    for (int i = 0; i < N; i++) { close(fd[i]); flk_drop(&me[i], 1); }
    CHECK(n == 6000 && no > 500 && no < 5500 && flk_count() == 0 && g_live == 0);
}

int main(void) {
    flocks();
    ranges();
    circles();
    for (unsigned s = 1; s <= 3; s++) as_here(s);
    if (!bad) puts("filelock: all passed");
    return bad != 0;
}
