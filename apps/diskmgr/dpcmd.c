/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Disk Management's disks in ring 3: fs/diskpart.c's calls for
 * diskmgr.c and apps/disktools - the list from /proc/diskscan, each change
 * an order to /proc/diskctl (kernel/diskctl.h): the kernel asks this app's
 * user for an administrator's rights, and says why it failed. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "i18n.h"
#include "types.h"
#include "kstring.h"
#include "diskpart.h"

/* a unit in the desktop's language (diskmgr.c); the command has it in English */
__attribute__((weak)) const char* dp_unit(const char* u) { return u; }

void dp_size_text(uint64_t b, char* out, int cap) {     /* (as fs/diskpart.c's) */
    if (b >= ((uint64_t)1 << 40)) ksnprintf(out, (size_t)cap, "%u.%u %s", (uint32_t)(b >> 40), (uint32_t)(((b >> 30) & 1023) * 10 / 1024), dp_unit("TB"));
    else if (b >= ((uint64_t)1 << 30)) ksnprintf(out, (size_t)cap, "%u.%u %s", (uint32_t)(b >> 30), (uint32_t)(((b >> 20) & 1023) * 10 / 1024), dp_unit("GB"));
    else if (b >= ((uint64_t)1 << 20)) ksnprintf(out, (size_t)cap, "%u %s", (uint32_t)(b >> 20), dp_unit("MB"));
    else ksnprintf(out, (size_t)cap, "%u %s", (uint32_t)(b >> 10), dp_unit("KB"));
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
            unsigned long long sec;
            if (sscanf(l + 5, "%llu %d %d %d %d %d%n", &sec, &d->system, &d->cdrom, &d->removable, &d->writable, &d->scheme, &used) == 6) {
                d->sectors = sec;
                char* s = l + 5 + used;
                if (*s == '\t') s++;
                s = field(s, d->name, sizeof(d->name));
                s = field(s, d->model, sizeof(d->model));
                field(s, d->kind, sizeof(d->kind));
                n++;
            } else d = NULL;
        } else if (!strncmp(l, "gap ", 4) && d && d->ngaps < DP_MAX_GAPS) {
            unsigned long long b, s;
            if (sscanf(l + 4, "%llu %llu", &b, &s) == 2) { d->gap_base[d->ngaps] = b; d->gap_sectors[d->ngaps] = s; d->ngaps++; }
        } else if (!strncmp(l, "part ", 5) && d && d->nparts < DP_MAX_PARTS) {
            dp_part_t* p = &d->parts[d->nparts];
            memset(p, 0, sizeof(*p));
            unsigned long long b, s, tot, fr;
            if (sscanf(l + 5, "%d %llu %llu %d %d %llu %llu%n", &p->number, &b, &s, &p->mnt, &p->system, &tot, &fr, &used) == 7) {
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

/* an order to /proc/diskctl (kernel/diskctl.h): 0, or -1. What it said, or
 * why not, in out */
int dp_order(char* out, int cap, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
int dp_order(char* out, int cap, const char* fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    out[0] = 0;
    int fd = n < (int)sizeof(line) ? open("/proc/diskctl", O_WRONLY) : -1;
    int ok = fd >= 0 && write(fd, line, (size_t)n) == n, e = errno;
    if (fd >= 0) close(fd);
    if (!ok && (fd < 0 || e == EPERM || e == EINVAL)) {
        kstrlcpy(out, e == EPERM ? _("an administrator's rights are needed") : _("that cannot be done"), (size_t)cap);
        return -1;
    }
    char* t = read_all("/proc/diskctl");
    char* s = t ? strchr(t, '\n') : NULL;
    if (s && atoi(t) == (int)getpid()) kstrlcpy(out, s + 1, (size_t)cap);
    free(t);
    if (!ok) {
        size_t k = strlen(out);
        if (k && out[k - 1] == '\n') out[k - 1] = 0;
        if (!k) kstrlcpy(out, _("it did not work"), (size_t)cap);
    }
    return ok ? 0 : -1;
}

/* what an order's caller gets: why it failed, and the disk read again */
static int done(dp_disk_t* d, int r, const char* said, char* err, int ecap) {
    if (err && ecap > 0) kstrlcpy(err, r ? said : "", (size_t)ecap);
    dp_rescan(d);
    return r;
}
#define ORDER(...) char o[1024]; int r = dp_order(o, sizeof(o), __VA_ARGS__); return done(d, r, o, err, ecap)
static const char* fs_word(int fs) { return fs == DP_EXFAT ? "exfat" : "fat32"; }

int dp_init(dp_disk_t* d, int scheme, char* err, int ecap) { ORDER("init %s %s", d->name, scheme == DP_GPT ? "gpt" : "mbr"); }

int dp_create(dp_disk_t* d, int gap, lba_t sectors, int fs, const char* label, int* number, char* err, int ecap) {
    char o[1024];
    int r = dp_order(o, sizeof(o), "create %s %d %llu %s %s", d->name, gap, (unsigned long long)sectors, fs_word(fs), label ? label : "");
    if (!r && number) {                              /* "created usb0p2" */
        const char* p = strrchr(o, 'p');
        *number = p ? atoi(p + 1) : 0;
    }
    return done(d, r, o, err, ecap);
}

int dp_format(dp_disk_t* d, int number, int fs, const char* label, char* err, int ecap) {
    ORDER("format %s %d %s %s", d->name, number, fs_word(fs), label ? label : "");
}
int dp_delete(dp_disk_t* d, int number, char* err, int ecap) { ORDER("delete %s %d", d->name, number); }
int dp_mount(dp_disk_t* d, int number, char* err, int ecap) { ORDER("mount %s %d", d->name, number); }
int dp_unmount(dp_disk_t* d, int number, char* err, int ecap) { ORDER("unmount %s %d", d->name, number); }

/* the disks or the USB devices changed (/proc/devgen: drivers/devices.c) */
uint32_t dp_generation(void) {
    char* t = read_all("/proc/devgen");
    uint32_t g = t && !strncmp(t, "gen ", 4) ? (uint32_t)strtoul(t + 4, NULL, 16) : 0;
    free(t);
    return g;
}
