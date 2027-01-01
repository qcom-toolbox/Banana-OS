/* SPDX-License-Identifier: GPL-3.0-or-later */
/* repod: the package repositories, a service of init's (apps/init/repod.svc).
 * apt and the App Store ask the kernel (repo_install...: banana_api.h), which
 * checks who may and passes the call on in /dev/repo (kernel/repodev.h). This
 * fetches the lists, checks their signatures, works out what is needed,
 * downloads it, checks it, and installs it (inst.c); it removes apps too.
 * kernel/repo.c does the first part, the same source as in the 32-bit kernel;
 * what it calls is here. Each call has a thread; one lock for all of repo.c's
 * data, one for /apps (taken while the first is held, never the other way). */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <banana.h>
#include "bpk.h"
#include "files.h"
#include "fs.h"
#include "image.h"
#include "kstring.h"
#include "repo.h"
#include "sha256.h"
#include "inst.h"
#include "repod.h"

#define ARCHIVES "/var/cache/pkg/archives"
#define PART     ARCHIVES "/download.bpk"       /* (one install at a time) */
#define MAX_LIST (16u << 20)
#define MAX_PKG  (1024u << 20)

static int             g_dev = -1;
static pthread_mutex_t g_big = PTHREAD_MUTEX_INITIALIZER, g_apps = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local unsigned t_id;             /* the call this thread does */
static _Thread_local int      t_stop;
static uint32_t        g_gen = 1;               /* moves when the lists or the sources did */
static char            g_ours[PKG_NAME_MAX];    /* the package comes with the system: its name (image.h) */

static void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char* fmt, ...) {
    char when[32], line[400];
    time_t t = time(NULL);
    struct tm tm;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    localtime_r(&t, &tm);
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm);
    printf("%s %s\n", when, line);
    fflush(stdout);
}

void repod_lock(void) { pthread_mutex_lock(&g_big); }
void repod_unlock(void) { pthread_mutex_unlock(&g_big); }

void repod_status(int pct, const char* text) {
    char b[256];
    int n = snprintf(b, sizeof(b), "status %u %d %s", t_id, pct, text);
    if (n >= (int)sizeof(b)) n = sizeof(b) - 1;
    if (write(g_dev, b, (size_t)n) < 0 && errno == ECANCELED) t_stop = 1;
}
int repod_stopped(void) { return t_stop; }

/* ── files, as repo.c wants them (fs.h; the rest: kport/kfs.c) ── */

int fs_mkdir_p(const char* path) {
    char p[FS_PATH_LEN];
    snprintf(p, sizeof(p), "%s", path);
    for (char* c = p + 1; ; c++) {
        if (*c && *c != '/') continue;
        char end = *c;
        *c = 0;
        if (mkdir(p, 0755) != 0 && errno != EEXIST) return -1;
        if (!end) return 0;
        *c = end;
    }
}

/* (a new file in its place: never half of one) */
int fs_write_path(const char* path, const void* data, uint32_t len) {
    char p[FS_PATH_LEN + 8];
    snprintf(p, sizeof(p), "%s.new", path);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644), bad = fd < 0;
    for (uint32_t at = 0; !bad && at < len;) {
        ssize_t n = write(fd, (const char*)data + at, len - at);
        if (n <= 0) bad = 1;
        else at += (uint32_t)n;
    }
    if (fd >= 0 && close(fd) != 0) bad = 1;
    if (!bad && rename(p, path) != 0) bad = 1;
    if (bad) { int e = errno; say("%s: %s", path, strerror(e)); unlink(p); errno = e; return -1; }
    g_gen++;
    return 0;
}

void fs_delete(const char* path, int recursive) { (void)recursive; if (unlink(path) == 0) g_gen++; }
uint32_t fs_generation(void) { return g_gen; }

/* ── what is installed (pkg.h) ── */

int pkg_get(const char* name, pkg_info_t* out) {
    char p[FS_PATH_LEN];
    if (!bpk_valid_name(name)) return -1;
    snprintf(p, sizeof(p), PKG_DIR "/%s/manifest", name);
    int fi = fs_find_file(p);
    fs_file_t* f = fi >= 0 ? fs_get_file(fi) : NULL;
    if (!f || !f->content) return -1;
    memset(out, 0, sizeof(*out));
    bpk_manifest(f->content, f->size, out);
    kstrlcpy(out->name, name, sizeof(out->name));
    snprintf(p, sizeof(p), PKG_DIR "/%s/app-x86_64", name);
    out->has_x86_64 = access(p, F_OK) == 0;
    return 0;
}

int pkg_list(pkg_info_t* out, int max) {
    DIR* d = opendir(PKG_DIR);
    struct dirent* e;
    int n = 0;
    while (d && n < max && (e = readdir(d)))
        if (pkg_get(e->d_name, &out[n]) == 0 && strcmp(out[n].type, "driver")) n++;
    if (d) closedir(d);
    return n;
}

/* ── what is installed changes (inst.h) ── */

void sys_log(const char* fmt, ...) {
    char line[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    say("%s", line);
}

int sys_swap(const char* neu, const char* at_, const char* old) {
    char b[3 * PATHN];
    int n = snprintf(b, sizeof(b), "swap %s\n%s\n%s", neu, at_, old);
    if (n >= (int)sizeof(b)) { errno = ENAMETOOLONG; return -1; }
    return write(g_dev, b, (size_t)n) == n ? 0 : -1;
}

void sys_notify(const char* text) {
    char b[300];
    int n = snprintf(b, sizeof(b), "notify %s", text);
    if (write(g_dev, b, (size_t)n) < 0) say("%s", text);
}

void repod_apps_lock(void) { pthread_mutex_lock(&g_apps); }
void repod_apps_unlock(void) { pthread_mutex_unlock(&g_apps); }

/* (its process is the kernel's to start: /proc/hw/ctl, kernel/hwctl.c) */
int sys_driver(const char* name, char* err, int ecap) {
    char b[FS_PATH_LEN];
    int fd = open("/proc/hw/ctl", O_RDWR | O_CLOEXEC), n = snprintf(b, sizeof(b), "driver-load " PKG_DIR "/%s/driver-x86_64 %s", name, name);
    int ok = fd >= 0 && write(fd, b, (size_t)n) == n;
    snprintf(err, (size_t)ecap, "%s", strerror(errno));
    if (fd >= 0 && !ok && lseek(fd, 0, SEEK_SET) == 0) {
        ssize_t k = read(fd, b, sizeof(b) - 1);
        if (k > 0) { b[k] = 0; b[strcspn(b, "\n")] = 0; snprintf(err, (size_t)ecap, "%s", b); }
    }
    if (fd >= 0) close(fd);
    return ok ? 0 : -1;
}

int sys_in_ram(void) {
    static int ram = 1;                           /* (the live system's files go to the disk once it has installed one) */
    char l[128];
    if (!ram) return 0;
    FILE* f = fopen("/proc/mounts", "re");
    ram = f && fgets(l, sizeof(l), f) && !strncmp(l, "rootfs ", 7);
    if (f) fclose(f);
    return ram;
}

void sys_copying(uint32_t done, uint32_t all) {
    char b[48];
    int n = snprintf(b, sizeof(b), "copying %u %u\n", (unsigned)done, (unsigned)all);
    if (write(g_dev, b, (size_t)n) < 0) return;   /* (the bar stands still) */
}

static int install_file(const char* path, char* msg, int mcap) {
    pthread_mutex_lock(&g_apps);
    int rc = inst_package(path, msg, mcap);
    pthread_mutex_unlock(&g_apps);
    say("%s", msg);
    return rc;
}

int pkg_remove(const char* name, char* msg, int mcap) {
    pthread_mutex_lock(&g_apps);
    int rc = inst_remove(name, msg, mcap);
    pthread_mutex_unlock(&g_apps);
    if (!rc) say("%s", msg);
    return rc;
}

/* "Banana OS version 0.6 (...) (build 611, 6ac10d4) ..." */
const char* repod_system_build(void) {
    static char b[24];
    char l[300] = "";
    if (b[0]) return b;
    FILE* f = fopen("/proc/version", "r");
    if (f && !fgets(l, sizeof(l), f)) l[0] = 0;
    if (f) fclose(f);
    const char* p = strstr(l, "(build ");
    snprintf(b, sizeof(b), "%.*s", p ? (int)strcspn(p + 7, ",) ") : 3, p ? p + 7 : "dev");
    return b;
}

/* ── downloads ── */

/* a file of this computer (file://): its bytes to sink */
static int local(const char* path, int (*sink)(void*, const uint8_t*, uint32_t), void* ctx, char* err, int ecap) {
    static uint8_t b[65536];                    /* (the lock is held) */
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(err, (size_t)ecap, "%s: no such file", path);
        if (fd >= 0) close(fd);
        return -1;
    }
    ssize_t n;
    int rc = 0;
    while (!rc && (n = read(fd, b, sizeof(b))) != 0) {
        if (n < 0) { snprintf(err, (size_t)ecap, "%s: %s", path, strerror(errno)); rc = -1; }
        else if (sink(ctx, b, (uint32_t)n) != 0) { snprintf(err, (size_t)ecap, "too big, or no room for it"); rc = -1; }
    }
    close(fd);
    return rc;
}

static int bring(const char* url, const char* what, int (*sink)(void*, const uint8_t*, uint32_t), void* ctx, char* err, int ecap) {
    if (!strncmp(url, "file://", 7)) return local(url + 7, sink, ctx, err, ecap);
    repod_unlock();
    int rc = get_url(url, what, sink, ctx, err, ecap);
    repod_lock();
    return rc;
}

typedef struct { char* d; uint32_t n, cap; } mem_t;
static int to_mem(void* ctx, const uint8_t* d, uint32_t n) {
    mem_t* m = ctx;
    if (n > MAX_LIST - m->n) return -1;
    if (m->n + n + 1 > m->cap) {
        uint32_t cap = (m->n + n + 1) * 2;
        char* p = realloc(m->d, cap);
        if (!p) return -1;
        m->d = p;
        m->cap = cap;
    }
    memcpy(m->d + m->n, d, n);
    m->n += n;
    m->d[m->n] = 0;
    return 0;
}

int repod_fetch(const char* url, const char* what, char** data, uint32_t* len, char* err, int ecap) {
    mem_t m = { calloc(1, 1), 0, 1 };
    if (!m.d || bring(url, what, to_mem, &m, err, ecap) != 0) { free(m.d); return -1; }
    *data = m.d;
    *len = m.n;
    return 0;
}

typedef struct { int fd; uint32_t n; sha256_ctx_t h; } file_t;
static int to_file(void* ctx, const uint8_t* d, uint32_t n) {
    file_t* f = ctx;
    if (n > MAX_PKG - f->n) return -1;
    sha256_update(&f->h, d, n);
    f->n += n;
    while (n) {
        ssize_t w = write(f->fd, d, n);
        if (w <= 0) return -1;
        d += w;
        n -= (uint32_t)w;
    }
    return 0;
}

int repod_get(const char* url, const char* what, uint32_t* len, uint8_t hash[32], char* err, int ecap) {
    g_ours[0] = 0;
    if (!strncmp(url, "builtin:", 8)) {
        const char* n = strrchr(url, '/') ? strrchr(url, '/') + 1 : url + 8;
        size_t l = strlen(n);
        if (l < 5 || l - 4 >= sizeof(g_ours)) { snprintf(err, (size_t)ecap, "%s: no such package", url); return -1; }
        snprintf(g_ours, sizeof(g_ours), "%.*s", (int)l - 4, n);
        return 0;
    }
    fs_mkdir_p(ARCHIVES);
    chmod(ARCHIVES, 0700);
    file_t f;
    f.n = 0;
    f.fd = open(PART, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (f.fd < 0) { snprintf(err, (size_t)ecap, PART ": %s", strerror(errno)); return -1; }
    sha256_init(&f.h);
    int rc = bring(url, what, to_file, &f, err, ecap);
    if (close(f.fd) != 0 && !rc) { snprintf(err, (size_t)ecap, PART ": %s", strerror(errno)); rc = -1; }
    if (rc) { unlink(PART); return -1; }
    sha256_final(&f.h, hash);
    *len = f.n;
    return 0;
}

int repod_put(char* msg, int mcap) {
    int rc;
    repod_unlock();
    if (g_ours[0]) {
        char name[PKG_NAME_MAX];                    /* (the lock is not held) */
        strcpy(name, g_ours);
        rc = image_install(name, msg, mcap);
        say("%s", msg);
    } else rc = install_file(PART, msg, mcap);
    repod_lock();
    repod_drop();
    return rc < 0 ? -1 : 0;
}

void repod_drop(void) { unlink(PART); }

/* ── the calls ── */

/* what there is for this computer, given to the kernel (repo_list) */
static void publish(void) {
    static uint32_t gen;
    if (gen == g_gen) return;
    int n = repo_count(), k = 0;
    char* b = calloc(1, 5 + (size_t)(n + 1) * sizeof(banana_pkg_t));
    if (!b) return;
    memcpy(b, "list\n", 5);
    for (int i = 0; i < n; i++) {
        const repo_pkg_t* p = repo_at(i);
        if (!p || p != repo_candidate(p->name)) continue;           /* (an older version, another CPU's) */
        banana_pkg_t o;
        memset(&o, 0, sizeof(o));
#define F(f) kstrlcpy(o.f, p->f, sizeof(o.f))
        F(name); F(title); F(version); F(type); F(category); F(description); F(author); F(depends);
#undef F
        o.size = p->size;
        o.flags = BANANA_PKG_AVAILABLE;
        memcpy(b + 5 + (size_t)k++ * sizeof(o), &o, sizeof(o));
    }
    size_t len = 5 + (size_t)k * sizeof(banana_pkg_t);
    if (write(g_dev, b, len) == (ssize_t)len) gen = g_gen;
    else say("the list of %d packages: %s", k, strerror(errno));
    free(b);
}

/* changed by hand meanwhile? */
static void look(void) {
    static long long was;
    long long now = 0;
    char p[FS_PATH_LEN];
    struct stat st;
    if (stat(REPO_SOURCES, &st) == 0) now = (long long)st.st_mtime * 31 + (long long)st.st_size * 7 + (long long)st.st_ino + 1;
    DIR* d = opendir(REPO_LISTS);
    for (struct dirent* e; d && (e = readdir(d));) {
        if (e->d_name[0] == '.' || snprintf(p, sizeof(p), REPO_LISTS "/%s", e->d_name) >= (int)sizeof(p) || stat(p, &st) != 0) continue;
        now += (long long)st.st_mtime * 1000003 + (long long)st.st_size * 7919 + (long long)st.st_ino * 31 + 1;
    }
    if (d) closedir(d);
    if (now != was) { was = now; g_gen++; }
}

/* (repo.c tells each step) */
static void step(void* ctx, const char* line) { (void)ctx; say("%s", line); }

static int call(char* verb, char** arg, char* out, int cap) {
    if (!strcmp(verb, "update")) return repo_update(step, NULL, out, cap);
    if (!strcmp(verb, "upgrade")) return repo_upgrade(step, NULL, out, cap);
    if (!strcmp(verb, "install")) return repo_install(arg[0], arg[1][0] == '1', step, NULL, out, cap);
    if (!strcmp(verb, "remove")) return repo_remove(arg[0], out, cap);
    if (!strcmp(verb, "icon")) return repo_icon(arg[0], out, cap);
    if (!strcmp(verb, "addsource")) return repo_add_source(arg[0], arg[1][0] ? arg[1] : NULL, arg[2][0] == '1', out, cap);
    if (!strcmp(verb, "rmsource")) return repo_remove_source(arg[0], out, cap);
    if (!strcmp(verb, "sources")) {
        static repo_source_t s[16];
        int n = repo_sources(s, 16), at = 0;
        for (int i = 0; i < n && at < cap; i++) at += snprintf(out + at, (size_t)(cap - at), "%s\t%d\t%d\n", s[i].url, s[i].has_key > 0, s[i].trusted);
        return n;
    }
    snprintf(out, (size_t)cap, "unknown call %s", verb);
    return -1;
}

static void* work(void* p) {
    char *rq = p, *arg[3] = { "", "", "" }, *save = NULL;
    char out[8000], b[8100];
    unsigned id = (unsigned)strtoul(rq, &save, 10);
    char* verb = *save == ' ' ? save + 1 : save;
    char* l = strchr(verb, '\n');
    for (int i = 0; l && i < 3; i++) {
        *l++ = 0;
        if (!*l) break;
        arg[i] = l;
        l = strchr(l, '\n');
    }
    if (l) *l = 0;
    t_id = id;
    t_stop = 0;
    out[0] = 0;
    int rc;
    if (!strcmp(verb, "installfile")) rc = install_file(arg[0], out, sizeof(out));       /* (nothing of a repository's) */
    else if (!strcmp(verb, "settle")) { rc = image_settle(out, sizeof(out)); say("%s", out); }
    else if (!strcmp(verb, "next")) { rc = image_next(out, sizeof(out)); say("%s", out); }
    else {
        repod_lock();
        look();
        rc = call(verb, arg, out, sizeof(out));
        if (rc < 0 && strcmp(verb, "icon")) say("%s %s: %s", verb, arg[0], out);
        else if (!strcmp(verb, "update") || !strcmp(verb, "upgrade")) say("%s: %s", verb, out);
        publish();
        repod_unlock();
    }
    int n = snprintf(b, sizeof(b), "done %u %d\n%s", id, rc, out);
    if (write(g_dev, b, (size_t)n) < 0) say("%s: the answer: %s", verb, strerror(errno));
    free(rq);
    return NULL;
}

int main(int argc, char** argv) {
    char b[1024];
    if (argc == 3 && !strcmp(argv[1], "--get")) return get_main(argv[2]);
    if (argc >= 2 && (!strcmp(argv[1], "--copy") || !strcmp(argv[1], "--next") || !strcmp(argv[1], "--check"))) return image_main(argc - 1, argv + 1);
    signal(SIGPIPE, SIG_IGN);
    umask(022);
    g_dev = open("/dev/repo", O_RDWR | O_CLOEXEC);
    if (g_dev < 0) {
        fprintf(stderr, "repod: /dev/repo: %s\n", errno == EBUSY ? "another one has it" : errno == EACCES ? "only root (service repod start)" : strerror(errno));
        return 1;
    }
    unlink(PART);
    inst_recover();
    repod_lock();
    repo_builtin_refresh();
    look();
    publish();
    repod_unlock();
    say("%d packages known", repo_count());
    int fd = open("/run/repod.pid", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { dprintf(fd, "%d\n", (int)getpid()); close(fd); }
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 256u << 10);
    image_start();
    for (;;) {
        struct pollfd p = { g_dev, POLLIN, 0 };
        if (poll(&p, 1, -1) < 0) { if (errno == EINTR) continue; perror("repod: poll"); return 1; }
        if (!p.revents) continue;
        ssize_t n = read(g_dev, b, sizeof(b) - 1);
        if (n <= 0) continue;
        b[n] = 0;
        pthread_t t;
        char* rq = strdup(b);
        if (!rq || pthread_create(&t, &at, work, rq) != 0) {
            int k = snprintf(b, sizeof(b), "done %lu -1\nout of memory", strtoul(b, NULL, 10));
            if (write(g_dev, b, (size_t)k) < 0) say("%s", strerror(errno));
            free(rq);
        }
    }
}
