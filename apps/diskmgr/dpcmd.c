/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Disk Management's disks in ring 3: kernel/diskpart.c's calls for
 * diskmgr.c - the list from /proc/diskscan, each change the `diskmgr`
 * command (shell/diskcmd.c) run as this app's user: the kernel asks for an
 * administrator's rights (kernel/elevate.c) and says why it failed. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "types.h"
#include "kstring.h"
#include "diskpart.h"
#include "kport.h"

void dp_size_text(uint64_t b, char* out, int cap) {     /* (as kernel/diskpart.c's) */
    if (b >= ((uint64_t)1 << 40)) ksnprintf(out, (size_t)cap, "%u.%u TB", (uint32_t)(b >> 40), (uint32_t)(((b >> 30) & 1023) * 10 / 1024));
    else if (b >= ((uint64_t)1 << 30)) ksnprintf(out, (size_t)cap, "%u.%u GB", (uint32_t)(b >> 30), (uint32_t)(((b >> 20) & 1023) * 10 / 1024));
    else if (b >= ((uint64_t)1 << 20)) ksnprintf(out, (size_t)cap, "%u MB", (uint32_t)(b >> 20));
    else ksnprintf(out, (size_t)cap, "%u KB", (uint32_t)(b >> 10));
}

static char* read_all(const char* path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 32768, n = 0;
    char* b = malloc(cap);
    while (b) {
        if (n + 4096 > cap) { char* nb = realloc(b, cap *= 2); if (!nb) { free(b); b = NULL; break; } b = nb; }
        ssize_t r = read(fd, b + n, cap - n - 1);
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fd);
    if (b) b[n] = 0;
    return b;
}

static char* field(char* s, char* out, int cap) {
    char* e = s;
    while (*e && *e != '\t' && *e != '\n') e++;
    int n = (int)(e - s);
    if (n > cap - 1) n = cap - 1;
    memcpy(out, s, (size_t)n);
    out[n] = 0;
    return *e == '\t' ? e + 1 : e;
}

int dp_scan(dp_disk_t* out, int max) {
    char* t = read_all("/proc/diskscan");
    if (!t) return 0;
    int n = 0;
    dp_disk_t* d = NULL;
    for (char* l = t; *l; ) {
        char* end = strchr(l, '\n');
        if (end) *end = 0;
        int used = 0;
        if (!strncmp(l, "disk ", 5) && n < max) {
            d = &out[n];
            memset(d, 0, sizeof(*d));
            unsigned sec;
            if (sscanf(l + 5, "%u %d %d %d %d %d%n", &sec, &d->system, &d->cdrom, &d->removable, &d->writable, &d->scheme, &used) == 6) {
                d->sectors = sec;
                char* s = l + 5 + used;
                if (*s == '\t') s++;
                s = field(s, d->name, sizeof(d->name));
                s = field(s, d->model, sizeof(d->model));
                field(s, d->kind, sizeof(d->kind));
                n++;
            } else d = NULL;
        } else if (!strncmp(l, "gap ", 4) && d && d->ngaps < DP_MAX_GAPS) {
            unsigned b, s;
            if (sscanf(l + 4, "%u %u", &b, &s) == 2) { d->gap_base[d->ngaps] = b; d->gap_sectors[d->ngaps] = s; d->ngaps++; }
        } else if (!strncmp(l, "part ", 5) && d && d->nparts < DP_MAX_PARTS) {
            dp_part_t* p = &d->parts[d->nparts];
            memset(p, 0, sizeof(*p));
            unsigned b, s;
            unsigned long long tot, fr;
            if (sscanf(l + 5, "%d %u %u %d %d %llu %llu%n", &p->number, &b, &s, &p->mnt, &p->system, &tot, &fr, &used) == 7) {
                p->base = b; p->sectors = s; p->total = tot; p->free_bytes = fr;
                char* q = l + 5 + used;
                if (*q == '\t') q++;
                q = field(q, p->type, sizeof(p->type));
                q = field(q, p->fs, sizeof(p->fs));
                q = field(q, p->label, sizeof(p->label));
                field(q, p->where, sizeof(p->where));
                d->nparts++;
            }
        }
        if (!end) break;
        l = end + 1;
    }
    free(t);
    return n;
}

/* the disk again, after a change (the kernel's dp_* left it up to date too) */
int dp_rescan(dp_disk_t* d) {
    dp_disk_t* all = malloc(sizeof(dp_disk_t) * DP_MAX_DISKS);
    if (!all) return -1;
    int n = dp_scan(all, DP_MAX_DISKS), r = -1;
    for (int i = 0; i < n; i++) if (!strcmp(all[i].name, d->name)) { *d = all[i]; r = 0; }
    free(all);
    return r;
}

/* runs a `diskmgr ...` line; 0, or -1 with why in err (its words, or the
 * kernel's "an administrator's rights are needed...") */
static int run(char* out, int ocap, char* err, int ecap, const char* fmt, ...) __attribute__((format(printf, 5, 6)));
static int run(char* out, int ocap, char* err, int ecap, const char* fmt, ...) {
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    int st = kport_cmd_out(out, ocap, "%s", line);
    /* its first line that says what went wrong */
    const char* bad = strstr(out, "diskmgr: ");
    if (!bad) bad = strstr(out, "rights are needed");
    if (!bad && st == 0) { if (err && ecap) err[0] = 0; return 0; }
    if (!bad) bad = out[0] ? out : "it did not work";
    if (!strncmp(bad, "diskmgr: ", 9)) bad += 9;
    else if (strstr(out, "rights are needed")) bad = out;        /* (the whole line: "diskmgr: an administrator's...") */
    if (err && ecap) {
        kstrlcpy(err, bad, (size_t)ecap);
        char* nl = strchr(err, '\n');
        if (nl) *nl = 0;
    }
    return -1;
}

static void part_arg(const dp_disk_t* d, int number, char* out, int cap) {
    if (number > 0) ksnprintf(out, (size_t)cap, "%sp%d", d->name, number);
    else kstrlcpy(out, d->name, (size_t)cap);
}
static const char* fs_word(int fs) { return fs == DP_EXFAT ? "exfat" : "fat32"; }

int dp_init(dp_disk_t* d, int scheme, char* err, int ecap) {
    char o[2048];
    int r = run(o, sizeof(o), err, ecap, "diskmgr init %s %s -y", d->name, scheme == DP_GPT ? "gpt" : "mbr");
    dp_rescan(d);
    return r;
}

int dp_create(dp_disk_t* d, int gap, uint32_t sectors, int fs, const char* label, int* number, char* err, int ecap) {
    char o[2048], size[24];
    if (sectors) ksnprintf(size, sizeof(size), "%uM", sectors / 2048u); else kstrlcpy(size, "all", sizeof(size));
    int r = label && label[0] ? run(o, sizeof(o), err, ecap, "diskmgr create %s %s %s free%d \"%s\" -y", d->name, size, fs_word(fs), gap + 1, label)
                              : run(o, sizeof(o), err, ecap, "diskmgr create %s %s %s free%d -y", d->name, size, fs_word(fs), gap + 1);
    if (!r && number) {                              /* "created usb0p2" */
        const char* c = strstr(o, "created ");
        const char* p = c ? strrchr(c, 'p') : NULL;
        *number = p ? atoi(p + 1) : 0;
    }
    dp_rescan(d);
    return r;
}

int dp_format(dp_disk_t* d, int number, int fs, const char* label, char* err, int ecap) {
    char o[2048], pa[24];
    part_arg(d, number, pa, sizeof(pa));
    int r = label && label[0] ? run(o, sizeof(o), err, ecap, "diskmgr format %s %s \"%s\" -y", pa, fs_word(fs), label)
                              : run(o, sizeof(o), err, ecap, "diskmgr format %s %s -y", pa, fs_word(fs));
    dp_rescan(d);
    return r;
}

int dp_delete(dp_disk_t* d, int number, char* err, int ecap) {
    char o[2048], pa[24];
    part_arg(d, number, pa, sizeof(pa));
    int r = run(o, sizeof(o), err, ecap, "diskmgr delete %s -y", pa);
    dp_rescan(d);
    return r;
}

int dp_mount(dp_disk_t* d, int number, char* err, int ecap) {
    char o[2048], pa[24];
    part_arg(d, number, pa, sizeof(pa));
    int r = run(o, sizeof(o), err, ecap, "diskmgr mount %s", pa);
    dp_rescan(d);
    return r;
}

int dp_unmount(dp_disk_t* d, int number, char* err, int ecap) {
    char o[2048], pa[24];
    part_arg(d, number, pa, sizeof(pa));
    int r = run(o, sizeof(o), err, ecap, "diskmgr unmount %s", pa);
    dp_rescan(d);
    return r;
}

/* the disks or the USB devices changed (/proc/devgen: kernel/devices.c) */
uint32_t dp_generation(void) {
    char* t = read_all("/proc/devgen");
    uint32_t g = t && !strncmp(t, "gen ", 4) ? (uint32_t)strtoul(t + 4, NULL, 16) : 0;
    free(t);
    return g;
}
