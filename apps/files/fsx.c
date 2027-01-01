/* SPDX-License-Identifier: GPL-3.0-or-later */
/* fsx.h: Files' file work in the app, through the C library */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include "i18n.h"
#include "fsx.h"
#include "kport.h"

static int g_errno;                 /* the last failure's */

const char* fs_home_path(void) {
    const char* h = getenv("HOME");
    return h && *h ? h : "/home/banana";
}
const char* fs_home_join(const char* rel) {
    static char b[8][FS_PATH_LEN];
    static unsigned k;
    char* o = b[k++ & 7];
    snprintf(o, FS_PATH_LEN, "%s%s", fs_home_path(), rel ? rel : "");
    return o;
}

static int fail(void) { g_errno = errno; return -1; }
int fx_perm_error(void) { return g_errno == EACCES || g_errno == EPERM || g_errno == EROFS; }
int fx_io_error(void) { return g_errno == EIO; }

static int join(const char* dir, const char* name, char* out, int cap) {
    int n = !strcmp(dir, "/") ? snprintf(out, (size_t)cap, "/%s", name) : snprintf(out, (size_t)cap, "%s/%s", dir, name);
    return n >= 0 && n < cap ? 0 : -1;
}

int fx_is_dir(const char* p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
int fx_exists(const char* p) { struct stat st; return lstat(p, &st) == 0; }
uint32_t fx_mtime(const char* p) { struct stat st; return stat(p, &st) == 0 ? (uint32_t)st.st_mtime : 0; }

/* a date as rtc_format writes it: the local time */
static uint32_t local(time_t t) { return t > 0 ? (uint32_t)t + (uint32_t)__banana->utc_offset((unsigned)t) : 0; }

int fx_list(const char* dir, fx_entry_t* out, int max) {
    DIR* d = opendir(dir);
    if (!d) return fail();
    int n = 0;
    struct dirent* e;
    char full[FS_PATH_LEN];
    while (n < max && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (join(dir, e->d_name, full, sizeof(full)) < 0) continue;
        struct stat st;
        time_t made;
#ifdef STATX_BTIME
        struct statx sx;
        if (statx(AT_FDCWD, full, 0, STATX_BASIC_STATS | STATX_BTIME, &sx) != 0 &&
            statx(AT_FDCWD, full, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS | STATX_BTIME, &sx) != 0) continue;
        st.st_mode = sx.stx_mode;
        st.st_size = (off_t)sx.stx_size;
        st.st_mtime = (time_t)sx.stx_mtime.tv_sec;
        made = sx.stx_mask & STATX_BTIME ? (time_t)sx.stx_btime.tv_sec : 0;
#else
        if (stat(full, &st) != 0 && lstat(full, &st) != 0) continue;
        made = st.st_ctime;
#endif
        fx_entry_t* it = &out[n++];
        it->is_dir = S_ISDIR(st.st_mode);
        snprintf(it->name, sizeof(it->name), "%s", e->d_name);
        it->size = it->is_dir ? 0 : (uint32_t)st.st_size;
        it->mtime = local(st.st_mtime);
        it->ctime = local(made);
    }
    closedir(d);
    return n;
}

int fx_count(const char* dir) {
    DIR* d = opendir(dir);
    if (!d) return -1;
    int n = 0;
    struct dirent* e;
    while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    closedir(d);
    return n;
}

int fx_mkdir(const char* p) { return mkdir(p, 0755) == 0 ? 0 : fail(); }
int fx_mkdir_p(const char* p) {
    char b[FS_PATH_LEN];
    snprintf(b, sizeof(b), "%s", p);
    for (char* s = b + 1; *s; s++)
        if (*s == '/') { *s = 0; if (!fx_is_dir(b)) mkdir(b, 0755); *s = '/'; }
    return fx_is_dir(b) || mkdir(b, 0755) == 0 ? 0 : fail();
}
int fx_write_empty(const char* p) {
    int fd = open(p, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return fail();
    close(fd);
    return 0;
}
int fx_rename(const char* a, const char* b) { return rename(a, b) == 0 ? 0 : fail(); }

/* ── fileops ── */
static int g_stage, g_perm;
static fileops_fail_fn g_fail;
int fileops_failed_stage(void) { return g_stage; }
int fileops_failed_perm(void) { return g_perm; }
void fileops_on_fail(fileops_fail_fn fn) { g_fail = fn; }

const char* fileops_base(const char* path) {
    const char* s = strrchr(path, '/');
    return s ? s + 1 : path;
}

void fileops_parent(const char* path, char* out, int cap) {
    snprintf(out, (size_t)cap, "%s", path);
    char* s = strrchr(out, '/');
    if (!s) { snprintf(out, (size_t)cap, "/"); return; }
    if (s == out) s[1] = 0; else *s = 0;
}

int fileops_unique(const char* dir, const char* base, char* out, int cap) {
    out[0] = 0;
    if (!base[0] || strlen(base) >= FS_NAME_LEN || join(dir, base, out, cap) < 0) { out[0] = 0; return -1; }
    if (!fx_exists(out)) return 0;
    char stem[FS_NAME_LEN], ext[FS_NAME_LEN] = "";
    snprintf(stem, sizeof(stem), "%s", base);
    char* dot = strrchr(stem, '.');
    if (dot && dot != stem) { snprintf(ext, sizeof(ext), "%s", dot); *dot = 0; }
    for (int n = 2; n < 1000; n++) {
        char nm[FS_NAME_LEN];
        int len = snprintf(nm, sizeof(nm), "%s (%d)%s", stem, n, ext);
        if (len < 0 || len >= (int)sizeof(nm) || join(dir, nm, out, cap) < 0) break;
        if (!fx_exists(out)) return 0;
    }
    out[0] = 0;
    return -1;
}

static int copy_file(const char* src, const char* dst) {
    int in = open(src, O_RDONLY);
    if (in < 0) return fail();
    struct stat st;
    int mode = fstat(in, &st) == 0 ? (int)(st.st_mode & 0777) : 0644;
    int out = open(dst, O_WRONLY | O_CREAT | O_EXCL, mode);
    if (out < 0) { fail(); close(in); return -1; }
    static char buf[65536];
    int rc = 0;
    for (;;) {
        ssize_t r = read(in, buf, sizeof(buf));
        if (r < 0) { rc = fail(); break; }
        if (r == 0) break;
        for (ssize_t o = 0; o < r; ) {
            ssize_t w = write(out, buf + o, (size_t)(r - o));
            if (w <= 0) { rc = fail(); break; }
            o += w;
        }
        if (rc) break;
    }
    close(in);
    if (close(out) != 0 && !rc) rc = fail();
    return rc;
}

static int copy_tree(const char* src, const char* dst, int depth) {
    if (depth > 12) return -1;
    if (!fx_is_dir(src)) return copy_file(src, dst);
    if (mkdir(dst, 0755) != 0) return fail();
    DIR* d = opendir(src);
    if (!d) return fail();
    int rc = 0;
    struct dirent* e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char s[FS_PATH_LEN], t[FS_PATH_LEN];
        if (join(src, e->d_name, s, sizeof(s)) < 0 || join(dst, e->d_name, t, sizeof(t)) < 0) { rc = -1; continue; }
        if (copy_tree(s, t, depth + 1) < 0) rc = -1;
    }
    closedir(d);
    return rc;
}

static int delete_tree(const char* p, int depth) {
    struct stat st;
    if (lstat(p, &st) != 0) return fail();
    if (!S_ISDIR(st.st_mode)) return unlink(p) == 0 ? 0 : fail();
    if (depth > 32) return -1;
    DIR* d = opendir(p);
    if (!d) return fail();
    int rc = 0;
    struct dirent* e;
    char (*names)[FS_NAME_LEN] = NULL;
    int n = 0, cap = 0;
    while ((e = readdir(d))) {                 /* (the names first: deleting while reading skips some) */
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 32;
            void* nn = realloc(names, (size_t)cap * FS_NAME_LEN);
            if (!nn) { rc = -1; break; }
            names = nn;
        }
        snprintf(names[n++], FS_NAME_LEN, "%s", e->d_name);
    }
    closedir(d);
    for (int i = 0; i < n; i++) {
        char c[FS_PATH_LEN];
        if (join(p, names[i], c, sizeof(c)) < 0 || delete_tree(c, depth + 1) < 0) rc = -1;
    }
    free(names);
    if (rmdir(p) != 0) rc = fail();
    return rc;
}

int fileops_delete(const char* path) {
    g_errno = 0;
    if (!fx_exists(path)) return -1;
    delete_tree(path, 0);
    return fx_exists(path) ? -1 : 0;
}

int fileops_on_usb(const char* path) { return fx_path_mount(path) != 0; }

int fileops_transfer(const char* src, const char* dstdir, int copy, char* out, int cap, char* err, int ecap) {
    g_stage = 0;
    g_perm = 0;
    g_errno = 0;
    char e[8];
    if (!err) { err = e; ecap = sizeof(e); }
    int dir = fx_is_dir(src);
    if (!dir && !fx_exists(src)) { snprintf(err, (size_t)ecap, "it is gone"); return -1; }
    if (!fx_is_dir(dstdir)) { snprintf(err, (size_t)ecap, "no such folder"); return -1; }
    size_t sl = strlen(src);
    if (dir && !strncmp(dstdir, src, sl) && (dstdir[sl] == 0 || dstdir[sl] == '/')) {
        snprintf(err, (size_t)ecap, "a folder cannot go into itself");
        return -1;
    }
    char parent[FS_PATH_LEN];
    fileops_parent(src, parent, sizeof(parent));
    if (!copy && !strcmp(parent, dstdir)) { if (out) snprintf(out, (size_t)cap, "%s", src); return 0; }
    char dst[FS_PATH_LEN];
    if (fileops_unique(dstdir, fileops_base(src), dst, sizeof(dst)) < 0) {
        snprintf(err, (size_t)ecap, "no available destination name (or path too long)");
        return -1;
    }
    int ok;
    int across = fx_path_mount(src) != fx_path_mount(dstdir);
    if (!copy && !across) {
        ok = rename(src, dst) == 0;
        if (!ok) {
            fail();
            if (errno == EXDEV) across = 1;
            else g_perm = fx_perm_error();
        }
        if (ok || !across) goto done;
    }
    ok = copy_tree(src, dst, 0) == 0;
    if (!ok) {
        g_perm = fx_perm_error();
        if (fx_exists(dst)) { int sv = g_errno; delete_tree(dst, 0); g_errno = sv; }   /* (nothing half-done is left) */
    } else if (!copy) {
        ok = fileops_delete(src) == 0;
        if (!ok) { g_perm = fx_perm_error(); g_stage = 1; }    /* (copied - the source could not go) */
    }
done:
    if (!ok) {
        snprintf(err, (size_t)ecap, "%s", g_perm ? "permission denied" : fx_io_error() ? "the drive reported an error" : "it could not be written");
        return -1;
    }
    if (out) snprintf(out, (size_t)cap, "%s", dst);
    return 0;
}

/* ── the desktop's file clipboard: /proc/fileclip, set with deskctl ── */
static char g_clip[CLIP_MAX][FS_PATH_LEN];
static int  g_nclip, g_clip_cut;

static void clip_read(void) {
    g_nclip = 0;
    FILE* f = fopen("/proc/fileclip", "r");
    if (!f) return;
    char line[FS_PATH_LEN + 8];
    int cut = 0, n = 0;
    if (fgets(line, sizeof(line), f) && sscanf(line, "clip %d %d", &cut, &n) == 2) {
        g_clip_cut = cut;
        while (g_nclip < n && g_nclip < CLIP_MAX && fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\n")] = 0;
            snprintf(g_clip[g_nclip++], FS_PATH_LEN, "%s", line);
        }
    }
    fclose(f);
}

int fx_write_list(char* out_path, int cap, const char* tag, const char* const* lines, int n) {
    snprintf(out_path, (size_t)cap, "/tmp/.files-%s-%d", tag, getpid());
    FILE* f = fopen(out_path, "w");
    if (!f) return -1;
    for (int i = 0; i < n; i++) fprintf(f, "%s\n", lines[i]);
    return fclose(f) == 0 ? 0 : -1;
}

void fileops_clip_set(const char* const* paths, int n, int cut) {
    char list[64];
    if (fx_write_list(list, sizeof(list), "clip", paths, n) == 0) kport_cmd("deskctl clip %s %s", cut ? "cut" : "copy", list);
    unlink(list);
}

int fileops_clip_count(void) { clip_read(); return g_nclip; }

int fileops_paste(const char* dir, char* status, int cap) {
    clip_read();
    int done = 0, failed = 0;
    char why[64] = "";
    for (int i = 0; i < g_nclip; i++) {
        char err[64];
        if (fileops_transfer(g_clip[i], dir, !g_clip_cut, NULL, 0, err, sizeof(err)) == 0) done++;
        else {
            failed++;
            snprintf(why, sizeof(why), "%s", err);
            if (g_fail) g_fail(g_clip[i], dir, !g_clip_cut, g_stage, g_perm);
        }
    }
    if (g_clip_cut && !failed && g_nclip) kport_cmd("deskctl clip clear");    /* moved: nothing left to paste */
    if (status) {
        if (failed) snprintf(status, (size_t)cap, g_clip_cut ? _("%d of %d could not be moved: %s") : _("%d of %d could not be copied: %s"), failed, done + failed, _(why));
        else {
            char n[40];
            snprintf(n, sizeof(n), tr_n(done, "%d item", "%d items"), done);
            snprintf(status, (size_t)cap, g_clip_cut ? _("Moved: %s") : _("Pasted: %s"), n);
        }
    }
    return done;
}

/* ── the Recycle Bin (the desktop's: the same folders and info files) ── */
int in_trash(const char* path) {
    const char* t = TRASH_FILES;
    size_t n = strlen(t);
    return !strncmp(path, t, n) && path[n] == '/';
}

static void info_path(const char* trashed, char* out, int cap) {
    char nm[FS_PATH_LEN];
    snprintf(nm, sizeof(nm), "%s.trashinfo", fileops_base(trashed));
    join(TRASH_INFO, nm, out, cap);
}

int trash_put(const char* path) {
    g_perm = 0;
    char tf[FS_PATH_LEN];
    snprintf(tf, sizeof(tf), "%s", TRASH_FILES);
    if (in_trash(path) || !strcmp(path, tf) || !fx_exists(path)) return -1;
    fx_mkdir_p(tf);
    fx_mkdir_p(TRASH_INFO);
    char dst[FS_PATH_LEN], err[64];
    if (fileops_transfer(path, tf, 0, dst, sizeof(dst), err, sizeof(err)) != 0) return -1;
    char ip[FS_PATH_LEN], when[24];
    info_path(dst, ip, sizeof(ip));
    unsigned utc = __banana->time_utc();
    rtc_format(utc ? utc + (unsigned)__banana->utc_offset(0) : 0, when, sizeof(when));   /* (the local time, as the desktop writes it) */
    FILE* f = fopen(ip, "w");
    if (f) { fprintf(f, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", path, when); fclose(f); }
    return 0;
}

static void trash_origin(const char* trashed, char* out, int cap) {
    out[0] = 0;
    char ip[FS_PATH_LEN], line[FS_PATH_LEN + 16];
    info_path(trashed, ip, sizeof(ip));
    FILE* f = fopen(ip, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, "Path=", 5)) { line[strcspn(line, "\r\n")] = 0; snprintf(out, (size_t)cap, "%s", line + 5); break; }
    fclose(f);
}

int trash_restore(const char* trashed) {
    if (!in_trash(trashed)) return -1;
    char orig[FS_PATH_LEN], dir[FS_PATH_LEN], ip[FS_PATH_LEN], dst[FS_PATH_LEN];
    trash_origin(trashed, orig, sizeof(orig));
    if (!orig[0]) snprintf(orig, sizeof(orig), "%s", fs_home_join("/restored"));
    fileops_parent(orig, dir, sizeof(dir));
    fx_mkdir_p(dir);
    if (fileops_unique(dir, fileops_base(orig), dst, sizeof(dst)) < 0) return -1;
    int ok = rename(trashed, dst) == 0;
    if (!ok) {
        char err[64];
        ok = fileops_transfer(trashed, dir, 0, NULL, 0, err, sizeof(err)) == 0;
    }
    info_path(trashed, ip, sizeof(ip));
    if (ok) unlink(ip);
    return ok ? 0 : -1;
}

int trash_empty(void) {
    char tf[FS_PATH_LEN];
    snprintf(tf, sizeof(tf), "%s", TRASH_FILES);
    int n = fx_count(tf);
    if (fx_is_dir(TRASH_DIR)) delete_tree(TRASH_DIR, 0);
    fx_mkdir_p(tf);
    fx_mkdir_p(TRASH_INFO);
    return n > 0 ? n : 0;
}

/* ── drives ── */
int fx_volumes(fx_vol_t* out, int max) {
    FILE* f = fopen("/proc/volumes", "r");
    if (!f) return 0;
    char line[FS_PATH_LEN + 160];
    int n = 0;
    while (n < max && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = 0;
        fx_vol_t* v = &out[n];
        memset(v, 0, sizeof(*v));
        char kind[8], icon[8];
        unsigned t = 0, fr = 0;
        int mnt = 0;
        if (sscanf(line, "%7s %d %7s %u %u", kind, &mnt, icon, &t, &fr) != 5) continue;
        char* a = strchr(line, '\t');
        if (!a) continue;
        a++;
        char* b = strchr(a, '\t');
        if (!b) continue;
        *b++ = 0;
        char* c = strchr(b, '\t');
        if (c) *c++ = 0;
        v->mnt = !strcmp(kind, "root") ? 0 : mnt;
        v->usb = !strcmp(icon, "usb");
        v->total_kb = t;
        v->free_kb = fr;
        snprintf(v->point, sizeof(v->point), "%s", a);
        snprintf(v->label, sizeof(v->label), "%s", b);
        snprintf(v->fs, sizeof(v->fs), "%s", c ? c : "");
        n++;
    }
    fclose(f);
    return n;
}

int fx_path_mount(const char* path) {
    fx_vol_t v[17];
    int n = fx_volumes(v, 17), best = 0;
    size_t bl = 0;
    for (int i = 0; i < n; i++) {
        if (!v[i].mnt) continue;
        size_t l = strlen(v[i].point);
        if (l > bl && !strncmp(path, v[i].point, l) && (path[l] == 0 || path[l] == '/')) { best = v[i].mnt; bl = l; }
    }
    return best;
}

uint32_t fx_fsgen(void) {
    FILE* f = fopen("/proc/fsgen", "r");
    unsigned g = 0;
    if (f) { if (fscanf(f, "gen %x", &g) != 1) g = 0; fclose(f); }
    return g;
}

/* ── the desktop ── */
/* a path for a command line: in quotes ('...' if it has a ") */
static void quoted(const char* p, char* out, int cap) {
    snprintf(out, (size_t)cap, strchr(p, '"') ? "'%s'" : "\"%s\"", p);
}

int fx_cmd_path(const char* cmd, const char* path, const char* after) {
    char q[FS_PATH_LEN + 4];
    quoted(path, q, sizeof(q));
    return kport_cmd("%s %s%s%s", cmd, q, after ? " " : "", after ? after : "");
}

int fx_app_installed(const char* name) {
    char p[FS_PATH_LEN];
    snprintf(p, sizeof(p), "/apps/%s", name);
    return fx_is_dir(p);
}

int fx_app_run(const char* name, const char* path, char* err, int ecap) {
    char* argv[2] = { (char*)name, (char*)path };
    return __banana->app_run(name, path ? 2 : 1, argv, err, ecap);
}

/* ── the kernel's small helpers ── */
#ifndef BANANA_DESKTOP
int keyboard_mods(void) { return __banana->key_mods(); }
#endif

/* "dd/mm/yyyy hh:mm" (drivers/rtc.c's) */
void rtc_format(uint32_t t, char* out, int cap) {
    if (!t) { if (cap > 0) out[0] = 0; return; }
    uint32_t days = t / 86400, s = t % 86400;
    /* days since 1970-01-01 -> y/m/d (Howard Hinnant's civil_from_days) */
    int64_t z = (int64_t)days + 719468;
    int64_t era = z / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;
    snprintf(out, (size_t)cap, "%02u/%02u/%04u %02u:%02u", d, m, (unsigned)y, s / 3600, s / 60 % 60);
}

int wallpaper_is_image_name(const char* name) {
    const char* dot = strrchr(name, '.');
    if (!dot) return 0;
    return !strcasecmp(dot, ".png") || !strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") ||
           !strcasecmp(dot, ".bmp") || !strcasecmp(dot, ".gif");
}

#ifndef BANANA_DESKTOP                 /* (it has gui/shortcut.c) */
int shortcut_is(const char* name) {
    size_t n = strlen(name);
    return n > 5 && !strcasecmp(name + n - 5, ".link");
}
#endif

int zip_is_zip_name(const char* name) {
    size_t n = strlen(name);
    return n > 4 && !strcasecmp(name + n - 4, ".zip");
}
