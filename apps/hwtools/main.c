/* SPDX-License-Identifier: GPL-3.0-or-later */
/* laptop, usbc, gamepad, irqaffinity, drivers, driver, gpu, gpu3d, gpubench,
 * usb, usbctl, vmtools, latency and prof: what /proc/hw/ says of the
 * hardware, and orders to /proc/hw/ctl (kernel/hwctl.h). Run by another
 * user, one that changes the hardware goes through doas. */
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CTL "/proc/hw/ctl"

static const char* me;
static int g_argc;
static char** g_argv;
static char g_text[70000];

static int fail(const char* msg) { fflush(stdout); fprintf(stderr, "%s: %s\n", me, msg); return 1; }
static int usage(const char* s) { fprintf(stderr, "usage: %s\n", s); return 2; }
static int on_off(const char* s) { return !strcmp(s, "on") || !strcmp(s, "off"); }

static int load(const char* path) {
    size_t n = 0;
    ssize_t r = -1;
    int fd = open(path, O_RDONLY);
    while (fd >= 0 && n < sizeof(g_text) - 1 && (r = read(fd, g_text + n, sizeof(g_text) - 1 - n)) > 0) n += (size_t)r;
    g_text[n] = 0;
    if (r < 0) { fprintf(stderr, "%s: %s: %s\n", me, path, strerror(errno)); if (fd >= 0) close(fd); return -1; }
    close(fd);
    return 0;
}

/* what /proc/hw/<name> says, "prefix: " before its first line */
static int show(const char* name, const char* prefix) {
    char p[40];
    snprintf(p, sizeof(p), "/proc/hw/%s", name);
    if (load(p)) return 1;
    if (prefix) printf("%s: ", prefix);
    fputs(g_text, stdout);
    return 0;
}

/* the whole command again, by doas: it comes back only when that failed */
static int as_root(void) {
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

/* the order given: 0 done, else errno; what it said is in g_text */
static int give(const char* fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    g_text[0] = 0;
    if (n < 0 || n >= (int)sizeof(b)) return E2BIG;
    int fd = open(CTL, O_WRONLY);
    if (fd < 0) return errno;
    int e = write(fd, b, (size_t)n) == n ? 0 : errno;
    close(fd);
    if (e == EACCES && geteuid() != 0) exit(as_root());
    if (load(CTL)) return e ? e : EIO;
    return e;
}

/* why it was refused: its own words, or the error's */
static int refused(int e) {
    g_text[strcspn(g_text, "\n")] = 0;
    return fail(g_text[0] ? g_text : strerror(e));
}

/* ── laptop, usbc, gamepad, usb ── */

static int usbc(int argc, char** argv) {
    const char* u = "usbc [role PORT source|sink]";
    if (argc == 1) return show("usbc", NULL);
    if (argc != 4 || strcmp(argv[1], "role") || (strcmp(argv[3], "source") && strcmp(argv[3], "sink"))) return usage(u);
    int e = give("usbc-role %s %s", argv[2], argv[3]);
    if (e == EINVAL) return usage(u);
    if (e == EAGAIN) return fail("no ready port or a request is already pending");
    if (e) return refused(e);
    puts("usbc: power-role request queued; firmware may reject it. Run usbc to check.");
    return 0;
}

static int usb(int argc, char** argv) {
    if (argc != 2 || strcmp(argv[1], "rescan")) return usage("usb rescan     (lsusb lists devices)");
    int fd = open("/proc/diskctl", O_WRONLY);
    if (fd < 0 || write(fd, "usb-rescan", 10) != 10) return fail(strerror(errno));
    close(fd);
    puts("usb: looked again (lsusb lists the devices)");
    return 0;
}

/* ── irqaffinity, drivers ── */

static int irqaffinity(int argc, char** argv) {
    const char* u = "irqaffinity [IRQ|all CPU]";
    if (argc == 3 && !strcmp(argv[1], "bh") && on_off(argv[2])) {
        int e = give("irq-bh %s", argv[2]);
        if (e) return refused(e);
        puts(argv[2][1] == 'n' ? "irqaffinity: bottom halves on the interrupt's core (network receive)"
                               : "irqaffinity: bottom halves off - their tasks on core 0 do the work");
        return 0;
    }
    if (argc != 1 && argc != 3) return usage(u);
    if (argc == 3) {
        int e = give("irq %s %s", argv[1], argv[2]);
        if (e == EINVAL && !g_text[0]) return usage(u);
        if (e) return refused(e);
    }
    if (load("/proc/hw/irqs")) return 1;
    printf("%s%s", strncmp(g_text, "irq ", 4) ? "irqaffinity: " : "", g_text);
    return 0;
}

static int driver(int argc, char** argv) {
    char p[4096];
    if (argc != 3 || strcmp(argv[1], "load")) return usage("driver load FILE     (drivers lists them)");
    if (!realpath(argv[2], p)) return fail(strerror(errno));
    if (strchr(p, ' ')) return fail("a path without spaces, please");
    int e = give("driver-load %s", p);
    if (e) return refused(e);
    puts("driver: loaded (see: drivers)");
    return 0;
}

/* ── graphics ── */

static int gpu3d(int argc, char** argv) {
    const char* w = argc > 1 ? argv[1] : "status";
    if (argc > 2 || (strcmp(w, "status") && strcmp(w, "test") && !on_off(w)))
        return usage("gpu3d [status | on | off | test]   (Intel graphics, 1st - 10th generation Core)");
    if (!strcmp(w, "test")) {
        puts("gpu3d: testing the render engine (if the screen freezes, the GPU hung: dmesg has the last test)");
        fflush(stdout);
        int e = give("gpu3d test");
        if (e) return refused(e);
        fputs(g_text, stdout);
        return strstr(g_text, "  FAIL  ") != NULL;
    }
    if (on_off(w)) {
        int e = give("gpu3d %s", w);
        if (e) return refused(e);
        puts(w[1] == 'n' ? "gpu3d: on - new OpenGL apps may use the GPU (Intel, or a Radeon HD 5450 - 7450); glinfo reports the actual renderer"
                         : "gpu3d: off - OpenGL apps started from now on draw on the processor");
        return 0;
    }
    if (load("/proc/hw/gpu3d")) return 1;
    char* l = strchr(g_text, '\n');
    printf("gpu3d: %.*s\n", (int)(l ? l - g_text : (long)strlen(g_text)), g_text);
    if (l && l[1]) printf("gpu3d: %s", l + 1);
    return 0;
}

static int gpu(int argc, char** argv) {
    const char *a = argc > 1 ? argv[1] : "", *b = argc > 2 ? argv[2] : "";
    if (!strcmp(a, "load") && argc == 2) {            /* (busy since the last look: two, a second apart) */
        int pct = -1;
        unsigned mb = 0;
        if (load("/proc/hw/gpuload")) return 1;
        if (atoi(g_text) < 0) return fail("load: not measured with this driver (the Radeon HD 5000-7000 3D driver measures it)");
        sleep(1);
        if (load("/proc/hw/gpuload") || sscanf(g_text, "%d %u", &pct, &mb) != 2) return 1;
        printf("gpu load: 3D engine %d%% busy over the last second, %u MB of video memory used by apps\n", pct, mb);
        return 0;
    }
    if (!strcmp(a, "experimental") && argc == 2) return show("gpu", "gpu");
    if (!strcmp(a, "experimental") && argc == 3 && on_off(b)) {
        int e = give("gpu experimental %s", b);
        if (e) return refused(e);
        if (b[1] == 'n') printf("gpu: experimental drivers on (AMD Radeon HD 5000-7000: resolutions, hardware cursor, vsync; RX 400/500: cursor and vsync)\ngpu: %s", g_text);
        else puts("gpu: experimental drivers off from the next start");
        return 0;
    }
    if (!strcmp(a, "radeon") && !strcmp(b, "dump") && argc <= 4) {
        char dir[4096];
        const char *d = argc > 3 ? argv[3] : NULL, *h = getenv("HOME");
        if (!d) snprintf(dir, sizeof(dir), "%s/radeon-report", h ? h : "/root");
        else if (*d == '/') snprintf(dir, sizeof(dir), "%s", d);
        else { size_t n = getcwd(dir, sizeof(dir)) ? strlen(dir) : 0; snprintf(dir + n, sizeof(dir) - n, "/%s", d); }
        int e = give("gpu radeon dump %s", dir);
        if (e) return refused(e);
        printf("gpu radeon dump: %s", g_text);
        return 0;
    }
    if (!strcmp(a, "radeon") && !strcmp(b, "3d") && argc == 3) {
        int e = give("gpu radeon 3d");
        if (e) return refused(e);
        printf("gpu radeon 3d: %s", g_text);
        return 0;
    }
    if (!strcmp(a, "radeon") && !strcmp(b, "power")) {
        if (argc < 4 || argc > 5 || (strcmp(argv[3], "on") && argc < 5))
            return usage("gpu radeon power on | limit WATTS|default | fan-target C|default | level auto|low|high   "
                         "(RX 470 / 480 / 570 / 580: on loads the card's SMC firmware and starts its power management - the "
                         "clocks move with the load, the SMC runs the fan; UNTESTED on a real card: watch the fan and the "
                         "temperature in lsgpu, and restart to undo)");
        int e = give("gpu radeon power %s%s%s", argv[3], argc > 4 ? " " : "", argc > 4 ? argv[4] : "");
        if (e) return refused(e);
        printf("gpu radeon power: %s", g_text);
        return 0;
    }
    return usage("gpu experimental [on | off] | gpu load | gpu radeon dump [folder] | gpu radeon 3d | gpu radeon power on|limit|fan-target|level   (lsgpu: the graphics card)");
}

static int gpubench(int argc) {
    if (argc > 1) return usage("gpubench");
    int e = give("gpubench");
    if (e) return refused(e);
    fputs(g_text, stdout);
    return 0;
}

/* ── vmtools, latency, prof ── */

static int vmtools(int argc, char** argv) {
    if (argc == 1) return show("vmtools", NULL);
    if (argc == 2 && !strcmp(argv[1], "time")) {
        if (load("/proc/hw/vmtools")) return 1;
        char* h = strstr(g_text, "Host clock:");
        if (!h) return fail("the hypervisor gives no clock here (the guest agent's guest-set-time sets it)");
        printf("%.*s\n", (int)strcspn(h, "\n"), h);
        return 0;
    }
    if (argc != 2 || !on_off(argv[1])) return usage("vmtools [on|off|time]");
    int e = give("vmtools %s", argv[1]);
    if (e) return refused(e);
    printf("vmtools: %s from the next start\n", argv[1]);
    return 0;
}

static int latency(int argc, char** argv) {
    if (argc > 2 || (argc == 2 && !on_off(argv[1]) && strcmp(argv[1], "status"))) return usage("latency [on | off | status]");
    int e = give("latency %s", argc == 2 && on_off(argv[1]) ? argv[1] : "sample");
    if (e) return refused(e);
    if (show("latency", NULL)) return 1;
    puts("latency: sample written to the system's log (dmesg)");
    return 0;
}

static int prof(int argc, char** argv) {
    int quiet = argc > 1 && !strcmp(argv[1], "-q"), i = 1 + quiet;
    long sec = 10;
    char *end = "", path[4096];
    if (i < argc) sec = strtol(argv[i++], &end, 10);
    if (*end || i < argc || sec < 1 || sec > 60) return usage("prof [-q] [seconds 1..60]   (10 by default; -q: only the file)");
    if (!quiet) printf("prof: looking at every core for %ld s - use the system as usual (start the game first)...\n", sec);
    fflush(stdout);
    int e = give("prof %ld", sec);
    if (e == EACCES) return fail("only who sits at the computer, or root");
    if (e) return refused(e);
    if (!quiet) fputs(g_text, stdout);
    struct passwd* pw = getpwuid(getuid());
    const char* h = getenv("HOME");
    snprintf(path, sizeof(path), "%s/prof.txt", h && *h ? h : pw ? pw->pw_dir : "/tmp");
    FILE* f = fopen(path, "w");
    if (!f || fputs(g_text, f) < 0 || fclose(f)) { fprintf(stderr, "prof: %s: %s\n", path, strerror(errno)); return 1; }
    if (!quiet) printf("prof: saved in %s\n", path);
    return 0;
}

int main(int argc, char** argv) {
    static const struct { const char *name, *file; } JUST[] = { { "laptop", "laptop" }, { "gamepad", "gamepads" }, { "drivers", "drivers" }, { "usbctl", "usb" } };
    me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    g_argc = argc;
    g_argv = argv;
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); return fail("cannot run help"); }
    for (unsigned i = 0; i < sizeof(JUST) / sizeof(JUST[0]); i++)
        if (!strcmp(me, JUST[i].name)) return argc > 1 ? usage(me) : show(JUST[i].file, NULL);
    if (!strcmp(me, "usbc")) return usbc(argc, argv);
    if (!strcmp(me, "usb")) return usb(argc, argv);
    if (!strcmp(me, "irqaffinity")) return irqaffinity(argc, argv);
    if (!strcmp(me, "driver")) return driver(argc, argv);
    if (!strcmp(me, "gpu")) return gpu(argc, argv);
    if (!strcmp(me, "gpu3d")) return gpu3d(argc, argv);
    if (!strcmp(me, "gpubench")) return gpubench(argc);
    if (!strcmp(me, "vmtools")) return vmtools(argc, argv);
    if (!strcmp(me, "latency")) return latency(argc, argv);
    if (!strcmp(me, "prof")) return prof(argc, argv);
    fprintf(stderr, "hwtools: laptop, usbc, gamepad, irqaffinity, drivers, driver, gpu, gpu3d, gpubench, usb, usbctl, vmtools, latency, prof\n");
    return 2;
}
