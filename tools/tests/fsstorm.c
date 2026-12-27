/* SPDX-License-Identifier: BSD-2-Clause */
/* fsstorm PROCS SECONDS [DIR]: files, links and folders made, moved and
 * deleted by several processes at once, each in folders of its own, and logs
 * that several write to - every answer compared with what must be true, and
 * every child's exit status with what it ended with. A call that did its work and says it failed (or the
 * other way round) is what this looks for. Ends with a line
 *   fsstorm: N operations, M children, B wrong
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct { long ops, kids, bad; } sum_t;
static sum_t* g_sum;
static int    g_me;
static unsigned g_seed;

static unsigned rnd(unsigned n) { g_seed = g_seed * 1103515245u + 12345u; return (g_seed >> 8) % n; }

static void wrong(const char* what, const char* name, long got, int err) {
    __atomic_add_fetch(&g_sum->bad, 1, __ATOMIC_RELAXED);
    printf("WRONG %d: %s %s: %ld, %s\n", g_me, what, name, got, err ? strerror(err) : "no error");
    fflush(stdout);
}
#define OP() __atomic_add_fetch(&g_sum->ops, 1, __ATOMIC_RELAXED)

static int is(const char* name, mode_t type) {
    struct stat st;
    return lstat(name, &st) == 0 && (st.st_mode & S_IFMT) == type;
}

/* argv run, its messages thrown away; what it ended with */
static int run(char* const argv[]) {
    __atomic_add_fetch(&g_sum->kids, 1, __ATOMIC_RELAXED);
    pid_t p = fork();
    if (p < 0) return -errno;
    if (!p) { execvp(argv[0], argv); _exit(127); }
    int st = 0;
    pid_t w = waitpid(p, &st, 0);
    return w != p ? -1000 : WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
}

static void one(int k) {
    char a[64], b[64], src[256], cwd[200], t[256];
    snprintf(a, sizeof(a), "d%d/link_number_%d.c", k % 4, k);
    snprintf(b, sizeof(b), "d%d/other_%d.c", (k + 1) % 4, k);
    if (!getcwd(cwd, sizeof(cwd))) { wrong("getcwd", ".", 0, errno); return; }
    snprintf(src, sizeof(src), "%s/src/file_%d.c", cwd, k);
    unlink(a);
    unlink(b);
    int r = symlink(src, a), e = errno;
    OP();
    if (r || !is(a, S_IFLNK)) wrong("symlink", a, r, r ? e : 0);
    ssize_t n = readlink(a, t, sizeof(t));
    if (n != (ssize_t)strlen(src) || memcmp(t, src, (size_t)n)) wrong("readlink", a, n, n < 0 ? errno : 0);
    if (symlink(src, a) == 0 || errno != EEXIST) wrong("symlink over one", a, 0, errno);
    r = rename(a, b); e = errno;
    OP();
    if (r || is(a, S_IFLNK) || !is(b, S_IFLNK)) wrong("rename", b, r, r ? e : 0);
    r = unlink(b); e = errno;
    OP();
    if (r || is(b, S_IFLNK)) wrong("unlink", b, r, r ? e : 0);
    r = link(src, a); e = errno;
    OP();
    if (r || !is(a, S_IFREG)) wrong("link", a, r, r ? e : 0);
    int fd = open(b, O_CREAT | O_EXCL | O_RDWR, 0644);
    e = errno;
    OP();
    if (fd < 0) wrong("create", b, fd, e);
    else {
        if (write(fd, src, strlen(src)) != (ssize_t)strlen(src)) wrong("write", b, 0, errno);
        close(fd);
    }
    unlink(a);
    unlink(b);
    r = mkdir(a, 0755); e = errno;
    OP();
    if (r || !is(a, S_IFDIR)) wrong("mkdir", a, r, r ? e : 0);
    r = rmdir(a); e = errno;
    OP();
    if (r || is(a, S_IFDIR)) wrong("rmdir", a, r, r ? e : 0);
}

/* as a configure script does it: by programs, their exit status the answer */
static void by_programs(int k) {
    char a[64], src[256], cwd[200];
    snprintf(a, sizeof(a), "d%d/by_ln_%d.c", k % 4, k);
    if (!getcwd(cwd, sizeof(cwd))) return;
    snprintf(src, sizeof(src), "%s/src/file_%d.c", cwd, k);
    unlink(a);
    char* ln[] = { "ln", "-s", src, a, NULL };
    int r = run(ln);
    if (r || !is(a, S_IFLNK)) wrong("ln -s", a, r, 0);
    int want = (int)rnd(200);
    char code[32];
    snprintf(code, sizeof(code), "exit %d", want);
    char* sh[] = { "sh", "-c", code, NULL };
    r = run(sh);
    if (r != want) { snprintf(code, sizeof(code), "of exit %d", want); wrong("sh", code, r, 0); }
    char cmd[700];
    snprintf(cmd, sizeof(cmd), "rm -f %s; ln -s %s %s || exit 3; test -L %s || exit 4; rm %s || exit 5; test -L %s && exit 6; exit 9", a, src, a, a, a, a);
    char* s2[] = { "sh", "-c", cmd, NULL };
    r = run(s2);
    if (r != 9) wrong("sh, a link", a, r, 0);
}

static int count(const char* dir) {
    DIR* d = opendir(dir);
    if (!d) return -1;
    int n = 0;
    for (struct dirent* e; (e = readdir(d)); ) n += e->d_name[0] != '.';
    closedir(d);
    return n;
}

/* One log for several processes, as `make -j > log` has it: each writes whole
 * lines, through the descriptor all of them got (how 0), one of its own that
 * appends (1), or either (2). Every line must be in it, whole, once. */
#define WRITERS 6
static void one_log(int round) {
    char name[32];
    int how = round % 3, lines = 60 + (int)rnd(200);
    snprintf(name, sizeof(name), "log%d", g_me);
    unlink(name);
    int fd = open(name, O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (fd < 0) { wrong("create", name, fd, errno); return; }
    if (how) { close(fd); fd = open(name, O_RDWR | O_APPEND); }
    pid_t kid[WRITERS];
    for (int w = 0; w < WRITERS; w++) {
        kid[w] = fork();
        if (kid[w]) continue;
        g_seed += (unsigned)w * 31337u;
        int o = how == 1 || (how == 2 && w % 2) ? open(name, O_WRONLY | O_APPEND) : fd, bad = o < 0;
        for (int i = 0; i < lines && !bad; i++) {
            char t[600];
            int len = snprintf(t, sizeof(t), "%c%05d", 'a' + w, i), more = (int)rnd(rnd(8) ? 90 : 500);
            memset(t + len, 'a' + w, (size_t)more);
            len += more;
            t[len++] = '\n';
            bad = write(o, t, (size_t)len) != len;
        }
        _exit(bad);
    }
    for (int w = 0; w < WRITERS; w++) {
        int st;
        if (kid[w] < 0 || waitpid(kid[w], &st, 0) != kid[w] || st) wrong("a writer of", name, w, 0);
    }
    struct stat st;
    fstat(fd, &st);
    char* t = malloc((size_t)st.st_size + 1);
    ssize_t n = t ? pread(fd, t, (size_t)st.st_size, 0) : -1;
    int next[WRITERS] = { 0 }, odd = 0, seen = 0;
    if (n > 0) t[n] = 0;
    for (char* l = t, * e; n > 0 && l < t + n; l = e + 1, seen++) {
        e = memchr(l, '\n', (size_t)(t + n - l));
        int w = l[0] - 'a';
        if (!e || w < 0 || w >= WRITERS || e - l < 6 || atoi(l + 1) != next[w]) { odd++; if (!e) break; continue; }
        next[w]++;
        for (char* c = l + 6; c < e; c++) if (*c != l[0]) { odd++; break; }
    }
    if (n != st.st_size || odd || seen != lines * WRITERS) {
        printf("  (%d of %d lines, %d not right, way %d)\n", seen, lines * WRITERS, odd, how);
        wrong("the lines of", name, n, 0);
    }
    free(t);
    close(fd);
    __atomic_add_fetch(&g_sum->ops, lines * WRITERS, __ATOMIC_RELAXED);
}

static void work(int secs) {
    char dir[32];
    snprintf(dir, sizeof(dir), "p%d", g_me);
    if ((mkdir(dir, 0755) && errno != EEXIST) || chdir(dir)) { wrong("the folder", dir, 0, errno); return; }
    mkdir("src", 0755);
    for (int i = 0; i < 4; i++) { char d[8]; snprintf(d, sizeof(d), "d%d", i); mkdir(d, 0755); }
    for (int k = 0; k < 60; k++) {
        char f[64];
        snprintf(f, sizeof(f), "src/file_%d.c", k);
        int fd = open(f, O_CREAT | O_WRONLY, 0644);
        if (fd < 0) { wrong("create", f, fd, errno); return; }
        close(fd);
    }
    time_t end = time(NULL) + secs;
    for (unsigned i = 0; time(NULL) < end; i++) {
        one((int)rnd(60));
        if (i % 8 == 0) by_programs((int)rnd(60));
        if (i % 32 == 0) one_log((int)(i / 32));
        if (i % 64 == 0) { int n = count("src"); if (n != 60) wrong("the names in", "src", n, 0); }
    }
}

int main(int argc, char** argv) {
    int procs = argc > 1 ? atoi(argv[1]) : 4, secs = argc > 2 ? atoi(argv[2]) : 20;
    const char* dir = argc > 3 ? argv[3] : "fsstorm.d";
    if ((mkdir(dir, 0755) && errno != EEXIST) || chdir(dir)) { perror(dir); return 2; }
    /* (counted by all of them, in a memory file: the SDK's small C library shares no other memory with a child) */
    int sfd = memfd_create("fsstorm", 0);
    if (sfd < 0 || ftruncate(sfd, 4096) != 0) { perror("memfd_create"); return 2; }
    g_sum = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
    close(sfd);
    if (g_sum == MAP_FAILED) { perror("mmap"); return 2; }
    for (int i = 0; i < procs; i++) {
        pid_t p = fork();
        if (p < 0) { perror("fork"); return 2; }
        if (!p) { g_me = i; g_seed = (unsigned)(i * 7919 + time(NULL)); work(secs); _exit(0); }
    }
    for (int i = 0; i < procs; i++) {
        int st;
        if (wait(&st) < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) { g_sum->bad++; printf("WRONG: a process ended with %x\n", st); }
    }
    if (!g_sum->ops) g_sum->bad++;                   /* (nothing was counted: nothing was checked) */
    printf("fsstorm: %ld operations, %ld children, %ld wrong\n", g_sum->ops, g_sum->kids, g_sum->bad);
    return g_sum->bad != 0;
}
