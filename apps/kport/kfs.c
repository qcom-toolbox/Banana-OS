/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kport/kfs.c: the kernel's file calls (fs/fs.h: files and folders by
 * index, a file's whole content in memory) for kernel code compiled into a
 * ring-3 app - Notepad, the file chooser. Each index is a slot here that
 * remembers a path; the files themselves are the app's, through the C
 * library, with the rights of the user who runs it. Also the clipboard
 * and the clock. */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>
#include <sys/stat.h>
#include "types.h"
#include "kstring.h"
#include "fs.h"
#include "clipboard.h"
#include "rtc.h"

#define SLOTS 1024                       /* (the file chooser lists up to 400 of each) */

typedef struct { char path[FS_PATH_LEN]; fs_file_t f; } fslot_t;
typedef struct { char path[FS_PATH_LEN]; fs_dir_t d; } dslot_t;
static fslot_t* g_f;
static dslot_t* g_d;
static int g_fnext, g_dnext;

static const char* base_name(const char* p) {
    const char* s = strrchr(p, '/');
    return s && s[1] ? s + 1 : p;
}

static void drop(fslot_t* s) {
    free(s->f.content);
    s->f.content = NULL;
    s->f.loaded = 0;
}

/* a slot for path (the one it had, or the next, round) */
static int fslot(const char* path, const struct stat* st) {
    if (!g_f && !(g_f = calloc(SLOTS, sizeof(fslot_t)))) return -1;
    int i;
    for (i = 0; i < SLOTS; i++) if (g_f[i].f.used && !strcmp(g_f[i].path, path)) break;
    if (i == SLOTS) { i = g_fnext; g_fnext = (g_fnext + 1) % SLOTS; }
    fslot_t* s = &g_f[i];
    drop(s);                                     /* (read again when asked: it may have changed) */
    kstrlcpy(s->path, path, sizeof(s->path));
    kstrlcpy(s->f.name, base_name(path), sizeof(s->f.name));
    s->f.used = 1;
    s->f.size = (uint32_t)st->st_size;
    s->f.mtime = (uint32_t)st->st_mtime;
    s->f.mode = (uint32_t)st->st_mode;
    s->f.uid = (uint32_t)st->st_uid;
    s->f.gid = (uint32_t)st->st_gid;
    return i;
}

static int dslot(const char* path, const struct stat* st) {
    if (!g_d && !(g_d = calloc(SLOTS, sizeof(dslot_t)))) return -1;
    int i;
    for (i = 0; i < SLOTS; i++) if (g_d[i].d.used && !strcmp(g_d[i].path, path)) break;
    if (i == SLOTS) { i = g_dnext; g_dnext = (g_dnext + 1) % SLOTS; }
    dslot_t* s = &g_d[i];
    kstrlcpy(s->path, path, sizeof(s->path));
    kstrlcpy(s->d.name, base_name(path), sizeof(s->d.name));
    s->d.used = 1;
    s->d.parent_dir = -1;
    s->d.mtime = (uint32_t)st->st_mtime;
    s->d.mode = (uint32_t)st->st_mode;
    s->d.uid = (uint32_t)st->st_uid;
    s->d.gid = (uint32_t)st->st_gid;
    return i;
}

int fs_find_file(const char* path) {
    struct stat st;
    if (!path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    return fslot(path, &st);
}

int fs_find_dir(const char* path) {
    struct stat st;
    if (!path || stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    return dslot(path, &st);
}

fs_file_t* fs_file_info(int idx) {
    return g_f && idx >= 0 && idx < SLOTS && g_f[idx].f.used ? &g_f[idx].f : NULL;
}

/* with its content read in (NUL-ended at [size]) */
fs_file_t* fs_get_file(int idx) {
    fs_file_t* f = fs_file_info(idx);
    if (!f || f->loaded) return f;
    int fd = open(g_f[idx].path, O_RDONLY);
    if (fd < 0) return f;
    struct stat st;
    uint32_t size = fstat(fd, &st) == 0 ? (uint32_t)st.st_size : f->size;
    char* b = malloc((size_t)size + 1);
    uint32_t got = 0;
    if (b) {
        while (got < size) {
            ssize_t r = read(fd, b + got, size - got);
            if (r <= 0) break;
            got += (uint32_t)r;
        }
        b[got] = 0;
    }
    close(fd);
    if (!b) return f;
    f->content = b;
    f->size = got;
    f->cap = got + 1;
    f->loaded = 1;
    return f;
}

const fs_dir_t* fs_get_dir(int idx) {
    return g_d && idx >= 0 && idx < SLOTS && g_d[idx].d.used ? &g_d[idx].d : NULL;
}

int fs_create(const char* path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    close(fd);
    return fs_find_file(path);
}

int fs_write(int idx, const void* data, uint32_t len) {
    if (!fs_file_info(idx)) return -1;
    int fd = open(g_f[idx].path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    uint32_t put = 0;
    while (put < len) {
        ssize_t w = write(fd, (const char*)data + put, len - put);
        if (w <= 0) break;
        put += (uint32_t)w;
    }
    int bad = close(fd) != 0 || put != len;
    drop(&g_f[idx]);
    g_f[idx].f.size = put;
    return bad ? -1 : 0;
}

#if defined(BANANA_DESKTOP) || defined(BANANA_WEBHOST)      /* (the other programs that need some of these have their own) */
int fs_append(int idx, const void* data, uint32_t len) {
    if (!g_f || idx < 0 || idx >= SLOTS || !g_f[idx].path[0]) return -1;
    int fd = open(g_f[idx].path, O_WRONLY | O_APPEND);
    if (fd < 0) return -1;
    int ok = write(fd, data, len) == (ssize_t)len;
    close(fd);
    drop(&g_f[idx]);
    return ok ? 0 : -1;
}
int fs_read(int idx, uint32_t off, void* buf, uint32_t len) {
    if (!g_f || idx < 0 || idx >= SLOTS || !g_f[idx].path[0]) return -1;
    int fd = open(g_f[idx].path, O_RDONLY);
    if (fd < 0) return -1;
    uint32_t n = 0;
    if (lseek(fd, (off_t)off, SEEK_SET) >= 0)
        for (ssize_t r; n < len && (r = read(fd, (char*)buf + n, len - n)) > 0; ) n += (uint32_t)r;
    close(fd);
    return (int)n;
}
/* the whole file, new or in place of the one there */
int fs_write_path(const char* path, const void* data, uint32_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    uint32_t n = 0;
    for (ssize_t r; n < len && (r = write(fd, (const char*)data + n, len - n)) > 0; ) n += (uint32_t)r;
    close(fd);
    int idx = fs_find_file(path);
    if (idx >= 0) drop(&g_f[idx]);
    return n == len ? idx : -1;
}
/* a file, a link, an empty folder (nothing here deletes a folder with what is in it) */
void fs_delete(const char* path, int recursive) {
    (void)recursive;
    if (unlink(path) != 0) rmdir(path);
}
int fs_mkdir_p(const char* path) {
    char b[FS_PATH_LEN];
    struct stat st;
    kstrlcpy(b, path, sizeof(b));
    for (char* p = b + 1; ; p++) {
        if (*p && *p != '/') continue;
        char c = *p;
        *p = 0;
        if (stat(b, &st) != 0 ? mkdir(b, 0755) != 0 : !S_ISDIR(st.st_mode)) return -1;
        *p = c;
        if (!c) return 0;
    }
}
#endif

#ifdef BANANA_WEBHOST
int fs_access_entry(int is_dir, int idx, uint32_t want) {
    const char* path = is_dir ? (fs_get_dir(idx) ? g_d[idx].path : NULL) : fs_file_info(idx) ? g_f[idx].path : NULL;
    return path && access(path, (want & 4 ? R_OK : 0) | (want & 2 ? W_OK : 0) | (want & 1 ? X_OK : 0)) == 0;
}
#endif

int fs_mkdir(const char* path) {
    return mkdir(path, 0755) == 0 ? fs_find_dir(path) : -1;
}

/* NUL bytes in its first 8 KiB: not text */
int fs_is_binary(int idx) {
    fs_file_t* f = fs_get_file(idx);
    if (!f || !f->content) return 0;
    uint32_t n = f->size < 8192 ? f->size : 8192;
    return memchr(f->content, 0, n) != NULL;
}

static int list(const char* path, int* out, int max, int dirs) {
    DIR* d = opendir(path);
    if (!d) return 0;
    int n = 0;
    struct dirent* e;
    char full[FS_PATH_LEN];
    while (n < max && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(full, sizeof(full), "%s%s%s", path, path[0] && path[strlen(path) - 1] == '/' ? "" : "/", e->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (dirs ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode)) continue;
        int i = dirs ? dslot(full, &st) : fslot(full, &st);
        if (i >= 0) out[n++] = i;
    }
    closedir(d);
    return n;
}
int fs_list_files(const char* path, int* out, int max) { return list(path, out, max, 0); }
int fs_list_dirs(const char* path, int* out, int max) { return list(path, out, max, 1); }

void fs_pin(int idx) { (void)idx; }
void fs_unpin(int idx) { (void)idx; }

#ifndef BANANA_DESKTOP                 /* (it has ../files/fsx.c) */
const char* fs_home_path(void) {
    const char* h = getenv("HOME");
    return h && *h ? h : "/home/banana";
}
const char* fs_home_join(const char* rel) {
    static char b[FS_PATH_LEN];
    snprintf(b, sizeof(b), "%s%s", fs_home_path(), rel ? rel : "");
    return b;
}

/* (the rights are the app's own: its user's) */
#endif

const fs_cred_t* fs_cred_swap(const fs_cred_t* c) { (void)c; return NULL; }
const void* session_cred(void) { return NULL; }

void clipboard_set(const char* text, uint32_t len) { __banana->clipboard_set(text, len); }
const char* clipboard_get(uint32_t* len) {
    unsigned long n = 0;
    const char* s = __banana->clipboard_get(&n);
    if (!s) { s = ""; n = 0; }
    if (len) *len = (uint32_t)n;
    return s;
}

int rtc_read_datetime(rtc_datetime_t* dt) {
    time_t t = time(NULL);
    struct tm* tm = t > 0 ? localtime(&t) : NULL;
    if (!tm || !dt) return -1;
    dt->second = (uint8_t)tm->tm_sec;
    dt->minute = (uint8_t)tm->tm_min;
    dt->hour = (uint8_t)tm->tm_hour;
    dt->day = (uint8_t)tm->tm_mday;
    dt->month = (uint8_t)(tm->tm_mon + 1);
    dt->year = (uint16_t)(tm->tm_year + 1900);
    return 0;
}
