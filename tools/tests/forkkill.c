/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Programs killed while their threads make children that end at once: every
 * one of those children has to end for good - init takes what its parent left.
 * forkkill ROUNDS: how many were left ten seconds later (the exit status: 1) */
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void* forks(void* a) {
    for (;;) {
        pid_t k = fork();
        if (!k) _exit(0);
        if (k > 0 && !a) waitpid(k, NULL, 0);
    }
    return NULL;
}

/* processes of this program's whose parent is not there */
static int left(int say) {
    DIR* d = opendir("/proc");
    struct dirent* e;
    int n = 0;
    while (d && (e = readdir(d))) {
        char p[64], b[256], *q, st;
        int pid = atoi(e->d_name), ppid = 0;
        if (pid <= 0) continue;
        snprintf(p, sizeof p, "/proc/%d/stat", pid);
        FILE* f = fopen(p, "r");
        if (!f) continue;
        size_t k = fread(b, 1, sizeof b - 1, f);
        fclose(f);
        b[k] = 0;
        if (!strstr(b, "(forkkill") || !(q = strrchr(b, ')')) || sscanf(q + 1, " %c %d", &st, &ppid) != 2) continue;
        if (pid == getpid() || (ppid > 1 && kill(ppid, 0) == 0 && st != 'Z')) continue;
        n++;
        if (say && n <= 8) printf("left: %d %c, parent %d\n", pid, st, ppid);
    }
    if (d) closedir(d);
    return n;
}

int main(int argc, char** argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 100;
    srand(1);
    for (int i = 0; i < rounds; i++) {
        pid_t p = fork();
        if (!p) {
            pthread_t t;
            for (long k = 0; k < 3; k++) pthread_create(&t, NULL, forks, (void*)(k & 1));
            for (;;) pause();
        }
        usleep((useconds_t)(2000 + rand() % 30000));
        kill(p, SIGKILL);
        waitpid(p, NULL, 0);
    }
    int n = 1;
    for (int i = 0; i < 100 && n; i++) { usleep(100000); n = left(0); }
    if (n) left(1);
    printf("forkkill: %d rounds, %d left\n", rounds, n);
    return n != 0;
}
