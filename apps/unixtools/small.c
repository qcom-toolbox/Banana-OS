/* SPDX-License-Identifier: GPL-3.0-or-later */
/* time (for what is no shell: bash has its own) and asa (the line printer's
 * first column) */
#include "tools.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int time_main(int argc, char** argv) {
    struct timespec a, b;
    struct rusage u;
    int st = 0, at = 1;
    if (at < argc && !strcmp(argv[at], "-p")) at++;
    if (at < argc && !strcmp(argv[at], "--")) at++;
    else if (at < argc && argv[at][0] == '-') at = argc;
    if (at >= argc) { fputs("usage: time [-p] command [argument...]\n", stderr); return 2; }
    clock_gettime(CLOCK_MONOTONIC, &a);
    pid_t pid = fork();
    if (pid < 0) { fprintf(stderr, "time: %s\n", strerror(errno)); return 125; }
    if (pid == 0) {
        execvp(argv[at], argv + at);
        int e = errno;
        fprintf(stderr, "time: %s: %s\n", argv[at], strerror(e));
        _exit(e == ENOENT ? 127 : 126);
    }
    signal(SIGINT, SIG_IGN);                                   /* (they are for the command) */
    signal(SIGQUIT, SIG_IGN);
    while (wait4(pid, &st, 0, &u) < 0) if (errno != EINTR) return 125;
    clock_gettime(CLOCK_MONOTONIC, &b);
    fprintf(stderr, "real %.2f\nuser %ld.%02ld\nsys %ld.%02ld\n", (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9,
            (long)u.ru_utime.tv_sec, (long)u.ru_utime.tv_usec / 10000, (long)u.ru_stime.tv_sec, (long)u.ru_stime.tv_usec / 10000);
    return WIFSIGNALED(st) ? 128 + WTERMSIG(st) : WEXITSTATUS(st);
}

int asa_main(int argc, char** argv) {
    int r = 0, lines = 0, at = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1, none = at >= argc;
    for (int i = at; i < argc || none; i++, none = 0) {
        FILE* f = none || !strcmp(argv[i], "-") ? stdin : fopen(argv[i], "r");
        if (!f) { fprintf(stderr, "asa: %s: %s\n", argv[i], strerror(errno)); r = 1; continue; }
        for (int c; (c = getc(f)) != EOF; lines++) {
            if (lines) putchar(c == '+' ? '\r' : '\n');        /* (the line before ends only now: + writes over it) */
            if (c == '0') putchar('\n');
            if (c == '1') putchar('\f');
            while (c != '\n' && (c = getc(f)) != EOF && c != '\n') putchar(c);
        }
        if (f != stdin) fclose(f);
    }
    if (lines) putchar('\n');
    return fflush(stdout) != 0 || ferror(stdout) ? 1 : r;
}
