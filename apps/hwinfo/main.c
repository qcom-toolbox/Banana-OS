/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lsusb, lsblk, sensors, boottime, sysinfo and proc_info, ram_info, gpu_info,
 * hw_info: what /proc/usb, block, sensors, boottime and sysinfo hold;
 * lsgpu, lsaudio, lscam, lsinput, disks, sched, build (kernel/hwproc.c, usb/usbcore.c), laid out for reading. */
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

/* ── /proc/sysinfo: "key: value" lines ── */
static char info[8192];

static void info_load(void) {
    FILE* f = fopen("/proc/sysinfo", "r");
    if (!f) { perror("/proc/sysinfo"); exit(1); }
    info[fread(info, 1, sizeof(info) - 1, f)] = 0;
    fclose(f);
}

static int sysinfo(void) {
    info_load();
    char* e = strstr(info, "\n\n");         /* (the rest: the commands' below) */
    if (e) e[1] = 0;
    fputs(info, stdout);
    return 0;
}

/* a key's value ("" if missing) */
static const char* val(const char* key) {
    static char out[8][256];
    static int at;
    char *o = out[at++ % 8], k[40];
    snprintf(k, sizeof(k), "\n%s: ", key);
    const char* p = strstr(info, k);
    *o = 0;
    if (p) { p += strlen(k); snprintf(o, 256, "%.*s", (int)strcspn(p, "\n"), p); }
    return o;
}
static unsigned num(const char* key) { return (unsigned)strtoul(val(key), NULL, 10); }

static void label(const char* s) { printf(isatty(1) ? "\033[1;36m%s: \033[0m" : "%s: ", s); }
static void line(const char* name, const char* v) { label(name); puts(v); }

/* is `flag` among the options (all of them, when there is none)? */
static int want(int n, char** o, const char* flag) {
    for (int i = 0; i < n; i++) if (!strcmp(o[i], flag)) return 1;
    return !n;
}

static void proc_info(int n, char** o) {
    if (want(n, o, "-n")) { const char* c = val("cpu"); line("CPU name", strcmp(c, "unknown") ? c : "Unknown"); }
    if (want(n, o, "-v")) line("Vendor", val("cpu_vendor"));
    if (want(n, o, "-c")) line("Cores", val("cpu_cores"));
    if (want(n, o, "-t")) line("Threads", val("cpu_threads"));
    if (want(n, o, "-f")) line("Family", val("cpu_family"));
    if (want(n, o, "-m")) line("Model", val("cpu_model"));
    if (want(n, o, "-s")) line("Stepping", val("cpu_stepping"));
    if (want(n, o, "-ht")) line("Hyper-Threading", val("cpu_ht"));
}

static void ram_info(int n, char** o) {
    unsigned total = num("memory_total_kb"), used = num("memory_used_kb"), left = num("memory_free_kb");
    if (want(n, o, "-t")) { label("Total RAM"); printf("%u MB\n", total / 1024 + 1); }
    if (want(n, o, "-u")) { label("Used (kernel + heap)"); printf("%u MB\n", used / 1024 + 1); }
    if (want(n, o, "-h")) {
        label("Kernel heap");
        printf("%u KiB used of %u KiB (files: %u KiB, largest free block %u KiB)\n", num("heap_used_kb"), num("heap_total_kb"),
               num("heap_files_kb"), num("heap_largest_kb"));
    }
    if (want(n, o, "-f")) { label("Estimated free"); printf("%u MB\n", left / 1024 + 1); }
    if (want(n, o, "-p")) { label("Used percent"); printf("%u%%\n", total ? (unsigned)(used * 100ull / total) : 0); }
    if (want(n, o, "-m")) { label("Raw totals"); printf("total=%uKiB used=%uKiB free=%uKiB\n", total, used, left); }
}

static void gpu_info(int n, char** o) {
    if (!*val("resolution")) { puts("No framebuffer GPU info available."); return; }
    if (want(n, o, "-n")) {
        label("GPU");
        if (*val("gpu_driver")) printf("%s (driver %s)\n", val("gpu"), val("gpu_driver"));
        else puts("Generic VBE/Multiboot framebuffer (no driver)");
    }
    if (want(n, o, "-r")) line("Resolution", val("resolution"));
    if (want(n, o, "-b")) line("BPP", val("fb_bpp"));
    if (want(n, o, "-p")) { label("Pitch"); printf("%s bytes/row\n", val("fb_pitch")); }
    if (want(n, o, "-m")) line("Framebuffer addr", val("fb_addr"));
}

static void hw_info(int n, char** o) {
    if (want(n, o, "-c")) proc_info(4, (char*[]){ "-n", "-v", "-c", "-t" });
    if (want(n, o, "-m")) ram_info(4, (char*[]){ "-t", "-u", "-f", "-p" });
    if (want(n, o, "-g")) gpu_info(3, (char*[]){ "-n", "-r", "-b" });
    if (want(n, o, "-u")) line("USB", val("usb"));
    if (want(n, o, "-k")) line("Keyboard layout", val("keyboard"));
    if (want(n, o, "-r")) { if (*val("rtc")) line("RTC", val("rtc")); else puts("RTC: unavailable"); }
}

/* the ones with options: which each knows */
static const struct { const char *name, *opts; void (*run)(int, char**); } INFO[] = {
    { "proc_info", " -c -t -n -v -f -m -s -ht ", proc_info }, { "ram_info", " -t -u -h -f -p -m ", ram_info },
    { "gpu_info", " -n -r -b -p -m ", gpu_info }, { "hw_info", " -c -m -g -u -k -r ", hw_info },
};

/* ── the files that are shown as they are ── */
static int show(const char* path, int title) {
    char b[512];
    FILE* f = fopen(path, "r");
    if (!f) { perror(path); return 1; }
    for (int i = 1; fgets(b, sizeof(b), f); i++) {
        if (i != title || !isatty(1)) { fputs(b, stdout); continue; }
        b[strcspn(b, "\n")] = 0;
        printf("\033[30;102m%s\033[0m\n", b);
    }
    fclose(f);
    return 0;
}

static int lsgpu(void) { return show("/proc/graphics", 0); }
static int lsaudio(void) { return show("/proc/sound", 0); }
static int lscam(void) { return show("/proc/camera", 0); }
static int lsinput(void) { return show("/proc/pointers", 0); }
static int disks(void) { return show("/proc/disks", 0); }

static int sched(void) {
    if (show("/proc/schedstat", 2)) return 1;
    puts("GAVE UP: it slept / waited / yielded;  PREEMPT: its slice ended or a woken task took over;\n"
         "WAIT: from ready to running;  LONGEST: its longest run without letting other tasks in.");
    return 0;
}

static int build(void) { info_load(); puts(val("build")); return 0; }

int main(int argc, char** argv) {
    static const struct { const char* name; int (*run)(void); } CMDS[] = {
        { "lsusb", lsusb }, { "lsblk", lsblk }, { "sensors", sensors }, { "boottime", boottime },
        { "sysinfo", sysinfo },
        { "lsgpu", lsgpu }, { "lsaudio", lsaudio }, { "lscam", lscam }, { "lsinput", lsinput }, { "disks", disks }, { "sched", sched },
        { "build", build },
    };
    const char* me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
    for (unsigned i = 0; i < sizeof(INFO) / sizeof(INFO[0]); i++) {
        if (strcmp(me, INFO[i].name)) continue;
        for (int k = 1; k < argc; k++) {
            char o[16];
            snprintf(o, sizeof(o), " %s ", argv[k]);
            if (argv[k][0] != '-' || !strstr(INFO[i].opts, o)) { fprintf(stderr, "usage: %s [%.*s]\n", me, (int)strlen(INFO[i].opts) - 2, INFO[i].opts + 1); return 2; }
        }
        info_load();
        INFO[i].run(argc - 1, argv + 1);
        return 0;
    }
    for (unsigned i = 0; i < sizeof(CMDS) / sizeof(CMDS[0]); i++) {
        if (strcmp(me, CMDS[i].name)) continue;
        if (argc == 1) return CMDS[i].run();
        fprintf(stderr, "usage: %s\n", me);
        return 2;
    }
    fprintf(stderr, "hwinfo: lsusb, lsblk, sensors, boottime, sysinfo, proc_info, ram_info, gpu_info, hw_info, lsgpu, lsaudio, lscam, lsinput, disks, sched, build\n");
    return 2;
}
