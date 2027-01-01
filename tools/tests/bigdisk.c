/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Drives of more than 2 TiB and drives whose sectors are 1024 to 4096 bytes,
 * on Linux without Banana OS (tools/test_bigdisk.py): fs/blockdev.c,
 * volume.c, diskpart.c, fat32.c, exfat.c and fs.c on a file with holes. The
 * drive takes whole sectors of its own only, and nothing past its end.
 * usage: bigdisk FILE NATIVE COMMAND...
 *   init gpt|mbr     create MIB|all fat32|exfat LABEL     format N fat32|exfat LABEL
 *   fill N | check N (files on partition N written, read back)     list     pieces SEED */
#include <fcntl.h>
#include <linux/falloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "volume_world.h"
#include "../../fs/diskpart.h"
#include "../../fs/fsdisk.h"
#include "../../drivers/disk.h"

void task_set_background(void) { }
void task_yield(void) { }
int task_create(const char* n, void (*f)(void)) { (void)n; (void)f; return 1; }
int disk_probe(ata_disk_t* o, int max) { (void)o; (void)max; return 0; }
blockdev_t* disk_blockdev(const ata_disk_t* d) { (void)d; return NULL; }
int disk_read(const ata_disk_t* d, lba_t lba, uint32_t n, void* b) { (void)d; (void)lba; (void)n; (void)b; return -1; }
int disk_same(const ata_disk_t* a, const ata_disk_t* b) { return a == b; }
int fsdisk_is_installed(void) { return 0; }
int fsdisk_find_installed(ata_disk_t* d) { (void)d; return 0; }
const char* fsdisk_fs_type(void) { return ""; }
void fsdisk_space(uint64_t* u, uint64_t* c) { *u = *c = 0; }
void random_bytes(void* p, size_t n) { for (size_t i = 0; i < n; i++) ((uint8_t*)p)[i] = (uint8_t)rand(); }
uint32_t random_u32(void) { return (uint32_t)rand(); }

static int fd;
static uint32_t native;
static uint64_t own;                                            /* sectors of its own */
static uint64_t written;
static _Noreturn void die(const char* why, const char* what) { printf("%s%s%s\n", why, what ? ": " : "", what ? what : ""); exit(1); }
static void in_it(lba_t lba, uint32_t n) { if (!n || lba >= own || n > own - lba) { printf("sectors %llu + %u of %llu\n", (unsigned long long)lba, n, (unsigned long long)own); exit(1); } }
static int rd(blockdev_t* b, lba_t lba, uint32_t n, void* p) {
    (void)b; in_it(lba, n);
    size_t len = (size_t)n * native;
    return pread(fd, p, len, (off_t)(lba * native)) == (ssize_t)len ? 0 : -1;
}
static int wr(blockdev_t* b, lba_t lba, uint32_t n, const void* p) {
    (void)b; in_it(lba, n);
    size_t len = (size_t)n * native;
    const uint8_t* q = p;
    written += len;
    if (!q[0] && !memcmp(q, q + 1, len - 1)) return fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)(lba * native), (off_t)len);
    return pwrite(fd, p, len, (off_t)(lba * native)) == (ssize_t)len ? 0 : -1;
}

/* the file number i of partition p, and how long it is */
static uint32_t content(int p, int i, uint8_t* b) {
    static const uint32_t N[] = { 0, 1, 511, 512, 4095, 4096, 4097, 70000, 300001, 131072 };
    uint32_t n = N[i % 10] + (uint32_t)(i / 10) * 1111, x = (uint32_t)(p * 7919 + i * 104729 + 1);
    for (uint32_t k = 0; k < n; k++) { x = x * 1103515245u + 12345u; b[k] = (uint8_t)(x >> 16); }
    return n;
}
enum { FILES = 30 };
static uint8_t buf[2 << 20], got[2 << 20];

static dp_disk_t* scan(void) {
    static dp_disk_t d[DP_MAX_DISKS];
    if (dp_scan(d, DP_MAX_DISKS) != 1) die("dp_scan", NULL);
    return d;
}

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    fd = open(argv[1], O_RDWR);
    native = (uint32_t)atoi(argv[2]);
    own = (uint64_t)lseek(fd, 0, SEEK_END) / native;
    srand((unsigned)own + native);
    fs_init();
    fs_mkdir_p("/mnt");
    blockdev_t* bd = blockdev_register("BIG DRIVE", own, native, rd, wr, NULL);
    if (!bd) die("it is not taken", NULL);
    if (bd->sectors != own * (native / 512) || bd->sector_size != 512) die("its size is wrong", NULL);
    const char* c = argv[3];
    char err[120] = "";
    if (!strcmp(c, "pieces")) {                                 /* reads and writes of any length anywhere, against a copy */
        enum { N = 256 };
        static uint8_t copy[N * 512];
        srand((unsigned)atoi(argv[4]));
        lba_t at = bd->sectors - N;
        if (bd->read(bd, at, N, copy)) die("the first read", NULL);
        for (int i = 0; i < 20000; i++) {
            uint32_t s = (uint32_t)rand() % N, n = 1 + (uint32_t)rand() % (rand() % 3 ? 9 : N);
            if (n > N - s) n = N - s;
            if (rand() & 1) {
                for (uint32_t k = 0; k < n * 512; k++) copy[s * 512 + k] = (uint8_t)rand();
                if (bd->write(bd, at + s, n, copy + s * 512)) die("a write", NULL);
            } else if (bd->read(bd, at + s, n, got) || memcmp(got, copy + s * 512, n * 512)) die("what was read is not what was written", NULL);
        }
        puts("same");
        return 0;
    }
    int n = volume_mount_all(bd, err, sizeof(err));
    dp_disk_t* d = scan();
    if (!strcmp(c, "list")) {
        dp_print((char*)buf, sizeof(buf));
        fputs((char*)buf, stdout);
        for (int v = 0; v < bd->nvol; v++) { volume_describe(bd->vol_mnt[v], (char*)buf, 200); puts((char*)buf); }
        if (n <= 0) printf("not mounted: %s\n", err);
        return 0;
    }
    if (!strcmp(c, "init")) {
        if (dp_init(d, !strcmp(argv[4], "gpt") ? DP_GPT : DP_MBR, err, sizeof(err))) die("init", err);
    } else if (!strcmp(c, "create") || !strcmp(c, "format")) {
        int fs = !strcmp(argv[5], "fat32") ? DP_FAT32 : DP_EXFAT, num = atoi(argv[4]), best = 0;
        for (int g = 1; g < d->ngaps; g++) if (d->gap_sectors[g] > d->gap_sectors[best]) best = g;
        if (c[0] == 'c' ? dp_create(d, best, (lba_t)atoll(argv[4]) * 2048, fs, argv[6], &num, err, sizeof(err))
                        : dp_format(d, num, fs, argv[6], err, sizeof(err))) die(c, err);
        printf("p%d %llu MB written\n", num, (unsigned long long)(written >> 20));
    } else {                                                    /* fill, check */
        int num = atoi(argv[4]), bad = 0;
        dp_part_t* p = dp_part(d, num);
        if (!p || !p->mnt) die("the partition is not mounted", err);
        for (int i = 0; i < FILES; i++) {
            char path[200];
            uint32_t len = content(num, i, buf);
            snprintf(path, sizeof(path), "%s/folder %d/file number %d.bin", p->where, i % 3, i);
            if (!strcmp(c, "fill")) {
                char dir[200];
                snprintf(dir, sizeof(dir), "%s/folder %d", p->where, i % 3);
                fs_mkdir_p(dir);
                if (fs_write_path(path, (const char*)buf, len) < 0) die("not written", path);
            } else {
                int f = fs_find_file(path);
                if (f < 0) die("missing", path);
                if (F(f).size != len || (len && (fs_read(f, 0, got, len) != (int)len || memcmp(got, buf, len)))) { printf("different: %s\n", path); bad++; }
            }
        }
        for (int v = 0; v < bd->nvol; v++) { uint64_t t = 0, f = 0; volume_space(bd->vol_mnt[v], &t, &f); printf("volume %d: %llu MB, %llu free\n", v, (unsigned long long)(t >> 20), (unsigned long long)(f >> 20)); }
        if (bad) return 1;
    }
    blockdev_eject_all(bd);
    return 0;
}
