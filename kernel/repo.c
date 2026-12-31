/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The repositories: in the 32-bit kernel. On the 64-bit system this is the
 * program apps/repod, and the kernel only asks it (kernel/repodev.c). */
#if !defined(__x86_64__) || defined(BANANA_USER_WORKER)
#include "repo.h"
#include "pkg.h"
#include "bpk.h"
#include "fs.h"
#include "kheap.h"
#include "kstring.h"
#include "../net/http.h"
#include "../crypto/sha256.h"
#include "../crypto/ed25519.h"
#include "builtin_apps.h"
#include "buildinfo.h"
#include "crc32c.h"
#ifdef BANANA_USER_WORKER
#include "repod.h"
#endif

#define MAX_SOURCES   16
#define MAX_PKGS      2048
#define MAX_FETCH     (96u << 20)          /* the biggest package downloaded */
#define MAX_PLAN      48                   /* packages one install may bring */

static const char* DEFAULT_SOURCES =
    "# Banana OS package sources - `apt update` after changing this file.\n"
    "#\n"
    "#   repo <url> key=<public key, 64 hex digits>   a signed repository\n"
    "#   repo <url> key=<key>,<key>                   ... with either of two keys\n"
    "#   repo <url> trusted                           no signature (local folders)\n"
    "#\n"
    "# Make your own repository on Linux with tools/repo/banana-repo (see\n"
    "# docs/APPS.md): `banana-repo key` prints the line to put here.\n"
    "\n"
    "# the apps and the examples that come with Banana OS (built into it: no network)\n"
    "repo builtin: trusted\n"
#ifdef BANANA_USER_WORKER
    "\n"
    "# the official repository: github.com/qcom-toolbox/Banana-Packages\n"
    "repo " REPO_OFFICIAL " key=" REPO_OFFICIAL_KEYS "\n"
#endif
    ;

/* the built-in packages' source (kernel/builtin_apps.c) */
#define BUILTIN_URL "builtin:"

/* ── small helpers ───────────────────────────────────────────────── */

static volatile int g_busy;               /* one update / install at a time */
static char         g_stat[160];
static volatile int g_pct = -1;

static int lock(char* msg, int mcap) {
    if (__sync_lock_test_and_set(&g_busy, 1)) {
        kstrlcpy(msg, "another install or update is running - try again when it is done", (size_t)mcap);
        return -1;
    }
    return 0;
}
/* what is going on: kept, and on the 64-bit system told the kernel */
static void told(void) {
#ifdef BANANA_USER_WORKER
    repod_status(g_pct < 0 ? 0 : g_pct, g_stat);
#endif
}
static void unlock(void) {
    g_pct = -1;
    g_stat[0] = 0;
#ifdef BANANA_USER_WORKER
    repod_status(-1, "");
#endif
    __sync_lock_release(&g_busy);
}

static void status(int pct, const char* s) { if (s) kstrlcpy(g_stat, s, sizeof(g_stat)); g_pct = pct; told(); }

int repo_status(char* msg, int mcap) {
    if (msg && mcap > 0) kstrlcpy(msg, g_stat, (size_t)mcap);
    return g_busy ? (g_pct < 0 ? 0 : g_pct) : -1;
}

static void say(repo_log_t log, void* ctx, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
static void say(repo_log_t log, void* ctx, const char* fmt, ...) {
    char line[256];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    kvsnprintf(line, sizeof(line), fmt, ap);
    __builtin_va_end(ap);
    kstrlcpy(g_stat, line, sizeof(g_stat));
    told();
    if (log) log(ctx, line);
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int unhex(const char* s, uint8_t* out, int n) {
    for (int i = 0; i < n; i++) {
        int a = hexval(s[2 * i]), b = a < 0 ? -1 : hexval(s[2 * i + 1]);
        if (a < 0 || b < 0) return -1;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return 0;
}

static void tohex(const uint8_t* d, int n, char* out) {
    static const char H[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) { out[2 * i] = H[d[i] >> 4]; out[2 * i + 1] = H[d[i] & 15]; }
    out[2 * n] = 0;
}

/* a file's bytes, kmalloc'd and NUL-terminated */
static int read_file(const char* path, char** data, uint32_t* len) {
    int fi = fs_find_file(path);
    if (fi < 0) return -1;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    if (!f || (!f->content && f->size)) { fs_unpin(fi); return -1; }
    char* d = (char*)kmalloc(f->size + 1);
    if (!d) { fs_unpin(fi); return -1; }
    if (f->size) memcpy(d, f->content, f->size);
    d[f->size] = 0;
    *data = d;
    *len = f->size;
    fs_unpin(fi);
    return 0;
}

/* ── downloads ───────────────────────────────────────────────────── */

#ifdef BANANA_USER_WORKER
/* (another process, with no rights, talks to the server: apps/repod/get.c) */
void repo_progress(const char* what, uint32_t got, int32_t total) {
    char s[160];
    if (total > 0) ksnprintf(s, sizeof(s), "Downloading %s - %u of %u KB", what, got / 1024, (uint32_t)total / 1024);
    else ksnprintf(s, sizeof(s), "Downloading %s - %u KB", what, got / 1024);
    status(total > 0 ? (int)((uint64_t)got * 100 / (uint32_t)total) : g_pct < 0 ? 0 : g_pct, s);
}
#define fetch repod_fetch
#else

typedef struct { char* buf; uint32_t n, cap; int oom; const char* what; } dl_t;

static int dl_body(void* ctx, const uint8_t* d, uint32_t n) {
    dl_t* b = (dl_t*)ctx;
    if (b->n + n + 1 > MAX_FETCH) { b->oom = 1; return -1; }
    if (b->n + n + 1 > b->cap) {
        uint32_t cap = (b->n + n + 1) * 2;
        if (cap > MAX_FETCH) cap = MAX_FETCH;
        char* nb = (char*)krealloc(b->buf, cap);
        if (!nb) { b->oom = 1; return -1; }
        b->buf = nb;
        b->cap = cap;
    }
    memcpy(b->buf + b->n, d, n);
    b->n += n;
    b->buf[b->n] = 0;
    return 0;
}

static void dl_progress(void* ctx, uint32_t got, int32_t total) {
    dl_t* b = (dl_t*)ctx;
    char s[160];
    if (total > 0) {
        ksnprintf(s, sizeof(s), "Downloading %s - %u of %u KB", b->what, got / 1024, (uint32_t)total / 1024);
        status((int)((uint64_t)got * 100 / (uint32_t)total), s);
    } else {
        ksnprintf(s, sizeof(s), "Downloading %s - %u KB", b->what, got / 1024);
        status(g_pct < 0 ? 0 : g_pct, s);
    }
}

/* url: http://, https:// or file:///path; 0 with *data (kmalloc'd), or -1 */
static int fetch(const char* url, const char* what, char** data, uint32_t* len, char* err, int ecap) {
    if (!strncmp(url, BUILTIN_URL, 8)) {                 /* builtin:/name.bpk - out of the kernel */
        const char* f = strrchr(url, '/');
        f = f ? f + 1 : url + 8;
        if (builtin_package(f, data, len) != 0) { ksnprintf(err, (size_t)ecap, "%s: not built in", f); return -1; }
        return 0;
    }
    if (!strncmp(url, "file://", 7)) {
        if (read_file(url + 7, data, len) != 0) { ksnprintf(err, (size_t)ecap, "%s: no such file", url + 7); return -1; }
        return 0;
    }
    dl_t b = { 0, 0, 0, 0, what };
    http_request_t req;
    memset(&req, 0, sizeof(req));
    req.method = "GET";
    req.follow_redirects = 1;
    req.max_redirects = 10;
    req.timeout_ms = 20000;
    req.user_agent = "BananaOS-apt/1.0";
    req.ctx = &b;
    req.on_body = dl_body;
    req.on_progress = dl_progress;
    http_response_t* resp = (http_response_t*)kmalloc(sizeof(http_response_t));
    if (!resp) { kstrlcpy(err, "out of memory", (size_t)ecap); return -1; }
    char e[128];
    int rc = http_fetch(url, &req, resp, e, sizeof(e));
    if (rc != NET_OK || b.oom || resp->status >= 300) {
        if (b.oom) kstrlcpy(err, "too big, or out of memory", (size_t)ecap);
        else if (rc != NET_OK) kstrlcpy(err, e, (size_t)ecap);
        else ksnprintf(err, (size_t)ecap, "HTTP %d %s", resp->status, resp->reason);
        if (b.buf) kfree(b.buf);
        kfree(resp);
        return -1;
    }
    kfree(resp);
    if (!b.buf) { b.buf = (char*)kmalloc(1); if (!b.buf) return -1; b.buf[0] = 0; }
    *data = b.buf;
    *len = b.n;
    return 0;
}

#endif

/* base + "/" + rel (rel may be a full URL already) */
static void join_url(const char* base, const char* rel, char* out, int cap) {
    if (!strncmp(rel, "http://", 7) || !strncmp(rel, "https://", 8) || !strncmp(rel, "file://", 7) ||
        !strncmp(rel, BUILTIN_URL, 8)) {
        kstrlcpy(out, rel, (size_t)cap);
        return;
    }
    kstrlcpy(out, base, (size_t)cap);
    int n = (int)strlen(out);
    while (n > 0 && out[n - 1] == '/') out[--n] = 0;
    while (*rel == '/') rel++;
    kstrlcat(out, "/", (size_t)cap);
    kstrlcat(out, rel, (size_t)cap);
}

/* ── sources.list ────────────────────────────────────────────────── */

static int kept_list(const char* url, char** d, uint32_t* len, int drop);

static void ensure_sources(void) {
    if (fs_find_file(REPO_SOURCES) >= 0) return;
    fs_mkdir_p("/etc/pkg");
    fs_write_path(REPO_SOURCES, DEFAULT_SOURCES, (uint32_t)strlen(DEFAULT_SOURCES));
}

static int next_word(const char** ps, char* out, int cap) {
    const char* s = *ps;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s || *s == '#' || *s == '\n' || *s == '\r') { *ps = s; return 0; }
    int n = 0;
    while (*s && *s != ' ' && *s != '\t' && *s != '\n' && *s != '\r') { if (n < cap - 1) out[n++] = *s; s++; }
    out[n] = 0;
    *ps = s;
    return 1;
}

/* "HEX" or "HEX,HEX": r's keys too. 0, or -1 (no keys, or too many) */
static int add_keys(repo_source_t* r, const char* s) {
    for (;; s++) {
        if (r->has_key >= REPO_KEYS || unhex(s, r->key[r->has_key], 32) != 0) return -1;
        s += 64;
        if (*s && *s != ',') return -1;
        r->has_key++;
        if (!*s) return 0;
    }
}

int repo_sources(repo_source_t* out, int max) {
    ensure_sources();
    char* d;
    uint32_t len;
    if (read_file(REPO_SOURCES, &d, &len) != 0) return 0;
    int n = 0;
    for (char* line = d; line && *line && n < max;) {
        char* e = strchr(line, '\n');
        if (e) *e = 0;
        const char* s = line;
        char w[8 + 65 * REPO_KEYS];
        if (next_word(&s, w, sizeof(w)) && (!strcmp(w, "repo") || !strcmp(w, "deb"))) {
            repo_source_t* r = &out[n];
            memset(r, 0, sizeof(*r));
            if (next_word(&s, r->url, sizeof(r->url))) {
                while (next_word(&s, w, sizeof(w))) {
                    if (!strncmp(w, "key=", 4)) add_keys(r, w + 4);
                    else if (!strcmp(w, "trusted") || !strcmp(w, "[trusted=yes]")) r->trusted = 1;
                }
                n++;
            }
        }
        line = e ? e + 1 : NULL;
    }
    kfree(d);
    return n;
}

#ifdef BANANA_USER_WORKER
/* the official repository, by its key: its address may change */
static int is_official(const repo_source_t* s) {
    uint8_t key[32];
    if (unhex(REPO_OFFICIAL_KEYS, key, 32) != 0) return 0;
    for (int k = 0; k < s->has_key; k++) if (!memcmp(s->key[k], key, 32)) return 1;
    return 0;
}
/* its address among the sources, or NULL */
static const char* official_there(void) {
    static repo_source_t src[MAX_SOURCES];
    int n = repo_sources(src, MAX_SOURCES);
    for (int i = 0; i < n; i++) if (is_official(&src[i])) return src[i].url;
    return NULL;
}
#endif

int repo_add_source(const char* url, const char* key_hex, int trusted, char* msg, int mcap) {
#ifdef BANANA_USER_WORKER
    if (!strcmp(url, "official")) {
        const char* at = official_there();
        if (at) { ksnprintf(msg, (size_t)mcap, "the official repository is already a source (%s)", at); return -1; }
        url = REPO_OFFICIAL;
        key_hex = REPO_OFFICIAL_KEYS;
        trusted = 0;
    }
#endif
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8) && strncmp(url, "file://", 7) &&
        strcmp(url, BUILTIN_URL)) {
        kstrlcpy(msg, "the address must start with https://, http:// or file:// (or be builtin:)", (size_t)mcap);
        return -1;
    }
    if (strlen(url) >= sizeof(((repo_source_t*)0)->url)) { kstrlcpy(msg, "the address is too long", (size_t)mcap); return -1; }
    for (const char* c = url; *c; c++)                   /* one word on its line of sources.list */
        if ((unsigned char)*c <= ' ' || *c == 0x7F) { kstrlcpy(msg, "the address has a space in it", (size_t)mcap); return -1; }
    static repo_source_t k;
    k.has_key = 0;
    if (key_hex && add_keys(&k, key_hex) != 0) {
        kstrlcpy(msg, "a key is 64 hex digits (banana-repo key prints it)", (size_t)mcap);
        return -1;
    }
    static repo_source_t src[MAX_SOURCES];
    int n = repo_sources(src, MAX_SOURCES);
    for (int i = 0; i < n; i++)
        if (!strcmp(src[i].url, url)) { ksnprintf(msg, (size_t)mcap, "%s is already a source", url); return -1; }
    if (n >= MAX_SOURCES) { kstrlcpy(msg, "too many sources", (size_t)mcap); return -1; }
    char line[sizeof(k.url) + 65 * REPO_KEYS + 24];
    ksnprintf(line, sizeof(line), "repo %s%s%s%s\n", url, key_hex ? " key=" : "", key_hex ? key_hex : "",
              trusted ? " trusted" : "");
    char* d;
    uint32_t len, ll = (uint32_t)strlen(line);
    if (read_file(REPO_SOURCES, &d, &len) != 0) { kstrlcpy(msg, "cannot read " REPO_SOURCES, (size_t)mcap); return -1; }
    char* out = (char*)kmalloc(len + ll + 2);
    if (out) {
        memcpy(out, d, len);
        if (len && d[len - 1] != '\n') out[len++] = '\n';        /* (edited by hand, its last line without an end) */
        memcpy(out + len, line, ll);
    }
    int rc = out ? fs_write_path(REPO_SOURCES, out, len + ll) : -1;
    kfree(out);
    kfree(d);
    if (rc < 0) { kstrlcpy(msg, "cannot write " REPO_SOURCES, (size_t)mcap); return -1; }
    ksnprintf(msg, (size_t)mcap, "added %s - now: apt update", url);
    return 0;
}

int repo_remove_source(const char* which, char* msg, int mcap) {
    ensure_sources();
#ifdef BANANA_USER_WORKER
    if (!strcmp(which, "official")) {
        which = official_there();
        if (!which) { kstrlcpy(msg, "the official repository is not a source", (size_t)mcap); return -1; }
    }
#endif
    char* d;
    uint32_t len;
    if (read_file(REPO_SOURCES, &d, &len) != 0) { kstrlcpy(msg, "cannot read " REPO_SOURCES, (size_t)mcap); return -1; }
    uint32_t num = 0;
    int by_num = k_parse_u32(which, &num);
    char* out = (char*)kmalloc(len + 1);
    if (!out) { kfree(d); return -1; }
    uint32_t o = 0;
    int idx = 0, removed = 0;
    for (char* line = d; line && *line;) {
        char* e = strchr(line, '\n');
        uint32_t ll = e ? (uint32_t)(e - line) + 1 : (uint32_t)strlen(line);
        char copy[320];
        uint32_t cl = ll < sizeof(copy) - 1 ? ll : sizeof(copy) - 1;
        memcpy(copy, line, cl);
        copy[cl] = 0;
        const char* s = copy;
        char w[200], url[200];
        int drop = 0;
        if (next_word(&s, w, sizeof(w)) && (!strcmp(w, "repo") || !strcmp(w, "deb")) && next_word(&s, url, sizeof(url))) {
            idx++;
            if ((by_num && (uint32_t)idx == num) || (!by_num && !strcmp(url, which))) drop = 1;
        }
        if (drop) {                              /* (added again, it starts anew) */
            char* old;
            uint32_t ol;
            kept_list(url, &old, &ol, 1);
            removed++;
        } else { memcpy(out + o, line, ll); o += ll; }
        line = e ? e + 1 : NULL;
    }
    if (removed) fs_write_path(REPO_SOURCES, out, o);
    kfree(out);
    kfree(d);
    if (!removed) { ksnprintf(msg, (size_t)mcap, "no source %s (apt sources lists them)", which); return -1; }
    kstrlcpy(msg, "source removed", (size_t)mcap);
    return 0;
}

/* ── the index ───────────────────────────────────────────────────── */

static repo_pkg_t* g_pkgs;
static int         g_npkgs;
static int         g_loaded;
static uint32_t    g_lists_gen;            /* fs generation when the lists were read */

/* a source's list: named by its URL (until build 611 by its number, "source3",
 * which moved when a source before it was removed) */
static void list_path(const char* url, char* out, int cap) {
    ksnprintf(out, (size_t)cap, "%s/%08x", REPO_LISTS, crc32c(0, url, (uint32_t)strlen(url)));
}

/* the list kept of a source, read: 0, or -1. "#source <url>" is on top: it
 * belongs to the source it came from. drop: deleted instead */
static int kept_list(const char* url, char** d, uint32_t* len, int drop) {
    char want[220], path[FS_PATH_LEN];
    ksnprintf(want, sizeof(want), "#source %s\n", url);
    for (int k = -1; k < MAX_SOURCES; k++) {
        if (k < 0) list_path(url, path, sizeof(path));
        else ksnprintf(path, sizeof(path), "%s/source%d", REPO_LISTS, k);
        if (read_file(path, d, len) != 0) continue;
        int his = !strncmp(*d, want, strlen(want));
        if (his && !drop) return 0;
        kfree(*d);
        if (his) fs_delete(path, 0);
    }
    return -1;
}

/* ... written, with that on top: 0, or -1 */
static int keep_list(const char* url, const char* more, const char* d, uint32_t len) {
    char head[280], path[FS_PATH_LEN], *old;
    uint32_t ol;
    ksnprintf(head, sizeof(head), "#source %s\n%s", url, more);
    uint32_t hl = (uint32_t)strlen(head);
    char* out = (char*)kmalloc(hl + len + 1);
    if (!out) return -1;
    memcpy(out, head, hl);
    memcpy(out + hl, d, len);
    kept_list(url, &old, &ol, 1);
    fs_mkdir_p(REPO_LISTS);
    list_path(url, path, sizeof(path));
    int rc = fs_write_path(path, out, hl + len);
    kfree(out);
    return rc < 0 ? -1 : 0;
}

/* "# Serial: N" among the comments at an index's top: N, or 0 */
static uint32_t serial_of(const char* d) {
    uint32_t v = 0;
    while (d && *d == '#') {
        if (!strncmp(d, "# Serial: ", 10)) { k_parse_u32(d + 10, &v); return v; }
        d = strchr(d, '\n');
        if (d) d++;
    }
    return 0;
}

static int signed_by(const repo_source_t* s, const uint8_t sig[64], const char* d, uint32_t len) {
    for (int k = 0; k < s->has_key; k++) if (ed25519_verify(sig, (const uint8_t*)d, len, s->key[k]) == 0) return 1;
    return 0;
}

/* an index with its signature in it, its last line - or two of them, by two
 * keys. (One file: a server's caches can give today's list with yesterday's
 * Packages.sig.) 1: good, and d is what they sign, without them */
static int signed_inside(const repo_source_t* s, char* d, uint32_t* len) {
    static const char MARK[] = "#signature ";
    uint32_t at = *len;
    for (int lines = 0; lines < 4 && at; lines++) {
        uint32_t l = at - 1;
        while (l && d[l - 1] != '\n') l--;
        if (strncmp(d + l, MARK, sizeof(MARK) - 1)) break;
        at = l;
    }
    for (const char* p = d + at; p && *p;) {
        uint8_t sig[64];
        if (!strncmp(p, MARK, sizeof(MARK) - 1) && unhex(p + sizeof(MARK) - 1, sig, 64) == 0 && signed_by(s, sig, d, at)) {
            d[at] = 0;
            *len = at;
            return 1;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return 0;
}

static int newer_system(repo_pkg_t* p);

static void field(repo_pkg_t* p, const char* k, const char* v) {
#define F(key, dst) if (!strcasecmp(k, key)) { kstrlcpy(p->dst, v, sizeof(p->dst)); return; }
    F("Package", name) F("Version", version) F("Title", title) F("Type", type) F("Category", category)
    F("Description", description) F("Author", author) F("Depends", depends) F("Arch", arch)
    F("Architecture", arch) F("Filename", filename) F("Icon", icon) F("SHA256", sha256)
#undef F
    if (!strcasecmp(k, "Size")) { uint32_t v32 = 0; k_parse_u32(v, &v32); p->size = v32; }
}

/* one index's stanzas into g_pkgs */
static void parse_index(char* text, int source) {
    repo_pkg_t cur;
    memset(&cur, 0, sizeof(cur));
    char* line = text;
    for (;;) {
        char* e = line ? strchr(line, '\n') : NULL;
        if (e) *e = 0;
        int blank = !line || !*line || !strcmp(line, "\r");
        if (blank) {
            if (cur.name[0] && cur.filename[0] && g_npkgs < MAX_PKGS) {
                if (!cur.title[0]) kstrlcpy(cur.title, cur.name, sizeof(cur.title));
                if (!cur.type[0]) kstrlcpy(cur.type, "console", sizeof(cur.type));
                cur.source = source;
                cur.newer = newer_system(&cur);
                g_pkgs[g_npkgs++] = cur;
            }
            memset(&cur, 0, sizeof(cur));
            if (!line) break;
        } else if (line[0] != '#') {
            int l = (int)strlen(line);
            if (l && line[l - 1] == '\r') line[--l] = 0;
            if ((line[0] == ' ' || line[0] == '\t') && cur.name[0]) {     /* a continued description */
                kstrlcat(cur.description, " ", sizeof(cur.description));
                const char* s = line;
                while (*s == ' ' || *s == '\t') s++;
                kstrlcat(cur.description, strcmp(s, ".") ? s : "", sizeof(cur.description));
            } else {
                char* c = strchr(line, ':');
                if (c) {
                    *c = 0;
                    const char* v = c + 1;
                    while (*v == ' ') v++;
                    field(&cur, line, v);
                }
            }
        }
        line = e ? e + 1 : NULL;
    }
}

static void load_index(void) {
    if (g_loaded && g_lists_gen == fs_generation()) return;
    if (!g_pkgs) g_pkgs = (repo_pkg_t*)kmalloc(sizeof(repo_pkg_t) * MAX_PKGS);
    g_npkgs = 0;
    g_loaded = 1;
    if (!g_pkgs) return;
    static repo_source_t src[MAX_SOURCES];
    int n = repo_sources(src, MAX_SOURCES);
    for (int i = 0; i < n; i++) {
        char* d;
        uint32_t len;
        if (kept_list(src[i].url, &d, &len, 0) != 0) continue;
        parse_index(d, i);
        kfree(d);
    }
    g_lists_gen = fs_generation();
}

int repo_count(void) { load_index(); return g_npkgs; }
const repo_pkg_t* repo_at(int i) { load_index(); return i >= 0 && i < g_npkgs ? &g_pkgs[i] : NULL; }

int repo_never_updated(void) { return fs_find_dir(REPO_LISTS) < 0; }

static int arch_ok(const repo_pkg_t* p) {
    if (!p->arch[0] || strstr(p->arch, "all")) return 1;
    return strstr(p->arch, BANANA_ARCH) != NULL;
}

const repo_pkg_t* repo_candidate(const char* name) {
    load_index();
    const repo_pkg_t* best = NULL;
    for (int i = 0; i < g_npkgs; i++) {
        const repo_pkg_t* p = &g_pkgs[i];
        if (strcmp(p->name, name) || !arch_ok(p) || p->newer) continue;
        if (!best || repo_vercmp(p->version, best->version) > 0) best = p;
    }
    return best;
}

/* "op version" satisfied by have? */
static int constraint_ok(const char* have, const char* op, const char* ver) {
    if (!op[0]) return 1;
    int c = repo_vercmp(have, ver);
    if (!strcmp(op, ">=")) return c >= 0;
    if (!strcmp(op, "<=")) return c <= 0;
    if (!strcmp(op, ">>") || !strcmp(op, ">")) return c > 0;
    if (!strcmp(op, "<<") || !strcmp(op, "<")) return c < 0;
    if (!strcmp(op, "=")) return c == 0;
    return 1;
}

/* ── installed packages' extras ──────────────────────────────────── */

static void app_file(const char* name, const char* file, char* out, int cap) {
    ksnprintf(out, (size_t)cap, "%s/%s/%s", PKG_DIR, name, file);
}

int repo_is_auto(const char* name) {
    char p[FS_PATH_LEN];
    app_file(name, ".auto", p, sizeof(p));
    return fs_find_file(p) >= 0;
}

/* an installed package's depends= (from its manifest) */
static void installed_depends(const char* name, char* out, int cap) {
    out[0] = 0;
    char p[FS_PATH_LEN];
    app_file(name, "manifest", p, sizeof(p));
    char* d;
    uint32_t len;
    if (read_file(p, &d, &len) != 0) return;
    for (char* line = d; line && *line;) {
        char* e = strchr(line, '\n');
        if (e) *e = 0;
        if (!strncmp(line, "depends=", 8)) {
            kstrlcpy(out, line + 8, (size_t)cap);
            int l = (int)strlen(out);
            while (l && (out[l - 1] == '\r' || out[l - 1] == ' ')) out[--l] = 0;
        }
        line = e ? e + 1 : NULL;
    }
    kfree(d);
}

/* each "name (op version)" of a Depends line, alternatives split by | */
typedef struct { char name[PKG_NAME_MAX]; char op[3]; char ver[24]; } dep_t;

static int parse_alts(const char* s, dep_t* alts, int max) {
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ' || *s == '|') s++;
        if (!*s) break;
        dep_t* d = &alts[n];
        memset(d, 0, sizeof(*d));
        int k = 0;
        while (*s && *s != ' ' && *s != '(' && *s != '|') { if (k < PKG_NAME_MAX - 1) d->name[k++] = *s; s++; }
        while (*s == ' ') s++;
        if (*s == '(') {
            s++;
            while (*s == ' ') s++;
            k = 0;
            while (*s == '<' || *s == '>' || *s == '=') { if (k < 2) d->op[k++] = *s; s++; }
            while (*s == ' ') s++;
            k = 0;
            while (*s && *s != ')' && *s != ' ') { if (k < 23) d->ver[k++] = *s; s++; }
            while (*s && *s != ')') s++;
            if (*s == ')') s++;
        }
        while (*s == ' ') s++;
        if (d->name[0]) n++;
        if (*s == '|') s++;
        else if (*s && *s != '|') break;
    }
    return n;
}

/* ── the system a package needs ──────────────────────────────────── */

#define SYSTEM "banana-os"

/* this system, as a package's version: its build ("dev": newer than any) */
static const char* system_version(void) {
#ifdef BANANA_USER_WORKER
    const char* b = repod_system_build();
#else
    const char* b = banana_build();
#endif
    return k_isdigit((unsigned char)b[0]) ? b : "99999999";
}

/* p's "banana-os (>= N)" taken out of its Depends, as no package is called
 * that: 1 when this system is not what it asks for */
static int newer_system(repo_pkg_t* p) {
    if (!strstr(p->depends, SYSTEM)) return 0;
    char left[sizeof(p->depends)] = "";
    int newer = 0;
    for (const char* s = p->depends; *s;) {
        char part[128];
        dep_t d;
        int k = 0;
        while (*s == ' ') s++;
        while (*s && *s != ',') { if (k < (int)sizeof(part) - 1) part[k++] = *s; s++; }
        part[k] = 0;
        if (*s == ',') s++;
        if (parse_alts(part, &d, 1) == 1 && !strcmp(d.name, SYSTEM)) { newer |= !constraint_ok(system_version(), d.op, d.ver); continue; }
        if (left[0]) kstrlcat(left, ", ", sizeof(left));
        kstrlcat(left, part, sizeof(left));
    }
    kstrlcpy(p->depends, left, sizeof(p->depends));
    return newer;
}

/* ── installing ──────────────────────────────────────────────────── */

typedef struct { repo_pkg_t p; int as_dep; } plan_t;   /* copies: the index is re-read as files change */

static int in_plan(plan_t* plan, int n, const char* name) {
    for (int i = 0; i < n; i++) if (!strcmp(plan[i].p.name, name)) return 1;
    return 0;
}

/* there is a package of that name, but this system is too old for it */
static int only_newer(const char* name) {
    int newer = 0;
    for (int i = 0; i < g_npkgs; i++) newer |= !strcmp(g_pkgs[i].name, name) && arch_ok(&g_pkgs[i]) && g_pkgs[i].newer;
    return newer && !repo_candidate(name);
}

/* adds what p needs (first) and p to the plan; -1 with msg if it cannot */
static int plan_add(const repo_pkg_t* p, int as_dep, plan_t* plan, int* n, int depth, char* msg, int mcap) {
    if (depth > 16) { ksnprintf(msg, (size_t)mcap, "%s: dependencies go round in circles", p->name); return -1; }
    if (in_plan(plan, *n, p->name)) return 0;
    const char* s = p->depends;
    while (*s) {
        char part[128];
        int k = 0;
        while (*s && *s != ',') { if (k < (int)sizeof(part) - 1) part[k++] = *s; s++; }
        part[k] = 0;
        if (*s == ',') s++;
        dep_t alts[4];
        int na = parse_alts(part, alts, 4);
        if (!na) continue;
        int ok = 0;
        /* already installed in a good version, or on its way */
        for (int a = 0; a < na && !ok; a++) {
            pkg_info_t inst;
            if (pkg_get(alts[a].name, &inst) == 0 && constraint_ok(inst.version, alts[a].op, alts[a].ver)) ok = 1;
            else if (in_plan(plan, *n, alts[a].name)) ok = 1;
        }
        for (int a = 0; a < na && !ok; a++) {
            const repo_pkg_t* c = repo_candidate(alts[a].name);
            if (c && constraint_ok(c->version, alts[a].op, alts[a].ver)) {
                if (plan_add(c, 1, plan, n, depth + 1, msg, mcap) != 0) return -1;
                ok = 1;
            }
        }
        if (!ok && only_newer(alts[0].name)) {
            ksnprintf(msg, (size_t)mcap, "%s needs %s, which needs a newer Banana OS than this one (build %s): `update` gets it", p->name, alts[0].name, system_version());
            return -1;
        }
        if (!ok) {
            ksnprintf(msg, (size_t)mcap, "%s needs %s%s%s%s%s, which no source has (apt update?)", p->name, alts[0].name,
                      alts[0].op[0] ? " (" : "", alts[0].op, alts[0].op[0] ? alts[0].ver : "", alts[0].op[0] ? ")" : "");
            return -1;
        }
    }
    if (*n >= MAX_PLAN) { kstrlcpy(msg, "too many packages at once", (size_t)mcap); return -1; }
    plan[*n].p = *p;
    plan[*n].as_dep = as_dep;
    (*n)++;
    return 0;
}

/* one package downloaded: in memory, or (the program) in a file of its own */
typedef struct {
    uint32_t len;
    uint8_t  hash[32];
    int      ours;               /* the kernel's own (builtin:): it checks what it installs */
    char*    data;
} got_t;

#ifdef BANANA_USER_WORKER
static int  get_package(const char* url, const char* name, got_t* g, char* err, int ecap) {
    memset(g, 0, sizeof(*g));
    g->ours = !strncmp(url, BUILTIN_URL, 8);
    return repod_get(url, name, &g->len, g->hash, err, ecap);
}
static int  put_package(got_t* g, char* msg, int mcap) { (void)g; return repod_put(msg, mcap); }
static void drop_package(got_t* g) { (void)g; repod_drop(); }
#else
static int get_package(const char* url, const char* name, got_t* g, char* err, int ecap) {
    memset(g, 0, sizeof(*g));
    if (fetch(url, name, &g->data, &g->len, err, ecap) != 0) return -1;
    sha256(g->data, g->len, g->hash);
    return 0;
}
static int put_package(got_t* g, char* msg, int mcap) {
    int rc = pkg_install_mem((const uint8_t*)g->data, g->len, msg, mcap);
    kfree(g->data);
    return rc;
}
static void drop_package(got_t* g) { kfree(g->data); }
#endif

/* who asked is gone (Ctrl+C) */
static int stopped(void) {
#ifdef BANANA_USER_WORKER
    return repod_stopped();
#else
    return 0;
#endif
}

/* downloads, checks and installs one package */
static int install_one(const repo_pkg_t* p, int as_dep, repo_log_t log, void* ctx, char* msg, int mcap) {
    if (stopped()) { kstrlcpy(msg, "stopped", (size_t)mcap); return -1; }
    static repo_source_t src[MAX_SOURCES];
    int ns = repo_sources(src, MAX_SOURCES);
    if (p->source >= ns) { kstrlcpy(msg, "the sources changed - run apt update", (size_t)mcap); return -1; }
    const repo_source_t* s = &src[p->source];
    char url[512];
    join_url(s->url, p->filename, url, sizeof(url));
    say(log, ctx, "Get: %s %s (%u KB)", p->name, p->version, (p->size + 1023) / 1024);
    got_t g;
    char err[160];
    if (get_package(url, p->name, &g, err, sizeof(err)) != 0) {
        ksnprintf(msg, (size_t)mcap, "%s: %s", url, err);
        return -1;
    }
    /* the signed index says what the file must be */
    if (!g.ours && p->size && g.len != p->size) {
        ksnprintf(msg, (size_t)mcap, "%s: %u bytes, the index says %u - not installed", p->name, g.len, p->size);
        drop_package(&g);
        return -1;
    }
    if (!g.ours && (p->sha256[0] || s->has_key)) {
        char hx[65];
        tohex(g.hash, 32, hx);
        if (strcasecmp(hx, p->sha256) != 0) {
            ksnprintf(msg, (size_t)mcap, "%s: the download does not match the index (SHA256) - not installed", p->name);
            drop_package(&g);
            return -1;
        }
    }
    int was_auto = repo_is_auto(p->name);
    pkg_info_t before;
    int had = pkg_get(p->name, &before) == 0;
    say(log, ctx, "%s %s (%s)...", had ? "Upgrading" : "Installing", p->name, p->version);
    if (put_package(&g, msg, mcap) != 0) return -1;
    char path[FS_PATH_LEN];
    /* installed only because something needs it: autoremove may take it */
    if ((as_dep && !had) || (had && was_auto && as_dep)) {
        app_file(p->name, ".auto", path, sizeof(path));
        fs_write_path(path, "", 0);
    }
    app_file(p->name, ".origin", path, sizeof(path));
    if (!g.ours) fs_write_path(path, s->url, (uint32_t)strlen(s->url));     /* (its folder may be the image's) */
    if (as_dep) say(log, ctx, "%s", msg);       /* (the last one is the caller's message) */
    return 0;
}

static int install_locked(const char* name, int reinstall, repo_log_t log, void* ctx, char* msg, int mcap) {
    const repo_pkg_t* c = repo_candidate(name);
    if (!c) {
        load_index();
        int other = 0;
        for (int i = 0; i < g_npkgs; i++) if (!strcmp(g_pkgs[i].name, name)) other = 1;
        if (only_newer(name)) ksnprintf(msg, (size_t)mcap, "%s needs a newer Banana OS than this one (build %s): `update` gets it", name, system_version());
        else if (other) ksnprintf(msg, (size_t)mcap, "%s is not made for this computer (%s)", name, BANANA_ARCH);
        else if (repo_never_updated()) ksnprintf(msg, (size_t)mcap, "unknown package %s - run apt update first", name);
        else ksnprintf(msg, (size_t)mcap, "unknown package %s (apt search finds packages)", name);
        return -1;
    }
    pkg_info_t inst;
    if (!reinstall && pkg_get(name, &inst) == 0 && repo_vercmp(inst.version, c->version) >= 0) {
        if (repo_is_auto(name)) {                        /* asked for by name now: keep it */
            char path[FS_PATH_LEN];
            app_file(name, ".auto", path, sizeof(path));
            fs_delete(path, 0);
        }
        ksnprintf(msg, (size_t)mcap, "%s is already the newest version (%s)", name, inst.version);
        return 0;
    }
    static plan_t plan[MAX_PLAN];
    int n = 0;
    if (plan_add(c, 0, plan, &n, 0, msg, mcap) != 0) return -1;
    if (n > 1) {
        char line[200] = "";
        for (int i = 0; i < n; i++) {
            if (i) kstrlcat(line, " ", sizeof(line));
            kstrlcat(line, plan[i].p.name, sizeof(line));
        }
        say(log, ctx, "The following packages will be installed: %s", line);
    }
    for (int i = 0; i < n; i++) {
        if (install_one(&plan[i].p, plan[i].as_dep, log, ctx, msg, mcap) != 0) return -1;
        status((i + 1) * 100 / n, NULL);
    }
    if (repo_is_auto(name)) {
        char path[FS_PATH_LEN];
        app_file(name, ".auto", path, sizeof(path));
        fs_delete(path, 0);
    }
    if (n > 1) ksnprintf(msg, (size_t)mcap, "installed %s %s and %d package%s it needs", plan[n - 1].p.title, plan[n - 1].p.version, n - 1, n == 2 ? "" : "s");
    return 0;
}

int repo_install(const char* name, int reinstall, repo_log_t log, void* ctx, char* msg, int mcap) {
    if (lock(msg, mcap)) return -1;
    status(0, "Preparing...");
    int rc = install_locked(name, reinstall, log, ctx, msg, mcap);
    unlock();
    return rc;
}

/* ── upgrades, removal ───────────────────────────────────────────── */

#define INST_MAX 256
static pkg_info_t g_inst[INST_MAX];

int repo_upgradable(void) {
    int n = pkg_list(g_inst, INST_MAX), up = 0;
    for (int i = 0; i < n && i < INST_MAX; i++) {
        const repo_pkg_t* c = repo_candidate(g_inst[i].name);
        if (c && repo_vercmp(c->version, g_inst[i].version) > 0) up++;
    }
    return up;
}

int repo_upgrade(repo_log_t log, void* ctx, char* msg, int mcap) {
    if (lock(msg, mcap)) return -1;
    static pkg_info_t inst[INST_MAX];
    int n = pkg_list(inst, INST_MAX), done = 0, failed = 0;
    for (int i = 0; i < n && i < INST_MAX && !stopped(); i++) {
        const repo_pkg_t* c = repo_candidate(inst[i].name);
        if (!c || repo_vercmp(c->version, inst[i].version) <= 0) continue;
        say(log, ctx, "%s: %s -> %s", inst[i].name, inst[i].version, c->version);
        char m[160], path[FS_PATH_LEN];
        int was_auto = repo_is_auto(inst[i].name);
        if (install_locked(inst[i].name, 0, log, ctx, m, sizeof(m)) == 0) {
            done++;
            if (was_auto) {                              /* (nobody asked for it by name) */
                app_file(inst[i].name, ".auto", path, sizeof(path));
                fs_write_path(path, "", 0);
            }
        }
        else { failed++; say(log, ctx, "%s: %s", inst[i].name, m); }
    }
    if (!done && !failed) kstrlcpy(msg, "everything is up to date", (size_t)mcap);
    else ksnprintf(msg, (size_t)mcap, "%d upgraded%s", done, failed ? ", some failed (see above)" : "");
    unlock();
    return failed ? -1 : done;
}

int repo_remove(const char* name, char* msg, int mcap) {
    if (lock(msg, mcap)) return -1;
    int rc = pkg_remove(name, msg, mcap);
    unlock();
    return rc;
}

/* marks everything name needs (installed) as needed */
static void mark_needed(const char* name, char* needed, int n, int depth) {
    if (depth > 16) return;
    char deps[128];
    installed_depends(name, deps, sizeof(deps));
    const char* s = deps;
    while (*s) {
        char part[128];
        int k = 0;
        while (*s && *s != ',') { if (k < (int)sizeof(part) - 1) part[k++] = *s; s++; }
        part[k] = 0;
        if (*s == ',') s++;
        dep_t alts[4];
        int na = parse_alts(part, alts, 4);
        for (int a = 0; a < na; a++)
            for (int i = 0; i < n; i++)
                if (!needed[i] && !strcmp(g_inst[i].name, alts[a].name)) { needed[i] = 1; mark_needed(g_inst[i].name, needed, n, depth + 1); }
    }
}

int repo_autoremove(repo_log_t log, void* ctx, char* msg, int mcap) {
    if (lock(msg, mcap)) return -1;
    int n = pkg_list(g_inst, INST_MAX);
    if (n > INST_MAX) n = INST_MAX;
    char needed[INST_MAX];
    for (int i = 0; i < n; i++) needed[i] = !repo_is_auto(g_inst[i].name);
    for (int i = 0; i < n; i++) if (needed[i]) mark_needed(g_inst[i].name, needed, n, 0);
    int removed = 0;
    for (int i = 0; i < n; i++) {
        if (needed[i]) continue;
        char m[160];
        if (pkg_remove(g_inst[i].name, m, sizeof(m)) == 0) { removed++; say(log, ctx, "Removing %s", g_inst[i].name); }
    }
    if (removed) ksnprintf(msg, (size_t)mcap, "%d package%s removed", removed, removed == 1 ? "" : "s");
    else kstrlcpy(msg, "nothing to remove", (size_t)mcap);
    unlock();
    return removed;
}

/* ── apt update ──────────────────────────────────────────────────── */

/* a local folder without an index: its .bpk files are the packages */
static char* flat_index(const char* dir, int* count) {
    int idx[128];
    int n = fs_list_files(dir, idx, 128);
    if (n > 128) n = 128;
    bpk_index_t x = { (char*)kmalloc(4096), 0, 4096, 0 };
    if (!x.text) return NULL;
    x.text[0] = 0;
    for (int i = 0; i < n; i++) {
        fs_file_t* fi = fs_file_info(idx[i]);
        if (!fi) continue;
        int nl = (int)strlen(fi->name);
        if (nl < 5 || strcasecmp(fi->name + nl - 4, ".bpk")) continue;
        char path[FS_PATH_LEN];
        ksnprintf(path, sizeof(path), "%s/%s", dir, fi->name);
        char* d;
        uint32_t dl;
        if (read_file(path, &d, &dl) != 0) continue;
        uint8_t h[32];
        sha256(d, dl, h);
        bpk_index_add(&x, (const uint8_t*)d, dl, dl, h, strrchr(path, '/') + 1);
        kfree(d);
    }
    *count = x.count;
    return x.text;
}

/* the packages that come with the system (builtin:) */
#ifdef BANANA_USER_WORKER
/* (their index is a file of the image: tools/mk_sysapps.py) */
uint32_t builtin_packages_stamp(void) {
    char* d;
    uint32_t len, v = 0;
    if (read_file(REPO_BUILTIN, &d, &len) != 0) return 0;
    if (len > 7 && !strncmp(d, "#stamp ", 7))
        for (const char* c = d + 7; hexval(*c) >= 0; c++) v = v << 4 | (uint32_t)hexval(*c);
    kfree(d);
    return v;
}
static char* builtin_index(int* count) {
    char* d;
    uint32_t len;
    *count = 0;
    if (read_file(REPO_BUILTIN, &d, &len) != 0) return NULL;
    char* e = strchr(d, '\n');
    if (e && d[0] == '#') memmove(d, e + 1, strlen(e + 1) + 1);
    return d;
}
#else
static char* builtin_index(int* count) {
    bpk_index_t x = { (char*)kmalloc(4096), 0, 4096, 0 };
    if (!x.text) return NULL;
    x.text[0] = 0;
    for (int i = 0; i < builtin_package_count(); i++) {
        char fname[40];
        kstrlcpy(fname, builtin_package_file(i), sizeof(fname));
        /* what the build found out about it (tools/mkbuiltinmeta.py) - else
         * the package itself, unpacked and hashed (~0.9 s for them all in QEMU) */
        const uint8_t* skel;
        uint32_t skl, size;
        uint8_t h[32];
        if (builtin_package_meta(fname, &size, h, &skel, &skl) == 0) {
            bpk_index_add(&x, skel, skl, size, h, fname);
            continue;
        }
        char* d;
        uint32_t dl;
        if (builtin_package(fname, &d, &dl) != 0) continue;
        sha256(d, dl, h);
        bpk_index_add(&x, (const uint8_t*)d, dl, dl, h, fname);
        kfree(d);
    }
    *count = x.count;
    return x.text;
}
#endif

#ifdef BANANA_USER_WORKER
/* the official repository is a source from the start; on a system that was
 * there before it, once. One that the user takes out stays out */
#define OFFICIAL_ONCE "/var/lib/pkg/official"
static void official_source(void) {
    static repo_source_t src[MAX_SOURCES];
    char msg[200];
    if (fs_find_file(OFFICIAL_ONCE) >= 0) return;
    int n = repo_sources(src, MAX_SOURCES), there = 0;
    for (int i = 0; i < n; i++) there |= !strcmp(src[i].url, REPO_OFFICIAL) || is_official(&src[i]);
    if (!there && repo_add_source(REPO_OFFICIAL, REPO_OFFICIAL_KEYS, 0, msg, sizeof(msg)) != 0) return;
    fs_mkdir_p("/var/lib/pkg");
    fs_write_path(OFFICIAL_ONCE, "", 0);
}
#endif

/* At boot: the builtin: source is in sources.list (systems from before
 * build 159 get it; their ~/Examples source goes, the same packages being
 * built in), and its list is made again when this kernel's packages
 * changed - so the App Store shows them without an `apt update`. */
void repo_builtin_refresh(void) {
    static repo_source_t src[MAX_SOURCES];
#ifdef BANANA_USER_WORKER
    official_source();
#endif
    int n = repo_sources(src, MAX_SOURCES), there = 0;
    for (int i = 0; i < n; i++) there |= !strcmp(src[i].url, BUILTIN_URL);
    if (!there) {
        char msg[96];
        repo_remove_source("file:///home/banana/Examples", msg, sizeof(msg));
        if (repo_add_source(BUILTIN_URL, NULL, 1, msg, sizeof(msg)) != 0) return;
    }
    char stamp[40];
    ksnprintf(stamp, sizeof(stamp), "#stamp %x\n", builtin_packages_stamp());
    char* d;
    uint32_t len;
    if (kept_list(BUILTIN_URL, &d, &len, 0) == 0) {
        const char* second = strchr(d, '\n');
        int same = second && !strncmp(second + 1, stamp, strlen(stamp));
        kfree(d);
        if (same) return;                              /* (made from these packages already) */
    }
    int count = 0;
    char* idx = builtin_index(&count);
    if (!idx) return;
    if (keep_list(BUILTIN_URL, stamp, idx, (uint32_t)strlen(idx)) == 0) g_loaded = 0;
    kfree(idx);
}

/* a source's index, its signature checked: 0 (*d kmalloc'd), or -1 with err.
 * *flat: made here, of packages that need no signature */
static int read_index(const repo_source_t* s, char** d, uint32_t* len, int* flat, char* err, int ecap) {
    char url[512];
    *d = NULL;
    *len = 0;
    *flat = 0;
    if (!strcmp(s->url, BUILTIN_URL)) {                     /* the kernel's own packages */
        int count = 0;
        *d = builtin_index(&count);
        if (!*d) { kstrlcpy(err, "its list is not there", (size_t)ecap); return -1; }
        *len = (uint32_t)strlen(*d);
        *flat = 1;
        return 0;
    }
    join_url(s->url, "Packages", url, sizeof(url));
    if (fetch(url, "the package list", d, len, err, ecap) != 0) {
        *d = NULL;
        /* a plain local folder of .bpk files */
        if (!strncmp(s->url, "file://", 7) && fs_find_dir(s->url + 7) >= 0) {
            int count = 0;
            *d = flat_index(s->url + 7, &count);
            if (*d) { *len = (uint32_t)strlen(*d); *flat = 1; return 0; }
        }
        return -1;
    }
    if (s->has_key && !signed_inside(s, *d, len)) {
        char* sig = NULL;
        uint32_t sl = 0;
        uint8_t sb[64];
        join_url(s->url, "Packages.sig", url, sizeof(url));
        int good = fetch(url, "the signature", &sig, &sl, err, ecap) == 0 && sl >= 128 &&
                   unhex(sig, sb, 64) == 0 && signed_by(s, sb, *d, *len);
        if (sig) kfree(sig);
        if (good) return 0;
        kstrlcpy(err, "the signature does not match its key: ignored", (size_t)ecap);
    } else if (!s->has_key && !s->trusted) {
        ksnprintf(err, (size_t)ecap, "not signed: add key=<its key> (or trusted) in %s", REPO_SOURCES);
    } else return 0;
    kfree(*d);
    *d = NULL;
    return -1;
}

#ifdef BANANA_USER_WORKER
/* sources.list with one address in place of another */
static int change_source(const char* from, const char* to) {
    char *d, *out;
    uint32_t len, o = 0, tl = (uint32_t)strlen(to), fl = (uint32_t)strlen(from);
    if (read_file(REPO_SOURCES, &d, &len) != 0) return -1;
    out = (char*)kmalloc(len + tl + 1);
    if (!out) { kfree(d); return -1; }
    int changed = 0;
    for (char* line = d; *line;) {
        char* e = strchr(line, '\n');
        uint32_t ll = e ? (uint32_t)(e - line) + 1 : (uint32_t)strlen(line);
        const char* s = line;
        char w[8], url[200];
        if (!changed && next_word(&s, w, sizeof(w)) && (!strcmp(w, "repo") || !strcmp(w, "deb")) && next_word(&s, url, sizeof(url)) && !strcmp(url, from)) {
            uint32_t at = (uint32_t)(s - line) - fl;
            memcpy(out + o, line, at);
            memcpy(out + o + at, to, tl);
            memcpy(out + o + at + tl, s, ll - at - fl);
            o += ll - fl + tl;
            changed = 1;
        } else { memcpy(out + o, line, ll); o += ll; }
        line += ll;
    }
    int rc = changed ? fs_write_path(REPO_SOURCES, out, o) : -1;
    kfree(out);
    kfree(d);
    return rc < 0 ? -1 : 0;
}

/* The official repository does not answer, or not with its key: its owner's
 * name on GitHub may have changed, and its address with it. GitHub is asked
 * for the one it has now (by its number, which nobody else can get; by curl,
 * which makes sure that it is GitHub), and what is there counts only with the
 * same keys. 0: *s has the new address, and its
 * index is in *d */
static int official_moved(repo_source_t* s, repo_log_t log, void* ctx, char** d, uint32_t* len) {
    static char j[32768];
    char err[160], owner[64], name[104];
    int flat, o = 0, n = 0;
    if (!is_official(s) || repod_ask(REPO_OFFICIAL_NOW, j, sizeof(j)) != 0) return -1;
    const char* p = strstr(j, "\"full_name\"");
    if (p) p = strchr(p + 11, '"');
    if (p) p++;
    for (; p && *p && *p != '/' && *p != '"' && o < (int)sizeof(owner) - 1; p++) owner[o++] = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    if (p && *p == '/') for (p++; *p && *p != '"' && n < (int)sizeof(name) - 1; p++) name[n++] = *p;
    int whole = p && *p == '"';
    owner[o] = name[n] = 0;
    for (int i = 0; i < o; i++) whole &= owner[i] == '-' || (owner[i] >= '0' && owner[i] <= '9') || (owner[i] >= 'a' && owner[i] <= 'z');
    for (int i = 0; i < n; i++) whole &= name[i] == '-' || name[i] == '.' || name[i] == '_' || (name[i] >= '0' && name[i] <= '9') || ((name[i] | 32) >= 'a' && (name[i] | 32) <= 'z');
    if (!whole || !o || !n) return -1;
    static repo_source_t t;
    t = *s;
    ksnprintf(t.url, sizeof(t.url), "https://%s.github.io/%s", owner, name);
    if (!strcmp(t.url, s->url) || read_index(&t, d, len, &flat, err, sizeof(err)) != 0) return -1;
    say(log, ctx, "The official repository is at %s now", t.url);
    *s = t;
    return 0;
}
#endif

int repo_update(repo_log_t log, void* ctx, char* msg, int mcap) {
    if (lock(msg, mcap)) return -1;
    static repo_source_t src[MAX_SOURCES];
    int n = repo_sources(src, MAX_SOURCES);
    fs_mkdir_p(REPO_LISTS);
    int ok = 0, bad = 0;
    char why[260] = "";                          /* the first source that failed */
#define FAILED(...) do { char l_[260]; ksnprintf(l_, sizeof(l_), __VA_ARGS__); say(log, ctx, "Err:%d %s", i + 1, l_); bad++; \
                         if (!why[0]) kstrlcpy(why, l_, sizeof(why)); } while (0)
    for (int i = 0; i < n && !stopped(); i++) {
        repo_source_t* s = &src[i];
        status(i * 100 / (n ? n : 1), NULL);
        char err[160], before[sizeof(s->url)];
        char* d;
        uint32_t len;
        int flat;
        kstrlcpy(before, s->url, sizeof(before));
        say(log, ctx, "Get:%d %s", i + 1, s->url);
        if (read_index(s, &d, &len, &flat, err, sizeof(err)) != 0) {
#ifdef BANANA_USER_WORKER
            if (official_moved(s, log, ctx, &d, &len) != 0)
#endif
            { FAILED("%s - %s", s->url, err); continue; }
        }
        /* (signed once, but not today's: what it had wrong could come back) */
        char* old;
        uint32_t ol, was = 0;
        if (s->has_key && !flat && kept_list(before, &old, &ol, 0) == 0) {
            was = serial_of(old);
            kfree(old);
        }
        if (serial_of(d) < was) {
            /* (the serial is a time. A server's caches can give the one of some minutes ago) */
            if (was - serial_of(d) > 86400) FAILED("%s - its list is older than the one there is: ignored", s->url);
            else { say(log, ctx, "Hit:%d %s", i + 1, s->url); ok++; }
            kfree(d);
            continue;
        }
        if (keep_list(s->url, "", d, len) == 0) ok++;
        else FAILED("%s - its list cannot be written", s->url);
        kfree(d);
#ifdef BANANA_USER_WORKER
        if (strcmp(before, s->url) && change_source(before, s->url) == 0) kept_list(before, &old, &ol, 1);
#endif
    }
#undef FAILED
    g_loaded = 0;
    load_index();
    int avail = 0;
    for (int i = 0; i < g_npkgs; i++) if (arch_ok(&g_pkgs[i]) && repo_candidate(g_pkgs[i].name) == &g_pkgs[i]) avail++;
    unlock();
    int up = repo_upgradable();
    ksnprintf(msg, (size_t)mcap, "%d package%s from %d source%s", avail, avail == 1 ? "" : "s", ok, ok == 1 ? "" : "s");
    if (up) {
        char more[64];
        ksnprintf(more, sizeof(more), " - %d can be upgraded (apt upgrade)", up);
        kstrlcat(msg, more, (size_t)mcap);
    }
    if (bad) {
        kstrlcat(msg, bad > 1 ? " - some sources failed: " : " - one failed: ", (size_t)mcap);
        kstrlcat(msg, why, (size_t)mcap);
    }
    return bad && !ok ? -1 : avail;
}

/* ── icons ───────────────────────────────────────────────────────── */

int repo_icon(const char* name, char* path, int cap) {
    char p[FS_PATH_LEN];
    app_file(name, "icon.png", p, sizeof(p));
    if (fs_find_file(p) >= 0) { kstrlcpy(path, p, (size_t)cap); return 0; }
    const repo_pkg_t* c = repo_candidate(name);
    if (!c || !c->icon[0]) return -1;
    ksnprintf(p, sizeof(p), "%s/%s-%s.png", REPO_ICONS, name, c->version);
    if (fs_find_file(p) >= 0) { kstrlcpy(path, p, (size_t)cap); return 0; }
    static repo_source_t src[MAX_SOURCES];
    int ns = repo_sources(src, MAX_SOURCES);
    if (c->source >= ns) return -1;
    char url[512], err[128];
    join_url(src[c->source].url, c->icon, url, sizeof(url));
    char* d;
    uint32_t len;
    if (fetch(url, "an icon", &d, &len, err, sizeof(err)) != 0) return -1;
    fs_mkdir_p(REPO_ICONS);
    int rc = len > 0 && len < (1u << 20) ? fs_write_path(p, d, len) : -1;
    kfree(d);
    if (rc < 0) return -1;
    kstrlcpy(path, p, (size_t)cap);
    return 0;
}

/* the version a repository has for this computer: 1, or 0 (none) */
int repo_newest(const char* name, char* out, int cap) {
    const repo_pkg_t* c = repo_candidate(name);
    if (c) kstrlcpy(out, c->version, (size_t)cap);
    return c != NULL;
}
#endif
