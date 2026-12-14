/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Device Manager's data in ring 3: drivers/devices.c's devices_scan() as
 * the kernel prints it in /proc/devscan, read back into device_t. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "types.h"
#include "kstring.h"
#include "devices.h"
#include "devmgr.h"

static uint32_t g_gen;

/* (the same names as drivers/devices.c: English, shown through _()) */
static const char* const CATS[DC_COUNT] = {
    "Computer", "Disk drives", "Display adapters", "DVD/CD-ROM drives", "Human Interface Devices",
    "IDE ATA/ATAPI controllers", "Keyboards", "Mice and other pointing devices", "Monitors",
    "Network adapters", "Other devices", "Ports (COM & LPT)", "Processors",
    "Sound, video and game controllers", "Storage controllers", "System devices",
    "Universal Serial Bus controllers", "Universal Serial Bus devices",
};
const char* device_category_name(int cat) { return cat >= 0 && cat < DC_COUNT ? CATS[cat] : ""; }
const char* device_status_text(const device_t* d) {
    if (d->status == DS_NODRIVER) return "No driver is installed for this device.";
    return "This device is working properly.";
}

static char* read_all(const char* path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 65536, n = 0;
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

/* the next tab-ended field of a line, copied (cut to cap) */
static char* field(char* s, char* out, int cap) {
    char* e = s;
    while (*e && *e != '\t' && *e != '\n') e++;
    int n = (int)(e - s);
    if (out) { if (n > cap - 1) n = cap - 1; memcpy(out, s, (size_t)n); out[n] = 0; }
    return *e == '\t' ? e + 1 : e;
}

/* the reads are cheap enough for once a second (a few hundred lines) */
static void read_gen(const char* t) {
    const char* g = strstr(t, "gen ");
    if (g == t) g_gen = (uint32_t)strtoul(g + 4, NULL, 16);
}

uint32_t devices_generation(void) {
    char* t = read_all("/proc/devgen");             /* (just the first line: cheap) */
    if (t) { read_gen(t); free(t); }
    return g_gen;
}

int devices_scan(device_t* out, int max) {
    char* t = read_all("/proc/devscan");
    if (!t) return 0;
    read_gen(t);
    int n = 0;
    for (char* l = t; *l && n < max; ) {
        char* end = strchr(l, '\n');
        if (end) *end = 0;
        if (!strncmp(l, "dev ", 4)) {
            device_t* d = &out[n];
            memset(d, 0, sizeof(*d));
            unsigned bus, dev, fn, sec;
            int used = 0;
            if (sscanf(l + 4, "%d %d %d %d %u %u %u %u %d%n", &d->cat, &d->status, &d->kind, &d->parent,
                       &bus, &dev, &fn, &sec, &d->slot, &used) == 9) {
                d->bus = (uint8_t)bus; d->dev = (uint8_t)dev; d->fn = (uint8_t)fn; d->secondary = (uint8_t)sec;
                char* s = l + 4 + used;
                if (*s == '\t') s++;
                s = field(s, d->name, sizeof(d->name));
                s = field(s, d->driver, sizeof(d->driver));
                s = field(s, d->maker, sizeof(d->maker));
                s = field(s, d->loc, sizeof(d->loc));
                s = field(s, d->hwid, sizeof(d->hwid));
                s = field(s, d->key, sizeof(d->key));
                while (*s && d->nres < DEV_RES) s = field(s, d->res[d->nres++], sizeof(d->res[0]));
                n++;
            }
        }
        if (!end) break;
        l = end + 1;
    }
    free(t);
    return n;
}
