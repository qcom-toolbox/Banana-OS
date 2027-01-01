/* SPDX-License-Identifier: GPL-3.0-or-later */
/* diskmgr (diskpart), mkfs.fat, mkfs.exfat, mount, umount, eject, fsck, swap,
 * drop_caches and devmgr. What there is comes from /proc (diskscan, drives,
 * zswap, devscan), the changes are orders to /proc/diskctl
 * (kernel/diskctl.h) - root's, but for mounting: run by another user, a
 * command that changes a disk goes through doas. */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "types.h"
#include "kstring.h"
#include "diskpart.h"
#include "disktools.h"

/* (dpcmd.c asks for it: the commands speak English) */
const char* tr(const char* s) { return s; }

const char *YELLOW = "", *RED = "", *GREEN = "", *PLAIN = "";
static const char* me;
static int g_argc;
static char** g_argv;

/* the kernel's, for dpcmd.c */
int ksnprintf(char* b, size_t cap, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, cap, fmt, ap);
    va_end(ap);
    return n;
}
size_t kstrlcpy(char* d, const char* s, size_t cap) { return (size_t)snprintf(d, cap, "%s", s); }

int fail(const char* msg) { fflush(stdout); fprintf(stderr, "%s: %s\n", me, msg); return 1; }

int window(const char* name) {
    char p[40];
    snprintf(p, sizeof(p), "/bin/%s", name);
    execl(p, name, (char*)NULL);
    return fail("cannot open the window");
}

/* not root: the whole command again, by doas - it comes back only when
 * that failed */
static int as_root(void) {
    if (geteuid() == 0) return 0;
    char** a = calloc((size_t)g_argc + 2, sizeof(*a));
    char self[40];
    if (!a) return fail("out of memory");
    snprintf(self, sizeof(self), "/bin/%s", me);
    a[0] = "doas";
    a[1] = self;
    for (int i = 1; i < g_argc; i++) a[i + 1] = g_argv[i];
    fflush(stdout);
    execv("/bin/doas", a);
    return fail("cannot run doas");
}

/* ── diskmgr, mkfs ── */

static const char* scheme_name(int s) { return s == DP_GPT ? "GPT" : s == DP_MBR ? "MBR" : "none"; }

static void disk_line(const dp_disk_t* d) {
    char sz[16], fr[16];
    uint64_t f = 0;
    for (int g = 0; g < d->ngaps; g++) f += (uint64_t)d->gap_sectors[g] * 512u;
    dp_size_text((uint64_t)d->sectors * 512u, sz, sizeof(sz));
    dp_size_text(f, fr, sizeof(fr));
    printf("%-7s %-9s %8s  %-4s  %8s free  %s%s\n", d->name, d->kind, d->cdrom ? "-" : sz, d->cdrom ? "" : scheme_name(d->scheme),
           d->cdrom ? "-" : fr, d->model, d->system ? "  (Banana OS)" : "");
}

static void show(const dp_disk_t* d) {
    char sz[16], fr[16], use[40], name[32];
    disk_line(d);
    if (d->cdrom) return;
    for (int i = 0; i < d->nparts; i++) {
        const dp_part_t* p = &d->parts[i];
        dp_size_text((uint64_t)p->sectors * 512u, sz, sizeof(sz));
        dp_size_text(p->free_bytes, fr, sizeof(fr));
        snprintf(use, sizeof(use), p->total ? "%s free" : "", fr);
        snprintf(name, sizeof(name), p->number ? "%sp%d" : "%s", d->name, p->number);
        printf("  %-9s %8s  %-6s %-12s %-14s %-12s %s\n", name, sz, p->fs[0] ? p->fs : "?", p->label[0] ? p->label : "-",
               p->where[0] ? p->where : "(not mounted)", use, p->type);
    }
    for (int g = 0; g < d->ngaps; g++) {
        dp_size_text((uint64_t)d->gap_sectors[g] * 512u, sz, sizeof(sz));
        printf("  free%-5d %8s  unallocated (sectors %llu-%llu)\n", g + 1, sz, (unsigned long long)d->gap_base[g], (unsigned long long)(d->gap_base[g] + d->gap_sectors[g] - 1));
    }
    if (!d->nparts && !d->ngaps) puts(d->scheme == DP_NONE ? "  (no partition table: diskmgr init)" : "  (empty)");
}

/* "usb0p2": usb0, 2; "usb0": -1 */
static int split_dev(const char* s, char* disk, size_t cap) {
    if (!strncmp(s, "/dev/", 5)) s += 5;
    snprintf(disk, cap, "%s", s);
    size_t n = strlen(disk), i = n;
    while (i && disk[i - 1] >= '0' && disk[i - 1] <= '9') i--;
    if (i < 2 || i == n || disk[i - 1] != 'p' || disk[i - 2] < '0' || disk[i - 2] > '9') return -1;
    disk[i - 1] = 0;
    return atoi(disk + i);
}

static dp_disk_t g_disk[DP_MAX_DISKS];
static int g_disks;

static dp_disk_t* find_disk(const char* s, int* num) {
    char b[32];
    *num = split_dev(s, b, sizeof(b));
    for (int i = 0; i < g_disks; i++) if (!strcmp(g_disk[i].name, b)) return &g_disk[i];
    return NULL;
}

static int report(int r, const char* err, const char* ok, const dp_disk_t* d) {
    if (r) return fail(err);
    puts(ok);
    show(d);
    return 0;
}

static int parse_fs(const char* s) {
    return !strcasecmp(s, "fat32") || !strcasecmp(s, "fat") || !strcasecmp(s, "vfat") ? DP_FAT32 : !strcasecmp(s, "exfat") ? DP_EXFAT : 0;
}

/* "500M", "2G", "100" (MB), "all" -> sectors (0 = all); -1 if not a size */
static long long parse_size(const char* s) {
    if (!strcasecmp(s, "all") || !strcasecmp(s, "max")) return 0;
    char* e;
    if (*s < '0' || *s > '9') return -1;
    unsigned long long mb = strtoull(s, &e, 10);
    int u = *e;
    if (u && e[1] && strcasecmp(e + 1, "B") && strcasecmp(e + 1, "iB")) return -1;
    if (mb > 1u << 30) return -1;
    if (u == 'G' || u == 'g') mb <<= 10;
    else if (u == 'T' || u == 't') mb <<= 20;
    else if (u && u != 'M' && u != 'm') return -1;
    return mb && mb <= 1ull << 34 ? (long long)(mb * 2048) : -1;
}

static int mkfs(int argc, char** argv, int fs) {
    const char *label = "", *dev = NULL;
    char err[200];
    int num;
    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "-n") || !strcmp(argv[i], "-L")) && i + 1 < argc) label = argv[++i];
        else if (!strcmp(argv[i], "-F") && i + 1 < argc) i++;
        else if (argv[i][0] != '-') dev = argv[i];
    }
    if (!dev) { fprintf(stderr, "usage: %s [-n LABEL] DISK[pN]   (lsblk / diskmgr list the disks)\n", me); return 2; }
    dp_disk_t* d = find_disk(dev, &num);
    if (!d) return fail("no such disk or partition (diskmgr list)");
    if (as_root()) return 1;
    return report(dp_format(d, num < 0 ? 0 : num, fs, label, err, sizeof(err)), err, fs == DP_FAT32 ? "formatted as FAT32" : "formatted as exFAT", d);
}

static int diskmgr(int argc, char** argv) {
    const char* sub = argc > 1 ? argv[1] : "";
    char err[200];
    int num = -1, yes = 0, r;
    if (!strcmp(sub, "gui")) return window("diskmgmt.msc");
    if (!sub[0]) {
        printf("%sDISK    KIND          SIZE  TABLE      FREE        MODEL%s\n", YELLOW, PLAIN);
        for (int i = 0; i < g_disks; i++) disk_line(&g_disk[i]);
        return 0;
    }
    if (!strcmp(sub, "list")) { for (int i = 0; i < g_disks; i++) show(&g_disk[i]); return 0; }
    int init = !strcmp(sub, "init"), create = !strcmp(sub, "create"), format = !strcmp(sub, "format"), delete = !strcmp(sub, "delete");
    int mount = !strcmp(sub, "mount"), unmount = !strcmp(sub, "unmount") || !strcmp(sub, "umount");
    if (argc < 3 || (!init && !create && !format && !delete && !mount && !unmount && strcmp(sub, "show"))) {
        fputs("usage: diskmgr [list | show DISK | init DISK mbr|gpt | create DISK [SIZE] [fat32|exfat] [LABEL] |\n"
              "        format DISK[pN] fat32|exfat [LABEL] | delete DISKpN | mount DISKpN | unmount DISKpN | gui]\n"
              "       (the changes ask for -y: they erase what is there)\n", stderr);
        return 2;
    }
    dp_disk_t* d = find_disk(argv[2], &num);
    if (!d) return fail("no such disk (diskmgr lists them: sata1, usb0, usb0p1...)");
    if (!strcmp(sub, "show")) { show(d); return 0; }
    if (mount || unmount) {
        if (num < 0) num = d->nparts == 1 ? d->parts[0].number : -1;
        if (num < 0) return fail("which partition? (usb0p1)");
        r = mount ? dp_mount(d, num, err, sizeof(err)) : dp_unmount(d, num, err, sizeof(err));
        return report(r, err, mount ? "mounted" : "unmounted - safe to remove", d);
    }
    for (int i = 1; i < argc; i++) yes |= !strcmp(argv[i], "-y") || !strcmp(argv[i], "--yes");
    if (!yes) {
        snprintf(err, sizeof(err), "this erases what is on %.40s - add -y to go ahead", argv[2]);
        return fail(err);
    }
    if (init) {
        int sc = argc > 3 && !strcasecmp(argv[3], "gpt") ? DP_GPT : argc > 3 && !strcasecmp(argv[3], "mbr") ? DP_MBR : 0;
        if (!sc) { fputs("usage: diskmgr init DISK mbr|gpt -y\n", stderr); return 2; }
        if (as_root()) return 1;
        return report(dp_init(d, sc, err, sizeof(err)), err, "new partition table written", d);
    }
    if (create) {
        long long size = 0;
        int fs = 0, gap = -1, pn = 0, sized = 0;
        const char* label = "";
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "-y") || !strcmp(argv[i], "--yes")) continue;
            if (parse_fs(argv[i])) fs = parse_fs(argv[i]);
            else if (!strncmp(argv[i], "free", 4) && argv[i][4] >= '1' && argv[i][4] <= '9') gap = atoi(argv[i] + 4) - 1;
            else if (!sized && parse_size(argv[i]) >= 0) { size = parse_size(argv[i]); sized = 1; }
            else label = argv[i];
        }
        if (gap < 0) {                                   /* the biggest free space */
            lba_t best = 0;
            for (int g = 0; g < d->ngaps; g++) if (d->gap_sectors[g] > best) { best = d->gap_sectors[g]; gap = g; }
            if (gap < 0) gap = 0;
        }
        /* (who does not say gets FAT32, which every system knows; where it does not go, exFAT) */
        if (!fs) fs = gap < d->ngaps && (!size || (lba_t)size > d->gap_sectors[gap]) ? dp_default_fs(d->gap_sectors[gap]) : size ? dp_default_fs((lba_t)size) : DP_FAT32;
        if (as_root()) return 1;
        r = dp_create(d, gap, (lba_t)size, fs, label, &pn, err, sizeof(err));
        char ok[64];
        snprintf(ok, sizeof(ok), "created %sp%d", d->name, pn);
        return report(r, err, ok, d);
    }
    if (format) {
        int fs = argc > 3 ? parse_fs(argv[3]) : 0;
        const char* label = argc > 4 && argv[4][0] != '-' ? argv[4] : "";
        if (!fs) { fputs("usage: diskmgr format DISK[pN] fat32|exfat [LABEL] -y\n", stderr); return 2; }
        if (as_root()) return 1;
        return report(dp_format(d, num < 0 ? 0 : num, fs, label, err, sizeof(err)), err, "formatted", d);
    }
    if (num < 0) num = d->nparts == 1 && d->scheme == DP_NONE ? 0 : -1;
    if (num < 0) return fail("which partition? (diskmgr delete usb0p1 -y)");
    if (as_root()) return 1;
    return report(dp_delete(d, num, err, sizeof(err)), err, "deleted", d);
}

/* ── mount, umount ── */

static int print_file(const char* path) {
    char b[4096];
    size_t n, all = 0;
    FILE* f = fopen(path, "r");
    if (!f) { perror(path); return -1; }
    while ((n = fread(b, 1, sizeof(b), f)) > 0) { fwrite(b, 1, n, stdout); all += n; }
    fclose(f);
    return (int)all;
}

static int told(int r, const char* say) {
    if (r) return fail(say);
    fputs(say, stdout);
    return 0;
}

static int mount_(int argc, char** argv) {
    char say[2048], disk[32], where[1024] = "";
    if (argc < 2) {
        int n = print_file("/proc/drives");
        if (!n) puts("no drive mounted - plug one in (FAT32 or exFAT), or `usb rescan`");
        return n < 0;
    }
    if (!strcmp(argv[1], "-a")) {
        if (order(say, sizeof(say), "automount")) return fail(say);
        puts("looking for drives to mount again...");
        return 0;
    }
    if (argv[1][0] == '-' || argc > 3) { fputs("usage: mount [-a] | mount <drive>[p<N>] [folder]\n", stderr); return 2; }
    int num = split_dev(argv[1], disk, sizeof(disk));
    if (argc == 3) {
        char cwd[512] = "";
        if (argv[2][0] != '/' && !getcwd(cwd, sizeof(cwd))) return fail(strerror(errno));
        snprintf(where, sizeof(where), "%s%s%s", cwd, *cwd && strcmp(cwd, "/") ? "/" : "", argv[2]);
        if (num < 0) g_disks = dp_scan(g_disk, DP_MAX_DISKS);
        dp_disk_t* d = num < 0 ? find_disk(argv[1], &num) : NULL;          /* (a drive with one volume: that one) */
        if (d && d->nparts == 1) num = d->parts[0].number;
        if (num < 0) return fail("a folder is for one volume: which partition? (usb0p1)");
    }
    return told(order(say, sizeof(say), "mount %s %d %s", disk, num, where), say);
}

static int umount(int argc, char** argv) {
    char say[2048], disk[32], path[1024], cwd[512] = "";
    if (argc > 2 || (argc == 2 && argv[1][0] == '-')) { fprintf(stderr, "usage: %s [folder|drive]\n", me); return 2; }
    int n = dp_scan(g_disk, DP_MAX_DISKS);
    if (argc < 2) {                                      /* the first one there is */
        for (int i = 0; i < n; i++)
            for (int p = 0; p < g_disk[i].nparts; p++) {
                const dp_part_t* q = &g_disk[i].parts[p];
                if (q->mnt && !q->system) return told(order(say, sizeof(say), "unmount-at %s", q->where), say);
            }
        return fail("nothing is mounted");
    }
    int num = split_dev(argv[1], disk, sizeof(disk));
    for (int i = 0; i < n; i++)
        if (!strcmp(g_disk[i].name, disk)) return told(order(say, sizeof(say), "unmount %s %d", disk, num), say);
    if (argv[1][0] != '/' && !getcwd(cwd, sizeof(cwd))) return fail(strerror(errno));
    snprintf(path, sizeof(path), "%s%s%s", cwd, *cwd && strcmp(cwd, "/") ? "/" : "", argv[1]);
    return told(order(say, sizeof(say), "unmount-at %s", path), say);
}

/* ── fsck, swap, drop_caches ── */

static int fsck(int argc, char** argv) {
    static char say[20000];
    int full = 0, fix = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-') continue;
        for (const char* o = argv[i] + 1; *o; o++) {
            if (*o == 'f') full = 1;
            else if (*o == 'y' || *o == 'p' || *o == 'a') fix = 1;
            else if (*o == 'n') fix = 0;
            else { fprintf(stderr, "usage: %s [-f] [-y|-n]   (-f: read every file back, -y: repair the tree)\n", me); return 2; }
        }
    }
    if (as_root()) return 8;
    int r = order(say, sizeof(say), "fsck %s %s", full ? "full" : "quick", fix ? "fix" : "look");
    char* last = strstr(say, "\nfsck: ");
    if (!last) return fail(say);
    *last++ = 0;
    printf("%s\n%s%s%s", say, r ? YELLOW : GREEN, last, PLAIN);
    return r ? (fix ? 1 : 4) : 0;                        /* (as e2fsck: 1 repaired, 4 left) */
}

static unsigned long long zs(const char* t, const char* key) {
    char k[24];
    snprintf(k, sizeof(k), "%s ", key);
    for (const char* l = t; l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) if (!strncmp(l, k, strlen(k))) return strtoull(l + strlen(k), NULL, 10);
    return 0;
}

static const char* human(unsigned long long v, char* b, size_t cap) {
    if (v >= 1ull << 30) snprintf(b, cap, "%llu.%llu GiB", v >> 30, ((v >> 20) & 1023) * 10 / 1024);
    else if (v >= 1ull << 20) snprintf(b, cap, "%llu.%llu MiB", v >> 20, ((v >> 10) & 1023) * 10 / 1024);
    else snprintf(b, cap, "%llu KiB", v >> 10);
    return b;
}

static int swap(int argc, char** argv) {
    char t[1024], a[24], b[24], say[512];
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "on") && strcmp(argv[1], "off") && strcmp(argv[1], "now") && strcmp(argv[1], "disk") && strcmp(argv[1], "status"))) {
        fputs("usage: swap [on | off | now | disk]   (no argument: what is compressed, what is on the disk)\n", stderr);
        return 2;
    }
    if (argc == 2 && strcmp(argv[1], "status")) {
        if (as_root()) return 1;
        if (told(order(say, sizeof(say), "swap %s", argv[1]), say)) return 1;
    }
    FILE* f = fopen("/proc/zswap", "r");
    if (!f) { perror("/proc/zswap"); return 1; }
    t[fread(t, 1, sizeof(t) - 1, f)] = 0;
    fclose(f);
    unsigned long long pages = zs(t, "pages"), bytes = zs(t, "bytes"), area = zs(t, "disk_bytes");
    printf("Compressed memory: %s - %s of app memory (%llu pages, %llu of them zeros) in %s of RAM\n", zs(t, "on") ? "on" : "off",
           human(pages * 4096, a, sizeof(a)), pages, zs(t, "zero_pages"), human(bytes, b, sizeof(b)));
    if (bytes) printf("  %llu.%llux smaller; since boot", pages * 4096 / bytes, pages * 40960 / bytes % 10);
    else printf("  since boot");
    printf(" %llu pages compressed, %llu brought back\n", zs(t, "out"), zs(t, "in"));
    if (area) printf("Swap area on the disk: %s used of %s; since boot %llu pages written, %llu read back\n", human(zs(t, "disk_used"), a, sizeof(a)),
                     human(area, b, sizeof(b)), zs(t, "disk_out"), zs(t, "disk_in"));
    else puts("Swap area on the disk: none (the live CD: an installed system has one)");
    puts("  (apps' pages not used lately are compressed when RAM runs low, brought back when touched;\n"
         "   the oldest compressed ones go to the disk when that is not enough)");
    return 0;
}

int main(int argc, char** argv) {
    me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    g_argc = argc;
    g_argv = argv;
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
    if (isatty(1)) { YELLOW = "\033[1;33m"; RED = "\033[1;31m"; GREEN = "\033[1;32m"; PLAIN = "\033[0m"; }
    if (!strcmp(me, "devmgr") || !strcmp(me, "lsdev")) return devmgr(argc, argv);
    if (!strcmp(me, "mount")) return mount_(argc, argv);
    if (!strcmp(me, "umount") || !strcmp(me, "eject")) return umount(argc, argv);
    if (!strcmp(me, "fsck") || !strcmp(me, "e2fsck")) return fsck(argc, argv);
    if (!strcmp(me, "swap")) return swap(argc, argv);
    if (!strcmp(me, "drop_caches")) {
        char say[512];
        return as_root() ? 1 : told(order(say, sizeof(say), "drop_caches"), say);
    }
    g_disks = dp_scan(g_disk, DP_MAX_DISKS);
    if (!strcmp(me, "mkfs.fat") || !strcmp(me, "mkfs.vfat")) return mkfs(argc, argv, DP_FAT32);
    if (!strcmp(me, "mkfs.exfat")) return mkfs(argc, argv, DP_EXFAT);
    if (!strcmp(me, "diskmgr") || !strcmp(me, "diskpart")) return diskmgr(argc, argv);
    fputs("disktools: diskmgr, mkfs.fat, mkfs.exfat, mount, umount, eject, fsck, swap, drop_caches, devmgr\n", stderr);
    return 2;
}
