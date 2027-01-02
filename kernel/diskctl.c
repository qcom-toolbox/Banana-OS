/* SPDX-License-Identifier: GPL-3.0-or-later */
/* /proc/diskctl, /proc/drives and /proc/zswap (diskctl.h) */
#ifdef __x86_64__
#include "diskctl.h"
#include "app.h"
#include "elevate.h"
#include "kheap.h"
#include "kstring.h"
#include "procfs.h"
#include "task.h"
#include "zswap.h"
#include "../fs/blockdev.h"
#include "../fs/diskpart.h"
#include "../fs/ext4.h"
#include "../fs/fs.h"
#include "../fs/fsdisk.h"
#include "../fs/volume.h"
#include "../usb/usbcore.h"

#define ANSWER 16384
static char g_text[ANSWER];                     /* what the last order said */
static textbuf_t g_say = { g_text, 0, ANSWER };
static int g_from;                              /* the process that gave it */
static volatile int g_busy;                     /* one order at a time */

static void say(const char* s) { tb_line(&g_say, s); }

static void sayf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void sayf(const char* fmt, ...) {
    char b[256];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    kvsnprintf(b, sizeof(b), fmt, ap);
    __builtin_va_end(ap);
    say(b);
}

static int no(const char* why) { say(why); return -5; }

/* the next word of *s ("" at the end); the rest stays in *s */
static const char* word(char** s) {
    char* w = *s;
    while (*w == ' ') w++;
    char* e = w;
    while (*e && *e != ' ') e++;
    if (*e) *e++ = 0;
    *s = e;
    return w;
}

static int number(const char* w, int* out) {
    uint32_t v;
    int neg = *w == '-', k = k_parse_u32(w + neg, &v);
    if (k <= 0 || w[neg + k] || v > 0x7FFFFFFFu) return 0;
    *out = neg ? -(int)v : (int)v;
    return 1;
}

static int fs_kind(const char* w) { return !strcmp(w, "fat32") ? DP_FAT32 : !strcmp(w, "exfat") ? DP_EXFAT : 0; }

/* ── the partition table and the volumes ── */

static int partition(const char* what, char* s) {
    const char* disk = word(&s);
    char err[96] = "";
    int num, r = -22;
    dp_disk_t* all = (dp_disk_t*)kmalloc(sizeof(dp_disk_t) * DP_MAX_DISKS);
    if (!all) return -12;
    dp_disk_t* d = NULL;
    for (int i = 0, n = dp_scan(all, DP_MAX_DISKS); i < n; i++) if (!strcmp(all[i].name, disk)) d = &all[i];
    if (!d) { kfree(all); no("no such disk"); return -19; }
    if (!strcmp(what, "init")) {
        const char* t = word(&s);
        int scheme = !strcmp(t, "gpt") ? DP_GPT : !strcmp(t, "mbr") ? DP_MBR : 0;
        if (scheme) r = dp_init(d, scheme, err, sizeof(err));
    } else if (!strcmp(what, "create")) {
        int gap, made = 0, ok = number(word(&s), &gap);
        uint64_t sectors = 0;
        const char* w = word(&s);
        int k = k_parse_u64(w, &sectors), fs = fs_kind(word(&s));
        while (*s == ' ') s++;
        if (ok && k > 0 && !w[k] && fs) {
            r = dp_create(d, gap, sectors, fs, s, &made, err, sizeof(err));
            if (!r) sayf("created %sp%d", d->name, made);
        }
    } else if (number(word(&s), &num)) {
        if (!strcmp(what, "format")) {
            int fs = fs_kind(word(&s));
            while (*s == ' ') s++;
            if (fs) r = dp_format(d, num, fs, s, err, sizeof(err));
        } else if (!strcmp(what, "delete")) r = dp_delete(d, num, err, sizeof(err));
    }
    if (r && r != -22) r = no(err[0] ? err : "it did not work");
    kfree(all);
    return r;
}

/* ── mounting ── */

static const char* point_of(blockdev_t* bd, lba_t base) {
    for (int v = 0; v < bd->nvol; v++) if (bd->vol_base[v] == base) return fs_mount_point(bd->vol_mnt[v]);
    return "";
}

/* partition num of bd: its first sector, 1; 0 if there is none */
static int part_base(blockdev_t* bd, int num, lba_t* base) {
    vol_part_t* parts = (vol_part_t*)kmalloc(sizeof(vol_part_t) * VOL_MAX_PARTS);
    int found = 0;
    if (!parts) return 0;
    for (int i = 0, n = volume_partitions(bd, parts, VOL_MAX_PARTS, NULL); i < n; i++)
        if (parts[i].number == num) { *base = parts[i].base; found = 1; }
    if (!num && !found) { *base = 0; found = 1; }           /* (the whole disk, without a table) */
    kfree(parts);
    return found;
}

static int do_mount(char* s) {
    blockdev_t* bd = blockdev_find(word(&s));
    int num;
    if (!number(word(&s), &num)) return -22;
    if (!bd) return no("no such drive (lsblk lists them: sata1, usb0, nvme0p2...)");
    if (bd->system) return no("that is Banana OS's own disk");
    char err[96] = "";
    if (num < 0) {
        if (bd->nvol) { sayf("%s: already mounted at %s", bd->name, fs_mount_point(bd->mnt)); return 0; }
        if (volume_mount_all(bd, err, sizeof(err)) <= 0) { bd->mount_state = -1; return no(err[0] ? err : "no volume on it"); }
        for (int v = 0; v < bd->nvol; v++) sayf("%s: mounted at %s", bd->name, fs_mount_point(bd->vol_mnt[v]));
        return 0;
    }
    lba_t base;
    if (!part_base(bd, num, &base)) return no("no such partition");
    if (point_of(bd, base)[0]) { sayf("%sp%d: already mounted at %s", bd->name, num, point_of(bd, base)); return 0; }
    while (*s == ' ') s++;
    int m = volume_mount_at(bd, base, *s ? s : NULL, err, sizeof(err));
    if (m <= 0) return no(err[0] ? err : "it did not work");
    sayf("%sp%d: mounted at %s", bd->name, num, fs_mount_point(m));
    return 0;
}

static int unmount_id(int mnt) {
    char point[FS_PATH_LEN];
    kstrlcpy(point, fs_mount_point(mnt), sizeof(point));
    if (!blockdev_eject(mnt)) fs_unmount(mnt);
    sayf("%s unmounted - the drive can be removed", point);
    return 0;
}

static int do_unmount(char* s) {
    blockdev_t* bd = blockdev_find(word(&s));
    int num;
    if (!number(word(&s), &num)) return -22;
    if (!bd) return no("no such drive");
    if (num < 0) {
        if (!bd->nvol) return no("nothing of it is mounted");
        blockdev_eject_all(bd);
        sayf("%s unmounted - the drive can be removed", bd->name);
        return 0;
    }
    lba_t base;
    if (!part_base(bd, num, &base)) return no("no such partition");
    for (int v = 0; v < bd->nvol; v++) if (bd->vol_base[v] == base) return unmount_id(bd->vol_mnt[v]);
    return no("it is not mounted");
}

/* ── the check, the swap, the caches ── */

static void say_in(const char* line) { sayf("  %s", line); }

static int do_fsck(char* s) {
    int full = !strcmp(word(&s), "full"), fix = !strcmp(word(&s), "fix");
    sayf("fsck: the installed disk's filesystem: %s", fsdisk_fs_type());
    say("Pass 1: the tree in memory (folders, files, names, links)");
    int p1 = fs_check(fix, say_in);
    sayf("  %u folders, %u files - %d problem%s%s", fs_used_dirs(), fs_used_files(), p1, p1 == 1 ? "" : "s", p1 && fix ? " (repaired)" : "");
    say(full ? "Pass 2: the installed disk (metadata, extents, every file's checksum)"
             : "Pass 2: the installed disk (metadata, extents; -f also reads every file)");
    int total = p1 + fsdisk_check(full, say_in);
    if (!total) { say("fsck: clean"); return 0; }
    sayf("fsck: %d problem%s found%s", total, total == 1 ? "" : "s", fix ? "" : " - run fsck -y to repair the tree");
    return -5;
}

static int do_swap(char* s) {
    const char* w = word(&s);
    if (!strcmp(w, "on") || !strcmp(w, "off")) zswap_enable(w[1] == 'n');
    else if (!strcmp(w, "now")) {
        uint32_t n = zswap_compress_now();
        sayf("swap: %u pages of app memory compressed (%u KiB)", n, n * 4u);
    } else if (!strcmp(w, "disk")) {
        if (!zswap_disk_bytes()) return no("no swap area (an installed system has one on its disk)");
        sayf("swap: %u compressed pages written to the disk", zswap_writeback(0xFFFFFFFFu));
    } else return -22;
    return 0;
}

static int do_drop(void) {
    uint32_t files = fs_evict(0xFFFFFFFFu, 0), blocks = 0;
    if (ext4_mounted()) { ext4_flush(); blocks = ext4_cache_trim(ext4_cache_bytes()); }
    uint32_t entries = fs_unload_idle(0), code = 0;
#ifdef __x86_64__
    code = app_code_trim(0);                        /* (programs that ended: their code is kept for a minute) */
#endif
    sayf("drop_caches: %u KB of file data, %u KB of disk blocks, %u KB of programs not running, %u entries of folders not in use", files / 1024u, blocks / 1024u, code / 1024u, entries);
    return 0;
}

/* ── orders ── */

/* what an administrator is asked for; NULL: anyone may; "": no such order */
static const char* asks(const char* what) {
    static const char* const ANYONE[] = { "mount", "unmount", "unmount-at", "automount", "usb-rescan" };
    static const char* const DISKS[] = { "init", "create", "format", "delete" };
    for (unsigned i = 0; i < sizeof(ANYONE) / sizeof(ANYONE[0]); i++) if (!strcmp(what, ANYONE[i])) return NULL;
    for (unsigned i = 0; i < sizeof(DISKS) / sizeof(DISKS[0]); i++) if (!strcmp(what, DISKS[i])) return "change the disks";
    return !strcmp(what, "fsck") ? "check and repair the disk" : !strcmp(what, "swap") ? "change the swap area" :
           !strcmp(what, "drop_caches") ? "test the system" : "";
}

int diskctl_write(const char* order) {
    char line[256], *s = line;
    kstrlcpy(line, order, sizeof(line));
    const char* what = word(&s);
    const char* need = asks(what);
    if (need && !*need) return -22;
    if (need && !app_may_administer(need)) return -1;
    while (__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) task_sleep_ms(10);
    g_say.n = 0;
    g_text[0] = 0;
    g_from = app_current_pid();
    int r = 0;
    if (!strcmp(what, "mount")) r = do_mount(s);
    else if (!strcmp(what, "unmount")) r = do_unmount(s);
    else if (!strcmp(what, "unmount-at")) {
        while (*s == ' ') s++;
        int mnt = fs_path_mount(s);
        r = mnt ? unmount_id(mnt) : no("not a mounted drive");
    }
    else if (!strcmp(what, "automount")) blockdev_retry_all();
    else if (!strcmp(what, "usb-rescan")) usb_rescan();
    else if (!strcmp(what, "fsck")) r = do_fsck(s);
    else if (!strcmp(what, "swap")) r = do_swap(s);
    else if (!strcmp(what, "drop_caches")) r = do_drop();
    else r = partition(what, s);
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    return r;
}

void diskctl_answer(textbuf_t* tb) {
    char b[24];
    ksnprintf(b, sizeof(b), "%d", g_from);
    tb_line(tb, b);
    for (const char* c = g_text; *c && tb->n < tb->cap - 1; c++) tb->b[tb->n++] = *c;
    tb->b[tb->n] = 0;
}

void diskctl_drives(textbuf_t* tb) {
    char line[200];
    for (int m = 1; m <= FS_MAX_MOUNTS; m++) if (volume_describe(m, line, 160)) tb_line(tb, line);
    for (int i = 0; i < BLOCKDEV_MAX; i++) {
        blockdev_t* bd = blockdev_get(i);
        if (!bd || !bd->present || bd->mount_state == 1 || bd->system) continue;
        ksnprintf(line, sizeof(line), "%s: %s, %u MiB - %s", bd->name, bd->model, (uint32_t)(((uint64_t)bd->sectors * bd->sector_size) >> 20),
                  bd->mount_state == 0 ? "mounting..." : bd->mount_state == 2 ? "unmounted (`mount -a` or `mount <drive>` mounts it again)"
                                                                           : "no FAT32 or exFAT volume (see the boot log)");
        tb_line(tb, line);
    }
}

void diskctl_zswap(textbuf_t* tb) {
    zswap_stats_t z;
    char b[400];
    zswap_stats(&z);
    ksnprintf(b, sizeof(b), "on %d\npages %u\nzero_pages %u\nbytes %llu\nout %llu\nin %llu\ndisk_bytes %llu\ndisk_used %llu\ndisk_out %llu\ndisk_in %llu",
              zswap_enabled() ? 1 : 0, z.pages, z.zero_pages, (unsigned long long)z.bytes, (unsigned long long)z.pages_out, (unsigned long long)z.pages_in,
              (unsigned long long)zswap_disk_bytes(), (unsigned long long)z.disk_used, (unsigned long long)z.disk_out, (unsigned long long)z.disk_in);
    tb_line(tb, b);
}
#endif
