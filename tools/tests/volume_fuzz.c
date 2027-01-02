/* SPDX-License-Identifier: GPL-3.0-or-later */
/* USB sticks that lie, on Linux without Banana OS (tools/test_volume_fuzz.py):
 * fs/volume.c, fs/fat32.c, fs/exfat.c and fs/fs.c, built with the sanitizers,
 * mount a good image with some of its bytes changed - the boot sector, the
 * FAT, the bitmap, folders' entries: the sectors the mount reads - as the
 * system does by itself with any stick that is plugged in. Then a user's
 * work on it: every folder listed, files read, written, made, renamed,
 * deleted, and it is unmounted. In some rounds reads or writes fail, memory
 * runs out or the stick is pulled out. Nothing outside what was allocated is
 * touched, nothing hangs, all memory is given back.
 * usage: volume_fuzz IMAGE SEED ROUNDS (each in a process of its own; round N is SEED + N)
 *        volume_fuzz IMAGE fill (files and folders written on it) */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
extern char* u32_to_str(uint32_t, char*, int);
#include "../../kernel/smp.h"
#define cpu_id() 0
#include "../../fs/fs.c"
#include "../../fs/volume.h"
#include "../../kernel/iowait.h"
#include "../../drivers/rtc.h"
#include "rtc_time.inc"                         /* (drivers/rtc.c's dates) */

/* ── the kernel's world, as much as these files need ── */
static uint32_t now = 1000;
static long live, used, fail_alloc = -1;
typedef struct { size_t n, pad; } hdr_t;
void* kmalloc(size_t n) {
    if (fail_alloc >= 0 && fail_alloc-- == 0) return NULL;
    if (n > 128u << 20 || (size_t)used + n > 512u << 20) return NULL;      /* (a small machine's) */
    hdr_t* h = malloc(sizeof(hdr_t) + (n ? n : 1));
    h->n = n; used += (long)n; live++;
    memset(h + 1, 0xA5, n);
    return h + 1;
}
void* kzalloc(size_t n) { void* p = kmalloc(n); if (p) memset(p, 0, n); return p; }
void kfree(void* p) { if (!p) return; hdr_t* h = (hdr_t*)p - 1; used -= (long)h->n; live--; free(h); }
void* krealloc(void* p, size_t n) {
    if (!p) return kmalloc(n);
    void* q = kmalloc(n);
    if (!q) return NULL;
    size_t o = ((hdr_t*)p - 1)->n;
    memcpy(q, p, o < n ? o : n);
    kfree(p);
    return q;
}
uint32_t kheap_largest_free(void) { return 128u << 20; }
uint32_t timer_ms(void) { return now; }
uint32_t rtc_now(void) { return 1795000000; }
uint64_t rtc_now_utc_ns(void) { return 1795000000ull * 1000000000u; }
uint64_t rtc_now_utc_ns_near(void) { return rtc_now_utc_ns(); }
int rtc_read_datetime(rtc_datetime_t* o) { rtc_split_time(rtc_now(), o); return 0; }
uint32_t tz_to_local(uint32_t t) { return t; }
uint32_t tz_to_utc(uint32_t t) { return t; }
uint64_t* task_op_time(void) { static uint64_t t; return &t; }
static int cwd_slot;
int* task_cwd_slot(void) { return &cwd_slot; }
int task_in_folder(int d) { return cwd_slot == d; }
void task_folder_gone(int d, int up) { if (cwd_slot == d || cwd_slot == -2 - d) cwd_slot = up < 0 ? -1 : -2 - up; }
static const void* cred_slot;
const void** task_cred_slot(void) { return &cred_slot; }
int task_current_pid(void) { return 3; }
void task_sleep_ms(uint32_t n) { now += n; }
void task_maybe_yield(void) { }
void io_lock(iowait_t* l) { (void)l; }
void io_unlock(iowait_t* l) { (void)l; }
void klog(const char* fmt, ...) { (void)fmt; }
void terminal_write(const char* s) { (void)s; }
void terminal_writeln(const char* s) { (void)s; }
void terminal_write_color(const char* s, uint8_t a, uint8_t b) { (void)s; (void)a; (void)b; }
void terminal_putchar(char c) { (void)c; }
int cfg_persist(void) { return 0; }
int sysinfo_live_boot(void) { return 1; }
int gui_is_enabled(void) { return 0; }
void gui_request_redraw(void) { }
int settings_get(const char* key, char* out, int cap) { (void)key; (void)out; (void)cap; return 0; }
char* u32_to_str(uint32_t v, char* b, int n) { snprintf(b, (size_t)n, "%u", v); return b; }

/* ── the stick ── */
static uint8_t* img;
static uint32_t secs;
static long fail_read = -1, fail_write = -1, pulled = -1;      /* after so many */
static blockdev_t bd;
static uint8_t* hot;                                           /* sectors the mount read: 1 + how often */
static int dev_ok(uint32_t lba, uint32_t n) {
    if (pulled >= 0 && pulled-- == 0) bd.present = 0;
    return bd.present && n && lba < secs && n <= secs - lba;
}
static int dread(blockdev_t* b, uint32_t lba, uint32_t n, void* p) {
    (void)b;
    if (!dev_ok(lba, n) || (fail_read >= 0 && fail_read-- == 0)) return -1;
    memcpy(p, img + (size_t)lba * 512, (size_t)n * 512);
    if (hot) for (uint32_t i = 0; i < n; i++) hot[lba + i] = 1;
    return 0;
}
static int dwrite(blockdev_t* b, uint32_t lba, uint32_t n, const void* p) {
    (void)b;
    if (!dev_ok(lba, n) || (fail_write >= 0 && fail_write-- == 0)) return -1;
    memcpy(img + (size_t)lba * 512, p, (size_t)n * 512);
    return 0;
}
void blockdev_add_volume(blockdev_t* b, int mnt, uint32_t base) {
    if (b->nvol < BD_MAX_VOLS) { b->vol_mnt[b->nvol] = mnt; b->vol_base[b->nvol++] = base; }
}
blockdev_t* blockdev_of_mount(int mnt, uint32_t* base) { (void)mnt; if (base) *base = 0; return &bd; }

/* ── rounds ── */
static uint64_t rs;
static uint32_t rnd(uint32_t n) { rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27; return (uint32_t)((rs * 2685821657736338717ull) >> 33) % n; }

static uint32_t* hots;
static uint32_t nhot;

static void spoil(void) {
    static const uint32_t V[] = { 0, 1, 2, 3, 0x7F, 0x80, 0xFF, 0x0FFFFFF7, 0x0FFFFFF8, 0x0FFFFFFF, 0xFFFFFFF7, 0xFFFFFFFF, 0x80000000, 0x7FFFFFFF, 0xFFF, 0xFFFF, 0x10000, 0xFFFFFE00, 0xFFFF0000 };
    for (uint32_t k = 1 + rnd(8); k; k--) {
        uint32_t s = rnd(4) ? hots[rnd(nhot)] : hots[rnd(nhot < 24 ? nhot : 24)];      /* (the first: boot sector, FAT) */
        uint8_t* p = img + (size_t)s * 512;
        uint32_t at = rnd(3) ? rnd(128) * 4 : rnd(96), v = rnd(3) ? V[rnd(sizeof(V) / sizeof(V[0]))] : rnd(2) ? rnd(8192) : rnd(0x7FFFFFFF) * 2 + rnd(2);
        switch (rnd(8)) {
        case 0: p[at] = (uint8_t)v; break;
        case 1: p[at] ^= (uint8_t)(1u << rnd(8)); break;
        case 2: memcpy(p + (at & ~1u), &v, 2); break;
        case 3: case 4: memcpy(p + (at > 508 ? 508 : at), &v, 4); break;
        case 5: memcpy(p + rnd(16) * 32, p + rnd(16) * 32, 32); break;         /* an entry twice, or a chain's piece */
        case 6: memcpy(p, img + (size_t)hots[rnd(nhot)] * 512, 512); break;
        default: for (int i = 0; i < 32; i++) p[(at + (uint32_t)i) & 511] = (uint8_t)rnd(256);
        }
    }
}

static int files[400], nfiles;
static void walk(const char* path, int depth) {
    int d[200], f[200];
    int nd = fs_list_dirs(path, d, 200), nf = fs_list_files(path, f, 200);
    for (int i = 0; i < nf && i < 200; i++) if (nfiles < 400) files[nfiles++] = f[i];
    for (int i = 0; i < nd && i < 200 && depth < 12; i++) {
        char p[FS_PATH_LEN];
        fs_dir_path(d[i], p, sizeof(p));
        walk(p, depth + 1);
    }
}

static const char* some_path(void) {
    static char p[4][FS_PATH_LEN];
    static int k;
    char* o = p[k++ & 3];
    static const char* const N[] = { "new.txt", "a long name with spaces and \xC3\xA9\xC3\xA8 in it.document", "X", "New Folder", "SHORT.TXT", "dir/one", "dir/sub/two", "dir", "..", "big.bin", "caf\xC3\xA9", "con:?" };
    fs_file_t* f = nfiles && rnd(2) ? fs_get_file(files[rnd((uint32_t)nfiles)]) : NULL;
    if (f) fs_file_path(files[rnd((uint32_t)nfiles)], o, FS_PATH_LEN);
    else snprintf(o, FS_PATH_LEN, "/mnt/usb/%s", N[rnd(sizeof(N) / sizeof(N[0]))]);
    return o;
}

static void work(void) {
    static uint8_t buf[70000];
    char t[300];
    uint64_t a, b;
    for (int i = 0; i < bd.nvol; i++) { volume_describe(bd.vol_mnt[i], t, sizeof(t)); volume_space(bd.vol_mnt[i], &a, &b); }
    nfiles = 0;
    walk("/mnt", 0);
    for (int i = 0; i < nfiles; i++) {
        uint32_t size = F(files[i]).size;
        fs_read(files[i], rnd(4) ? 0 : rnd(size ? size : 1), buf, rnd(sizeof(buf)));
    }
    for (uint32_t k = rnd(30); k; k--) {
        const char* p = some_path();
        int i;
        memset(buf, (int)rnd(256), sizeof(buf));
        switch (rnd(11)) {
        case 0: fs_create(p); break;
        case 1: fs_write_path(p, (const char*)buf, rnd(sizeof(buf))); break;
        case 2: if ((i = fs_find_file(p)) >= 0) fs_write_at(i, rnd(200000), buf, rnd(sizeof(buf))); break;
        case 3: if ((i = fs_find_file(p)) >= 0) fs_truncate(i, rnd(3) ? rnd(300000) : 0); break;
        case 4: fs_delete(p, (int)rnd(2)); break;
        case 5: fs_mkdir(p); break;
        case 6: fs_rmdir(p); break;
        case 7: fs_rename(p, some_path()); break;
        case 8: fs_copy(p, some_path()); break;
        case 9: nfiles = 0; walk("/mnt", 0); break;
        default: if ((i = fs_find_file(p)) >= 0) fs_read(i, rnd(100000), buf, rnd(sizeof(buf)));
        }
        if (fs_find_dir("/mnt") < 0) break;
        nfiles = 0;
        walk("/mnt", 0);                                       /* (a slot may be another file's by now) */
    }
}

static int quiet, plug(void);
static void round_(uint64_t seed, int clean) {
    rs = (seed + 1) * 0x9E3779B97F4A7C15ull | 1;
    for (int i = 0; i < 4; i++) rnd(2);
    if (!clean) spoil();
    fs_init();
    fs_mkdir_p("/mnt");
    long live0 = live;
    if (!clean) switch (rnd(8)) {
        case 0: fail_read = rnd(200); break;
        case 1: fail_write = rnd(60); break;
        case 2: pulled = rnd(300); break;
        case 3: fail_alloc = rnd(150); break;
        default: break;
    }
    if (!clean) quiet = 1;
    plug();
    if (clean && !bd.nvol) _exit(3);
    if (bd.nvol) work();
    fail_alloc = -1;
    for (int i = 0; i < bd.nvol; i++) fs_unmount(bd.vol_mnt[i]);
    if (live > live0 + 40) { printf("%ld blocks were not given back\n", live - live0); _exit(4); }   /* (the tree's own tables grow) */
}

static int plug(void) {
    char err[120] = "";
    memset(&bd, 0, sizeof(bd));
    strcpy(bd.name, "usb0"); strcpy(bd.kind, "usb"); strcpy(bd.model, "FUZZ");
    bd.used = bd.present = 1; bd.sectors = secs; bd.sector_size = 512; bd.read = dread; bd.write = dwrite;
    int n = volume_mount_all(&bd, err, sizeof(err));
    if (n < 1 && !quiet) printf("it does not mount: %s\n", err);
    return n;
}

static int fill(const char* path) {
    static char b[90000];
    for (int i = 0; i < (int)sizeof(b); i++) b[i] = (char)(i * 7);
    fs_init(); fs_mkdir_p("/mnt");
    if (plug() < 1) return 1;
    int bad = fs_mkdir_p("/mnt/usb/dir/sub/deeper") < 0;
    bad |= fs_write_path("/mnt/usb/big.bin", b, sizeof(b)) < 0 || fs_write_path("/mnt/usb/SHORT.TXT", b, 20) < 0 || fs_write_path("/mnt/usb/dir/one", b, 5000) < 0;
    bad |= fs_write_path("/mnt/usb/dir/sub/two", b, 513) < 0 || fs_write_path("/mnt/usb/dir/sub/deeper/three.txt", b, 4096) < 0 || fs_create("/mnt/usb/empty") < 0;
    bad |= fs_write_path("/mnt/usb/a long name with spaces and \xC3\xA9\xC3\xA8 in it.document", b, 700) < 0;
    for (int i = 0; i < 40; i++) { char n[60]; snprintf(n, sizeof(n), "/mnt/usb/dir/file number %d.txt", i); bad |= fs_write_path(n, b, (uint32_t)i * 300) < 0; }
    for (int i = 0; i < 6; i++) { bad |= fs_write_at(fs_find_file("/mnt/usb/dir/one"), 5000 + (uint32_t)i * 4096, b, 4096) != 0; bad |= fs_write_at(fs_find_file("/mnt/usb/dir/sub/two"), 513 + (uint32_t)i * 4096, b, 4096) != 0; }   /* (in pieces) */
    fs_unmount(bd.vol_mnt[0]);
    FILE* f = fopen(path, "r+b");
    bad |= !f || fwrite(img, 512, secs, f) != secs || fclose(f);
    return bad;
}

static void gone(int s) { (void)s; static const char m[] = "it hangs\n"; if (write(1, m, sizeof(m) - 1)) {} abort(); }

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    FILE* f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END);
    secs = (uint32_t)(ftell(f) / 512);
    rewind(f);
    img = malloc((size_t)secs * 512);
    if (fread(img, 512, secs, f) != secs) return 2;
    fclose(f);
    if (!strcmp(argv[2], "fill")) return fill(argv[1]);
    if (argc < 4) return 2;
    uint64_t seed = strtoull(argv[2], NULL, 0);
    long rounds = atol(argv[3]), bad = 0;
    /* what the mount and a walk read of the good one: a child's work, told through a pipe */
    int p[2];
    if (pipe(p)) return 2;
    hot = calloc(1, secs);
    if (!fork()) {
        signal(SIGALRM, gone); alarm(20);
        rs = 1;
        uint8_t* h = hot;
        fs_init(); fs_mkdir_p("/mnt");
        int n = plug();
        hot = NULL;
        walk("/mnt", 0);
        printf("%s: %d volume, %d files\n", argv[1], n, nfiles);
        fflush(stdout);
        for (uint32_t at = 0; at < secs;) { ssize_t w = write(p[1], h + at, secs - at); if (w <= 0) _exit(1); at += (uint32_t)w; }
        _exit(0);
    }
    close(p[1]);
    for (uint32_t at = 0; at < secs;) { ssize_t r = read(p[0], hot + at, secs - at); if (r <= 0) return 2; at += (uint32_t)r; }
    wait(NULL);
    hots = malloc(secs * sizeof(uint32_t));
    for (uint32_t i = 0; i < secs; i++) if (hot[i]) hots[nhot++] = i;
    free(hot); hot = NULL;
    if (!nhot) return 2;
    for (long i = -1; i < rounds; i++) {
        fflush(stdout);
        pid_t c = fork();
        if (!c) { signal(SIGALRM, gone); alarm(20); round_(i < 0 ? 0 : seed + (uint64_t)i, i < 0); _exit(0); }
        int st;
        waitpid(c, &st, 0);
        if (st) { printf("FAILED: %s\n", i < 0 ? "the good image" : argv[1]); if (i >= 0) printf("  again: volume_fuzz %s %llu 1\n", argv[1], (unsigned long long)(seed + (uint64_t)i)); if (++bad >= 5 || i < 0) break; }
    }
    printf("%s: %ld rounds, %ld failed (%u sectors of a mount spoiled)\n", argv[1], rounds, bad, nhot);
    return bad != 0;
}
