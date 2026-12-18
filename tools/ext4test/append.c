/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A download's file (issue 59): 8 KiB at a time at its end, as Java's and curl's downloads write, with a second file
 * growing beside it. The file must stay in few extents, and its writes must not get slower as it grows (every
 * write loads and stores its extent list). Usage: append IMAGE [MB] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include "ext4.h"

static int fd;
static unsigned long writes;
static int rd(void* c, uint32_t s, uint32_t n, void* b) { (void)c; return pread(fd, b, (size_t)n * 512, (off_t)s * 512) == (ssize_t)n * 512 ? 0 : -1; }
static int wr(void* c, uint32_t s, uint32_t n, const void* b) { (void)c; writes++; return pwrite(fd, b, (size_t)n * 512, (off_t)s * 512) == (ssize_t)n * 512 ? 0 : -1; }
static int fl(void* c) { (void)c; return 0; }
static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static uint32_t extents(uint32_t ino) {
    ext4_run_t* r = 0;
    uint32_t n = 0;
    if (ext4_runs(ino, &r, &n) != 0) return 0xFFFFFFFFu;
    free(r);
    return n;
}

int main(int argc, char** argv) {
    uint64_t mb = argc > 2 ? strtoull(argv[2], 0, 10) : 80;
    uint64_t disk = (mb * 3 + 64) << 20;
    fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)disk) != 0) return 2;
    ext4_dev_t dev = { rd, wr, fl, 0, (uint32_t)(disk / 512) };
    CHECK(ext4_mkfs(&dev, "BANANA_OS", 0, 0) == 0);
    uint32_t a = ext4_create(EXT4_ROOT_INO, "download.bin", 0100644, 1000, 1000);
    uint32_t b = ext4_create(EXT4_ROOT_INO, "other.bin", 0100644, 1000, 1000);
    CHECK(a && b);
    static uint8_t chunk[8192], back[8192];
    for (size_t i = 0; i < sizeof(chunk); i++) chunk[i] = (uint8_t)(i * 7 + 3);
    uint64_t total = mb << 20, quarter = total / 4;
    double t0 = now(), first = 0, last = 0;
    for (uint64_t off = 0; off < total; off += sizeof(chunk)) {
        double s = now();
        CHECK(ext4_write(a, off, chunk, sizeof(chunk)) == 0);
        if ((off / sizeof(chunk)) % 4 == 0) CHECK(ext4_write(b, off / 4, chunk, sizeof(chunk)) == 0);
        if (off % (1u << 20) == 0) ext4_flush();
        double d = now() - s;
        if (off < quarter) first += d;
        if (off >= total - quarter) last += d;
    }
    CHECK(ext4_flush() == 0);
    uint32_t na = extents(a), nb = extents(b);
    printf("%llu MiB in 8 KiB writes: %.2f s (the first quarter %.3f s, the last %.3f s), %u and %u extents, %lu device writes\n",
           (unsigned long long)mb, now() - t0, first, last, na, nb, writes);
    for (uint64_t off = 0; off < total; off += 3u << 20) {
        CHECK(ext4_read(a, off, back, sizeof(back)) == (long)sizeof(back));
        CHECK(memcmp(back, chunk, sizeof(back)) == 0);
    }
    /* (two files growing together: a piece each MiB or so - not one each write) */
    CHECK(na <= mb / 2 + 16 && nb <= mb / 2 + 16);
    CHECK(last < first * 3 + 0.05);
    CHECK(ext4_unmount() == 0);
    printf(fails ? "append: %d failed\n" : "append: ok\n", fails);
    return fails != 0;
}
