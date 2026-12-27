/* SPDX-License-Identifier: BSD-2-Clause */
/* runstorm PROCESSES SECONDS: as many processes start one program after the
 * other, each of which runs for a moment only: its address space is made
 * where the last one's was, while other cores still let go of that. What is
 * started is this program again, with threads that map memory, write to it
 * and give it back (each time the cores that run the others are asked to
 * forget it), and /bin/true. Each must end as it should. Ends with a line
 *   runstorm: N programs, B wrong
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ENDS 7
static volatile int g_bad;

static void* maps(void* arg) {
    for (int k = 0; k < 12; k++) {
        volatile unsigned* p = mmap(NULL, 4 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) { g_bad = 1; break; }
        for (int i = 0; i < 4; i++) p[i * 1024] = (unsigned)(size_t)arg + (unsigned)i;
        for (int i = 0; i < 4; i++) if (p[i * 1024] != (unsigned)(size_t)arg + (unsigned)i) g_bad = 1;
        munmap((void*)p, 4 * 4096);
    }
    return NULL;
}

static int started(void) {
    pthread_t t[2];
    int n = 0;
    while (n < 2 && !pthread_create(&t[n], NULL, maps, (void*)(size_t)(100 * (n + 1)))) n++;
    maps((void*)7);
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
    return g_bad || n < 2 ? 1 : ENDS;
}

int main(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "started")) return started();
    int procs = argc > 1 ? atoi(argv[1]) : 3, secs = argc > 2 ? atoi(argv[2]) : 10, fd[2];
    if (procs < 1 || procs > 16 || pipe(fd)) return 2;
    for (int i = 0; i < procs; i++) {
        pid_t w = fork();
        if (w < 0) { perror("fork"); return 2; }
        if (w) continue;
        long n[2] = { 0, 0 };
        for (time_t end = time(NULL) + secs; time(NULL) < end; n[0]++) {
            int mine = n[0] % 3 != 0, st = 0;
            pid_t p = fork();
            if (!p) {
                if (mine) execl(argv[0], argv[0], "started", (char*)NULL);
                else execl("/bin/true", "true", (char*)NULL);
                _exit(99);
            }
            if (p < 0 || waitpid(p, &st, 0) != p || !WIFEXITED(st) || WEXITSTATUS(st) != (mine ? ENDS : 0)) {
                if (++n[1] <= 5) printf("WRONG: %s: %s %d\n", mine ? "this program" : "true", p < 0 ? "fork" : WIFSIGNALED(st) ? "signal" : "status",
                                        p < 0 ? errno : WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
                fflush(stdout);
            }
        }
        if (write(fd[1], n, sizeof(n)) != (ssize_t)sizeof(n)) _exit(1);
        _exit(0);
    }
    close(fd[1]);
    long all[2] = { 0, 0 }, n[2];
    int told = 0;
    while (read(fd[0], n, sizeof(n)) == (ssize_t)sizeof(n)) { all[0] += n[0]; all[1] += n[1]; told++; }
    while (wait(NULL) > 0) { }
    all[1] += procs - told;                       /* (one that said nothing) */
    printf("runstorm: %ld programs, %ld wrong\n", all[0], all[1]);
    return all[1] != 0;
}
