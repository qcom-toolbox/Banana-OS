/* SPDX-License-Identifier: GPL-3.0-or-later */
/* files.h */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "bpk.h"
#include "files.h"
#include "repo.h"

const char* inst_root = "";

/* a path made of its pieces ("" when it is too long: every call fails) */
char* put(char* out, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, PATHN, fmt, ap);
    va_end(ap);
    if (n < 0 || n >= PATHN) out[0] = 0;
    return out;
}

/* the system's path p, where it really is */
const char* at(const char* p, real_t* r) {
    if (!inst_root[0] || !p[0]) return p;
#ifdef INST_TEST
    /* (links on the way go to the system's paths too: followed here) */
    static _Thread_local int depth;
    int e = errno;
    char q[PATHN], to[PATHN];
    for (const char* c = p + 1; depth < 8 && (c = strchr(c, '/')); c++) {
        depth++;
        int l = goes_to(put(q, "%.*s", (int)(c - p), p), to);
        depth--;
        errno = e;
        if (l && to[0] == '/') { put(q, "%s%s", to, c); depth++; at(q, r); depth--; return r->s; }
    }
#endif
    snprintf(r->s, sizeof(r->s), "%s%s", inst_root, p);
    return r->s;
}

/* 'd', 'f', 'l' (a link itself), '?'; 0: nothing there */
int kind(const char* p) {
    struct stat st;
    if (lstat(AT(p), &st) != 0) return 0;
    return S_ISDIR(st.st_mode) ? 'd' : S_ISREG(st.st_mode) ? 'f' : S_ISLNK(st.st_mode) ? 'l' : '?';
}

int goes_to(const char* link, char to[PATHN]) {
    ssize_t n = readlink(AT(link), to, PATHN - 1);
    to[n > 0 ? n : 0] = 0;
    return n > 0;
}

int make_dirs(const char* path) {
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

int parent_dirs(const char* path) {
    char p[PATHN];
    put(p, "%s", path);
    char* s = strrchr(p, '/');
    if (!s || s == p) return 0;
    *s = 0;
    return kind(p) == 'd' ? 0 : make_dirs(p);
}

/* path and all that is in it: 0, or -1 */
int wipe(const char* path) {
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

int move(const char* from, const char* to) {
    real_t a, b;
    return rename(at(from, &a), at(to, &b));
}

/* a small file (a manifest), NUL at its end: malloc'd, or NULL */
char* slurp(const char* path, uint32_t* len) {
    struct stat st;
    int fd = open(AT(path), O_RDONLY | O_CLOEXEC);
    char* b = NULL;
    *len = 0;
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        if (st.st_size > TEXT_MAX) errno = EFBIG;
        else b = malloc((size_t)st.st_size + 1);
    }
    if (b) {
        ssize_t n;
        while (*len < (uint32_t)st.st_size && (n = read(fd, b + *len, (size_t)st.st_size - *len)) > 0) *len += (uint32_t)n;
        b[*len] = 0;
    }
    if (fd >= 0) close(fd);
    return b;
}

int read_at(int fd, uint64_t off, void* b, uint32_t n) {
    if (lseek(fd, (off_t)off, SEEK_SET) < 0) return -1;
    for (uint32_t k = 0; k < n;) {
        ssize_t r = read(fd, (char*)b + k, n - k);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { if (!r) errno = EIO; return -1; }
        k += (uint32_t)r;
    }
    return 0;
}

int write_all(int fd, const uint8_t* d, uint32_t n) {
    while (n) {
        ssize_t w = write(fd, d, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { if (!w) errno = ENOSPC; return -1; }
        d += w;
        n -= (uint32_t)w;
    }
    return 0;
}

int write_file(const char* path, const void* d, uint32_t len) {
    char tmp[PATHN];
    beside(tmp, path, ".new");
    int fd = open(AT(tmp), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    int bad = fd < 0 || write_all(fd, d, len) != 0;
    if (fd >= 0 && close(fd) != 0) bad = 1;
    if (!bad && move(tmp, path) == 0) return 0;
    int e = errno;
    unlink(AT(tmp));
    errno = e;
    return -1;
}

/* "unpack=<file>:<folder>": a ZIP of the package's that is unpacked into a
 * folder of the system's (OpenJDK: hundreds of files in folders, more than a
 * package holds). The folder is the package's: replaced on an upgrade,
 * deleted with it - so only one of its own under /usr, not one that others
 * have theirs in (inst.c looks at those installed). 1 (file, dest), 0 (none),
 * -1 (not allowed) */
int unpack_spec(const char* mf, uint32_t len, char file[BPK_ENT_NAME], char dest[PATHN]) {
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
    if (!strcmp(sub, "share") || !strcmp(sub, "lib") || !strcmp(sub, "local") || !strcmp(sub, "share/licenses")) return -1;
    return 1;
}

/* the folder beside dest: /usr/x/.LEAF<ext> */
char* beside(char out[PATHN], const char* dest, const char* ext) {
    const char* s = strrchr(dest, '/');
    if (!s) { out[0] = 0; return out; }
    return put(out, "%.*s/.%s%s", (int)(s - dest), dest, s + 1, ext);
}

/* the unpack= folder of the app that is (or was) in dir: 1, 0 */
int unpacked_of(const char* dir, char dest[PATHN]) {
    char p[PATHN], file[BPK_ENT_NAME];
    uint32_t len;
    char* mf = slurp(put(p, "%s/manifest", dir), &len);
    int r = mf ? unpack_spec(mf, len, file, dest) : 0;
    free(mf);
    if (r <= 0) dest[0] = 0;
    return r > 0;
}

/* link -> target, in one step whatever was there (/bin/bash is never missing) */
void link_to(const char* app, const char* link, const char* target) {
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

/* ── lists of names ──────────────────────────────────────────────── */

int names_have(const char* list, const char* name) {
    size_t n = strlen(name);
    for (const char* p = list; p && *p; p += strcspn(p, "\n"), p += *p == '\n')
        if (!strncmp(p, name, n) && (p[n] == '\n' || !p[n])) return 1;
    return 0;
}

int names_set(const char* path, const char* name, int in) {
    uint32_t len;
    char* have = slurp(path, &len);
    int rc = 0, is = have && names_have(have, name);
    if (is != in) {
        char* out = malloc(len + strlen(name) + 3);
        uint32_t n = 0;
        for (char *p = have, *e; out && p && *p; p = e) {
            size_t l = strcspn(p, "\n");
            e = p + l + (p[l] == '\n');
            if (!l || (l == strlen(name) && !strncmp(p, name, l))) continue;
            memcpy(out + n, p, l);
            n += (uint32_t)l;
            out[n++] = '\n';
        }
        if (out && in) n += (uint32_t)sprintf(out + n, "%s\n", name);
        if (!out) rc = -1;
        else if (n) rc = write_file(path, out, n);
        else rc = unlink(AT(path));
        free(out);
    }
    free(have);
    return rc;
}

/* ── the image's apps ────────────────────────────────────────────── */

tree_t* trees_of(char* text, int* n) {
    int cap = 1;
    for (char* c = text; *c; c++) cap += *c == '\n';
    tree_t* t = calloc((size_t)cap, sizeof(*t));
    *n = 0;
    for (char* l = strtok(text, "\n"); t && l; l = strtok(NULL, "\n")) {
        char flags[8], kb[16], folder[FS_PATH_LEN], fmt[48];
        tree_t* a = &t[*n];
        snprintf(fmt, sizeof(fmt), "%%%ds %%11s %%15s %%7s %%15s %%%ds", PKG_NAME_MAX - 1, FS_PATH_LEN - 1);
        if (sscanf(l, fmt, a->name, a->id, a->version, flags, kb, folder) != 6 || !bpk_valid_name(a->name)) continue;
        a->kb = (uint32_t)strtoul(kb, NULL, 10);
        a->opt = strchr(flags, 'o') != NULL;
        if (folder[0] == '/') snprintf(a->folder, sizeof(a->folder), "%s", folder);
        ++*n;
    }
    return t;
}

int tree_linked(const char* name) {
    char p[PATHN], to[PATHN], own[PATHN];
    return goes_to(put(p, PKG_DIR "/%s", name), to) && !strcmp(to, put(own, SYS_APPS "/%s", name));
}

int tree_here(const tree_t* t) {
    char p[PATHN], want[24];
    uint32_t len;
    int k = kind(put(p, PKG_DIR "/%s", t->name));
    if (!k) return -1;
    if (k == 'l') return tree_linked(t->name);
    char* b = slurp(put(p, PKG_DIR "/%s/.builtin", t->name), &len);
    snprintf(want, sizeof(want), "tree %s", t->id);
    int yes = b && names_have(b, want);
    free(b);
    return yes;
}

/* its version, when it is no folder an image had */
int tree_newer(const tree_t* t) {
    char p[PATHN];
    uint32_t len;
    pkg_info_t info;
    if (kind(put(p, PKG_DIR "/%s/.builtin", t->name))) return 0;
    char* mf = slurp(put(p, PKG_DIR "/%s/manifest", t->name), &len);
    memset(&info, 0, sizeof(info));
    if (mf) bpk_manifest(mf, len, &info);
    free(mf);
    return mf && repo_vercmp(info.version, t->version) > 0;
}

int tree_out(const tree_t* t, const char* skips) {
    return t->opt || (skips && names_have(skips, t->name) && !banana_system_component(t->name));
}

/* the app a path in /apps is of ("": it is not) */
static void app_of(const char* path, char name[PKG_NAME_MAX]) {
    name[0] = 0;
    if (strncmp(path, PKG_DIR "/", sizeof(PKG_DIR))) return;
    path += sizeof(PKG_DIR);
    size_t l = strcspn(path, "/");
    if (l < PKG_NAME_MAX && path[l]) snprintf(name, PKG_NAME_MAX, "%.*s", (int)l, path);
}

static int tree_index(const tree_t* t, int n, const char* name) {
    for (int i = 0; i < n; i++) if (!strcmp(t[i].name, name)) return i;
    return -1;
}

/* the links in dir that go to a file of /apps (any: to whatever) that is not
 * there: gone */
static void dead_links(const char* dir, int any) {
    char (*dead)[FS_NAME_LEN] = NULL, p[PATHN], to[PATHN], app[PKG_NAME_MAX];
    int n = 0;
    DIR* d = opendir(AT(dir));
    struct dirent* e;
    while (d && (e = readdir(d))) {
        if (!goes_to(put(p, "%s/%s", dir, e->d_name), to)) continue;
        app_of(to, app);
        if ((!app[0] && !any) || kind(to)) continue;
        void* m = realloc(dead, (size_t)(n + 1) * sizeof(*dead));
        if (!m) break;
        dead = m;
        snprintf(dead[n++], sizeof(*dead), "%s", e->d_name);
    }
    if (d) closedir(d);
    for (int i = 0; i < n; i++) unlink(AT(put(p, "%s/%s", dir, dead[i])));
    free(dead);
}

typedef struct { char *app, *how, *link, *to; int is; } line_t;      /* is: 1: its app is here */

void tree_links(const tree_t* t, int n, const char* only) {
    uint32_t len;
    int nl = 0, cap = 1;
    char* text = slurp(SYS_LINKS, &len);
    int* is = calloc((size_t)n + 1, sizeof(*is));
    if (!text || !is) { free(text); free(is); return; }
    for (char* c = text; *c; c++) cap += *c == '\n';
    line_t* v = calloc((size_t)cap, sizeof(*v));
    for (int i = 0; i < n; i++) is[i] = tree_here(&t[i]);
    for (char *l = strtok(text, "\n"), *s; v && l; l = strtok(NULL, "\n")) {
        line_t* x = &v[nl];
        x->app = strtok_r(l, " ", &s);
        x->how = strtok_r(NULL, " ", &s);
        x->link = strtok_r(NULL, " ", &s);
        x->to = strtok_r(NULL, " ", &s);
        if (!x->to) continue;
        int i = tree_index(t, n, x->app);
        x->is = !strcmp(x->app, "-") || (i >= 0 && is[i] == 1);
        nl++;
    }
    dead_links("/bin", 0);
    dead_links("/lib", 0);
    for (int i = 0; i < n; i++) {
        char p[PATHN];
        if ((only && strcmp(only, t[i].name)) || !kind(put(p, LICENSES "%s", t[i].name))) continue;
        dead_links(p, 1);
        rmdir(AT(p));                             /* (not when something else is in it) */
    }
    for (int i = 0; i < nl; i++) {
        char have[PATHN], app[PKG_NAME_MAX];
        const line_t* x = &v[i];
        int last = 1;
        if (!x->is || (only && strcmp(only, x->app))) continue;
        for (int k = i + 1; k < nl && last; k++) last = !(v[k].is && v[k].how[0] == 's' && !strcmp(v[k].link, x->link));
        if (!last) continue;                      /* (two have a command of that name: the last one) */
        int k = kind(x->link);
        if (k && x->how[0] == 'w') continue;
        if (k == 'l' && goes_to(x->link, have)) {
            if (!strcmp(have, x->to)) continue;
            app_of(have, app);
            int o = tree_index(t, n, app);
            if (app[0] && strcmp(app, x->app) && (o < 0 || is[o] != 1) && kind(have)) continue;    /* (another app's, from a repository) */
        }
        link_to(x->app, x->link, x->to);
    }
    free(v);
    free(is);
    free(text);
}

/* ── one of the image's apps put in its place ────────────────────── */

/* the same with what neu is, when it is no folder and no folder is there: one
 * step. Else what is there goes aside first (.was: deleted later) */
int take_place(const char* neu, const char* path) {
    char was[PATHN];
    int k = kind(path);
    if (!k || (k != 'd' && kind(neu) != 'd')) return move(neu, path);
    if (wipe(beside(was, path, ".was")) != 0) return -1;
    return sys_swap(neu, path, was);
}

static int link_in(const char* path, const char* target) {
    char neu[PATHN], have[PATHN];
    if (goes_to(path, have) && !strcmp(have, target)) return 0;
    beside(neu, path, ".lnk");
    parent_dirs(path);
    unlink(AT(neu));
    if (symlink(target, AT(neu)) == 0 && take_place(neu, path) == 0) return 0;
    sys_log("%s: cannot be a link to %s: %s", path, target, strerror(errno));
    unlink(AT(neu));
    return -1;
}

/* the unpack= folder of the version in dir, when t has its elsewhere: aside */
static void old_folder(const tree_t* t, const char* dir) {
    char old[PATHN], was[PATHN];
    unpacked_of(dir, old);
    if (!old[0] || !strcmp(old, t->folder) || !kind(old)) return;
    if (kind(old) != 'd') unlink(AT(old));
    else if (wipe(beside(was, old, ".was")) != 0 || move(old, was) != 0) wipe(old);
}

int tree_next(const tree_t* t) {
    char p[PATHN], want[24];
    uint32_t len;
    if (t->folder[0] && kind(beside(p, t->folder, ".next")) != 'd') return 0;
    char* b = slurp(put(p, PKG_DIR "/.%s.next/.builtin", t->name), &len);      /* (written last) */
    snprintf(want, sizeof(want), "tree %s", t->id);
    int yes = b && names_have(b, want);
    free(b);
    return yes;
}

int tree_take_next(const tree_t* t) {
    char dir[PATHN], p[PATHN];
    if (!tree_next(t)) return -1;
    old_folder(t, put(dir, PKG_DIR "/%s", t->name));
    if (t->folder[0] && take_place(beside(p, t->folder, ".next"), t->folder) != 0) return -1;
    return take_place(put(p, PKG_DIR "/.%s.next", t->name), dir);
}

int tree_link(const tree_t* t) {
    char dir[PATHN], to[PATHN];
    old_folder(t, put(dir, PKG_DIR "/%s", t->name));
    if (t->folder[0] && link_in(t->folder, put(to, SYS_UNPACK "/%s", t->name)) != 0) return -1;
    return link_in(dir, put(to, SYS_APPS "/%s", t->name));
}

static tree_t* trees_in(const char* path, int* n) {
    uint32_t len;
    char* text = slurp(path, &len);
    tree_t* t = text ? trees_of(text, n) : NULL;
    if (!t) *n = 0;
    free(text);
    return t;
}
tree_t* trees_now(int* n)  { return trees_in(SYS_TREES, n); }
tree_t* trees_next(int* n) { return trees_in(SYS_NEXT "/trees", n); }
