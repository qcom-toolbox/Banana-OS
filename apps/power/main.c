/* SPDX-License-Identifier: GPL-3.0-or-later */
/* shutdown, poweroff, reboot, halt: an order to /proc/power
 * (kernel/powerctl.h). The files are saved and the services stopped first.
 * Who sits at the computer may; anyone else asks doas. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define POWER "/proc/power"

static const char* me;
static char** g_argv;

static int give(const char* order) {
    int fd = open(POWER, O_WRONLY);
    if (fd < 0) return -1;
    ssize_t w = write(fd, order, strlen(order));
    int e = errno;
    close(fd);
    errno = e;
    return w < 0 ? -1 : 0;
}

/* 0: done. Not allowed: the whole command again, by doas */
static int ask(const char* order) {
    if (give(order) == 0) return 0;
    if (errno == EACCES && geteuid() != 0) {
        int n = 0;
        while (g_argv[n]) n++;
        char** a = calloc((size_t)n + 2, sizeof(*a));
        char self[32];
        snprintf(self, sizeof(self), "/bin/%s", me);
        if (a) {
            a[0] = "doas";
            a[1] = self;
            for (int i = 1; i < n; i++) a[i + 1] = g_argv[i];
            fflush(stdout);
            execv("/bin/doas", a);
        }
    }
    fprintf(stderr, "%s: %s\n", me, errno == EACCES ? "only an administrator, or who sits at the computer" : strerror(errno));
    return 1;
}

/* "now" is in a second: once the order is taken - not before, it may be
 * refused - there is time to say so, over ssh too */
static int off_now(const char* what, const char* order) {
    char o[24];
    snprintf(o, sizeof(o), "%s 1", order);
    if (ask(o)) return 1;
    printf("%s now...\n", what);
    fflush(stdout);
    sleep(30);                                  /* (the machine goes off meanwhile) */
    return 0;
}

/* what is pending: "off", "restart", "halt" and in how many seconds */
static int pending(char* what, size_t cap, unsigned* secs) {
    char b[64] = "";
    int fd = open(POWER, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    char w[16] = "";
    *secs = 0;
    if (sscanf(b, "%15s %u", w, secs) < 1 || !strcmp(w, "none")) return 0;
    snprintf(what, cap, "%s", w);
    return 1;
}

static int usage(FILE* to) {
    fprintf(to, "usage: shutdown [-r] [now | +MINUTES | HH:MM]   off (-r: restart) in one minute, now, or then\n"
                "       shutdown -c                             not after all\n"
                "       shutdown --show                         what is pending\n");
    return to == stderr ? 2 : 0;
}

/* seconds until `when`, -1 if it is not a time */
static long until(const char* when) {
    char* end;
    if (!strcmp(when, "now")) return 0;
    const char* colon = strchr(when, ':');
    if (colon) {
        long h = strtol(when, &end, 10);
        if (end != colon || end == when || h < 0 || h > 23) return -1;
        long m = strtol(colon + 1, &end, 10);
        if (*end || end != colon + 3 || m < 0 || m > 59) return -1;
        time_t now = time(NULL);
        struct tm t;
        localtime_r(&now, &t);
        t.tm_hour = (int)h;
        t.tm_min = (int)m;
        t.tm_sec = 0;
        time_t at = mktime(&t);
        if (at <= now) { t.tm_mday++; t.tm_isdst = -1; at = mktime(&t); }
        return (long)(at - now);
    }
    const char* d = when + (*when == '+');
    if (*d < '0' || *d > '9') return -1;
    long m = strtol(d, &end, 10);
    return *end || m > 7 * 24 * 60 ? -1 : m * 60;
}

static int do_shutdown(int argc, char** argv) {
    int restart = 0, halt = 0;
    const char* when = NULL;
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (!strcmp(a, "-c")) {
            char w[16];
            unsigned s;
            if (!pending(w, sizeof(w), &s)) { printf("No shutdown pending.\n"); return 0; }
            if (ask("cancel")) return 1;
            printf("Shutdown cancelled.\n");
            return 0;
        }
        if (!strcmp(a, "--show")) {
            char w[16];
            unsigned s;
            if (!pending(w, sizeof(w), &s)) printf("No shutdown pending.\n");
            else printf("%s in %u s\n", !strcmp(w, "restart") ? "Restart" : !strcmp(w, "halt") ? "Halt" : "Shutdown", s);
            return 0;
        }
        if (!strcmp(a, "-r")) restart = 1;
        else if (!strcmp(a, "-H")) halt = 1;
        else if (!strcmp(a, "-h") || !strcmp(a, "-P")) restart = halt = 0;
        else if (a[0] == '-') return usage(stderr);
        else if (!when) when = a;
        /* (more words: a message for the other users, as elsewhere) */
    }
    long s = when ? until(when) : 60;
    if (s < 0) { fprintf(stderr, "shutdown: not a time: %s\n", when); return usage(stderr); }
    const char* what = restart ? "restart" : halt ? "halt" : "off";
    if (s == 0) return off_now(restart ? "Rebooting" : halt ? "Stopping" : "Shutting down", what);
    char order[48];
    snprintf(order, sizeof(order), "%s %ld", what, s);
    if (ask(order)) return 1;
    if (s < 120) printf("System will %s in %ld seconds.\n", restart ? "restart" : "shutdown", s);
    else printf("System will %s in %ld minutes.\n", restart ? "restart" : "shutdown", (s + 30) / 60);
    printf("Use 'shutdown -c' to cancel.\n");
    return 0;
}

int main(int argc, char** argv) {
    const char* s = strrchr(argv[0], '/');
    me = s ? s + 1 : argv[0];
    if (!strncmp(me, "app-", 4) || !strcmp(me, "power")) {            /* power COMMAND ... */
        if (argc < 2) { fputs("usage: power shutdown|poweroff|reboot|halt [ARGS]\n", stderr); return 2; }
        argv++;
        argc--;
        me = argv[0];
    }
    g_argv = argv;
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        execl("/bin/help", "help", me, (char*)NULL);
        return 1;
    }
    if (!strcmp(me, "shutdown")) return do_shutdown(argc, argv);
    const char* order = !strcmp(me, "reboot") ? "restart" : !strcmp(me, "halt") ? "halt" : !strcmp(me, "poweroff") ? "off" : NULL;
    if (!order) { fprintf(stderr, "power: no such command: %s\n", me); return 2; }
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "now") && strcmp(argv[i], "-f") && strcmp(argv[i], "-p")) { fprintf(stderr, "usage: %s\n", me); return 2; }
    return off_now(!strcmp(me, "reboot") ? "Rebooting" : !strcmp(me, "halt") ? "Stopping" : "Shutting down", order);
}
