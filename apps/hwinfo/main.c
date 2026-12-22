/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lsusb, lsblk, sensors, boottime: what /proc/usb, block, sensors and
 * boottime hold (kernel/hwproc.c, usb/usbcore.c), laid out for reading. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROWS 400
#define FIELDS 8
static char* row[ROWS][FIELDS];         /* (a missing field: "") */

static int load(const char* path) {
    static char b[65536];
    FILE* f = fopen(path, "r");
    if (!f) { perror(path); exit(1); }
    b[fread(b, 1, sizeof(b) - 1, f)] = 0;
    fclose(f);
    int n = 0;
    for (char *l = b, *next; *l && n < ROWS; l = next) {
        char* e = strchr(l, '\n');
        next = e ? e + 1 : l + strlen(l);
        if (e) *e = 0;
        for (int k = 0; k < FIELDS; k++) {
            row[n][k] = l;
            char* t = k < FIELDS - 1 ? strchr(l, '\t') : NULL;
            if (t) { *t = 0; l = t + 1; } else l += strlen(l);
        }
        n++;
    }
    return n;
}

static int lsusb(void) {
    int n = load("/proc/usb"), devs = 1;
    if (!n) puts("no USB host controller in use (xHCI, EHCI, UHCI and OHCI are supported)");
    for (int i = 0; i < n; i++) {
        char** r = row[i];
        if (!strcmp(r[0], "bus")) {
            if (!devs) puts("  (no devices)");
            printf("Bus %03d: %s\n", atoi(r[1]), r[2]);
            devs = 0;
        } else if (!strcmp(r[0], "dev")) {
            printf("  Port %s: ID %s:%s %s %s  [%s%s%s]\n", r[1], r[2], r[3], r[4], *r[5] ? r[5] : "(unnamed)", r[6],
                   *r[7] ? ", driver: " : ", no driver", r[7]);
            devs++;
        } else puts(r[1]);
    }
    if (!devs) puts("  (no devices)");
    return 0;
}

static void size_text(unsigned long long v, char* out, size_t cap) {
    int u = 0;
    unsigned long long frac = 0;
    while (v >= 1024 && u < 5) { frac = v % 1024 * 10 / 1024; v /= 1024; u++; }
    if (u && v < 10) snprintf(out, cap, "%llu.%llu%c", v, frac, "BKMGTP"[u]);
    else snprintf(out, cap, "%llu%c", v, "BKMGTP"[u]);
}

static int lsblk(void) {
    int n = load("/proc/block"), tty = isatty(1);
    printf("%sNAME          SIZE  TYPE  FSTYPE MOUNTPOINT       MODEL / PARTITION TYPE%s\n", tty ? "\033[1;33m" : "", tty ? "\033[0m" : "");
    for (int i = 0; i < n; i++) {
        char** r = row[i];
        char sz[24], nm[40];
        int part = !strcmp(r[2], "part"), more = i + 1 < n && !strcmp(row[i + 1][2], "part");
        unsigned long long v = strtoull(r[1], NULL, 10);
        if (v) size_text(v, sz, sizeof(sz)); else strcpy(sz, "-");
        snprintf(nm, sizeof(nm), "%s%s", !part ? "" : more ? "|-" : "`-", r[0]);
        printf("%-10s %7s  %-4s  %-6s %-16s %s\n", nm, sz, r[2], r[3], r[4], r[5]);
    }
    return 0;
}

static int sensors(void) {
    int n = load("/proc/sensors"), smc = 0;
    if (!n) puts("No temperature sensor this kernel can read (a virtual machine, or an unsupported processor).");
    for (int i = 0; i < n; i++) {
        char** r = row[i];
        if (strcmp(r[0], "cpu") && !smc++) puts("Apple SMC:");
        if (!strcmp(r[0], "smc")) printf("  %-16s %s C  (%s)\n", r[1], r[2], r[3]);
        else if (!strcmp(r[0], "fan")) printf("  fan %s           %s RPM\n", r[1], r[2]);
        else {
            printf("CPU temperature:  %s C", r[1]);
            if (atoi(r[2])) printf("  (throttles at %s C)", r[2]);
            printf("\nSensor:           %s\n", r[3]);
        }
    }
    return 0;
}

static unsigned ms(const char* ns) { return (unsigned)(strtoull(ns, NULL, 10) / 1000000u); }

static int boottime(void) {
    int n = load("/proc/boottime"), first = 0, tty = isatty(1);
    unsigned long long longest[3] = { 0, 0, 0 };
#define AT(i) strtoull(row[i][1], NULL, 10)
    while (first < n && strcmp(row[first][0], "step")) {
        char** r = row[first++];
        if (!strcmp(r[0], "before")) printf("before the kernel (firmware, boot menu, loading it): about %u ms\n", ms(r[1]));
        else printf("  firmware %u ms, boot menu %u ms, loading the kernel %u ms, the loader's other work %u ms\n", ms(r[1]), ms(r[2]), ms(r[3]), ms(r[4]));
    }
    if (first == n) { puts("boottime: no boot steps recorded"); return 1; }
    for (int i = first; i + 1 < n; i++) {               /* the three longest steps */
        unsigned long long d = AT(i + 1) - AT(i);
        for (int k = 0; k < 3; k++) if (d > longest[k]) {
            for (int j = 2; j > k; j--) longest[j] = longest[j - 1];
            longest[k] = d;
            break;
        }
    }
    puts("    at ms   took ms  step");
    for (int i = first; i < n; i++) {
        if (i + 1 == n) { printf("  %7u         -  %s\n", ms(row[i][1]), row[i][2]); break; }
        unsigned long long d = AT(i + 1) - AT(i);
        int slow = tty && d >= longest[2] && d >= 50000000u;    /* (one of the 3 longest, 50 ms or more) */
        printf("%s  %7u   %7u  %s%s\n", slow ? "\033[1;33m" : "", ms(row[i][1]), (unsigned)(d / 1000000u), row[i][2], slow ? "\033[0m" : "");
    }
    printf("the kernel to the last step: %u ms%s\n", ms(row[n - 1][1]), first ? "" : " (the time before the kernel is not known here)");
    return 0;
}

int main(int argc, char** argv) {
    static const struct { const char* name; int (*run)(void); } CMDS[] = {
        { "lsusb", lsusb }, { "lsblk", lsblk }, { "sensors", sensors }, { "boottime", boottime },
    };
    const char* me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    for (unsigned i = 0; i < sizeof(CMDS) / sizeof(CMDS[0]); i++) {
        if (strcmp(me, CMDS[i].name)) continue;
        if (argc == 1) return CMDS[i].run();
        if (!strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
        fprintf(stderr, "usage: %s\n", me);
        return 2;
    }
    fprintf(stderr, "hwinfo: lsusb, lsblk, sensors, boottime\n");
    return 2;
}
