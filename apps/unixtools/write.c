/* SPDX-License-Identifier: GPL-3.0-or-later */
/* write USER [TERMINAL]: the lines one types appear on another user's
 * terminal. And what talk shares with it: which terminals a user has, and
 * whether they take messages (mesg). The kernel lets others write plain text
 * only there (kernel/pty.c), whoever they do it with. */
#include "tools.h"
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MANY 256                         /* (/dev/pts/0 to 255 are looked at) */

/* the path of a terminal's name as people give it: tty2, pts/3, /dev/pts/3 */
static void tty_path(const char* name, char* out, size_t cap) { snprintf(out, cap, "%s%s", name[0] == '/' ? "" : "/dev/", name); }

int tty_takes(const struct stat* st) { return getuid() == 0 || (st->st_mode & (S_IWGRP | S_IWOTH)) != 0; }

/* the terminal of user uid used last that takes messages, not the one called
 * mine unless there is no other: its path, and how many there are; 0: none
 * takes any, -1: the user has none */
int tty_of_user(uid_t uid, const char* mine, char* out, size_t cap) {
    int all = 0, good = 0, own = 0;
    time_t last = 0;
    for (int i = 0; i < MANY + 7; i++) {
        char p[40];
        struct stat st;
        if (i < MANY) snprintf(p, sizeof(p), "/dev/pts/%d", i);
        else if (i < MANY + 6) snprintf(p, sizeof(p), "/dev/tty%d", i - MANY + 1);
        else strcpy(p, "/dev/ttyS0");
        if (stat(p, &st) != 0 || !S_ISCHR(st.st_mode) || st.st_uid != uid) continue;
        all++;
        if (mine && !strcmp(p, mine)) { own = 1; continue; }
        if (!tty_takes(&st)) continue;
        if (!good++ || st.st_atime > last) { last = st.st_atime; snprintf(out, cap, "%s", p); }
    }
    if (!good && own) { snprintf(out, cap, "%s", mine); return 1; }
    return good ? good : all ? 0 : -1;
}

/* text for a terminal: letters, tabs, bells and line ends; the rest as ^X */
void tty_text(const char* s, size_t n, FILE* to) {
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i], d = i + 1 < n ? (unsigned char)s[i + 1] : 0;
        if (c == 0xC2 && d >= 0x80 && d < 0xA0) { fputc('?', to); i++; }
        else if (c == '\n' || c == '\t' || c == '\a' || (c >= 0x20 && c != 0x7F)) fputc(c, to);
        else fprintf(to, "^%c", c ^ 0x40);
    }
}

/* "Message from NAME@HOST (TERMINAL) [DATE]", with a bell */
void tty_hello(FILE* to, const char* mine) {
    char host[65] = "?", when[40];
    struct passwd* pw = getpwuid(getuid());
    time_t t = time(NULL);
    gethostname(host, sizeof(host) - 1);
    strftime(when, sizeof(when), "%a %b %e %H:%M:%S", localtime(&t));
    fprintf(to, "\n\aMessage from %s@%s (%s) [%s]", pw ? pw->pw_name : "?", host, mine ? mine + 5 : "no terminal", when);
}

static volatile sig_atomic_t g_end;
static void on_end(int s) { (void)s; g_end = 1; }

int write_main(int argc, char** argv) {
    if (argc < 2 || argc > 3 || argv[1][0] == '-') { fputs("usage: write USER [TERMINAL]\n", stderr); return 1; }
    struct passwd* pw = getpwnam(argv[1]);
    if (!pw) { fprintf(stderr, "write: there is no user %s\n", argv[1]); return 1; }
    char path[256], own[64];
    const char* mine = NULL;
    for (int fd = 0; fd < 3 && !mine; fd++) if (isatty(fd) && ttyname_r(fd, own, sizeof(own)) == 0) mine = own;
    struct stat st;
    if (argc == 3) {
        tty_path(argv[2], path, sizeof(path));
        if (stat(path, &st) != 0 || !S_ISCHR(st.st_mode) || st.st_uid != pw->pw_uid) { fprintf(stderr, "write: %s is not on %s\n", argv[1], argv[2]); return 1; }
        if (!tty_takes(&st) && st.st_uid != getuid()) { fprintf(stderr, "write: %s takes no messages on %s (mesg n)\n", argv[1], argv[2]); return 1; }
    } else {
        int n = tty_of_user(pw->pw_uid, mine, path, sizeof(path));
        if (n < 0) { fprintf(stderr, "write: %s is not logged in\n", argv[1]); return 1; }
        if (!n) { fprintf(stderr, "write: %s takes no messages (mesg n)\n", argv[1]); return 1; }
        if (n > 1) fprintf(stderr, "write: %s is on %d terminals; writing to %s\n", argv[1], n, path + 5);
    }
    if (mine && getuid() && stat(mine, &st) == 0 && !tty_takes(&st)) fputs("write: your own terminal takes no messages: no answer can come (mesg y)\n", stderr);

    int fd = open(path, O_WRONLY | O_NOCTTY);
    FILE* to = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (!to) { fprintf(stderr, "write: %s: %s\n", path, strerror(errno)); return 1; }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_end;                              /* (no SA_RESTART: the line being read ends) */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    tty_hello(to, mine);
    fputs(" ...\n", to);
    fflush(to);
    char* line = NULL;
    size_t cap = 0;
    ssize_t n;
    while (!g_end && (n = getline(&line, &cap, stdin)) > 0) {
        tty_text(line, (size_t)n, to);
        if (fflush(to) != 0) { fprintf(stderr, "write: %s: %s\n", path, strerror(errno)); return 1; }
    }
    free(line);
    fputs("EOT\n", to);
    return fclose(to) != 0;
}
