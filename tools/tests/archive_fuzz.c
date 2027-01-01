/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Archives that lie: what the kernel reads of a .zip (kernel/zip.c), a package
 * (kernel/bpk.c) and a theme (gui/theme.c), on this PC with the sanitizers
 * (tools/test_archive_fuzz.py).
 *   archive_fuzz SEED ROUNDS
 * Good ones are made, read back, spoiled: sizes, places, names, or their end is
 * missing. Nothing outside them is read, nothing outside the chosen folder is
 * written, and what comes out of a .zip has the checksum it names. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "../../third_party/stb/stb_image.h"
#pragma GCC diagnostic pop
#include "../../kernel/zip.c"
#define order order_of
#include "../../kernel/bpk.c"
#include "../../gui/theme.c"

static uint32_t seed;
static uint32_t R(uint32_t n) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return n ? seed % n : 0; }
static unsigned long g_round;
static void fail(const char* what, const char* of) { fprintf(stderr, "FAIL (round %lu): %s: %s\n", g_round, what, of); abort(); }

/* ── a file system: some files with their whole path, any folder ── */
#define FILES 64
static struct { char path[FS_PATH_LEN]; fs_file_t f; } g_file[FILES];
static const char* g_dest;               /* where may be written, NULL: anywhere */
static uint32_t g_room;                  /* bytes that may still be written */
int fs_find_file(const char* p) { for (int i = 0; i < FILES; i++) if (g_file[i].path[0] && !strcmp(g_file[i].path, p)) return i; return -1; }
int fs_find_dir(const char* p) { size_t n = strlen(p); for (int i = 0; i < FILES; i++) if (!strncmp(g_file[i].path, p, n) && g_file[i].path[n] == '/') return 1000 + i; return -1; }
int fs_mkdir_p(const char* p) { if (g_dest && (strncmp(p, g_dest, strlen(g_dest)) || strstr(p, "/../"))) fail("a folder outside", p); return 999; }
fs_file_t* fs_get_file(int i) { return i >= 0 && i < FILES && g_file[i].path[0] ? &g_file[i].f : NULL; }
fs_file_t* fs_file_info(int i) { return fs_get_file(i); }
int fs_read(int i, uint32_t off, void* b, uint32_t n) { fs_file_t* f = fs_get_file(i); if (!f || off >= f->size) return 0; if (n > f->size - off) n = f->size - off; if (n > 1000) n = 1000; memcpy(b, f->content + off, n); return (int)n; }
void fs_delete(const char* p, int r) { (void)r; int i = fs_find_file(p); if (i < 0) return; free(g_file[i].f.content); memset(&g_file[i], 0, sizeof(g_file[i])); }
int fs_write_path(const char* p, const void* d, uint32_t n) {
    if (g_dest && (strncmp(p, g_dest, strlen(g_dest)) || p[strlen(g_dest)] != '/' || strstr(p, "/../") || !strcmp(p + strlen(p) - 3 * (strlen(p) > 3), "/..") )) fail("a file outside", p);
    if (strlen(p) >= FS_PATH_LEN || n > g_room) return -1;
    char* c = malloc(n ? n : 1);
    memcpy(c, d, n);
    fs_delete(p, 0);
    for (int i = 0; i < FILES; i++) if (!g_file[i].path[0]) {
        const char* b = strrchr(p, '/');
        strcpy(g_file[i].path, p);
        kstrlcpy(g_file[i].f.name, b ? b + 1 : p, sizeof(g_file[i].f.name));
        g_file[i].f.content = c;
        g_file[i].f.size = n;
        g_room -= n;
        return i;
    }
    free(c);
    return -1;
}
int fs_append(int i, const void* d, uint32_t n) { fs_file_t* f = fs_get_file(i); f->content = realloc(f->content, f->size + n + 1); memcpy(f->content + f->size, d, n); f->size += n; return 0; }
int fs_list_files(const char* dir, int* idx, int max) {
    size_t n = strlen(dir);
    int k = 0;
    for (int i = 0; i < FILES && k < max; i++) if (!strncmp(g_file[i].path, dir, n) && g_file[i].path[n] == '/' && !strchr(g_file[i].path + n + 1, '/')) idx[k++] = i;
    return k;
}
int fs_list_dirs(const char* dir, int* idx, int max) { (void)dir; (void)idx; (void)max; return 0; }
const fs_dir_t* fs_get_dir(int i) { (void)i; return NULL; }
void fs_dir_path(int i, char* b, int cap) { (void)i; kstrlcpy(b, "/in", (size_t)cap); }
int fs_stat(const char* p, int follow, fs_stat_t* s) { (void)p; (void)follow; memset(s, 0, sizeof(*s)); return 0; }
void fs_set_times(int dir, int i, uint64_t m, uint64_t c, uint32_t a) { (void)dir; (void)i; (void)a; (void)m; (void)c; }
int fs_access_entry(int dir, int i, uint32_t how) { (void)dir; (void)i; (void)how; return 1; }
static void wipe(void) { for (int i = 0; i < FILES; i++) if (g_file[i].path[0]) { free(g_file[i].f.content); memset(&g_file[i], 0, sizeof(g_file[i])); } g_room = 64u << 20; }

/* ── the rest of the system ── */
size_t kstrlcpy(char* d, const char* s, size_t n) { size_t l = strlen(s), k = l < n ? l : n - 1; if (n) { memcpy(d, s, k); d[k] = 0; } return l; }
size_t kstrlcat(char* d, const char* s, size_t n) { size_t l = strlen(d); return l < n ? l + kstrlcpy(d + l, s, n - l) : l + strlen(s); }
int k_isdigit(int c) { return c >= 48 && c <= 57; }
int ksnprintf(char* b, size_t n, const char* f, ...) { va_list a; va_start(a, f); int r = vsnprintf(b, n, f, a); va_end(a); return n && r >= (int)n ? (int)n - 1 : r; }
void* kmalloc(size_t n) { return n > (256u << 20) ? NULL : malloc(n); }
void* krealloc(void* p, size_t n) { return realloc(p, n); }
void  kfree(void* p) { free(p); }
uint32_t rtc_now(void) { return 1700000000; }
uint32_t rtc_make_time(int y, int mo, int d, int h, int mi, int s) { return (uint32_t)((((y - 1970) * 372 + mo * 31 + d) * 24 + h) * 60 + mi) * 60u + (uint32_t)s; }
void rtc_split_time(uint32_t t, rtc_datetime_t* dt) { memset(dt, 0, sizeof(*dt)); dt->year = 2026; dt->month = 12; dt->day = (int)(t % 28) + 1; }
uint32_t tz_to_utc(uint32_t t) { return t; }
uint32_t tz_to_local(uint32_t t) { return t; }
int  boottime_ready(void) { return 0; }
void task_maybe_yield(void) { }
int  settings_get(const char* k, char* v, int cap) { (void)k; (void)v; (void)cap; return 0; }
void settings_set(const char* k, const char* v) { (void)k; (void)v; }
int  wallpaper_find_preset(const char* n) { (void)n; return -1; }
void wallpaper_set_preset(int i) { (void)i; }
int  wallpaper_set_file(const char* p, image_mode_t m, char* e, uint32_t n) { (void)m; (void)e; (void)n; if (strlen(p) >= FS_PATH_LEN) fail("a path", p); return 0; }

/* ── spoiling ── */
static uint32_t odd(uint32_t len) {
    switch (R(8)) {
    case 0: return R(64);
    case 1: return 0u - 1 - R(64);
    case 2: return len - 1 - R(64);
    case 3: return len + R(64);
    case 4: return 0x7FFFFFFFu + R(3);
    case 5: return 1u << R(32);
    case 6: return R(len);
    default: return R(0) ^ seed;
    }
}
static void put(uint8_t* d, uint32_t len, uint32_t o, uint32_t v, int n) { for (int i = 0; i < n; i++) if (o < len && (uint32_t)i < len - o) d[o + (uint32_t)i] = (uint8_t)(v >> 8 * i); }
static const char* const NAMES[] = { "../out", "/etc/passwd", "a/../../b", "C:/x", "..", ".", "", "a//b", "\\..\\x", "x/", "dark.theme", "sub/one.txt/two" };

static void spoil_zip(uint8_t* d, uint32_t* len) {
    uint32_t where[24];
    int n = 0;
    for (uint32_t i = 0; i + 4 < *len && n < 24; i++) { uint32_t s = get32(d + i); if (s == SIG_LOCAL || s == SIG_CENTRAL || s == SIG_END) where[n++] = i; }
    for (int k = 1 + (int)R(3); k > 0 && n; k--) {
        uint32_t o = where[R(3) ? n - 1 - (int)R((uint32_t)(n < 5 ? n : 5)) : (int)R((uint32_t)n)], s = get32(d + o);
        switch (R(6)) {
        case 0: put(d, *len, o + 4 + R(42), odd(*len), 1 + (int)R(4)); break;
        case 1: put(d, *len, o + (s == SIG_END ? 10 : s == SIG_CENTRAL ? 20 : 18), odd(*len), 4); break;
        case 2: put(d, *len, o + (s == SIG_END ? 16 : s == SIG_CENTRAL ? 42 : 26), odd(*len), 4); break;
        case 3: {                                                     /* another name */
            const char* w = NAMES[R(sizeof(NAMES) / sizeof(*NAMES))];
            uint32_t at = o + (s == SIG_CENTRAL ? 46 : 30), room = s == SIG_CENTRAL ? get16(d + o + 28) : 0;
            for (uint32_t i = 0; i < room; i++) put(d, *len, at + i, i < strlen(w) ? (uint8_t)w[i] : 0, 1);
            break;
        }
        case 4: put(d, *len, R(*len), R(256), 1); break;
        default: if (!R(4)) *len = R(*len) + 1; else put(d, *len, o + (s == SIG_CENTRAL ? 24 : 28), odd(*len), 4); break;
        }
    }
}
static void zip_back(const zip_entry_t* e, const char* note, void* arg) {
    char p[FS_PATH_LEN];
    if (note || e->is_dir || safe_path((const char*)arg, e->name, p, sizeof(p))) return;
    int i = fs_find_file(p);
    if (i < 0) fail("said to be there", p);
    if (g_file[i].f.size != e->size || crc32_update(0, (const uint8_t*)g_file[i].f.content, e->size) != e->crc) fail("not what was packed", p);
}
static const char THEME[] = "# one\nname=Night sky\nauthor=me\nwallpaper=stars.png\nbase=#101418\nsurface=#1A2026\nraised = #242C34\nline=#303A44\ntext_dim=#8899AA\ntext=#E8EEF4\naccent=#4FA3FF\n";

static void zips(unsigned long rounds) {
    char text[9000], err[200];
    const char* const in[] = { "/in/dark.theme", "/in/stars.png", "/in/long.txt", "/in/empty" };
    wipe();
    for (size_t i = 0; i < sizeof(text); i++) text[i] = (char)(i % 97 < 60 ? 'a' + i % 7 : R(256));
    fs_write_path(in[0], THEME, sizeof(THEME) - 1);
    fs_write_path(in[1], text + 3000, 700);
    fs_write_path(in[2], text, sizeof(text));
    fs_write_path(in[3], "", 0);
    zip_stats_t st;
    if (zip_create("/good.zip", in, 4, 0, NULL, NULL, &st, err, sizeof(err)) < 0) fail("a good one is not made", err);
    int g = fs_find_file("/good.zip");
    uint32_t n = g_file[g].f.size;
    uint8_t* good = malloc(n);
    memcpy(good, g_file[g].f.content, n);
    unsigned long whole = 0, files = 0;
    for (g_round = 0; g_round < rounds; g_round++) {
        uint32_t len = n;
        uint8_t* d = malloc(n);
        memcpy(d, good, n);
        if (g_round) spoil_zip(d, &len);
        uint8_t* exact = malloc(len);                                 /* (nothing behind it) */
        memcpy(exact, d, len);
        free(d);
        wipe();
        g_dest = NULL;
        fs_write_path("/bad.btheme", exact, len);
        free(exact);
        g_dest = "/out/x";
        int l = zip_list("/bad.btheme", NULL, NULL, err, sizeof(err)), r = zip_extract("/bad.btheme", "/out/x", ZIP_OVERWRITE, zip_back, (void*)"/out/x", &st, err, sizeof(err));
        if (!g_round && (l != 4 || r || st.files != 4 || st.failed)) fail("a good one is not read", err);
        whole += r == 0 && st.files == 4;
        files += (unsigned long)st.files;
        g_dest = THEME_DIR;
        theme_init();
        int t = theme_install("/bad.btheme", err, sizeof(err));
        if (!g_round && (t < 0 || strcmp(theme_get(t)->name, "Night sky"))) fail("a good theme is not taken", err);
        if (t >= 0) theme_apply(t);
    }
    free(good);
    g_dest = NULL;
    printf("zip: %lu spoiled, %lu gave all their files, %lu files in all\n", rounds, whole, files);
}

static void themes(unsigned long rounds) {
    unsigned long taken = 0;
    for (g_round = 0; g_round < rounds; g_round++) {
        uint32_t len = sizeof(THEME) - 1;
        char* d = malloc(len);
        memcpy(d, THEME, len);
        for (int k = (int)R(5); k > 0 && g_round; k--) d[R(len)] = (char)(R(2) ? "\n=# \t\r\0;["[R(9)] : (int)R(256));
        if (g_round && !R(5)) len = R(len) + 1;
        char* exact = malloc(len), err[40];
        memcpy(exact, d, len);
        free(d);
        theme_t t;
        int r = theme_parse(exact, len, &t, err, sizeof(err));
        if (!g_round && r) fail("a good theme", err);
        taken += r == 0;
        free(exact);
    }
    printf("theme: %lu spoiled, %lu still themes\n", rounds, taken);
}

static uint32_t pack(uint8_t* d, const char* const (*files)[2], int n) {
    uint32_t at = 8 + (uint32_t)n * BPK_ENT_SIZE;
    memcpy(d, "BPK1", 4);
    put32(d + 4, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        uint8_t* e = d + 8 + i * BPK_ENT_SIZE;
        uint32_t l = (uint32_t)strlen(files[i][1]);
        memset(e, 0, BPK_ENT_SIZE);
        strcpy((char*)e, files[i][0]);
        put32(e + BPK_ENT_NAME, at);
        put32(e + BPK_ENT_NAME + 4, l);
        memcpy(d + at, files[i][1], l);
        at += l;
    }
    return at;
}
static void packages(unsigned long rounds) {
    static const char* const F[][2] = { { "manifest", "name=demo\ntitle=A demo\nversion=1.2-3\ntype=gui\ndescription=Something to try\nauthor=me\ncategory=Office\ndepends=one, two (>= 2)\n" }, { "app-x86_64", "code" }, { "icon.png", "picture" }, { "data/a.txt", "text" } };
    static uint8_t good[4096];
    uint32_t n = pack(good, F, 4);
    unsigned long taken = 0;
    bpk_index_t x = { 0 };
    for (g_round = 0; g_round < rounds; g_round++) {
        uint32_t len = n;
        uint8_t* d = malloc(n);
        memcpy(d, good, n);
        for (int k = 1 + (int)R(3); k > 0 && g_round; k--) switch (R(6)) {
            case 0: put(d, n, 4, odd(n), 4); break;
            case 1: put(d, n, 8 + R(4) * BPK_ENT_SIZE + BPK_ENT_NAME, odd(n), 4); break;
            case 2: put(d, n, 8 + R(4) * BPK_ENT_SIZE + BPK_ENT_NAME + 4, odd(n), 4); break;
            case 3: for (uint32_t i = 0, o = 8 + R(4) * BPK_ENT_SIZE; i < BPK_ENT_NAME; i++) put(d, n, o + i, 'a' + R(26), 1); break;
            case 4: for (int i = (int)R(40), o = (int)(8 + 4 * BPK_ENT_SIZE + R(140)); i > 0; i--) put(d, n, (uint32_t)(o + i), R(3) ? (uint32_t)"=\n\r a"[R(5)] : R(256), 1); break;
            default: len = R(n) + 1; break;
        }
        uint8_t* exact = malloc(len);
        memcpy(exact, d, len);
        free(d);
        pkg_info_t p;
        char err[40];
        uint8_t sum[32] = { 0 };
        int r = pkg_inspect_mem(exact, len, &p, err, sizeof(err));
        if (!g_round && (r || strcmp(p.name, "demo") || strcmp(p.version, "1.2-3") || p.files != 4 || !p.has_x86_64 || p.has_i686)) fail("a good package", err);
        if (!r) { taken++; repo_vercmp(p.version, "1.2-3"); if (x.len < 1u << 20) bpk_index_add(&x, exact, len, len, sum, "demo.bpk"); }
        free(exact);
    }
    free(x.text);
    printf("bpk: %lu spoiled, %lu still packages\n", rounds, taken);
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    seed = (uint32_t)atoi(argv[1]) * 2654435761u | 1;
    unsigned long rounds = strtoul(argv[2], NULL, 10);
    zips(rounds);
    themes(rounds * 10);
    packages(rounds * 10);
    wipe();
    return 0;
}
