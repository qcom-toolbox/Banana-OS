/* SPDX-License-Identifier: GPL-3.0-or-later */
/* memstress PROCS MB SECONDS [fwu]: processes that each fill MB of memory with a pattern, read it back at
 * random, map and unmap parts, fork, and write and read small files - more than there is in all.
 * f, w, u: without forks, files, unmapping */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint32_t x;
static const char* no = "";
static uint32_t rnd(void) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static int work(int me, size_t mb, double end) {
    enum { P = 4096, CH = 1 << 20 };
    size_t n = mb;
    uint8_t** c = calloc(n, sizeof *c);
    uint32_t* gen = calloc(n, sizeof *gen);
    x = 2463534242u + (uint32_t)me * 7919u;
    unsigned long loops = 0;
    while (now() < end) {
        size_t i = rnd() % n;
        if (!c[i]) {
            c[i] = mmap(0, CH, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (c[i] == MAP_FAILED) { c[i] = 0; usleep(1000); continue; }
            gen[i] = rnd();
            for (size_t p = 0; p < CH; p += P) {
                uint32_t* w = (uint32_t*)(c[i] + p);
                for (int k = 0; k < 1024; k += (gen[i] & 1) ? 1 : 64) w[k] = gen[i] ^ (uint32_t)(p + k);
            }
        } else {
            for (int t = 0; t < 32; t++) {
                size_t p = (rnd() % (CH / P)) * P;
                uint32_t* w = (uint32_t*)(c[i] + p);
                for (int k = 0; k < 1024; k += 64)
                    if (w[k] != (gen[i] ^ (uint32_t)(p + k))) { printf("memstress %d: WRONG at %p: %x\n", me, (void*)(w + k), w[k]); return 3; }
            }
            if (rnd() % 8 == 0 && !strchr(no, 'u')) { munmap(c[i], CH); c[i] = 0; }
        }
        if (rnd() % 64 == 0 && !strchr(no, 'f')) {
            pid_t k = fork();
            if (k == 0) { for (size_t j = 0; j < n; j += 7) if (c[j]) c[j][0] ^= 1; _exit(0); }
            if (k > 0) waitpid(k, 0, 0);
        }
        if (rnd() % 16 == 0 && !strchr(no, 'w')) {
            char f[64], b[4096];
            snprintf(f, sizeof f, "/tmp/ms-%d-%u", me, rnd() % 200);
            int fd = open(f, O_RDWR | O_CREAT | O_TRUNC, 0600);
            if (fd >= 0) { memset(b, me, sizeof b); for (int k = 0; k < 16; k++) if (write(fd, b, sizeof b) < 0) break; close(fd); }
            if (rnd() % 2) unlink(f);
        }
        loops++;
    }
    printf("memstress %d: ok %lu\n", me, loops);
    return 0;
}

int main(int argc, char** argv) {
    int procs = argc > 1 ? atoi(argv[1]) : 4, secs = argc > 3 ? atoi(argv[3]) : 60, st, ok = 0, bad = 0;
    size_t mb = argc > 2 ? (size_t)atoi(argv[2]) : 200;
    double end = now() + secs;
    if (argc > 4) no = argv[4];
    setvbuf(stdout, 0, _IOLBF, 0);
    for (int i = 0; i < procs; i++) if (fork() == 0) _exit(work(i, mb, end));
    while (wait(&st) > 0) { if (WIFEXITED(st) && WEXITSTATUS(st) == 0) ok++; else { bad++; printf("memstress: one ended with %x\n", st); } }
    printf("memstress-done %d ok, %d not\n", ok, bad);
    return 0;
}
