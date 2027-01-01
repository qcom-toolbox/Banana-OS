/* SPDX-License-Identifier: GPL-3.0-or-later */
/* image.h. An app that comes with the system is a link to its folder of the
 * image first (init made it: apps/init/image.c). On an installed system it
 * becomes a folder of the disk, like any other app: copied beside
 * (/apps/.NAME.img), read back from the disk, and only then in the link's
 * place - in one step, so nothing that starts meanwhile misses a program or
 * /lib/libc.so. The copying is a process of its own (`repod --copy`, below).
 *
 * It is done while somebody waits for it anyway: as the last part of an
 * installation (the live system has the new disk's files by then), and of an
 * update the system makes of itself (image_next: for the next start). What is
 * a link all the same - an update from a stick or a CD, no repod then - is
 * copied in the background, a while after the start: at the lowest priority,
 * no faster than RATE nor more than a quarter of the time; Settings > System
 * update says how far it is (COPYING). An app there is no room for stays a
 * link: it runs from the image. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "bpk.h"
#include "crc32c.h"
#include "files.h"
#include "image.h"
#include "inst.h"

#define SELF        PKG_DIR "/repod/app-x86_64"
#define START_AFTER 45                    /* s: the start and the login's first things are over */
#define CHECK_AFTER 15                    /* s more, when there was nothing to copy */
#define CHECK_EVERY (7 * 86400)           /* s: all of them read back that often */
#define CHECKED     "/var/lib/pkg/checked"    /* (its time: when that was) */
#define COPYING     "/var/lib/pkg/copying"    /* "DONE ALL", in MB, while they are copied */
#define RATE        (10u << 20)           /* bytes a second at most, while nobody waits for it */
#define BATCH_APPS  16
#define BATCH_KB    (128u << 10)
/* room left on the disk: by a big app at least this, or an eighth of it */
#define KEEP_KB     (256u << 10)
#define KEEP_SMALL  (32u << 10)

/* one copies at a time; /apps itself is changed with repod_apps_lock held */
static pthread_mutex_t g_copying = PTHREAD_MUTEX_INITIALIZER;
static int g_hurry, g_copier;               /* an update waits for them; the process that copies (atomic) */
static int g_all, g_more;                   /* all the apps are being copied; one was installed meanwhile: one more pass (atomic) */
static int g_next;                          /* an update put apps beside for the next start (atomic) */
static uint32_t g_told, g_to_tell;          /* KB: those copied before these, and all there are (0: nobody is told) */

static const tree_t* tree_named(const tree_t* t, int n, const char* name) {
    for (int i = 0; i < n; i++) if (!strcmp(t[i].name, name)) return &t[i];
    return NULL;
}

static double secs(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ── the process that copies, and the one that checks ──────────────── */

static volatile sig_atomic_t g_gently;    /* (nobody waits for it) */
static void hurry(int sig) { (void)sig; g_gently = 0; }

static const char *g_sys = "/system", *g_ext = ".img";     /* (--next: SYS_NEXT, ".next") */
static int g_says;                        /* how far it is (copied, then read back: each KB twice): "at KB" */

/* a file read to its end, its CRC-32C; out: written there as well. 0, or -1 */
static int through(int in, int out, uint8_t* b, uint32_t size, uint32_t* crc) {
    static double due, woke;                  /* (when what was moved so far should have been, at RATE) */
    static uint64_t moved, said;
    uint32_t got = 0;
    *crc = 0;
    for (ssize_t n; (n = read(in, b, PIECE)) != 0;) {
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        *crc = crc32c(*crc, b, (uint32_t)n);
        got += (uint32_t)n;
        if (out >= 0 && write_all(out, b, (uint32_t)n) != 0) return -1;
        moved += (uint32_t)n;
        if (g_says && moved - said >= 16u << 20) { said = moved; printf("at %u\n", (unsigned)(moved >> 11)); fflush(stdout); }
        if (!g_gently) continue;
        /* (and a quarter of the time at most: a slow computer keeps the rest) */
        double now = secs(), rest;
        due = (due > now ? due : now) + (double)n / RATE;
        rest = now - woke < 0.1 ? 3 * (now - woke) : 0.3;
        if (due - now > rest) rest = due - now;
        if (rest > 0.001) usleep((useconds_t)(rest * 1e6));
        woke = secs();
    }
    if (got != size) { errno = EIO; return -1; }
    return 0;
}

/* the next line of a .files list: "crc32c size name" */
static int next_file(char** at_, uint32_t* crc, uint32_t* size, char** name) {
    char *l = *at_, *e;
    if (!l || !*l) return 0;
    e = l + strcspn(l, "\n");
    *at_ = *e ? e + 1 : e;
    *e = 0;
    *crc = (uint32_t)strtoul(l, &l, 16);
    *size = (uint32_t)strtoul(l, &l, 10);
    *name = *l == ' ' ? l + 1 : l;
    return 1;
}

static int mirror_dirs(const char* from, const char* to) {
    char a[PATHN], b[PATHN];
    if (make_dirs(to) != 0) return -1;
    DIR* d = opendir(AT(put(a, "%s/.", from)));
    if (!d) return -1;
    int rc = 0;
    for (struct dirent* e; !rc && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (kind(put(a, "%s/%s", from, e->d_name)) == 'd') rc = mirror_dirs(a, put(b, "%s/%s", to, e->d_name));
    }
    closedir(d);
    return rc;
}

/* app t's file name: where the image has it, and where the copy goes */
static void both(const tree_t* t, const char* name, char from[PATHN], char to[PATHN]) {
    size_t l = strlen(t->folder);
    char d[PATHN];
    if (name[0] == '/' && l && !strncmp(name, t->folder, l) && name[l] == '/') {
        put(from, "%s/unpack/%s%s", g_sys, t->name, name + l);
        put(to, "%s%s", beside(d, t->folder, g_ext), name + l);
    } else {
        put(from, "%s/apps/%s/%s", g_sys, t->name, name);
        put(to, PKG_DIR "/.%s%s/%s", t->name, g_ext, name);
    }
}

static int copy_file(const char* from, const char* to, uint8_t* b, uint32_t size, uint32_t* crc) {
    struct stat st;
    int in = open(AT(from), O_RDONLY | O_CLOEXEC), out = -1, rc = -1;
    if (in >= 0 && fstat(in, &st) == 0) out = open(AT(to), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out >= 0) {
        struct timespec ts[2] = { st.st_mtim, st.st_mtim };
        rc = through(in, out, b, size == ~0u ? (uint32_t)st.st_size : size, crc);
        if (!rc) rc = fchmod(out, (st.st_mode & 0777) | 0200);
        if (!rc) futimens(out, ts);
    }
    int e = errno;
    if (in >= 0) close(in);
    if (out >= 0 && close(out) != 0 && !rc) return -1;
    errno = e;
    return rc;
}

/* app t beside its link. again: what was written is read back instead */
static int copy_app(const tree_t* t, uint8_t* b, int again, char why[256]) {
    char from[PATHN], to[PATHN], *name;
    uint32_t len, crc, size, got = 0;
    int rc = 0, files = 0;
    if (!again) {
        put(from, "%s/apps/%s", g_sys, t->name);
        put(to, PKG_DIR "/.%s%s", t->name, g_ext);
        if (wipe(to) != 0 || mirror_dirs(from, to) != 0) rc = -1;
        if (!rc && t->folder[0]) {
            put(from, "%s/unpack/%s", g_sys, t->name);
            beside(to, t->folder, g_ext);
            if (wipe(to) != 0 || mirror_dirs(from, to) != 0) rc = -1;
        }
        if (rc) { snprintf(why, 256, "%.150s: %s", to, strerror(errno)); return -1; }
    }
    char *list = slurp(put(from, "%s/apps/%s/.files", g_sys, t->name), &len), *at_ = list;
    if (!list) { snprintf(why, 256, "its list of files: %s", strerror(errno)); return -1; }
    while (!rc && next_file(&at_, &crc, &size, &name)) {
        both(t, name, from, to);
        if (!again) rc = copy_file(from, to, b, size, &got);
        else {
            int fd = open(AT(to), O_RDONLY | O_CLOEXEC);
            rc = fd < 0 ? -1 : through(fd, -1, b, size, &got);
            if (fd >= 0) { int e = errno; close(fd); errno = e; }
        }
        if (rc) snprintf(why, 256, "%.150s: %s", name, strerror(errno));
        else if (got != crc) { snprintf(why, 256, "%.150s: %s", name, again ? "did not read back as it was written" : "the image's is damaged"); rc = -1; }
        files++;
    }
    free(list);
    /* (the list and the id last: a folder without them is no whole app) */
    static const char* const LAST[] = { ".files", ".builtin" };
    for (int i = 0; !rc && !again && i < 2; i++) {
        both(t, LAST[i], from, to);
        rc = copy_file(from, to, b, ~0u, &got);
        if (rc) snprintf(why, 256, "%s: %s", LAST[i], strerror(errno));
    }
    if (!rc) snprintf(why, 256, "%d", files);
    return rc;
}

/* what the system keeps of files in memory is let go: what is read after it
 * comes from the disk (kernel/diskctl.h) */
static void drop_caches(void) {
    int fd = open("/proc/diskctl", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    if (write(fd, "drop_caches", 11) < 0) fprintf(stderr, "drop_caches: %s\n", strerror(errno));
    close(fd);
}

/* `repod --copy GENTLY NAME...`: each app copied, then all of them read back;
 * a line for each: "ok NAME FILES", "no NAME WHY" */
static int copy_main(int argc, char** argv) {
    int n, bad[BATCH_APPS] = { 0 };
    tree_t* t = !strcmp(g_sys, SYS_NEXT) ? trees_next(&n) : trees_now(&n);
    uint8_t* b = malloc(PIECE);
    char why[256];
    if (!t || !b || argc > BATCH_APPS) return 1;
    for (int again = 0; again < 2; again++) {
        for (int i = 0; i < argc; i++) {
            const tree_t* a = tree_named(t, n, argv[i]);
            if (bad[i]) continue;
            bad[i] = !a || copy_app(a, b, again, why) != 0;
            if (bad[i]) printf("no %s %s\n", argv[i], a ? why : "the image has none");
            else if (again) printf("ok %s %s\n", argv[i], why);
            fflush(stdout);
        }
        if (!again) { sync(); if (!inst_root[0]) drop_caches(); }
    }
    free(t);
    free(b);
    return 0;
}

/* `repod --check`: the programs and libraries of the image's apps that are
 * on the disk; "no NAME FILE" for each app with one that is not right.
 * `repod --check look`: only that they are there, and whole by their size */
static int check_main(int look) {
    int n;
    tree_t* t = trees_now(&n);
    uint8_t* b = malloc(PIECE);
    if (!t || !b) return 1;
    for (int i = 0; i < n; i++) {
        char p[PATHN], *name;
        uint32_t len, crc, size, got;
        if (tree_linked(t[i].name) || tree_here(&t[i]) != 1) continue;
        char *list = slurp(put(p, PKG_DIR "/%s/.files", t[i].name), &len), *at_ = list;
        int bad = 0;
        while (!bad && next_file(&at_, &crc, &size, &name)) {
            const char* base = strrchr(name, '/') ? strrchr(name, '/') + 1 : name;
            size_t bl = strlen(base);
            struct stat st;
            if (name[0] == '/') put(p, "%s", name);
            else put(p, PKG_DIR "/%s/%s", t[i].name, name);
            int code = !strncmp(base, "app-", 4) || !strncmp(base, "driver-", 7) || (bl > 3 && !strcmp(base + bl - 3, ".so")) || strstr(base, ".so.");
            if (look) { bad = code && (stat(AT(p), &st) != 0 || (uint32_t)st.st_size != size); continue; }
            int fd = open(AT(p), O_RDONLY | O_CLOEXEC);
            bad = fd < 0 || fstat(fd, &st) != 0 || (uint32_t)st.st_size != size || (code && (through(fd, -1, b, size, &got) != 0 || got != crc));
            if (fd >= 0) close(fd);
        }
        if (bad) printf("no %s %s\n", t[i].name, name);
        free(list);
        fflush(stdout);
    }
    free(t);
    free(b);
    printf("ok - %d\n", n);
    return 0;
}

int image_main(int argc, char** argv) {
    int check = !strcmp(argv[0], "--check");
    signal(SIGUSR1, hurry);                   /* (repod: somebody waits now) */
    if (!strcmp(argv[0], "--next")) { g_sys = SYS_NEXT; g_ext = ".next"; }
    g_says = !check;
    g_gently = check || (argc > 1 && argv[1][0] == '1');
    if (g_gently) setpriority(PRIO_PROCESS, 0, 19);
    return check ? check_main(argc > 1 && !strcmp(argv[1], "look")) : copy_main(argc - 2, argv + 2);
}

/* ── repod's side ──────────────────────────────────────────────────── */

/* the copying in the background is waited for: as fast as it goes */
static void speed_up(void) {
    int pid = __atomic_load_n(&g_copier, __ATOMIC_SEQ_CST);
    if (pid <= 0) return;
    setpriority(PRIO_PROCESS, (id_t)pid, 0);
    kill(pid, SIGUSR1);
}

/* how far the copying is, for Settings (all 0: it is over) and for who waits */
static void tell(uint32_t kb, uint32_t all) {
    char s[32];
    int n = snprintf(s, sizeof(s), "%u %u\n", kb >> 10, all >> 10);
    sys_copying(kb >> 10, all >> 10);
    if (!all) { unlink(AT(COPYING)); return; }
    int fd = open(AT(COPYING), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    if (write(fd, s, (size_t)n) != n) unlink(AT(COPYING));
    close(fd);
}

/* that program run; each line it says to said(). 0, or -1 */
static int run(char* const argv[], void (*said)(void* ctx, int ok, const char* name, const char* more), void* ctx) {
    int fd[2], st = -1;
    if (pipe2(fd, O_CLOEXEC) != 0) return -1;
    signal(SIGUSR1, SIG_IGN);                     /* (the child has this too, until it listens: speed_up) */
    pid_t pid = fork();
    if (pid == 0) {
        dup2(fd[1], 1);
        for (int i = 3; i < 64; i++) close(i);
        char* const env[] = { "PATH=/bin", NULL };
#ifdef INST_TEST
        execve("/proc/self/exe", argv, env);
#endif
        execve(SELF, argv, env);
        execve(SYS_APPS "/repod/app-x86_64", argv, env);
        _exit(127);
    }
    close(fd[1]);
    __atomic_store_n(&g_copier, pid > 0 ? pid : 0, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_hurry, __ATOMIC_SEQ_CST)) speed_up();
    FILE* f = pid > 0 ? fdopen(fd[0], "r") : NULL;
    char l[400];
    while (f && fgets(l, sizeof(l), f)) {
        char *s, *how = strtok_r(l, " ", &s), *name = strtok_r(NULL, " ", &s), *more = strtok_r(NULL, "\n", &s);
        if (how && name && !strcmp(how, "at")) {
            uint32_t kb = g_told + (uint32_t)strtoul(name, NULL, 10);
            if (g_to_tell) tell(kb < g_to_tell ? kb : g_to_tell, g_to_tell);
        } else if (how && name) said(ctx, !strcmp(how, "ok"), name, more ? more : "");
    }
    if (f) fclose(f);
    else close(fd[0]);
    __atomic_store_n(&g_copier, 0, __ATOMIC_SEQ_CST);        /* (before its number can be another's) */
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    return pid > 0 && WIFEXITED(st) && !WEXITSTATUS(st) ? 0 : -1;
}

typedef struct { const tree_t* t; int n, copied; uint32_t kb; const char *only, *skips; int next; } batch_t;

/* app t is to be copied: a link to this image, or what the next one has of it */
static int wanted(const batch_t* c, const tree_t* t) {
    if (c->only && strcmp(c->only, t->name)) return 0;
    if (!c->next) return tree_linked(t->name);
    int is = tree_here(t);
    if (is < 0 ? tree_out(t, c->skips) : is == 1 ? !tree_linked(t->name) : tree_newer(t)) return 0;
    return !tree_next(t);                         /* (an update before, not started yet) */
}

/* a copy is there and right: it takes the link's place */
static void copied(void* ctx, int ok, const char* name, const char* more) {
    batch_t* c = ctx;
    const tree_t* t = tree_named(c->t, c->n, name);
    char img[PATHN], uimg[PATHN], p[PATHN];
    if (!t) return;
    put(img, PKG_DIR "/.%s%s", name, c->next ? ".next" : ".img");
    uimg[0] = 0;
    if (t->folder[0]) beside(uimg, t->folder, c->next ? ".next" : ".img");
    if (c->next && ok) { c->copied++; c->kb += t->kb; return; }        /* (init's, at the next start) */
    repod_apps_lock();
    /* (upgraded or removed meanwhile: it is not a link to the image any more) */
    int still = tree_linked(name), in = 0;
    if (ok && still) {
        in = (!uimg[0] || take_place(uimg, t->folder) == 0) && take_place(img, put(p, PKG_DIR "/%s", name)) == 0;
        if (!in) sys_log("%s: its copy cannot take its place: %s", name, strerror(errno));
        wipe(beside(img, p, ".was"));
        if (uimg[0]) wipe(beside(p, t->folder, ".was"));
    } else if (!ok) sys_log("%s: could not be copied from the image (it runs from it): %s", name, more);
    repod_apps_unlock();
    if (in) { c->copied++; c->kb += t->kb; return; }
    wipe(img);
    if (uimg[0]) wipe(uimg);
}

/* what the disk has free and holds, in KB */
static uint64_t disk(uint64_t* all) {
    struct statvfs v;
    if (statvfs(AT(PKG_DIR), &v) != 0) { *all = 0; return 0; }
    *all = (uint64_t)v.f_blocks * v.f_frsize / 1024;
    return (uint64_t)v.f_bavail * v.f_frsize / 1024;
}

/* those of the image's apps that are links to it, copied (only: this one):
 * how many. gently: in the background. next: the apps of the image that
 * starts next, beside them */
static int copy_in(const char* only, int gently, int next) {
    int n, done = 0;
    uint32_t len;
    if (sys_in_ram()) return 0;                   /* (the live system runs from the image) */
    tree_t* t = next ? trees_next(&n) : trees_now(&n);
    char* skips = next ? slurp(IMAGE_SKIPS, &len) : NULL;
    batch_t c = { t, n, 0, 0, only, skips, next };
    double t0 = secs();
    pthread_mutex_lock(&g_copying);
pass:
    if (!only && !next) __atomic_store_n(&g_all, 1, __ATOMIC_SEQ_CST);
    uint32_t todo = c.kb;
    for (int i = 0; i < n && !only; i++) if (wanted(&c, &t[i])) todo += t[i].kb;
    for (int i = 0; i < n;) {
        char* argv[BATCH_APPS + 4] = { "repod", next ? "--next" : "--copy", gently ? "1" : "0" };
        int k = 0;
        uint32_t kb = 0;
        for (; i < n && k < BATCH_APPS && (!k || kb + t[i].kb <= BATCH_KB); i++) {
            uint64_t all, room = disk(&all), keep = t[i].kb < KEEP_KB / 4 ? KEEP_SMALL : all / 8 > KEEP_KB ? all / 8 : KEEP_KB;
            if (!wanted(&c, &t[i])) continue;
            if (room < kb + t[i].kb + keep) {
                sys_log("%s: not copied from the image (it runs from it): it needs %u MB, the disk has %u MB free and keeps %u MB",
                        t[i].name, t[i].kb >> 10, (unsigned)(room >> 10), (unsigned)(keep >> 10));
                continue;
            }
            argv[3 + k++] = t[i].name;
            kb += t[i].kb;
        }
        if (!k) break;
        g_told = c.kb;
        g_to_tell = only ? 0 : todo;
        if (!only) tell(c.kb, todo);
        if (run(argv, copied, &c) != 0) { sys_log("the apps could not be copied from the image"); break; }
    }
    g_to_tell = 0;
    if (!only) {
        if (!next) {
            __atomic_store_n(&g_all, 0, __ATOMIC_SEQ_CST);
            if (__atomic_exchange_n(&g_more, 0, __ATOMIC_SEQ_CST)) goto pass;
        }
        tell(0, 0);
    }
    pthread_mutex_unlock(&g_copying);
    done = c.copied;
    if (done && next) sys_log("%d apps of the next start's image copied - %u MB (%.0f s)", done, c.kb >> 10, secs() - t0);
    else if (done && !only) sys_log("%d apps copied from the image to the disk - %u MB (%.0f s)", done, c.kb >> 10, secs() - t0);
    free(skips);
    free(t);
    return done;
}

/* what was replaced, or a copy cut short: deleted. (all: also what the kernel
 * of an older system left there) */
static void sweep(void) {
    static const char* const EXT[] = { ".was", ".img", ".lnk", ".next", "-image", "-new", "-old" };
    char p[PATHN], u[PATHN], w[PATHN];
    int n;
    repod_apps_lock();
    int next = __atomic_load_n(&g_next, __ATOMIC_SEQ_CST);
    tree_t* t = trees_now(&n);
    for (int i = 0; i < n; i++)
        for (int k = 0; k < 4 - next; k++) if (t[i].folder[0]) wipe(beside(p, t[i].folder, EXT[k]));
    free(t);
    for (int again = 1; again;) {
        DIR* d = opendir(AT(PKG_DIR));
        again = 0;
        for (struct dirent* e; d && !again && (e = readdir(d));) {
            size_t l = strlen(e->d_name);
            if (e->d_name[0] != '.') continue;
            for (unsigned k = 0; k < sizeof(EXT) / sizeof(EXT[0]) && !again; k++) {
                size_t x = strlen(EXT[k]);
                if (l <= x + 1 || strcmp(e->d_name + l - x, EXT[k]) || (next && k == 3)) continue;
                put(p, PKG_DIR "/%s", e->d_name);
                if ((!k || k == 3) && unpacked_of(p, u)) wipe(beside(w, u, EXT[k]));
                again = wipe(p) == 0;
            }
        }
        if (d) closedir(d);
    }
    repod_apps_unlock();
}

static void damaged(void* ctx, int ok, const char* name, const char* more) {
    char msg[200];
    int* n = ctx;
    if (ok) return;
    ++*n;
    sys_log("%s: %s is damaged or missing - the image's again", name, more);
    if (image_install(name, msg, sizeof(msg)) != 0) sys_log("%s: %s", name, msg);
}

/* all the image's apps were just read back: 1 to say so, 0 to ask if that is
 * still so (not after CHECK_EVERY, nor with a clock that went back) */
static int fresh(int now) {
    struct stat st;
    if (now) {
        int fd = open(AT(CHECKED), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0) { futimens(fd, NULL); close(fd); }
        return 1;
    }
    double age = stat(AT(CHECKED), &st) == 0 ? difftime(time(NULL), st.st_mtime) : -1;
    return age >= 0 && age < CHECK_EVERY;
}

static void* later(void* arg) {
    (void)arg;
    int bad = 0;
    tell(0, 0);                                   /* (cut short last time) */
    sleep(START_AFTER);
    pthread_mutex_lock(&g_copying);
    sweep();
    pthread_mutex_unlock(&g_copying);
    if (copy_in(NULL, 1, 0)) { fresh(1); return NULL; }    /* (read back already) */
    int look = fresh(0);                          /* (nothing is read of them, but the weekly time) */
    sleep(CHECK_AFTER);
    double t0 = secs();
    char* argv[] = { "repod", "--check", look ? "look" : NULL, NULL };
    run(argv, damaged, &bad);
    if (!look || bad) sys_log("the system's apps %s in the background - %d damaged (%.0f s)", look ? "looked at" : "checked", bad, secs() - t0);
    if (!look) fresh(1);
    if (bad) sys_notify("An app's files were damaged on the disk: they were put back.");
    return NULL;
}

void image_start(void) {
    pthread_attr_t at_;
    pthread_t t;
    if (sys_in_ram()) return;
    pthread_attr_init(&at_);
    pthread_attr_setdetachstate(&at_, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at_, 256u << 10);
    if (pthread_create(&t, &at_, later, NULL) != 0) sys_log("the image's apps are not copied: %s", strerror(errno));
}

int image_settle(char* msg, int mcap) {
    int n, left = 0;
    __atomic_store_n(&g_hurry, 1, __ATOMIC_SEQ_CST);
    speed_up();
    int done = copy_in(NULL, 0, 0);
    __atomic_store_n(&g_hurry, 0, __ATOMIC_SEQ_CST);
    if (done) fresh(1);                           /* (read back already) */
    tree_t* t = trees_now(&n);
    for (int i = 0; i < n; i++) left += tree_linked(t[i].name);
    free(t);
    snprintf(msg, (size_t)mcap, "%d apps copied from the image, %d stay on it", done, left);
    return 0;
}

int image_next(char* msg, int mcap) {
    int n, there = 0;
    tree_t* t = trees_next(&n);
    if (!t) { snprintf(msg, (size_t)mcap, "the new image's apps cannot be read"); return -1; }
    __atomic_store_n(&g_next, 1, __ATOMIC_SEQ_CST);
    int done = copy_in(NULL, 0, 1);
    for (int i = 0; i < n; i++) there += tree_here(&t[i]) == 1 && !tree_linked(t[i].name);
    free(t);
    snprintf(msg, (size_t)mcap, "%d of the new image's apps copied for the next start, %d are the same as now", done, there);
    return 0;
}

/* an app just linked to the image, copied - or left to the copy of all of
 * them if that is running (after the first start: minutes): it runs from the
 * image until then */
static void copy_soon(const char* name) {
    __atomic_store_n(&g_more, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&g_all, __ATOMIC_SEQ_CST)) copy_in(name, 0, 0);
}

int image_install(const char* name, char* msg, int mcap) {
    char p[PATHN];
    int n, rc;
    tree_t* all = trees_now(&n);
    const tree_t* t = tree_named(all, n, name);
    repod_apps_lock();
    if (!t) rc = inst_package(put(p, SYS_EXTRAS "/%s.bpk", name), msg, mcap);     /* (an example) */
    else {
        uint32_t len;
        pkg_info_t info;
        int had = kind(put(p, PKG_DIR "/%s", name)) != 0;
        names_set(IMAGE_SKIPS, name, 0);
        rc = tree_link(t);
        tree_links(all, n, name);
        memset(&info, 0, sizeof(info));
        char* mf = slurp(put(p, PKG_DIR "/%s/manifest", name), &len);
        if (mf) bpk_manifest(mf, len, &info);
        else rc = -1;
        free(mf);
        if (rc) snprintf(msg, (size_t)mcap, "%s cannot be read from the image (%s)", name, strerror(errno));
        else snprintf(msg, (size_t)mcap, "%s %s %s (%s app) - %s", had ? "reinstalled" : "installed", info.title, info.version, info.type,
                      !strcmp(info.type, "gui") ? "open it from Apps on the desktop" : "type its name to run it");
    }
    repod_apps_unlock();
    if (t && !rc) {
        copy_soon(name);
        repod_apps_lock();
        wipe(beside(p, put((char[PATHN]){ "" }, PKG_DIR "/%s", name), ".was"));
        if (t->folder[0]) wipe(beside(p, t->folder, ".was"));
        repod_apps_unlock();
    }
    free(all);
    return rc;
}
