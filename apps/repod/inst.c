/* SPDX-License-Identifier: GPL-3.0-or-later */
/* inst.c: packages installed and removed (inst.h; the format: kernel/pkg.h).
 *
 * A package is read from its file a piece at a time, never whole in memory,
 * and made complete beside what it replaces: /apps/.NAME.new, and for its
 * unpack= ZIP .LEAF.new next to the folder that goes to. Only then do they
 * take their places, a rename each; what was there is .NAME.old meanwhile.
 * /apps/NAME comes last: while it is there, the app is all there. So a
 * package that cannot be written (a full disk, a damaged one) leaves the old
 * version as it was, and a power cut leaves one of the two (inst_recover).
 * .NAME.old exists from before the first of those renames until everything
 * is done, empty when nothing was replaced; .NAME.gone is an app on its way
 * out. (None of these are apps' names: those have no dot.) */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "bpk.h"
#include "crc32c.h"
#include "deflate.h"
#include "fs.h"
#include "inflate.h"
#include "inst.h"

#define PATHN    (FS_PATH_LEN + 64)
#define LICENSES "/usr/share/licenses/"
#define PIECE    (256u << 10)
#define TAB_MAX  (8u + BPK_MAX_FILES * BPK_ENT_SIZE)
#define MF_MAX   (256u << 10)
#define ZDIR_MAX (64u << 20)

const char* inst_root = "";

/* ── files ───────────────────────────────────────────────────────── */

/* a path made of its pieces ("" when it is too long: every call fails) */
static char* put(char* out, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static char* put(char* out, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, PATHN, fmt, ap);
    va_end(ap);
    if (n < 0 || n >= PATHN) out[0] = 0;
    return out;
}

/* the system's path p, where it really is */
typedef struct { char s[PATHN + 256]; } real_t;
static const char* at(const char* p, real_t* r) {
    if (!inst_root[0] || !p[0]) return p;
    snprintf(r->s, sizeof(r->s), "%s%s", inst_root, p);
    return r->s;
}
#define AT(p) at(p, &(real_t){ "" })

/* 'd', 'f', 'l' (a link itself), '?'; 0: nothing there */
static int kind(const char* p) {
    struct stat st;
    if (lstat(AT(p), &st) != 0) return 0;
    return S_ISDIR(st.st_mode) ? 'd' : S_ISREG(st.st_mode) ? 'f' : S_ISLNK(st.st_mode) ? 'l' : '?';
}

static int make_dirs(const char* path) {
    char p[PATHN];
    put(p, "%s", path);
    if (!p[0]) { errno = ENAMETOOLONG; return -1; }
    for (char* c = p + 1; ; c++) {
        if (*c && *c != '/') continue;
        char end = *c;
        *c = 0;
        if (mkdir(AT(p), 0755) != 0 && errno != EEXIST) return -1;
        if (!end) return 0;
        *c = end;
    }
}

static int parent_dirs(const char* path) {
    char p[PATHN];
    put(p, "%s", path);
    char* s = strrchr(p, '/');
    if (!s || s == p) return 0;
    *s = 0;
    return kind(p) == 'd' ? 0 : make_dirs(p);
}

/* path and all that is in it: 0, or -1 */
static int wipe(const char* path) {
    int k = kind(path);
    if (!k) return 0;
    if (k != 'd') return unlink(AT(path));
    for (int again = 1; again;) {                     /* (a folder changed while it is read: read again) */
        DIR* d = opendir(AT(path));
        struct dirent* e;
        again = 0;
        while (d && (e = readdir(d))) {
            char p[PATHN];
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (put(p, "%s/%s", path, e->d_name)[0] && wipe(p) == 0) again = 1;
        }
        if (d) closedir(d);
        if (rmdir(AT(path)) == 0) return 0;
    }
    return -1;
}

static int move(const char* from, const char* to) {
    real_t a, b;
    return rename(at(from, &a), at(to, &b));
}

/* a small file (a manifest), NUL at its end: malloc'd, or NULL */
static char* slurp(const char* path, uint32_t* len) {
    struct stat st;
    int fd = open(AT(path), O_RDONLY | O_CLOEXEC);
    char* b = NULL;
    *len = 0;
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size < MF_MAX && (b = malloc((size_t)st.st_size + 1))) {
        ssize_t n;
        while (*len < (uint32_t)st.st_size && (n = read(fd, b + *len, (size_t)st.st_size - *len)) > 0) *len += (uint32_t)n;
        b[*len] = 0;
    }
    if (fd >= 0) close(fd);
    return b;
}

static int read_at(int fd, uint64_t off, void* b, uint32_t n) {
    if (lseek(fd, (off_t)off, SEEK_SET) < 0) return -1;
    for (uint32_t k = 0; k < n;) {
        ssize_t r = read(fd, (char*)b + k, n - k);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { if (!r) errno = EIO; return -1; }
        k += (uint32_t)r;
    }
    return 0;
}

static int write_all(int fd, const uint8_t* d, uint32_t n) {
    while (n) {
        ssize_t w = write(fd, d, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { if (!w) errno = ENOSPC; return -1; }
        d += w;
        n -= (uint32_t)w;
    }
    return 0;
}

/* a new file of len bytes, to be written from its start. In RAM it is made
 * of its size at once: growing it would copy it over and over */
static int new_file(const char* path, uint32_t len) {
    int fd = open(AT(path), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0 && len > PIECE && sys_in_ram() && ftruncate(fd, (off_t)len) != 0) { int e = errno; close(fd); errno = e; return -1; }
    return fd;
}

/* ── what a manifest asks for ────────────────────────────────────── */

/* "unpack=<file>:<folder>": a ZIP of the package's that is unpacked into a
 * folder of the system's (OpenJDK: hundreds of files in folders, more than a
 * package holds). The folder is the package's: replaced on an upgrade,
 * deleted with it - so only one of its own under /usr. 1 (file, dest),
 * 0 (none), -1 (not allowed) */
static int unpack_spec(const char* mf, uint32_t len, char file[BPK_ENT_NAME], char dest[PATHN]) {
    char v[FS_PATH_LEN];
    file[0] = dest[0] = 0;
    bpk_get(mf, len, "unpack", v, sizeof(v));
    if (!v[0]) return 0;
    char* c = strchr(v, ':');
    if (!c) return -1;
    *c = 0;
    if (strlen(v) >= BPK_ENT_NAME) return -1;
    strcpy(file, v);
    put(dest, "%s", c + 1);
    size_t n = strlen(dest);
    while (n > 1 && dest[n - 1] == '/') dest[--n] = 0;
    if (!file[0] || strchr(file, '/') || !strcmp(file, "manifest")) return -1;
    if (strncmp(dest, "/usr/", 5) || !dest[5] || strstr(dest, "..") || strstr(dest, "//") || strstr(dest, "/.")) return -1;
    /* (/bin's other names: a package's commands are bin=, its folder there would hide or replace the system's) */
    const char* sub = dest + 5;
    int l = !strncmp(sub, "sbin", 4) ? 4 : !strncmp(sub, "bin", 3) ? 3 : 0;
    if (l && (!sub[l] || sub[l] == '/')) return -1;
    return 1;
}

/* the folder beside dest: /usr/x/.LEAF<ext> */
static char* beside(char out[PATHN], const char* dest, const char* ext) {
    const char* s = strrchr(dest, '/');
    if (!s) { out[0] = 0; return out; }
    return put(out, "%.*s/.%s%s", (int)(s - dest), dest, s + 1, ext);
}

/* the unpack= folder of the app that is (or was) in dir: 1, 0 */
static int unpacked_of(const char* dir, char dest[PATHN]) {
    char p[PATHN], file[BPK_ENT_NAME];
    uint32_t len;
    char* mf = slurp(put(p, "%s/manifest", dir), &len);
    int r = mf ? unpack_spec(mf, len, file, dest) : 0;
    free(mf);
    if (r <= 0) dest[0] = 0;
    return r > 0;
}

static int link_name_ok(const char* n, int l) {
    if (l < 1 || l > 32 || (l <= 2 && n[0] == '.')) return 0;
    for (int i = 0; i < l; i++) {
        char c = n[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_' || c == '.' || c == '+' || c == '[')) return 0;
    }
    return 1;
}

/* the links a package has: "bin=<name>[,<name>...]" - /bin/<name>, to
 * /apps/<app>/<name> when the package has a file of that name (one of
 * several programs: findutils' xargs), else to /apps/<app>/app-x86_64 - and
 * "lib=" the same in /lib, only for a file the package has. A console app
 * without bin= is a command by its own name, if nothing else is (.weak) */
typedef struct { char path[40]; int lib, weak; } lnk_t;
typedef struct { lnk_t* v; int n; } lnks_t;

static void links_add(lnks_t* l, const char* mf, uint32_t len, const char* key) {
    char* v = malloc(4096);                           /* (coreutils: 105 commands) */
    if (!v) return;
    bpk_get(mf, len, key, v, 4096);
    for (char* p = v; *p;) {
        char* e = p;
        while (*e && *e != ',') e++;
        int n = (int)(e - p);
        while (n && p[n - 1] == ' ') n--;
        lnk_t* m = link_name_ok(p, n) ? realloc(l->v, (size_t)(l->n + 1) * sizeof(*m)) : NULL;
        if (m) {
            l->v = m;
            snprintf(m[l->n].path, sizeof(m[l->n].path), "/%s/%.*s", key, n, p);
            m[l->n].lib = key[0] == 'l';
            m[l->n++].weak = 0;
        }
        p = *e ? e + 1 : e;
        while (*p == ' ') p++;
    }
    free(v);
}

static lnks_t links_of(const char* app, const char* mf, uint32_t len) {
    lnks_t l = { NULL, 0 };
    pkg_info_t info;
    if (!mf) return l;
    memset(&info, 0, sizeof(info));
    bpk_manifest(mf, len, &info);
    links_add(&l, mf, len, "bin");
    if (!l.n && !strcmp(info.type, "console")) {
        char one[48];
        int n = snprintf(one, sizeof(one), "bin=%s\n", app);
        links_add(&l, one, (uint32_t)n, "bin");
        if (l.n) l.v[0].weak = 1;
    }
    links_add(&l, mf, len, "lib");
    return l;
}

/* is link one of app's? */
static int ours(const char* app, const char* link) {
    char to[PATHN], pre[48];
    ssize_t n = readlink(AT(link), to, sizeof(to) - 1);
    if (n <= 0) return 0;
    to[n] = 0;
    n = snprintf(pre, sizeof(pre), PKG_DIR "/%s/", app);
    return !strncmp(to, pre, (size_t)n);
}

/* link -> target, in one step whatever was there (/bin/bash is never missing) */
static void link_to(const char* app, const char* link, const char* target) {
    char have[PATHN], tmp[PATHN];
    int k = kind(link);
    if (k == 'd') { sys_log("%s: %s is a folder - not replaced", app, link); return; }
    ssize_t n = k == 'l' ? readlink(AT(link), have, sizeof(have) - 1) : -1;
    if (n > 0 && (have[n] = 0, !strcmp(have, target))) return;
    beside(tmp, link, ".new");
    parent_dirs(link);
    unlink(AT(tmp));
    if (symlink(target, AT(tmp)) != 0 || move(tmp, link) != 0) sys_log("%s: %s: %s", app, link, strerror(errno));
}

/* app's links as its manifest wants them, those of the version before that
 * it no longer has gone (mf NULL: all gone) */
static void links_sync(const char* app, const char* mf, uint32_t len, const char* was, uint32_t wlen) {
    lnks_t l = links_of(app, mf, len), o = links_of(app, was, wlen);
    for (int i = 0; i < o.n; i++) {
        int keep = 0;
        for (int k = 0; k < l.n; k++) keep |= !strcmp(l.v[k].path, o.v[i].path);
        if (!keep && ours(app, o.v[i].path)) unlink(AT(o.v[i].path));
    }
    for (int i = 0; i < l.n; i++) {
        char t[PATHN];
        if (l.v[i].weak && kind(l.v[i].path) && !ours(app, l.v[i].path)) continue;
        if (kind(put(t, PKG_DIR "/%s/%s", app, l.v[i].path + 5)) != 'f') {
            if (l.v[i].lib) continue;
            put(t, PKG_DIR "/%s/app-x86_64", app);
        }
        chmod(AT(t), 0755);
        link_to(app, l.v[i].path, t);
    }
    free(l.v);
    free(o.v);
}

/* its licences where Linux keeps them, /usr/share/licenses/<name>/: links to
 * those it carries (COPYING, LICENSE, NOTICE... at the top of its folder:
 * ports/port.sh puts the upstream source's there), and to the LICENSES
 * folder of what it unpacked (java.bpk: /usr/java/LICENSES) */
static int licence_name(const char* n) {
    static const char* const PRE[] = { "COPYING", "LICENSE", "LICENCE", "NOTICE", "COPYRIGHT", "THIRD_PARTY", "THIRD-PARTY" };
    for (unsigned i = 0; i < sizeof(PRE) / sizeof(PRE[0]); i++) if (!strncasecmp(n, PRE[i], strlen(PRE[i]))) return 1;
    return 0;
}

static void licences_drop(const char* app) {
    char d[PATHN], p[PATHN];
    put(d, LICENSES "%s", app);
    DIR* dir = opendir(AT(d));
    if (!dir) return;
    struct dirent* e;
    while ((e = readdir(dir))) if (put(p, "%s/%s", d, e->d_name)[0] && kind(p) == 'l') unlink(AT(p));
    closedir(dir);
    rmdir(AT(d));                                     /* (not when something else is in it) */
}

static void licences_add(const char* app, const char* udest) {
    char from[PATHN], to[PATHN];
    DIR* dir = opendir(AT(put(from, PKG_DIR "/%s", app)));
    struct dirent* e;
    while (dir && (e = readdir(dir))) {
        put(from, PKG_DIR "/%s/%s", app, e->d_name);
        if (licence_name(e->d_name) && kind(from) == 'f' && put(to, LICENSES "%s/%s", app, e->d_name)[0]) link_to(app, to, from);
    }
    if (dir) closedir(dir);
    if (udest[0] && kind(put(from, "%s/LICENSES", udest)) == 'd') link_to(app, put(to, LICENSES "%s/LICENSES", app), from);
}

/* ── a package being installed ───────────────────────────────────── */

typedef struct {
    int      fd, unpack, files;          /* files: that the ZIP gave */
    uint32_t size, count, ml;
    uint8_t* tab;
    char*    mf;
    uint8_t* buf;                        /* PIECE */
    FILE*    list;                       /* .files: "crc32c size name" of each, for `pkg verify` */
    pkg_info_t info;
    char     ufile[BPK_ENT_NAME];
    char     dir[PATHN], ndir[PATHN], odir[PATHN];             /* /apps/NAME, .NAME.new, .NAME.old */
    char     udest[PATHN], undir[PATHN], uodir[PATHN];         /* the same for the unpack= folder */
    char*    msg;
    int      mcap;
} job_t;

static int fail(job_t* j, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static int fail(job_t* j, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(j->msg, (size_t)j->mcap, fmt, ap);
    va_end(ap);
    return -1;
}

static const char* why_not(void) { return errno == ENOSPC || errno == EIO ? "the disk is full, or failed" : strerror(errno); }

static uint8_t* entry(const job_t* j, uint32_t i) { return j->tab + 8 + i * BPK_ENT_SIZE; }

/* names only the installer writes */
static int reserved(const char* n) {
    static const char* const R[] = { ".files", ".builtin", ".origin", ".auto" };
    for (unsigned i = 0; i < 4; i++) if (!strcmp(n, R[i])) return 1;
    for (; *n; n++) if ((unsigned char)*n < 32) return 1;
    return 0;
}

/* the package's table and manifest, checked */
static int open_package(job_t* j, const char* bpk) {
    struct stat st;
    j->fd = open(AT(bpk), O_RDONLY | O_CLOEXEC);
    if (j->fd < 0) return fail(j, errno == ENOENT ? "no such file" : "cannot read the file");
    if (fstat(j->fd, &st) != 0 || !S_ISREG(st.st_mode)) return fail(j, "cannot read the file");
    if (st.st_size >= INT32_MAX) return fail(j, "the package is too big");
    j->size = (uint32_t)st.st_size;
    j->tab = calloc(1, TAB_MAX);
    j->buf = malloc(PIECE);
    if (!j->tab || !j->buf) return fail(j, "out of memory");
    if (read_at(j->fd, 0, j->tab, j->size < TAB_MAX ? j->size : TAB_MAX) != 0) return fail(j, "cannot read the file");
    if (bpk_check(j->tab, j->size, &j->count, j->msg, j->mcap) != 0) return -1;
    int has = 0, zip = 0;
    for (uint32_t i = 0; i < j->count; i++) {
        const char* n = (const char*)entry(j, i);
        uint32_t off = bpk_rd32(entry(j, i) + BPK_ENT_NAME), len = bpk_rd32(entry(j, i) + BPK_ENT_NAME + 4);
        if (reserved(n)) return fail(j, "package has unsafe file names");
        has |= !strcmp(n, "app-x86_64") || !strcmp(n, "driver-x86_64");
        if (strcmp(n, "manifest") || j->mf) continue;
        if (len >= MF_MAX || !(j->mf = malloc(len + 1))) return fail(j, "damaged package (its manifest)");
        if (read_at(j->fd, off, j->mf, len) != 0) return fail(j, "cannot read the file");
        j->mf[len] = 0;
        j->ml = len;
    }
    if (!j->mf) return fail(j, "the package has no manifest");
    bpk_manifest(j->mf, j->ml, &j->info);
    if (!bpk_valid_name(j->info.name)) return fail(j, "bad app name in the manifest (a-z, 0-9, - and _, at most 24)");
    if (!has) return fail(j, "%s has no x86_64 program (rebuild it with the SDK for both CPUs)", j->info.name);
    j->unpack = unpack_spec(j->mf, j->ml, j->ufile, j->udest);
    if (j->unpack < 0) { j->unpack = 0; return fail(j, "bad unpack= in the manifest (a file of the package : a folder under /usr)"); }
    for (uint32_t i = 0; j->unpack && i < j->count; i++) zip |= !strcmp((const char*)entry(j, i), j->ufile);
    if (j->unpack && !zip) return fail(j, "the package has no %s to unpack", j->ufile);
    put(j->dir, PKG_DIR "/%s", j->info.name);
    put(j->ndir, PKG_DIR "/.%s.new", j->info.name);
    put(j->odir, PKG_DIR "/.%s.old", j->info.name);
    if (j->unpack) { beside(j->undir, j->udest, ".new"); beside(j->uodir, j->udest, ".old"); }
    return 0;
}

/* len bytes at off of the package are the new file path */
static int copy_out(job_t* j, uint32_t off, uint32_t len, const char* name, const char* path) {
    char show[PATHN];
    uint32_t crc = 0;
    int fd = parent_dirs(path) == 0 ? new_file(path, len) : -1, bad = fd < 0;
    int prog = !strncmp(name, "app-", 4) || !strncmp(name, "driver-", 7);
    for (uint32_t k = 0; !bad && k < len;) {
        uint32_t n = len - k < PIECE ? len - k : PIECE;
        if (read_at(j->fd, off + k, j->buf, n) != 0) { close(fd); return fail(j, "cannot read the package (%s)", strerror(errno)); }
        /* the programs can be run - the package's own other ones too (an ELF
         * executable: OpenSSH's sshd-session, run by its path in /apps) */
        if (!k && n > 18 && !memcmp(j->buf, "\x7f" "ELF", 4) && (j->buf[16] == 2 || j->buf[16] == 3)) prog = 1;    /* (ET_EXEC, ET_DYN) */
        crc = crc32c(crc, j->buf, n);
        bad = write_all(fd, j->buf, n) != 0;
        k += n;
    }
    if (!bad && prog) bad = fchmod(fd, 0755) != 0;
    if (fd >= 0) {
        int e = errno;
        if (close(fd) != 0 && !bad) bad = 1;
        else errno = e;
    }
    if (bad) return fail(j, "cannot write %s (%s)", put(show, "%s/%s", j->dir, name), why_not());
    fprintf(j->list, "%08x %u %s\n", crc, len, name);
    return 0;
}

/* ── its ZIP ─────────────────────────────────────────────────────── */

static uint32_t le16(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8; }

typedef struct {
    int      in, out;
    uint32_t left, got, max, crc, crc32;  /* left: of the input; max: what it must come to */
} zfile_t;

static int z_in(void* ctx, uint8_t* b, int cap) {
    zfile_t* z = ctx;
    ssize_t n = read(z->in, b, z->left < (uint32_t)cap ? z->left : (uint32_t)cap);
    if (n < 0 || (!n && z->left)) return -1;
    z->left -= (uint32_t)n;
    return (int)n;
}

static int z_out(void* ctx, const uint8_t* d, uint32_t n) {
    zfile_t* z = ctx;
    if (n > z->max - z->got) return -1;
    z->got += n;
    z->crc = crc32c(z->crc, d, n);
    z->crc32 = crc32_update(z->crc32, d, n);
    return write_all(z->out, d, n);
}

/* an entry's name as a path: 0, or -1 (absolute, "..", nothing left of it) */
static int safe_name(const char* n, char out[PATHN]) {
    size_t at_ = 0;
    if (n[0] == '/' || (n[0] && n[1] == ':')) return -1;      /* "/etc/x", "C:/x" */
    while (*n) {
        size_t l = strcspn(n, "/");
        if (l == 2 && n[0] == '.' && n[1] == '.') return -1;
        if (l && !(l == 1 && n[0] == '.')) {
            if (l >= FS_NAME_LEN || at_ + l + 2 > PATHN) return -1;
            if (at_) out[at_++] = '/';
            memcpy(out + at_, n, l);
            at_ += l;
        }
        n += l;
        if (*n) n++;
    }
    out[at_] = 0;
    for (const char* c = out; *c; c++) if ((unsigned char)*c < 32) return -1;
    return at_ ? 0 : -1;
}

static time_t dos_time(uint32_t t, uint32_t d) {
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = 80 + (int)(d >> 9);
    tm.tm_mon = (int)(d >> 5 & 15) - 1;
    tm.tm_mday = (int)(d & 31);
    tm.tm_hour = (int)(t >> 11);
    tm.tm_min = (int)(t >> 5 & 63);
    tm.tm_sec = (int)(t & 31) * 2;
    return tm.tm_mon < 0 || tm.tm_mon > 11 || !tm.tm_mday ? 0 : timegm(&tm);
}

/* the entry at c of the central directory into undir */
static int unzip_one(job_t* j, uint32_t zoff, uint32_t zlen, const uint8_t* c) {
    char raw[PATHN], name[PATHN], path[PATHN];
    uint8_t h[30];
    uint32_t flags = le16(c + 8), how = le16(c + 10), nl = le16(c + 28), cs = bpk_rd32(c + 20), us = bpk_rd32(c + 24), lo = bpk_rd32(c + 42);
    if (nl >= sizeof(raw)) return fail(j, "cannot unpack %s: a name is too long", j->ufile);
    memcpy(raw, c + 46, nl);
    raw[nl] = 0;
    for (char* s = raw; *s; s++) if (*s == '\\') *s = '/';    /* (archives made on Windows) */
    if (safe_name(raw, name) != 0) return fail(j, "cannot unpack %s: %s: unsafe name", j->ufile, raw);
    put(path, "%s/%s", j->undir, name);
    if (nl && raw[strlen(raw) - 1] == '/') return make_dirs(path) == 0 ? 0 : fail(j, "cannot unpack %s into %s: %s", j->ufile, j->udest, why_not());
    if (flags & 1) return fail(j, "cannot unpack %s: %s is encrypted", j->ufile, name);
    if ((how && how != 8) || cs == ~0u || us == ~0u) return fail(j, "cannot unpack %s: %s: unsupported compression", j->ufile, name);
    if ((uint64_t)lo + 30 > zlen || read_at(j->fd, zoff + lo, h, 30) != 0 || bpk_rd32(h) != 0x04034B50u) return fail(j, "cannot unpack %s: %s is damaged", j->ufile, name);
    uint64_t from = (uint64_t)lo + 30 + le16(h + 26) + le16(h + 28);
    if (from + cs > zlen || (!how && cs != us)) return fail(j, "cannot unpack %s: %s is damaged", j->ufile, name);
    zfile_t z = { j->fd, -1, cs, 0, us, 0, 0 };
    errno = 0;
    z.out = parent_dirs(path) == 0 ? new_file(path, us) : -1;
    int r = z.out < 0 || lseek(j->fd, (off_t)(zoff + from), SEEK_SET) < 0 ? INFLATE_IO : 0;
    if (!r && how) r = inflate_raw(z_in, z_out, &z);
    while (!r && !how && z.left) {
        int n = z_in(&z, j->buf, PIECE);
        if (n <= 0 || z_out(&z, j->buf, (uint32_t)n) != 0) r = INFLATE_IO;
    }
    if (!r && (z.got != us || z.crc32 != bpk_rd32(c + 16))) r = INFLATE_BAD;
    if (z.out >= 0) {
        time_t t = dos_time(le16(c + 12), le16(c + 14));
        struct timespec ts[2] = { { t, 0 }, { t, 0 } };
        int e = errno;
        if (!r && t) futimens(z.out, ts);
        errno = e;
        if (close(z.out) != 0 && !r) r = INFLATE_IO;
    }
    if (r == INFLATE_IO && errno) return fail(j, "cannot unpack %s into %s: %s: %s", j->ufile, j->udest, name, why_not());
    if (r) return fail(j, "cannot unpack %s: %s is damaged", j->ufile, name);
    fprintf(j->list, "%08x %u %s/%s\n", z.crc, us, j->udest, name);
    j->files++;
    return 0;
}

static int unzip(job_t* j, uint32_t zoff, uint32_t zlen) {
    /* its end record: in the last 22 bytes and up to 64 KiB of comment */
    uint32_t tail = zlen < PIECE ? zlen : PIECE, n = 0, dlen = 0, doff = 0;
    int e = -1, rc = 0;
    if (make_dirs(j->undir) != 0) return fail(j, "cannot unpack %s into %s: %s", j->ufile, j->udest, why_not());
    if (read_at(j->fd, zoff + zlen - tail, j->buf, tail) != 0) return fail(j, "cannot read the package (%s)", strerror(errno));
    for (int i = (int)tail - 22; i >= 0 && e < 0; i--)
        if (bpk_rd32(j->buf + i) == 0x06054B50u && (uint32_t)i + 22 + le16(j->buf + i + 20) <= tail) e = i;
    if (e >= 0) { n = le16(j->buf + e + 10); dlen = bpk_rd32(j->buf + e + 12); doff = bpk_rd32(j->buf + e + 16); }
    if (e < 0 || n == 0xFFFF || (uint64_t)doff + dlen > zlen || dlen > ZDIR_MAX) return fail(j, "cannot unpack %s: not a ZIP archive, or damaged", j->ufile);
    uint8_t* d = malloc(dlen + 1u);
    if (!d) return fail(j, "out of memory");
    if (read_at(j->fd, zoff + doff, d, dlen) != 0) rc = fail(j, "cannot read the package (%s)", strerror(errno));
    for (uint32_t p = 0; !rc && n--;) {
        if ((uint64_t)p + 46 > dlen || bpk_rd32(d + p) != 0x02014B50u ||
            (uint64_t)p + 46 + le16(d + p + 28) + le16(d + p + 30) + le16(d + p + 32) > dlen) rc = fail(j, "cannot unpack %s: damaged (its directory)", j->ufile);
        else {
            rc = unzip_one(j, zoff, zlen, d + p);
            p += 46u + le16(d + p + 28) + le16(d + p + 30) + le16(d + p + 32);
        }
    }
    free(d);
    return rc;
}

/* ── the two together ────────────────────────────────────────────── */

/* everything of the package in ndir and undir */
static int write_new(job_t* j) {
    char p[PATHN];
    uint32_t zoff = 0, zlen = 0;
    if (wipe(j->ndir) != 0 || (j->unpack && wipe(j->undir) != 0) || make_dirs(j->ndir) != 0)
        return fail(j, "cannot create the app folder in /apps (%s)", strerror(errno));
    j->list = fopen(AT(put(p, "%s/.files", j->ndir)), "we");
    if (!j->list) return fail(j, "cannot create the app folder in /apps (%s)", strerror(errno));
    STEP();
    for (uint32_t i = 0; i < j->count; i++) {
        const char* n = (const char*)entry(j, i);
        uint32_t off = bpk_rd32(entry(j, i) + BPK_ENT_NAME), len = bpk_rd32(entry(j, i) + BPK_ENT_NAME + 4);
        if (j->unpack && !strcmp(n, j->ufile)) { zoff = off; zlen = len; continue; }
        if (copy_out(j, off, len, n, put(p, "%s/%s", j->ndir, n)) != 0) return -1;
    }
    STEP();
    if (j->unpack && unzip(j, zoff, zlen) != 0) return -1;
    int bad = ferror(j->list);
    bad |= fclose(j->list) != 0;
    j->list = NULL;
    return bad ? fail(j, "cannot write %s/.files (%s)", j->dir, why_not()) : 0;
}

/* the new folders in, the old ones out. -1: nothing changed (inst_recover) */
static int swap(job_t* j) {
    char oudest[PATHN], ouodir[PATHN], old[PATHN];
    int had = kind(j->dir) == 'd';
    uint32_t wl = 0;
    char* was = had ? slurp(put(old, "%s/manifest", j->dir), &wl) : NULL;
    unpacked_of(j->dir, oudest);
    wipe(j->odir);
    if (had) {
        /* (one of the image's, on the live system: its folders are no files of ours to keep) */
        if (oudest[0]) sys_detach(oudest);
        sys_detach(j->dir);
        had = kind(j->dir) == 'd';
    }
    if ((had ? move(j->dir, j->odir) : mkdir(AT(j->odir), 0755)) != 0) goto bad;
    STEP();
    /* the old version's folder, when it is not also the new one's */
    if (oudest[0] && strcmp(oudest, j->udest) && kind(oudest) && had) {
        wipe(beside(ouodir, oudest, ".old"));
        if (move(oudest, ouodir) != 0) goto bad;
    }
    STEP();
    if (j->unpack) {
        wipe(j->uodir);
        if (kind(j->udest) && (had && !strcmp(oudest, j->udest) ? move(j->udest, j->uodir) : wipe(j->udest)) != 0) goto bad;
        STEP();
        if (parent_dirs(j->udest) != 0 || move(j->undir, j->udest) != 0) goto bad;
        STEP();
    }
    if (move(j->ndir, j->dir) != 0) goto bad;
    STEP();
    links_sync(j->info.name, j->mf, j->ml, was, wl);
    licences_drop(j->info.name);
    licences_add(j->info.name, j->udest);
    STEP();
    if (j->unpack) wipe(j->uodir);
    if (oudest[0] && strcmp(oudest, j->udest)) wipe(beside(ouodir, oudest, ".old"));
    STEP();
    wipe(j->odir);
    free(was);
    return 0;
bad:
    fail(j, "cannot put %s in its place (%s)", j->dir, strerror(errno));
    free(was);
    return -1;
}

static void recover_one(const char* name);

int inst_package(const char* bpk, char* msg, int mcap) {
    job_t* j = calloc(1, sizeof(*j));
    if (!j) { snprintf(msg, (size_t)mcap, "out of memory"); return -1; }
    j->fd = -1;
    j->msg = msg;
    j->mcap = mcap;
    int rc = open_package(j, bpk), upgrade = 0;
    if (!rc) {
        const pkg_info_t* i = &j->info;
        upgrade = kind(j->dir) == 'd';
        rc = write_new(j);
        if (j->list) fclose(j->list);
        if (!rc) rc = swap(j);
        if (rc) recover_one(i->name);                 /* (the old version back) */
        char did[160], err[96] = "", more[80] = "";
        snprintf(did, sizeof(did), "%s %s%s %s", upgrade ? "upgraded" : "installed", !strcmp(i->type, "driver") ? "driver " : "", i->title, i->version);
        if (rc) ;
        else if (!strcmp(i->type, "driver"))          /* a driver: loaded right away (and at every boot) */
            snprintf(msg, (size_t)mcap, "%s - %s", did, sys_driver(i->name, err, sizeof(err)) == 0 ? "loaded (see: drivers)" : err);
        else {
            if (j->unpack) snprintf(more, sizeof(more), " - %d files in %.40s", j->files, j->udest);
            snprintf(msg, (size_t)mcap, "%s (%s app)%s - %s", did, i->type, more,
                     !strcmp(i->type, "gui") ? "open it from Apps on the desktop" : "type its name to run it");
        }
    }
    if (j->fd >= 0) close(j->fd);
    free(j->tab);
    free(j->buf);
    free(j->mf);
    free(j);
    return rc;
}

/* /apps/.NAME.gone: the rest of a removed app deleted */
static void bury(const char* gone) {
    char udest[PATHN];
    if (unpacked_of(gone, udest)) wipe(udest);
    STEP();
    wipe(gone);
}

int inst_remove(const char* name, char* msg, int mcap) {
    char dir[PATHN], gone[PATHN], udest[PATHN], p[PATHN];
    uint32_t len = 0;
    pkg_info_t info;
    if (banana_system_component(name)) { snprintf(msg, (size_t)mcap, "%s is an integrated OS component", name); return -1; }
    char* mf = bpk_valid_name(name) ? slurp(put(p, PKG_DIR "/%s/manifest", name), &len) : NULL;
    if (!mf) { snprintf(msg, (size_t)mcap, "%.40s is not installed", name); return -1; }
    memset(&info, 0, sizeof(info));
    bpk_manifest(mf, len, &info);
    put(dir, PKG_DIR "/%s", name);
    put(gone, PKG_DIR "/.%s.gone", name);
    unpacked_of(dir, udest);
    if (udest[0]) sys_detach(udest);
    if (sys_detach(dir) == 0 && udest[0]) wipe(udest);          /* (one of the image's: only what was put in its place is left) */
    wipe(gone);
    if (kind(dir) && move(dir, gone) != 0) {
        snprintf(msg, (size_t)mcap, "cannot remove %s (%s)", info.title, strerror(errno));
        free(mf);
        return -1;
    }
    STEP();
    links_sync(name, NULL, 0, mf, len);
    licences_drop(name);
    free(mf);
    STEP();
    bury(gone);
    snprintf(msg, (size_t)mcap, "removed %s", info.title);
    return 0;
}

/* ── after a power cut, or a failure ─────────────────────────────── */

static void recover_one(const char* name) {
    char dir[PATHN], ndir[PATHN], odir[PATHN], gone[PATHN], a[PATHN], b[PATHN], nu[PATHN], ou[PATHN];
    put(dir, PKG_DIR "/%s", name);
    put(ndir, PKG_DIR "/.%s.new", name);
    put(odir, PKG_DIR "/.%s.old", name);
    put(gone, PKG_DIR "/.%s.gone", name);
    if (kind(gone)) {
        uint32_t len;
        char* mf = slurp(put(a, "%s/manifest", gone), &len);
        if (mf && !kind(dir)) { links_sync(name, NULL, 0, mf, len); licences_drop(name); bury(gone); }
        else wipe(gone);
        free(mf);
    }
    unpacked_of(odir, ou);
    if (kind(odir) && kind(dir)) {
        /* everything was in place: only the links and the rest of the old version */
        uint32_t len, wl;
        char* mf = slurp(put(a, "%s/manifest", dir), &len);
        char* was = slurp(put(b, "%s/manifest", odir), &wl);
        unpacked_of(dir, nu);
        links_sync(name, mf, len, was, wl);
        licences_drop(name);
        licences_add(name, nu);
        if (nu[0]) wipe(beside(a, nu, ".old"));
        if (ou[0]) wipe(beside(a, ou, ".old"));
        free(mf);
        free(was);
        wipe(odir);
    } else if (kind(odir)) {
        /* halfway: the old version again (or nothing, when there was none) */
        int new_in = unpacked_of(ndir, nu) && !kind(beside(a, nu, ".new"));
        if (new_in && (strcmp(nu, ou) || kind(beside(a, nu, ".old")))) wipe(nu);
        if (ou[0] && kind(beside(a, ou, ".old"))) { wipe(ou); move(a, ou); }
        if (kind(put(b, "%s/manifest", odir))) move(odir, dir);
        else wipe(odir);
    }
    if (unpacked_of(ndir, nu)) wipe(beside(a, nu, ".new"));
    wipe(ndir);
}

void inst_recover(void) {
    char names[64][PKG_NAME_MAX];
    int n;
    do {
        DIR* d = opendir(AT(PKG_DIR));
        struct dirent* e;
        n = 0;
        while (d && n < 64 && (e = readdir(d))) {
            char* dot = strrchr(e->d_name, '.');
            if (e->d_name[0] != '.' || !dot || dot == e->d_name || (strcmp(dot, ".new") && strcmp(dot, ".old") && strcmp(dot, ".gone"))) continue;
            int l = (int)(dot - e->d_name) - 1;
            if (l < 1 || l >= PKG_NAME_MAX) continue;
            memcpy(names[n], e->d_name + 1, (size_t)l);
            names[n][l] = 0;
            if (bpk_valid_name(names[n])) n++;
        }
        if (d) closedir(d);
        for (int i = 0; i < n; i++) { sys_log("%s: an install or a removal was cut short", names[i]); recover_one(names[i]); }
    } while (n == 64);
}
