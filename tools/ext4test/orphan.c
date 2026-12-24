/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Files deleted while they are open (ext4_unlink_keep, ext4_forget): their
 * data stays, the list in the superblock is right, a mount after a power cut
 * gives them back. Usage: orphan IMAGE cut|end */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "ext4.h"

static int fd, fails;
static int rd(void* c, uint32_t s, uint32_t n, void* b) { (void)c; return pread(fd, b, (size_t)n * 512, (off_t)s * 512) == (ssize_t)n * 512 ? 0 : -1; }
static int wr(void* c, uint32_t s, uint32_t n, const void* b) { (void)c; return pwrite(fd, b, (size_t)n * 512, (off_t)s * 512) == (ssize_t)n * 512 ? 0 : -1; }
static int fl(void* c) { (void)c; return 0; }
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)
#define MB 64u
#define N 5
#define BIG (3u << 20)

static uint8_t data[N][BIG], got[BIG + 10];
static uint32_t nfree(void) { uint64_t b, f; uint32_t i, fi; ext4_statfs(&b, &f, &i, &fi); return (uint32_t)f; }
static uint32_t ifree_(void) { uint64_t b, f; uint32_t i, fi; ext4_statfs(&b, &f, &i, &fi); return fi; }
static int holds(uint32_t ino, const uint8_t* want, uint32_t n) { return ext4_read(ino, 0, got, n + 10) == (long)n && !memcmp(got, want, n); }

int main(int argc, char** argv) {
    int cut = argc > 2 && !strcmp(argv[2], "cut");
    fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(ftruncate(fd, (off_t)MB << 20) == 0);
    ext4_dev_t dev = { rd, wr, fl, 0, MB * 2048u };
    CHECK(ext4_mkfs(&dev, "BANANA_OS", 0, 0) == 0);
    CHECK(ext4_unmount() == 0 && ext4_mount(&dev) == 0);
    uint32_t dir = ext4_mkdir(EXT4_ROOT_INO, "tmp", 0777, 0, 0), f[N], blocks = nfree(), inodes = ifree_();
    char name[16];
    for (int i = 0; i < N; i++) {
        for (uint32_t k = 0; k < BIG; k++) data[i][k] = (uint8_t)(k * 7 + k / 4096 + (uint32_t)i * 31);
        sprintf(name, "f%d", i);
        f[i] = ext4_create(dir, name, 0600, 1000, 1000);
        CHECK(f[i] && ext4_write(f[i], 0, data[i], BIG / 2) == 0);
    }
    /* f0 has a second name; f4 goes by a file renamed over it */
    CHECK(ext4_link(dir, "again", f[0]) == 0);
    CHECK(ext4_unlink_keep(dir, "f0") == 0);
    CHECK(ext4_unlink_keep(dir, "again") == 1);
    for (int i = 1; i < 4; i++) { sprintf(name, "f%d", i); CHECK(ext4_unlink_keep(dir, name) == 1 && !ext4_lookup(dir, name, 0)); }
    uint32_t neu = ext4_create(dir, "new", 0644, 0, 0);
    CHECK(neu && ext4_write(neu, 0, "new\n", 4) == 0);
    CHECK(ext4_rename_keep(dir, "new", dir, "f4") == 1 && ext4_lookup(dir, "f4", 0) == neu);
    CHECK(ext4_unlink_keep(dir, "f4") == 1 && ext4_forget(neu) == 0);
    /* read and written as before, and nobody else gets their blocks or numbers */
    for (int i = 0; i < N; i++) CHECK(ext4_write(f[i], BIG / 2, data[i] + BIG / 2, BIG / 2) == 0);
    uint32_t other = ext4_create(dir, "other", 0644, 0, 0);
    CHECK(ext4_write(other, 0, data[2], BIG) == 0);
    for (int i = 0; i < N; i++) CHECK(other != f[i] && holds(f[i], data[i], BIG));
    CHECK(ext4_unlink(dir, "other") == 0);
    CHECK(ext4_truncate(f[3], 100) == 0 && ext4_setattr(f[3], 0400, 5, 5, ~0u, ~0u, ~0u) == 0 && holds(f[3], data[3], 100));
    ext4_stat_t st;
    CHECK(ext4_stat(f[3], &st) == 0 && st.links == 0 && (st.mode & 07777) == 0400);
    /* one out of the middle of the list, its first, its last */
    CHECK(ext4_forget(f[2]) == 0 && ext4_forget(f[2]) == -1);
    CHECK(ext4_write(f[2], 0, "x", 1) != 0 && ext4_truncate(f[2], 0) != 0);
    if (!cut) CHECK(ext4_forget(f[4]) == 0 && ext4_forget(f[0]) == 0);
    CHECK(ext4_flush() == 0);
    if (cut) {                       /* the power goes: only the disk is left */
        CHECK(holds(f[4], data[4], BIG));
        printf(fails ? "orphan: %d failures\n" : "orphan: ok (cut)\n", fails);
        return fails != 0;
    }
    CHECK(ext4_forget(f[1]) == 0 && ext4_forget(f[3]) == 0);
    CHECK(nfree() == blocks && ifree_() == inodes);
    /* two left as the machine goes off, and a mount of what a cut left */
    for (int i = 0; i < 2; i++) { sprintf(name, "g%d", i); f[i] = ext4_create(dir, name, 0600, 0, 0); CHECK(ext4_write(f[i], 0, data[i], BIG) == 0 && ext4_unlink_keep(dir, name) == 1); }
    CHECK(ext4_flush() == 0 && ext4_mount(&dev) == 0);
    CHECK(nfree() == blocks && ifree_() == inodes);
    f[0] = ext4_create(dir, "h", 0600, 0, 0);
    CHECK(ext4_write(f[0], 0, data[0], BIG) == 0 && ext4_unlink_keep(dir, "h") == 1);
    CHECK(ext4_unmount() == 0 && ext4_mount(&dev) == 0);
    CHECK(nfree() == blocks && ifree_() == inodes && ext4_unmount() == 0);
    printf(fails ? "orphan: %d failures\n" : "orphan: ok\n", fails);
    return fails != 0;
}
