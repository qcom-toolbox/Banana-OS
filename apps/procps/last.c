/* SPDX-License-Identifier: GPL-3.0-or-later */
/* last: who was logged in, when and for how long; the system's starts and
 * stops too. From /var/log/wtmp, where the C library puts every record that a
 * program gives to pututxline (init: the consoles, the desktop, the system;
 * sshd: its sessions); init starts a new file when it has grown to 1 MB. */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>
#include "last.h"

#define WTMP "/var/log/wtmp"
#define KEEP 50000                                  /* records looked at: the newest */

static int g_full, g_host = 1, g_extra, g_left = -1;
static char** g_only;
static int g_nonly;

static void when(time_t t, int full, char* out, size_t cap) {
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, cap, full ? "%a %b %e %H:%M:%S %Y" : "%a %b %e %H:%M", &tm);
}

static int wanted(const char* user, const char* line) {
    if (!g_nonly) return 1;
    for (int i = 0; i < g_nonly; i++) {
        const char* o = g_only[i];
        if (!strcmp(o, user) || !strcmp(o, line) || (!strncmp(line, "tty", 3) && !strcmp(o, line + 3))) return 1;
    }
    return 0;
}

/* end: 0 it goes on (now: how that is said), -1 nothing is known of its end (now: what is said of it) */
static void row(const char* user, const char* line, const char* host, time_t from, time_t end, const char* now) {
    char a[40], b[40], d[32] = "";
    if (!g_left || !wanted(user, line)) return;
    if (g_left > 0) g_left--;
    when(from, g_full, a, sizeof a);
    printf("%-8.32s %-12.32s ", user, line);
    if (g_host) printf("%-16.*s ", g_full ? 45 : 16, host);
    if (!end) { printf("%s   %s\n", a, now); return; }
    if (end == (time_t)-1) { printf("%s - %s\n", a, now); return; }
    long s = end > from ? (long)(end - from) : 0;
    if (s >= 86400) snprintf(d, sizeof d, "(%ld+%02ld:%02ld)", s / 86400, s / 3600 % 24, s / 60 % 60);
    else snprintf(d, sizeof d, "(%02ld:%02ld)", s / 3600, s / 60 % 60);
    if (now) snprintf(b, sizeof b, "%s", now);
    else if (g_full) when(end, 1, b, sizeof b);
    else { struct tm tm; localtime_r(&end, &tm); strftime(b, sizeof b, "%H:%M", &tm); }
    printf("%s - %-5s  %s\n", a, b, d);
}

static int usage(FILE* f) {
    fprintf(f, "Usage: last [-NUMBER | -n NUMBER] [-F] [-R] [-x] [-f FILE] [USER | TTY | reboot]...\n"
               "  who was logged in, the newest first, and when the system was started\n"
               "  -n NUMBER  so many lines   -F  whole dates   -R  without the other computer's name\n"
               "  -x  the system's stops too   -f FILE  another file than " WTMP "\n");
    return f == stderr ? 2 : 0;
}

int last_main(int argc, char** argv) {
    const char* file = WTMP;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        const char* a = argv[i];
        if (!strcmp(a, "--")) { i++; break; }
        if (!strcmp(a, "--help")) return usage(stdout);
        if (a[1] >= '0' && a[1] <= '9') { g_left = atoi(a + 1); continue; }
        for (a++; *a; a++) {
            if (*a == 'F') g_full = 1;
            else if (*a == 'R') g_host = 0;
            else if (*a == 'x') g_extra = 1;
            else if (*a == 'w' || *a == 'i' || *a == 'a' || *a == 'd') {}
            else if (*a == 'n' || *a == 'f') {
                const char* v = a[1] ? a + 1 : i + 1 < argc ? argv[++i] : NULL;
                if (!v) return usage(stderr);
                if (*a == 'f') file = v;
                else g_left = atoi(v);
                break;
            } else return usage(stderr);
        }
    }
    g_only = argv + i;
    g_nonly = argc - i;

    FILE* f = fopen(file, "r");
    if (!f) { fprintf(stderr, "last: %s: %s\n", file, strerror(errno)); return 1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f) / (long)sizeof(struct utmpx), skip = n > KEEP ? n - KEEP : 0;
    fseek(f, skip * (long)sizeof(struct utmpx), SEEK_SET);
    struct utmpx* u = malloc((size_t)(n - skip + 1) * sizeof *u);
    if (!u) { fprintf(stderr, "last: out of memory\n"); return 1; }
    n = (long)fread(u, sizeof *u, (size_t)(n - skip), f);
    fclose(f);

    struct { char line[40]; time_t t; } out[64];           /* when each terminal's session ended, as read so far */
    int nout = 0, older = 0;                               /* older: of a start before this one */
    time_t down = 0;                                       /* when the start being looked at ended */
    const char* how = NULL;                                /* ... and how */
    for (long k = n - 1; k >= 0; k--) {
        struct utmpx* r = &u[k];
        char line[40], user[40], host[260];
        time_t t = (time_t)r->ut_tv.tv_sec;
        snprintf(line, sizeof line, "%.*s", (int)sizeof r->ut_line, r->ut_line);
        snprintf(user, sizeof user, "%.*s", (int)sizeof r->ut_user, r->ut_user);
        snprintf(host, sizeof host, "%.*s", (int)sizeof r->ut_host, r->ut_host);
        if (r->ut_type == BOOT_TIME) {
            row("reboot", "system boot", host, t, older ? down : 0, older ? (how && !strcmp(how, "crash") ? how : NULL) : "still running");
            older = 1; down = t; how = "crash"; nout = 0;
        } else if (r->ut_type == RUN_LVL) {
            if (strcmp(user, "shutdown")) continue;
            if (g_extra) row("shutdown", "system down", host, t, older ? down : 0, older ? NULL : "still down");
            older = 1; down = t; how = "down"; nout = 0;
        } else if (r->ut_type == USER_PROCESS || r->ut_type == DEAD_PROCESS) {
            int o = 0;
            while (o < nout && strcmp(out[o].line, line)) o++;
            if (r->ut_type == USER_PROCESS && user[0]) {
                if (o < nout) row(user, line, host, t, out[o].t, NULL);
                else if (older) row(user, line, host, t, down, how);
                else if (r->ut_pid > 1 && kill(r->ut_pid, 0) != 0 && errno == ESRCH) row(user, line, host, t, (time_t)-1, "gone, no logout");
                else row(user, line, host, t, 0, "still logged in");
            }
            if (o == nout) { if (nout == 64) continue; nout++; snprintf(out[o].line, sizeof out[o].line, "%s", line); }
            out[o].t = t;
        }
    }
    if (n > 0) {
        char a[40];
        const char* b = strrchr(file, '/');
        when((time_t)u[0].ut_tv.tv_sec, 1, a, sizeof a);
        printf("\n%s begins %s\n", b ? b + 1 : file, a);
    }
    free(u);
    return 0;
}

/* how many are logged in now */
int logged_in(void) {
    int n = 0;
    struct utmpx* u;
    setutxent();
    while ((u = getutxent()) != NULL) n += u->ut_type == USER_PROCESS;
    endutxent();
    return n;
}
