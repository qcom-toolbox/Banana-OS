/* SPDX-License-Identifier: GPL-3.0-or-later */
/* install, update, repair, checkmedium: the system copied from the CD, the
 * USB stick or an ISO file to a disk. The questions and the words are here;
 * the work is the kernel's (/proc/setup, kernel/setupctl.h). update also
 * finds the newest version on the Internet and downloads it (online.h); in
 * Settings that is the service `update` (apps/init/update.svc), this program. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "online.h"

#define CTL "/proc/setup"
#define RED    "\033[1;31m"
#define GREEN  "\033[1;32m"
#define YELLOW "\033[33m"
#define CYAN   "\033[1;36m"
#define GREY   "\033[1;30m"
#define WHITE  "\033[1;37m"
#define END    "\033[0m"

/* (fs/fsdisk.h) */
enum { OK = 0, NO_SOURCE = -3, TOO_SMALL = -4, ISO_TOO_BIG = -5, DISK_IO = -6, FULL = -7, BAD_SOURCE = -10, NEEDS_LIVE = -11, SOURCE_READ = -12, WRONG_ARCH = -13 };

typedef struct { int n, holds; unsigned mb; char where[64], model[80]; } disk_t;
typedef struct {
    int live, installed, running, ran, result, grows, layout, ndisks, has_self, has_source, apps;
    unsigned done, total, t[7];
    long long room;                          /* the biggest image the installed system's boot area takes; 0: not said */
    char build[32], job[16], why[220], where[140], from[60], profile[3][2][160];
    disk_t disk[32], self;
} setup_t;

static const char* me;
static int g_argc;
static char** g_argv;
static setup_t S;

static void say(const char* color, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(const char* color, const char* fmt, ...) {
    va_list ap;
    if (!isatty(1)) color = "";                      /* (the service's log) */
    fputs(color, stdout);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    if (*color) fputs(END, stdout);
}
static int fail(const char* msg) { say(RED, "%s: %s\n", me, msg); return 1; }

static int load(void) {
    static char t[16384];
    size_t n = 0;
    ssize_t r = -1;
    int fd = open(CTL, O_RDONLY);
    while (fd >= 0 && n < sizeof(t) - 1 && (r = read(fd, t + n, sizeof(t) - 1 - n)) > 0) n += (size_t)r;
    if (r < 0) { fprintf(stderr, "%s: " CTL ": %s\n", me, strerror(errno)); if (fd >= 0) close(fd); return -1; }
    close(fd);
    t[n] = 0;
    memset(&S, 0, sizeof(S));
    for (char *l = t, *e; *l; l = e) {
        e = l + strcspn(l, "\n");
        if (*e) *e++ = 0;
        char *a = strchr(l, '\t'), *b = a ? strchr(a + 1, '\t') : NULL;
        if (a) *a++ = 0;
        if (b) *b++ = 0;
        disk_t d = { 0 };
        int k;
        sscanf(l, "live %d installed %d build %31s", &S.live, &S.installed, S.build);
        sscanf(l, "state %d %d %15s %d %u %u", &S.running, &S.ran, S.job, &S.result, &S.done, &S.total);
        sscanf(l, "timing %u %u %u %u %u %u %u", &S.t[0], &S.t[1], &S.t[2], &S.t[3], &S.t[4], &S.t[5], &S.t[6]);
        sscanf(l, "apps %d", &S.apps);
        sscanf(l, "grows %d layout %d", &S.grows, &S.layout);
        sscanf(l, "room %lld", &S.room);
        if (!strncmp(l, "why ", 4)) snprintf(S.why, sizeof(S.why), "%s", l + 4);
        if (!b) continue;
        if (sscanf(l, "profile %d", &k) == 1 && k >= 0 && k < 3) {
            snprintf(S.profile[k][0], sizeof(S.profile[k][0]), "%s", a);
            snprintf(S.profile[k][1], sizeof(S.profile[k][1]), "%s", b);
        }
        if (!strcmp(l, "source")) {
            S.has_source = 1;
            snprintf(S.where, sizeof(S.where), "%s", a);
            snprintf(S.from, sizeof(S.from), "%s", b);
        }
        snprintf(d.where, sizeof(d.where), "%s", a);
        snprintf(d.model, sizeof(d.model), "%s", b);
        if (sscanf(l, "disk %d %d %u", &d.n, &d.holds, &d.mb) == 3 && S.ndisks < 32) S.disk[S.ndisks++] = d;
        if (sscanf(l, "self - %d %u", &d.holds, &d.mb) == 2) { d.n = -1; S.self = d; S.has_self = 1; }
    }
    return 0;
}

/* the whole command again, by doas: it comes back only when that failed */
static void as_root(void) {
    char** a = calloc((size_t)g_argc + 2, sizeof(*a));
    char self[40];
    if (!a) exit(1);
    snprintf(self, sizeof(self), "/bin/%s", me);
    a[0] = "doas";
    a[1] = self;
    for (int i = 1; i < g_argc; i++) a[i + 1] = g_argv[i];
    fflush(stdout);
    execv("/bin/doas", a);
    fprintf(stderr, "%s: cannot run doas\n", me);
    exit(1);
}

/* an order given: 0, or the error's number */
static int order(const char* fmt, ...) {
    char b[4200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    int fd = open(CTL, O_WRONLY), e = 0;
    if (fd < 0 || n >= (int)sizeof(b) || write(fd, b, (size_t)n) != n) e = errno ? errno : EIO;
    if (fd >= 0) close(fd);
    if (e == EACCES && geteuid() != 0) as_root();
    return e;
}
static void state(const char* stage, long long done, long long total, const char* text);
static int refused(int e) {
    const char* t = e == EBUSY ? "the system is being installed, updated or checked already" : strerror(e);
    state("error", 0, 0, t);
    return fail(t);
}

/* until the work ends, its progress on a terminal: the result */
static int finish(void) {
    int bar = isatty(1), shown = 0, apps = 0;
    struct timespec t = { 0, 250000000 };
    fflush(stdout);
    for (;;) {
        if (load()) return DISK_IO;
        if (!S.running) break;
        state(S.apps ? "apps" : !strcmp(S.job, "update") ? "write" : "compare", S.done / 512, S.total / 512, "");
        if (S.apps && !apps) {
            printf("%s%s: copying the apps to the disk...\n", shown ? "\r\033[K" : "", me);
            apps = 1;
        }
        if (bar && S.total) {
            printf("\r  %3u%%  (%u of %u MB) ", (unsigned)((unsigned long long)S.done * 100 / S.total), S.done / 512, S.total / 512);
            fflush(stdout);
            shown = 1;
        }
        nanosleep(&t, NULL);
    }
    if (shown) printf("\r\033[K");
    return S.ran ? S.result : DISK_IO;
}

/* "install: wrote 41 MB in 72.3 s (CD / stick 8.1 s, disk 3.9 s, files 0.4 s, apps 60.0 s)" */
static void timing(const char* what) {
    unsigned* t = S.t;
    printf("%s: %s %u MB in %u.%u s (CD / stick %u.%u s, disk %u.%u s", me, what, ((t[1] ? t[1] : t[0]) + 524287u) >> 20,
           t[2] / 1000, t[2] % 1000 / 100, t[3] / 1000, t[3] % 1000 / 100, t[4] / 1000, t[4] % 1000 / 100);
    if (t[5]) printf(", files %u.%u s", t[5] / 1000, t[5] % 1000 / 100);
    if (t[6]) printf(", apps %u.%u s", t[6] / 1000, t[6] % 1000 / 100);
    puts(")");
}

/* ── the questions ── */

static struct termios g_tty;
static int raw(int on) {
    if (!isatty(0)) return 0;
    if (!on) return tcsetattr(0, TCSANOW, &g_tty);
    if (tcgetattr(0, &g_tty)) return -1;
    struct termios t = g_tty;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    return tcsetattr(0, TCSAFLUSH, &t);              /* (what was typed before: dropped) */
}
static long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000 + t.tv_nsec / 1000000; }

/* the terminal first, then the question: an answer to it is never among what is dropped */
static int yes(const char* question) {
    int r = -1;
    char c;
    fflush(stdout);
    raw(1);
    say(YELLOW, "%s", question);
    fflush(stdout);
    long shown = now_ms();
    while (r < 0) {
        if (read(0, &c, 1) != 1) { r = 0; break; }
        if ((c == '\n' || c == '\r') && isatty(0) && now_ms() - shown < 500) continue;   /* (typed before it) */
        if (c == 'y' || c == 'Y') r = 1;
        else if (c == 'n' || c == 'N' || c == '\n' || c == '\r' || c == 3 || c == 4 || c == 27) r = 0;
    }
    raw(0);
    puts(r ? "y" : "n");
    return r;
}

/* a number from 1 to max and Enter; 0: cancelled */
static int number(int max) {
    char b[8];
    int n = 0, r = -1;
    char c;
    fflush(stdout);
    raw(1);
    say(YELLOW, "Which disk? [1-%d, Enter cancels] ", max);
    fflush(stdout);
    long shown = now_ms();
    while (r < 0) {
        if (read(0, &c, 1) != 1 || c == 3 || c == 4 || c == 27) { r = 0; break; }
        if (c == '\b' || c == 127) { if (n) { n--; printf("\b \b"); } }
        else if (c == '\n' || c == '\r') {
            if (!n) { if (!isatty(0) || now_ms() - shown >= 500) r = 0; continue; }
            b[n] = 0;
            r = atoi(b);
            if (r < 1 || r > max) { say(YELLOW, "\nNo disk %s - a number from 1 to %d: ", b, max); n = 0; r = -1; }
        } else if (c >= '0' && c <= '9' && n < (int)sizeof(b) - 1) { b[n++] = c; putchar(c); }
        fflush(stdout);
    }
    raw(0);
    putchar('\n');
    return r;
}

static void disk_line(const disk_t* d) {
    printf("  %s  %s", d->where, d->model);
    if (d->mb) printf("  ~%u MB", d->mb);
    putchar('\n');
}

/* the disk the number names (from 1), the only one, or the one asked for;
 * -1, and why */
static int pick(const char* num, int n) {
    if (*num) {
        char* e;
        long v = strtol(num, &e, 10);
        if (*e || v < 1 || v > n) { fail("no such disk number - see the list above"); return -1; }
        return (int)v - 1;
    }
    if (n == 1) return 0;
    int k = number(n);
    if (k < 1) printf("%s: cancelled.\n", me);
    return k - 1;
}

/* ── install ── */

/* `install -m 755 prog /usr/local/bin`, as makefiles write it, is GNU's: what
 * is no disk's number, with none of the options below */
static int is_gnu_install(int argc, char** argv) {
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--full") || !strcmp(argv[i], "--standard") || !strcmp(argv[i], "--minimal")) return 0;
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (*a && strspn(a, "0123456789") == strlen(a) && access(a, F_OK)) continue;
        return 1;
    }
    return 0;
}

static int install(int argc, char** argv) {
    if (is_gnu_install(argc, argv)) {
        execv("/apps/coreutils/app-x86_64", argv);
        perror("/apps/coreutils/app-x86_64");
        return 126;
    }
    int profile = 0;
    const char* num = "";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--full")) profile = 0;
        else if (!strcmp(argv[i], "--standard")) profile = 1;
        else if (!strcmp(argv[i], "--minimal")) profile = 2;
        else if (argv[i][0] == '-' || *num) { fputs("usage: install [number] [--full | --standard | --minimal]\n", stderr); return 2; }
        else num = argv[i];
    }
    int e = order("scan");
    if (e) return refused(e);
    if (load()) return 1;
    if (!S.ndisks) {
        say(RED, "install: no hard disk found. Attach a (blank) IDE, SATA, NVMe, virtio or SCSI\n"
                 "disk (or an eMMC / SD card) to the VM - besides the boot CD - then try again.\n");
        return 1;
    }
    for (int i = 0; i < S.ndisks; i++) {
        printf(GREY "  [" WHITE "%d" GREY "]" END, i + 1);
        if (S.disk[i].holds == 1) say(CYAN, " (Banana OS)");
        if (S.disk[i].holds == 2) say(RED, " (Banana OS - files unreadable)");
        disk_line(&S.disk[i]);
    }
    int k = pick(num, S.ndisks);
    if (k < 0) return 1;
    const disk_t d = S.disk[k];
    if (d.holds == 1)
        say(CYAN, "This disk already has Banana OS on it, with your files. To get the new version\n"
                  "and KEEP them, answer N and run 'update' instead.\n");
    if (d.holds == 2)
        say(RED, "This disk has a Banana OS system on it, but its files could not be read.\n"
                 "Installing ERASES them for good. If they matter, answer N and copy them off\n"
                 "the disk first (from another computer: it is an ext4 filesystem).\n");
    say(YELLOW, "This will ERASE ");
    printf("%s", d.model);
    say(YELLOW, " and make it directly bootable (copying the boot CD or USB stick onto it, then\n"
                "writing the current filesystem). This can take a little while.\n");
    printf("Apps: %s - %s\n", S.profile[profile][0], S.profile[profile][1]);
    if (!yes("Continue? [y/N] ")) { puts("install: cancelled."); return 1; }
    puts("install: copying boot image and filesystem, please wait...");
    e = order("install %d %d", d.n, profile);
    if (e) return refused(e);
    switch (finish()) {
    case OK:
        timing("wrote");
        say(GREEN, "install: done. This disk now boots Banana OS on its own - no CD or stick needed.\n"
                   "Files and settings are saved to it automatically, a few seconds after\n"
                   "each change ('sync' saves right away).\n");
        return 0;
    case NO_SOURCE:
        say(RED, "install: no Banana OS CD or USB stick to copy the system from. Boot from the\n"
                 "ISO (a CD, or a USB stick it was written to) and leave it plugged in.\n");
        return 1;
    case TOO_SMALL:
        say(RED, "install: target disk is too small (need room for the boot image\n"
                 "plus the files). Use a larger disk and retry.\n");
        return 1;
    case ISO_TOO_BIG:
        say(RED, "install: the boot image no longer fits the reserved space - this is a\n"
                 "Banana OS build issue, not something fixable from here.\n");
        return 1;
    case FULL: return fail("the files are too big for this disk - delete some first.");
    case SOURCE_READ:
    case BAD_SOURCE:
        say(RED, "install: the CD / USB stick does not read back as it was built - nothing was written.\n        ");
        puts(S.why);
        return 1;
    default: return fail("failed (disk I/O error).");
    }
}

/* ── update, repair ── */

/* the installed system repairing itself: every built-in app is installed
 * again at the next start, from the system's own copy - no stick needed */
static int repair_self(void) {
    const char* p = "/etc/builtin-apps-repair";
    if (geteuid() != 0) as_root();
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int bad = fd < 0 || write(fd, "*\n", 2) != 2 || fsync(fd) != 0;
    if (fd >= 0) close(fd);
    if (bad) return fail("could not write the request onto the disk.");
    say(GREEN, "repair: every built-in app (bash, Terminal, the App Store...) will be installed again\n"
               "        at the next start, from this system's own copy, and read back from the disk.\n"
               "        Your files, settings and password are kept. Restart now: reboot\n");
    return 0;
}

static int compare_failed(int r) {
    switch (r) {
    case NO_SOURCE:
        say(RED, "update: no Banana OS CD or USB stick found - plug in the one with the new version,\n"
                 "        or give the ISO file: update ~/Downloads/Banana_OS.iso\n");
        break;
    case WRONG_ARCH:
        say(RED, "update: this image has only the 32-bit system (Banana_OS-32.iso), and this computer\n"
                 "        runs the 64-bit one - nothing was changed. Use Banana_OS.iso (or -mesa, -full).\n");
        break;
    case ISO_TOO_BIG:
        say(RED, "update: this system image is too big for the installed disk's boot area.\n"
                 "        Back up your files and reinstall to create a larger boot area.\n");
        break;
    case NEEDS_LIVE:
        say(RED, "update: this system is bigger than the disk's boot area. Start the Banana OS CD / USB\n"
                 "        stick and run 'update' there once: the boot area grows and your files are moved\n"
                 "        after it (kept). After that this system updates itself again.\n");
        break;
    default: say(RED, "update: could not read the disk or the CD / USB stick.\n");
    }
    return 1;
}

static int update_failed(int r) {
    switch (r) {
    case SOURCE_READ:
        say(RED, "update: the USB stick / CD / ISO file stopped reading before anything was written -\n"
                 "        the disk is as it was. Plug it in again (and leave it in) and retry:\n        ");
        puts(S.why);
        break;
    case BAD_SOURCE:
        say(RED, "update: this USB stick / CD / ISO file does not read back as it was built - nothing was\n"
                 "        written to the disk. Write the ISO to the stick again (or use another\n"
                 "        stick) and retry. What was found:\n        ");
        puts(S.why);
        break;
    case WRONG_ARCH:
        say(RED, "update: this image lacks the kernel this computer runs (32-bit / 64-bit) - nothing was written.\n");
        break;
    case NEEDS_LIVE:
        say(RED, "update: this install uses the old disk layout - start the live USB stick and run\n"
                 "        'update' there once (it moves the files); after that it updates itself.\n");
        break;
    case ISO_TOO_BIG: say(RED, "update: this CD's system is too big for the disk's boot area.\n"); break;
    case TOO_SMALL:
    case FULL:
        say(RED, "update: the disk is too small for the new system's boot area and your files.\n"
                 "        Nothing was changed: delete some files (or use a bigger disk) and retry.\n");
        break;
    default: say(RED, "update: failed (disk I/O error). Your files are untouched; run 'update' again.\n");
    }
    return 1;
}

/* ── update, from the Internet (online.h) ── */

#define CACHE  "/var/cache/update"           /* root's: the image, whole or not yet */
#define STATUS "/run/update"                 /* what Settings shows: "STAGE DONE TOTAL BUILD PID<tab>TEXT" (MB) */

static const char* g_stage;                  /* one is being done (Settings may want to know) */
static int g_build;

static void state(const char* stage, long long done, long long total, const char* text) {
    static const char* last;
    static long at;
    if (!g_stage || (last && !strcmp(stage, last) && now_ms() - at < 500)) return;
    g_stage = last = stage;
    at = now_ms();
    FILE* f = fopen(STATUS "/new", "we");
    if (!f) return;
    fprintf(f, "%s %lld %lld %d %d\t%s\n", stage, done, total, g_build, (int)getpid(), text);
    if (fclose(f) == 0) rename(STATUS "/new", STATUS "/state");
}

static void on_stop(int sig) { (void)sig; online_stop = 1; }

/* what this system would be updated from: the image of its kind */
static const char* my_image(void) {
    /* (/system is gone once its image began to be replaced: then what the disk has of it) */
    if (!access("/system/apps/java", F_OK) || !access("/apps/java/.builtin", F_OK)) return "Banana_OS-full.iso";
    if (!access("/system/apps/mesa", F_OK) || !access("/apps/mesa/.builtin", F_OK)) return "Banana_OS-mesa.iso";
    return "Banana_OS.iso";
}

static long long g_from, g_from_ms;          /* where this download began, for its speed */
static void downloading(long long at, long long total) {
    static long shown;
    long t = now_ms();
    if (!g_from_ms) { g_from = at; g_from_ms = t; }
    state("download", at >> 20, total >> 20, "");
    if (!isatty(1) || (t - shown < 500 && at < total)) return;
    shown = t;
    long long ms = t - g_from_ms, rate = ms > 2000 ? (at - g_from) * 1000 / ms : 0;
    printf("\r\033[K  %3d%%  (%lld of %lld MB", (int)(at * 100 / total), at >> 20, total >> 20);
    if (rate > 0) {
        long long left = (total - at) / rate;
        printf(", %lld.%lld MB/s, ", rate >> 20, (rate & 1048575) * 10 >> 20);
        if (left >= 90) printf("%lld min left", (left + 30) / 60);
        else printf("%lld s left", left);
    }
    printf(") ");
    fflush(stdout);
}
static void checking(long long at, long long total) {
    static int pct = -1;
    int p = (int)(at * 100 / total);
    state("verify", at >> 20, total >> 20, "");
    if (!isatty(1) || p == pct) return;
    pct = p;
    printf("\r\033[K  %3d%% ", p);
    fflush(stdout);
}
static void line_end(void) { if (isatty(1)) printf("\r\033[K"); }

/* a failure, said here and in Settings */
static int gone_wrong(const char* text) {
    state(online_stop ? "stopped" : "error", 0, 0, text);
    return fail(text);
}

static int image(const char* file, const char* arg, int repair, int asked);

/* what is on the disk already of a build that starts at the next restart; 0: none */
static int waiting_build(void) {
    char st[16];
    long long a, b;
    int n = 0;
    FILE* f = fopen(STATUS "/state", "re");
    if (!f) return 0;
    if (fscanf(f, "%15s %lld %lld %d", st, &a, &b, &n) != 4 || strcmp(st, "done")) n = 0;
    fclose(f);
    return n > atoi(S.build) ? n : 0;
}

/* is there a newer one? For a person, for Settings (plain: one line) or for
 * the desktop, once a day (daily: its number, and only when it is news) */
enum { PERSON, PLAIN, DAILY };
#define DAY (20 * 3600)
static int look(int how) {
    release_t r;
    char err[400], path[200];
    int mine = atoi(S.build), told = 0;
    long long when = 0, now = time(NULL);
    if (how == DAILY) {
        /* (a system of one's own making, a live one: nothing to offer) */
        const char* home = getenv("HOME");
        if (!mine || !S.installed || !online_daily() || !home || snprintf(path, sizeof(path), "%s/.cache/update-check", home) >= (int)sizeof(path)) return 0;
        FILE* f = fopen(path, "re");
        if (f) { if (fscanf(f, "%lld %d", &when, &told) != 2) when = 0; fclose(f); }
        if (when && now >= when && now - when < DAY) return 0;
    }
    int got = online_find(my_image(), &r, err, sizeof(err));
    if (how == DAILY) {
        if (got < 0) return 1;                       /* (asked again in an hour) */
        int news = got > 0 && r.n > mine && r.n != told && waiting_build() < r.n;
        if (news) { printf("%d\n", r.n); told = r.n; }
        *strrchr(path, '/') = 0;
        mkdir(path, 0700);
        path[strlen(path)] = '/';
        FILE* f = fopen(path, "we");
        if (f) { fprintf(f, "%lld %d\n", now, told); fclose(f); }
        return 0;
    }
    if (how == PLAIN) {
        if (got < 0) printf("error %s\n", err);
        else if (!got) puts("none");
        else printf("%s %d %lld %s\n", r.n > mine ? "newer" : "same", r.n, r.size >> 20, r.date[0] ? r.date : "-");
        return got < 0;
    }
    if (got < 0) return fail(err);
    if (!got) { printf("update: no build with %s was found.\n", my_image()); return 0; }
    printf("update: this system is build %s; the newest is build %d (%s, %s, %lld MB).\n", S.build, r.n, r.date, r.file, r.size >> 20);
    if (r.n <= mine) say(GREEN, "        This system is up to date.\n");
    else if (waiting_build() >= r.n) say(GREEN, "        It is on the disk already: it starts at the next restart.\n");
    else if (S.installed) puts("        update --online downloads and installs it.");
    else puts("        Download it from https://github.com/qcom-toolbox/Banana-OS/releases");
    return 0;
}

/* downloads that were never finished, or are of no use any more (this system
 * was updated from a stick since): deleted, but this one */
static void others(const char* but) {
    char p[400];
    DIR* d = opendir(CACHE);
    for (struct dirent* e; d && (e = readdir(d)); ) {
        snprintf(p, sizeof(p), CACHE "/%s", e->d_name);
        if (!strncmp(e->d_name, "build-", 6) && strcmp(p, but)) unlink(p);
    }
    if (d) closedir(d);
}

static int online(int asked) {
    static release_t r;
    static char path[128];
    char err[400], q[400];
    struct stat st;
    if (!S.installed) {
        say(RED, "update: --online updates the installed system from itself: start it from its disk.\n"
                 "        This one runs from a CD or USB stick ('update' alone updates the disk from that).\n");
        return 1;
    }
    if (geteuid() != 0) as_root();
    umask(022);
    mkdir("/var", 0755);
    mkdir("/var/cache", 0755);
    mkdir("/run", 0755);
    mkdir(STATUS, 0755);
    if ((mkdir(CACHE, 0700) && errno != EEXIST) || lstat(CACHE, &st) || !S_ISDIR(st.st_mode) || st.st_uid) return fail(CACHE ": no folder of root's");
    int lock = open(CACHE "/lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) return fail("an update is being downloaded already");
    int done = waiting_build();
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    if (!done) g_stage = "";                                     /* (else Settings goes on saying "restart now") */
    state("look", 0, 0, "");
    puts("update: looking for a newer version on the Internet...");
    int got = online_find(my_image(), &r, err, sizeof(err)), mine = atoi(S.build);
    if (got < 0) return gone_wrong(err);
    if (got && r.n > mine) g_build = r.n;
    if (!got || r.n <= mine) {
        state("same", 0, 0, "");
        if (got) others("");
        if (got) say(GREEN, "update: this system is up to date (build %s; the newest is build %d).\n", S.build, r.n);
        else printf("update: no build with %s was found.\n", my_image());
        return 0;
    }
    if (done >= r.n) {
        say(GREEN, "update: build %d is on the disk already: it starts at the next restart.\n", r.n);
        return 0;
    }
    g_stage = "";
    /* before anything big: does it fit? (the scan says how big an image can be) */
    int bad = order("scan");
    if (bad) return refused(bad);
    if (load()) return 1;
    if (S.room && r.size > S.room) {
        state("error", 0, 0, "The new system is bigger than the disk's boot area: update once from its USB stick or CD.");
        return compare_failed(NEEDS_LIVE);
    }
    snprintf(path, sizeof(path), CACHE "/build-%d.iso", r.n);
    others(path);
    long long have = lstat(path, &st) == 0 && S_ISREG(st.st_mode) ? st.st_size : 0;
    struct statvfs vfs;
    if (statvfs(CACHE, &vfs) == 0) {
        long long avail = (long long)vfs.f_bavail * (long long)vfs.f_frsize, need = r.size - have + (64ll << 20);
        if (avail < need) {
            snprintf(q, sizeof(q), "not enough room on the disk: %lld MB are free, the download needs %lld MB (it is deleted afterwards)", avail >> 20, need >> 20);
            return gone_wrong(q);
        }
    }
    if (!asked) {
        if (mine) snprintf(q, sizeof(q), "Banana OS build %d (%s) is available; this is build %d.\n", r.n, r.date, mine);
        else snprintf(q, sizeof(q), "Banana OS build %d (%s) is available; this system is one built by hand (%s).\n", r.n, r.date, S.build);
        size_t k = strlen(q);
        snprintf(q + k, sizeof(q) - k, "Download it (%lld MB%s) and replace the system with it?\nYour files, settings and password are kept. [y/N] ",
                 (r.size - (have < r.size ? have : 0)) >> 20, have > 0 && have < r.size ? " are left" : "");
        if (!yes(q)) { state("stopped", 0, 0, ""); puts("update: cancelled."); return 1; }
    }
    for (int again = 0; ; again++) {
        printf("update: downloading build %d...\n", r.n);
        fflush(stdout);
        int e = online_get(&r, path, downloading, err, sizeof(err));
        line_end();
        if (e == -2) {
            state("stopped", 0, 0, "");
            puts("update: stopped. `update --online` goes on from there.");
            return 1;
        }
        if (e) return gone_wrong(err);
        puts("update: checking what was downloaded...");
        int ok = online_check(&r, path, checking);
        line_end();
        if (ok == 1) break;
        if (ok == -2) { state("stopped", 0, 0, ""); puts("update: stopped."); return 1; }
        unlink(path);
        if (ok < 0) return gone_wrong("the download could not be read back from the disk");
        /* (a part from another time may be of another file: once more, from its start) */
        if (again || have <= 0) return gone_wrong("the download is not the image that was published (its SHA-256 differs): it was deleted, nothing was changed");
        have = 0;
        g_from_ms = 0;
    }
    int e = image(path, "", 0, 1);
    if (!e) {
        order("scan");                                           /* (the system lets go of the file) */
        unlink(path);
        state("done", 0, 0, "");
    }
    return e;
}

/* the installed system replaced with the image in file ("": on the CD or the
 * stick). arg: the number of the disk; asked: it was agreed to already */
static int image(const char* file, const char* arg, int repair, int asked) {
    int self = S.installed;                          /* the installed system updating itself */
    int e = order(*file ? "scan %s" : "scan", file);
    if (e == EINVAL && *file) return fail("that file is not a Banana OS ISO (Banana_OS.iso from the releases).");
    if (e) return refused(e);
    if (load()) return 1;
    if (!S.has_source && self && !*file && !*arg) return online(asked);
    if (S.has_source) printf("update: from the %s - build %s; this system is build %s\n", S.where, S.from[0] ? S.from : "(older, no number)", S.build);
    disk_t inst[32];
    int ni = 0, broken = 0;
    if (self && S.has_self) inst[ni++] = S.self;
    for (int i = 0; i < S.ndisks && !self; i++) {
        if (S.disk[i].holds == 1) inst[ni++] = S.disk[i];
        broken |= S.disk[i].holds == 2;
    }
    if (!ni) {
        if (broken)                                  /* (never "use install": that erases the files) */
            say(RED, "update: a disk has Banana OS on it, but its files could not be read - it\n"
                     "        cannot be updated. 'install' would ERASE those files: copy them off\n"
                     "        first if they matter (it is an ext4 filesystem).\n");
        else say(RED, "update: no disk with Banana OS installed was found (use 'install').\n");
        return 1;
    }
    for (int i = 0; i < ni; i++) {
        if (ni > 1) printf("  [%d]", i + 1);
        disk_line(&inst[i]);
    }
    int k = pick(arg, ni), same = 0;
    if (k < 0) return 1;
    puts("update: comparing the installed system with the new one...");
    if (k == 0) {                                    /* (the comparison reads the first install) */
        e = order("compare");
        if (e) return refused(e);
        same = finish();
        if (same < 0) { state("error", 0, 0, same == NEEDS_LIVE ? "The new system is bigger than the disk's boot area: update once from its USB stick or CD." : "The disk could not be read."); return compare_failed(same); }
        timing("compared");
    }
    if (S.grows)
        puts("update: the new system is bigger than this disk's boot area - it grows (to 1 GB, as a\n"
             "        new install has it, or less if your files need the room) and your files are\n"
             "        moved after it. This takes a little longer; do not switch off meanwhile.");
    if (S.layout == 3)
        puts("update: this install uses the old disk layout (32 MB boot area) - it will be\n"
             "        moved to the new one: a 128 MB boot area, your files using the whole disk.");
    if (same == 1 && !repair) {
        say(GREEN, "update: the installed system is already the same as this CD - nothing to do.\n"
                   "        (repair: install every built-in app on it again%s)\n", self && !asked ? "; update --online: look for\n        a newer one on the Internet" : "");
        return 0;
    }
    if (!asked && !yes(repair
        ? "Repair Banana OS on this disk: write the system from the CD again and install\n"
          "every built-in app again at the next start (bash, Terminal, the App Store...)?\n"
          "Your files, settings and password are kept. [y/N] "
        : "Replace the Banana OS system on this disk with the new one?\n"
          "Your files, settings and password are kept. [y/N] ")) { printf("%s: cancelled.\n", me); return 1; }
    if (same != 1) {
        puts("update: writing the new system, please wait (do not switch off)...");
        e = self ? order("update self") : order("update %d", inst[k].n);
        if (e) return refused(e);
        int r = finish();
        if (r != OK) { state("error", 0, 0, S.why[0] ? S.why : "The new system could not be written to the disk: try again."); return update_failed(r); }
        timing("wrote");
    }
    if (repair) {
        e = order("repair %d", inst[k].n);
        if (e == EOPNOTSUPP || e == ENOTSUP)
            say(RED, "repair: this disk's files are not on ext4 (it has not started yet, or its layout is\n"
                     "        older): its apps cannot be marked for reinstalling from here.\n");
        else if (e) say(RED, "repair: could not write the request onto the disk.\n");
        else say(GREEN, "repair: every built-in app will be installed again at the next start from the disk.\n");
        if (e) return 1;
    }
    if (self) {
        say(GREEN, "update: done - the new system on the disk was read back and checked. It starts\n"
                   "        at the next restart (the apps are updated then); until then this one runs.\n%s",
            *file ? "" : "        Unplug the USB stick before restarting, or the PC may start it instead.\n");
        return 0;
    }
    say(GREEN, "update: done - the new system on the disk was read back and checked.\n");
    say(YELLOW, "        NOW REMOVE THE USB STICK (or CD), then restart. With it still plugged in,\n"
                "        the PC may start this live stick again instead of your installed system\n"
                "        (its programs then come from the stick, your files and settings are not used).\n");
    return 0;
}

static int update(int argc, char** argv, int repair) {
    const char* arg = "";
    static char file[4096];
    int net = 0, how = -1, sure = 0, bad = 0;
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (!repair && !strcmp(a, "--online")) net = 1;
        else if (!repair && !strcmp(a, "--check")) how = how < 0 ? PERSON : how;
        else if (!repair && !strcmp(a, "--plain")) how = PLAIN;
        else if (!repair && !strcmp(a, "--daily")) how = DAILY;
        else if (!repair && (!strcmp(a, "--yes") || !strcmp(a, "-y"))) sure = 1;
        else if (*a == '-' || *arg) bad = 1;
        else arg = a;
    }
    if (bad || (*arg && (net || how >= 0))) {
        fprintf(stderr, "usage: %s\n", repair ? "repair [number]" : "update [number | FILE.iso] [--yes]\n       update --check | --online [--yes]");
        return 2;
    }
    if (load()) return 1;
    if (how >= 0) return look(how);
    if (net) return online(sure);
    if (repair && S.installed) return repair_self();
    if (*arg && (*arg < '0' || *arg > '9' || !access(arg, R_OK))) {
        if (!realpath(arg, file)) { fprintf(stderr, "%s: %s: %s\n", me, arg, strerror(errno)); return 1; }
        arg = "";
    }
    if (geteuid() != 0) as_root();
    return image(file, arg, repair, sure);
}

/* ── checkmedium: the CD / USB stick read back whole ── */

static int checkmedium(int argc) {
    if (argc > 1) { fputs("usage: checkmedium\n", stderr); return 2; }
    if (geteuid() != 0) as_root();
    puts("checkmedium: reading the Banana OS CD / USB stick back...");
    int e = order("check");
    if (e) return refused(e);
    int r = finish();
    say(r == 0 ? GREEN : r == 1 ? YELLOW : RED, "checkmedium: %s%s\n", r == 0 ? "OK - " : r == 1 ? "" : "DAMAGED - ", S.why);
    return r == 0 || r == 1 ? 0 : 1;
}

int main(int argc, char** argv) {
    me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    g_argc = argc;
    g_argv = argv;
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
    if (!strcmp(me, "install")) return install(argc, argv);
    if (!strcmp(me, "update")) return update(argc, argv, 0);
    if (!strcmp(me, "repair")) return update(argc, argv, 1);
    if (!strcmp(me, "checkmedium")) return checkmedium(argc);
    fputs("setup: install, update, repair, checkmedium\n", stderr);
    return 2;
}
