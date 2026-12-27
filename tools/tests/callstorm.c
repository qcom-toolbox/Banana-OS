/* SPDX-License-Identifier: BSD-2-Clause */
/* callstorm THREADS SECONDS: system calls whose results the kernel writes in
 * the program's memory, made by several threads at once while another one
 * forks all the time (each fork takes every page away from the threads for a
 * moment: shared, copied when written). Before each call its buffer is
 * filled with something else; what the call says it wrote must be there
 * after it. Ends with a line
 *   callstorm: N calls, F forks, B wrong
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SIZE 12345
static volatile int g_stop;
static long g_calls, g_forks, g_bad;
static char g_file[64];

static void wrong(const char* what, long got) {
    if (__atomic_add_fetch(&g_bad, 1, __ATOMIC_RELAXED) > 20) return;
    printf("WRONG: %s: %ld\n", what, got);
    fflush(stdout);
}

static void* calls(void* arg) {
    unsigned me = (unsigned)(size_t)arg, n = 0;
    unsigned char* pg = mmap(NULL, 4 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int fd[2], zero = open("/dev/zero", O_RDONLY);
    if (pg == MAP_FAILED || pipe(fd) || zero < 0) { wrong("the thread's start", errno); return NULL; }
    sigset_t mine, old;
    sigemptyset(&mine);
    sigaddset(&mine, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &mine, NULL);
    for (; !g_stop; n++) {
        /* (over the end of a page: two of them) */
        unsigned char out[200], * in = pg + 4096 - 1 - n % 199;
        memset(out, (int)(1 + (n + me) % 250), sizeof(out));
        memset(in, 0, sizeof(out));
        long r = write(fd[1], out, sizeof(out));
        if (r != (long)sizeof(out)) wrong("write to a pipe", r);
        r = read(fd[0], in, sizeof(out));
        if (r != (long)sizeof(out)) wrong("read of a pipe", r);
        else if (memcmp(in, out, sizeof(out))) wrong("what a pipe's read brought", in[0]);

        struct stat* st = (struct stat*)(pg + 2 * 4096);
        memset(st, 0xA5, sizeof(*st));
        r = stat(g_file, st);
        if (r || st->st_size != SIZE || !S_ISREG(st->st_mode)) wrong("stat", r ? -errno : (long)st->st_size);
        memset(st, 0xA5, sizeof(*st));
        r = fstat(fd[0], st);
        if (r || !S_ISFIFO(st->st_mode)) wrong("fstat of a pipe", r ? -errno : (long)st->st_mode);

        memset(&old, 0xA5, sizeof(old));
        r = pthread_sigmask(SIG_BLOCK, NULL, &old);
        if (r || !sigismember(&old, SIGUSR1) || sigismember(&old, SIGUSR2)) wrong("the signal mask", r);

        int p[2] = { -7, -7 };
        r = pipe(p);
        if (r || p[0] < 0 || p[1] < 0) wrong("pipe", r ? -errno : (long)p[0]);
        if (p[0] >= 0) close(p[0]);
        if (p[1] >= 0) close(p[1]);

        memset(pg, 0xA5, 4096);
        r = read(zero, pg, 4096);
        if (r != 4096 || pg[0] || pg[4095]) wrong("read of /dev/zero", r != 4096 ? r : (long)pg[0]);
        __atomic_add_fetch(&g_calls, 8, __ATOMIC_RELAXED);
    }
    return NULL;
}

int main(int argc, char** argv) {
    int threads = argc > 1 ? atoi(argv[1]) : 3, secs = argc > 2 ? atoi(argv[2]) : 10;
    if (threads < 1 || threads > 64) threads = 3;
    snprintf(g_file, sizeof(g_file), "/tmp/callstorm-%d", (int)getpid());
    int fd = open(g_file, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, SIZE)) { perror(g_file); return 2; }
    close(fd);
    pthread_t t[64];
    for (int i = 0; i < threads; i++)
        if (pthread_create(&t[i], NULL, calls, (void*)(size_t)i)) { perror("pthread_create"); return 2; }
    time_t end = time(NULL) + secs;
    while (time(NULL) < end) {
        pid_t p = fork();
        if (p == 0) _exit(7);
        int st = 0;
        if (p < 0 || waitpid(p, &st, 0) != p || !WIFEXITED(st) || WEXITSTATUS(st) != 7) wrong("a child", p < 0 ? -errno : st);
        g_forks++;
    }
    g_stop = 1;
    for (int i = 0; i < threads; i++) pthread_join(t[i], NULL);
    unlink(g_file);
    printf("callstorm: %ld calls, %ld forks, %ld wrong\n", g_calls, g_forks, g_bad);
    return g_bad != 0;
}
