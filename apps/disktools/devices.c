/* SPDX-License-Identifier: GPL-3.0-or-later */
/* devmgr: every device and its driver (/proc/devscan) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "types.h"
#include "devices.h"
#include "disktools.h"

static void line_of(const device_t* d, int idx, int indent) {
    printf("%*s%c %3d  %-44s %s", indent, "", d->status == DS_NODRIVER ? '!' : ' ', idx, d->name,
           d->driver[0] ? d->driver : d->status == DS_BUILTIN ? "(none needed)" : "(no driver)");
}

static void by_type(const device_t* d, int n, int problems_only) {
    int k = 0;
    for (int c = 0; c < DC_COUNT; c++) {
        int any = 0;
        for (int i = 0; i < n; i++) {
            int bad = d[i].status == DS_NODRIVER;
            if (d[i].cat != c || (problems_only && !bad)) continue;
            if (!any++) printf("%s%s%s\n", YELLOW, device_category_name(c), PLAIN);
            if (bad) fputs(RED, stdout);
            line_of(&d[i], i, 2);
            puts(bad ? PLAIN : "");
            k += bad;
        }
    }
    if (problems_only && !k) puts("Every device has a driver (or needs none).");
}

static void tree(const device_t* d, int n, int parent, int depth) {
    for (int i = 0; i < n; i++) {
        if (d[i].parent != parent || d[i].cat == DC_COMPUTER) continue;
        line_of(&d[i], i, 2 + depth * 2);
        puts("");
        if (depth < 8) tree(d, n, i, depth + 1);
    }
}

static void show(const device_t* d, int idx) {
    printf("%s%d: %s%s\n", YELLOW, idx, d->name, PLAIN);
    printf("  Device type:   %s\n", device_category_name(d->cat));
    if (d->maker[0]) printf("  Manufacturer:  %s\n", d->maker);
    if (d->loc[0]) printf("  Location:      %s\n", d->loc);
    printf("  Status:        %s\n", device_status_text(d));
    printf("  Driver:        %s\n", d->driver[0] ? d->driver : d->status == DS_BUILTIN ? "(none needed)" : "(none)");
    if (d->hwid[0]) printf("  Hardware ID:   %s\n", d->hwid);
    if (d->key[0]) printf("  Drive:         %s (lsblk, mount, eject)\n", d->key);
    for (int r = 0; r < d->nres; r++) printf("  %s\n", d->res[r]);
}

int devmgr(int argc, char** argv) {
    const char* sub = argc > 1 ? argv[1] : "";
    char say[1024];
    if (!strcmp(sub, "gui")) return window("devmgmt.msc");
    if (!strcmp(sub, "eject")) {
        if (argc != 3) { fprintf(stderr, "usage: devmgr eject DRIVE   (usb0, sd0... - lsblk)\n"); return 2; }
        if (order(say, sizeof(say), "unmount %s -1", argv[2])) return fail(say);
        printf("%s: safe to remove\n", argv[2]);
        return 0;
    }
    if (!strcmp(sub, "rescan")) { if (order(say, sizeof(say), "usb-rescan")) return fail(say); sub = ""; }
    device_t* d = malloc(sizeof(*d) * DEV_MAX);
    if (!d) return fail("out of memory");
    int n = devices_scan(d, DEV_MAX), idx = -1;
    if (!sub[0] || !strcmp(sub, "-t")) by_type(d, n, 0);
    else if (!strcmp(sub, "-c")) { if (n) puts(d[0].name); tree(d, n, -1, 0); }
    else if (!strcmp(sub, "problems")) by_type(d, n, 1);
    else if (!strcmp(sub, "show") && argc > 2) {
        char* e;
        long v = strtol(argv[2], &e, 10);
        if (e != argv[2] && !*e) idx = v >= 0 && v < n ? (int)v : -1;
        else for (int i = 0; i < n && idx < 0; i++) if (strcasestr(d[i].name, argv[2]) || !strcasecmp(d[i].driver, argv[2])) idx = i;
        if (idx < 0) return fail("no such device (devmgr lists them with their numbers)");
        show(&d[idx], idx);
    } else { fprintf(stderr, "usage: devmgr [-c | show N|NAME | problems | rescan | eject DRIVE | gui]\n"); return 2; }
    return 0;
}
