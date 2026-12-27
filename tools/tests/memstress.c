/* SPDX-License-Identifier: GPL-3.0-or-later */
/* memstress PROCS MB SECONDS [fwu]: processes that each fill MB of memory with a pattern, read it back at
 * random, map and unmap parts, fork, and write and read small files - more than there is in all.
 * Also: memory not touched for long, so likely on the disk, given to the system to read and to
 * write - pipes, sockets, terminals, shared memory, random numbers, a signal's stack.
 * f, w, u, s: without forks, files, unmapping, that */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static uint32_t x;
static const char* no = "";
static uint32_t rnd(void) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static uint32_t word(uint32_t gen, size_t at) { return (gen & 1) || at % 256 == 0 ? gen ^ (uint32_t)((at & ~4095ul) + at % 4096 / 4) : 0; }
static void pattern(uint32_t* w, uint32_t gen, size_t at, size_t n) { for (size_t k = 0; k < n; k += 4) w[k / 4] = word(gen, at + k); }

enum { WAYS = 5, N = 16384 };
static int in[WAYS], out[WAYS], shm = -1, rnds = -1, tty = -1;
static volatile int signals;
static void on_signal(int s) { (void)s; signals++; }

static void ways(void) {
    struct sigaction a = { 0 };
    struct termios t;
    int p[2];
    memset(in, -1, sizeof in);
    if (pipe(p) == 0) { in[0] = p[0]; out[0] = p[1]; }
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, p) == 0) { in[1] = p[0]; out[1] = p[1]; }
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, p) == 0) { in[2] = p[0]; out[2] = p[1]; }
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m >= 0 && grantpt(m) == 0 && unlockpt(m) == 0 && (tty = open(ptsname(m), O_RDWR | O_NOCTTY)) >= 0 && tcgetattr(tty, &t) == 0) {
        t.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
        t.c_oflag &= ~OPOST;
        t.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
        tcsetattr(tty, TCSANOW, &t);
        in[3] = m; out[3] = tty;                 /* what a program writes, read by the terminal */
        in[4] = tty; out[4] = m;                 /* what is typed (8 KiB of it at most) */
    }
    shm = memfd_create("memstress", 0);
    if (shm >= 0 && ftruncate(shm, N)) shm = -1;
    rnds = open("/dev/urandom", O_RDONLY);
    stack_t s = { .ss_size = 1 << 20 };          /* (its end is what a signal uses) */
    s.ss_sp = mmap(0, s.ss_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    a.sa_handler = on_signal;
    a.sa_flags = SA_ONSTACK;
    if (s.ss_sp == MAP_FAILED || sigaltstack(&s, 0) || sigaction(SIGUSR1, &a, 0)) printf("memstress: no signal stack\n");
}

static int all(int fd, char* b, size_t n, int wr) {
    for (size_t at = 0; at < n; ) {
        ssize_t r = wr ? write(fd, b + at, n - at) : read(fd, b + at, n - at);
        if (r <= 0) { if (r < 0 && errno == EINTR) continue; return -1; }
        at += (size_t)r;
    }
    return 0;
}

/* n bytes of the pattern at c + at: read by the system from there, then written by it there */
static int system_uses(int me, uint8_t* c, uint32_t gen, size_t at) {
    static uint32_t want[N / 4], got[N / 4];
    uint32_t w = rnd() % (WAYS + 3);
    size_t n = w == 3 || w == 4 ? 2048 : N;
    pattern(want, gen, at, n);
    if (w == WAYS + 2) {
        int was = signals;
        raise(SIGUSR1);
        if (signals != was + 1) { printf("memstress %d: a signal was not handled\n", me); return -1; }
        return 0;
    }
    if (w == WAYS + 1) {                         /* random numbers and a terminal's modes over it, then the pattern again */
        if (rnds < 0 || all(rnds, (char*)c + at, n, 0)) { printf("memstress %d: urandom: %m\n", me); return -1; }
        if (tty >= 0 && tcgetattr(tty, (struct termios*)(c + at + 4096))) { printf("memstress %d: tcgetattr: %m\n", me); return -1; }
        memcpy(c + at, want, n);
        return 0;
    }
    int cold_first = rnd() & 1, bad;
    if (w == WAYS) {
        if (shm < 0) return 0;
        bad = cold_first ? pwrite(shm, c + at, n, 0) != (ssize_t)n || pread(shm, got, n, 0) != (ssize_t)n
                         : pwrite(shm, want, n, 0) != (ssize_t)n || pread(shm, c + at, n, 0) != (ssize_t)n;
    } else {
        if (in[w] < 0) return 0;
        bad = cold_first ? all(out[w], (char*)c + at, n, 1) || all(in[w], (char*)got, n, 0)
                         : all(out[w], (char*)want, n, 1) || all(in[w], (char*)c + at, n, 0);
    }
    if (bad) { printf("memstress %d: way %u: %m\n", me, w); return -1; }
    if (memcmp(cold_first ? (void*)got : (void*)(c + at), want, n)) { printf("memstress %d: WRONG through way %u (%d)\n", me, w, cold_first); return -1; }
    return 0;
}

static int work(int me, size_t mb, double end) {
    enum { P = 4096, CH = 1 << 20 };
    size_t n = mb;
    uint8_t** c = calloc(n, sizeof *c);
    uint32_t* gen = calloc(n, sizeof *gen);
    x = 2463534242u + (uint32_t)me * 7919u;
    unsigned long loops = 0;
    if (!strchr(no, 's')) ways();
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
            for (int t = 0; t < 4 && !strchr(no, 's'); t++) {
                size_t k = rnd() % n;
                if (c[k] && system_uses(me, c[k], gen[k], (rnd() % (CH / N)) * N)) return 3;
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
