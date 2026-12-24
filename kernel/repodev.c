/* SPDX-License-Identifier: GPL-3.0-or-later */
/* /dev/repo (repodev.h), and repo.h's calls on the 64-bit system: each asks
 * the program that reads the repositories (apps/repod). Tasks of the boot
 * core only, and nothing here gives the processor away but nap(): no lock. */
#ifdef __x86_64__
#include "repodev.h"
#include "repo.h"
#include "bpk.h"
#include "app.h"
#include "fs.h"
#include "fsdisk.h"
#include "kfile.h"
#include "kheap.h"
#include "kstring.h"
#include "serial.h"
#include "task.h"
#include "timer.h"
#include "builtin_apps.h"
#include "../crypto/sha256.h"

#define CALLS    16
#define REQ_MAX  640
#define LIST_MAX 2048
#define TEXT_MAX 8192

enum { FREE, ASKED, GIVEN, DONE };
typedef struct {
    int      st;
    uint32_t id, seen_ms;       /* seen_ms: when who asked looked last */
    int      task, stops;       /* stops: its end stops the work (typed in a terminal: Ctrl+C) */
    int      rc;
    char     req[REQ_MAX];
    char*    text;
} call_t;

static call_t        g_call[CALLS];
static uint32_t      g_id;
static int           g_open;
static char          g_stat[160];
static int           g_pct = -1;
static banana_pkg_t* g_list;
static int           g_n;

static void nap(void) {
    app_breathe();                               /* (its window, Ctrl+C: may not come back) */
    task_sleep_ms(10);
}

static void drop(call_t* c) {
    kfree(c->text);
    c->text = NULL;
    c->st = FREE;
}

/* the call "VERB\nARG\n..." passed on: its result, with its text in msg */
static int ask(char* msg, int mcap, const char* verb, const char* a1, const char* a2, const char* a3) {
    uint32_t t0 = timer_ms();
    call_t* c = NULL;
    const char* arg[3] = { a1, a2, a3 };
    for (;;) {
        for (int i = 0; g_open && i < CALLS && !c; i++) {
            if (g_call[i].st == DONE && timer_ms() - g_call[i].seen_ms > 5000) drop(&g_call[i]);     /* (who asked is gone) */
            if (g_call[i].st == FREE) c = &g_call[i];
        }
        if (c) break;
        /* (as the computer starts, init may not have come to it) */
        if (!g_open && timer_ms() - t0 >= (timer_ms() < 60000 ? 10000u : 1500u)) {
            kstrlcpy(msg, "the program for it does not run (service repod)", (size_t)mcap);
            return -1;
        }
        nap();
    }
    int n = ksnprintf(c->req, sizeof(c->req), "%u %s\n", ++g_id, verb);
    for (int i = 0; i < 3 && arg[i]; i++) {
        if (strchr(arg[i], '\n') || n + (int)strlen(arg[i]) + 2 > REQ_MAX) { kstrlcpy(msg, "too long, or not one line", (size_t)mcap); return -1; }
        n += ksnprintf(c->req + n, (size_t)(REQ_MAX - n), "%s\n", arg[i]);
    }
    uint32_t id = c->id = g_id;
    c->st = ASKED;
    c->seen_ms = timer_ms();
    c->task = task_current_pid();
    c->stops = app_cur_terminal();
    kfile_changed();                             /* (the program polls) */
    while (c->st != DONE) {
        nap();
        if (c->id != id || c->st == FREE) { kstrlcpy(msg, "the answer was lost", (size_t)mcap); return -1; }
        c->seen_ms = timer_ms();
    }
    int rc = c->rc;
    if (msg && mcap > 0) kstrlcpy(msg, c->text ? c->text : "", (size_t)mcap);
    drop(c);
    return rc;
}

/* ── the device ── */

int repodev_open(void) {
    if (g_open) return -16;
    g_open = 1;
    return 0;
}

static void answer(call_t* c, int rc, const char* text, uint32_t len) {
    c->rc = rc;
    c->text = (char*)kmalloc(len + 1);
    if (c->text) { memcpy(c->text, text, len); c->text[len] = 0; }
    c->st = DONE;
    task_wake(c->task);
}

void repodev_close(void) {
    static const char GONE[] = "the program for it stopped (service repod)";
    g_open = 0;
    g_pct = -1;
    g_stat[0] = 0;
    for (int i = 0; i < CALLS; i++)
        if (g_call[i].st == ASKED || g_call[i].st == GIVEN) answer(&g_call[i], -1, GONE, sizeof(GONE) - 1);
}

int repodev_news(void) {
    for (int i = 0; i < CALLS; i++) if (g_call[i].st == ASKED) return 1;
    return 0;
}

int repodev_read(char* out, int cap) {
    call_t* c = NULL;
    for (int i = 0; i < CALLS; i++)
        if (g_call[i].st == ASKED && (!c || (int32_t)(g_call[i].id - c->id) < 0)) c = &g_call[i];
    if (!c) return 0;
    c->st = GIVEN;
    kstrlcpy(out, c->req, (size_t)cap);
    return (int)strlen(out);
}

static call_t* given(uint32_t id) {
    for (int i = 0; i < CALLS; i++) if (g_call[i].st == GIVEN && g_call[i].id == id) return &g_call[i];
    return NULL;
}

/* "123" or "-1" at *p, and what ends it */
static int number(const char** p, const char* end, char stop, int* out) {
    char w[12];
    int n = 0, neg = 0;
    uint32_t v;
    if (*p < end && **p == '-') { neg = 1; (*p)++; }
    while (*p < end && k_isdigit(**p) && n < 10) w[n++] = *(*p)++;
    w[n] = 0;
    if (!n || *p >= end || **p != stop || !k_parse_u32(w, &v)) return 0;
    (*p)++;
    *out = neg ? -(int)v : (int)v;
    return 1;
}

static int take_list(const char* p, uint32_t len) {
    uint32_t n = len / sizeof(banana_pkg_t);
    if (len % sizeof(banana_pkg_t) || n > LIST_MAX) return -22;
    banana_pkg_t* l = (banana_pkg_t*)kmalloc(len + 1);
    if (!l) return -12;
    memcpy(l, p, len);
    for (uint32_t i = 0; i < n; i++) {
#define END(f) l[i].f[sizeof(l[i].f) - 1] = 0
        END(name); END(title); END(version); END(type); END(category); END(description); END(author); END(depends);
#undef END
        l[i].installed[0] = 0;
        l[i].flags = BANANA_PKG_AVAILABLE;
    }
    kfree(g_list);
    g_list = l;
    g_n = (int)n;
    return 0;
}

int repodev_write(const char* p, uint32_t len) {
    const char* end = p + len;
    int id, v;
    if (len >= 5 && !memcmp(p, "list\n", 5)) return take_list(p + 5, len - 5);
    if (len > TEXT_MAX) return -22;
    if (len > 5 && !memcmp(p, "done ", 5)) {
        p += 5;
        if (!number(&p, end, ' ', &id) || !number(&p, end, '\n', &v)) return -22;
        call_t* c = given((uint32_t)id);
        if (!c) return -116;
        answer(c, v, p, (uint32_t)(end - p));
        return 0;
    }
    if (len > 7 && !memcmp(p, "status ", 7)) {
        p += 7;
        if (!number(&p, end, ' ', &id) || !number(&p, end, ' ', &v)) return -22;
        uint32_t n = (uint32_t)(end - p) < sizeof(g_stat) - 1 ? (uint32_t)(end - p) : sizeof(g_stat) - 1;
        memcpy(g_stat, p, n);
        g_stat[n] = 0;
        g_pct = v < 0 ? -1 : v > 100 ? 100 : v;
        call_t* c = given((uint32_t)id);
        return v >= 0 && c && c->stops && timer_ms() - c->seen_ms > 1500 ? -125 : 0;
    }
    if (len > 7 && len < 7 + FS_PATH_LEN && !memcmp(p, "detach ", 7)) {
        char w[FS_PATH_LEN];
        memcpy(w, p + 7, len - 7);
        w[len - 7] = 0;
        return fsdisk_image_unmount_at(w) == 0 ? 0 : -2;
    }
    return -22;
}

int repodev_count(void) { return g_n; }

int repodev_at(int i, banana_pkg_t* out) {
    if (i < 0 || i >= g_n) return 0;
    *out = g_list[i];
    return 1;
}

int repodev_find(const char* name, banana_pkg_t* out) {
    for (int i = 0; i < g_n; i++) if (!strcmp(g_list[i].name, name)) return repodev_at(i, out);
    return 0;
}

/* ── repo.h ── */

static void app_file(const char* name, const char* file, char* out, int cap) {
    ksnprintf(out, (size_t)cap, "%s/%s/%s", PKG_DIR, name, file);
}

int repo_update(repo_log_t log, void* ctx, char* msg, int mcap) {
    (void)log; (void)ctx;
    return ask(msg, mcap, "update", NULL, NULL, NULL);
}

int repo_install(const char* name, int reinstall, repo_log_t log, void* ctx, char* msg, int mcap) {
    (void)log; (void)ctx;
    return ask(msg, mcap, "install", name, reinstall ? "1" : "0", NULL);
}

int repo_upgrade(repo_log_t log, void* ctx, char* msg, int mcap) {
    (void)log; (void)ctx;
    return ask(msg, mcap, "upgrade", NULL, NULL, NULL);
}

int repo_remove(const char* name, char* msg, int mcap) { return ask(msg, mcap, "remove", name, NULL, NULL); }

int repodev_install(const char* path, char* msg, int mcap) { return ask(msg, mcap, "installfile", path, NULL, NULL); }

int repo_is_auto(const char* name) {
    char p[FS_PATH_LEN];
    app_file(name, ".auto", p, sizeof(p));
    return fs_find_file(p) >= 0;
}

int repo_newest(const char* name, char* out, int cap) {
    banana_pkg_t p;
    if (!repodev_find(name, &p)) return 0;
    kstrlcpy(out, p.version, (size_t)cap);
    return 1;
}

int repo_status(char* msg, int mcap) {
    if (msg && mcap > 0) kstrlcpy(msg, g_stat, (size_t)mcap);
    return g_pct;
}

int repo_icon(const char* name, char* path, int cap) {
    char p[FS_PATH_LEN];
    app_file(name, "icon.png", p, sizeof(p));
    if (fs_find_file(p) >= 0) { kstrlcpy(path, p, (size_t)cap); return 0; }
    banana_pkg_t have;
    if (!repodev_find(name, &have)) return -1;
    return ask(path, cap, "icon", name, NULL, NULL);
}

int repo_sources(repo_source_t* out, int max) {
    char* t = (char*)kmalloc(TEXT_MAX);
    int n = 0;
    if (!t) return 0;
    if (ask(t, TEXT_MAX, "sources", NULL, NULL, NULL) >= 0) {
        for (char *l = t, *e; *l && n < max; l = e) {
            e = strchr(l, '\n');
            if (!e) break;
            *e++ = 0;
            char* tab = strchr(l, '\t');
            if (!tab || !tab[1] || tab[2] != '\t') continue;
            *tab = 0;
            memset(&out[n], 0, sizeof(out[n]));
            kstrlcpy(out[n].url, l, sizeof(out[n].url));
            out[n].has_key = tab[1] == '1';
            out[n].trusted = tab[3] == '1';
            n++;
        }
    }
    kfree(t);
    return n;
}

int repo_add_source(const char* url, const char* key_hex, int trusted, char* msg, int mcap) {
    return ask(msg, mcap, "addsource", url, key_hex ? key_hex : "", trusted ? "1" : "0");
}

int repo_remove_source(const char* which, char* msg, int mcap) { return ask(msg, mcap, "rmsource", which, NULL, NULL); }

/* at boot: the index of the packages that come with the system, for the
 * program - from the skeletons the build made (tools/mkbuiltinmeta.py), else
 * from the package. Made again when they changed */
void repo_builtin_refresh(void) {
    char head[32];
    int hl = ksnprintf(head, sizeof(head), "#stamp %x\n", builtin_packages_stamp());
    int fi = fs_find_file(REPO_BUILTIN);
    fs_file_t* f = fi >= 0 ? fs_get_file(fi) : NULL;
    if (f && f->content && f->size >= (uint32_t)hl && !memcmp(f->content, head, (size_t)hl)) return;
    bpk_index_t x = { (char*)kmalloc(65536), (uint32_t)hl, 65536, 0 };
    if (!x.text) return;
    memcpy(x.text, head, (size_t)hl + 1);
    for (int i = 0; i < builtin_package_count(); i++) {
        char file[40];
        const uint8_t* skel;
        uint32_t skl, size;
        uint8_t h[32];
        kstrlcpy(file, builtin_package_file(i), sizeof(file));
        if (builtin_package_meta(file, &size, h, &skel, &skl) == 0) { bpk_index_add(&x, skel, skl, size, h, file); continue; }
        char* d;
        uint32_t dl;
        if (builtin_package(file, &d, &dl) != 0) continue;
        sha256(d, dl, h);
        bpk_index_add(&x, (const uint8_t*)d, dl, dl, h, file);
        kfree(d);
    }
    fs_mkdir_p("/var/lib/pkg");
    if (fs_write_path(REPO_BUILTIN, x.text, x.len) < 0) klog("repo: cannot write " REPO_BUILTIN "\n");
    kfree(x.text);
}
#endif
