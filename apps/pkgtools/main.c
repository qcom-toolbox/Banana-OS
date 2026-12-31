/* SPDX-License-Identifier: GPL-3.0-or-later */
/* apt and pkg. What is installed is read in /apps (each app's manifest, and
 * .files: the list `pkg verify` checks); the repositories and every change
 * are the calls the App Store makes (repo_list, repo_install...:
 * sdk/include/banana_api.h). A change is root's: run by another user, the
 * command goes through doas. */
#include <banana.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define APPS "/apps"

static const char* me;
static int g_argc;
static char** g_argv;
static const char *RED = "", *GREEN = "", *PLAIN = "";

static int fail(const char* what, const char* msg) {
    fflush(stdout);
    if (!strncmp(me, "apt", 3)) fprintf(stderr, "%sE: %s%s\n", RED, msg, PLAIN);
    else fprintf(stderr, "%s%s%s%s: %s%s\n", RED, me, *what ? " " : "", what, msg, PLAIN);
    return 1;
}

static void as_root(void) {
    if (geteuid() == 0) return;
    char** a = calloc((size_t)g_argc + 2, sizeof(*a));
    char self[40];
    snprintf(self, sizeof(self), "/bin/%s", me);
    if (a) {
        a[0] = "doas";
        a[1] = self;
        for (int i = 1; i < g_argc; i++) a[i + 1] = g_argv[i];
        fflush(stdout);
        execv("/bin/doas", a);
    }
    exit(fail("", "cannot run doas"));
}

/* ── what is installed ── */

typedef struct {
    char name[25], title[48], version[24], type[8], description[96], author[48], depends[128];
    int  i686, x86_64;
} app_t;

static char* slurp(const char* path, size_t* len) {
    FILE* f = fopen(path, "rb");
    struct stat st;
    if (!f) return NULL;
    char* b = fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) ? malloc((size_t)st.st_size + 1) : NULL;
    if (b) {
        *len = fread(b, 1, (size_t)st.st_size, f);
        b[*len] = 0;
    }
    fclose(f);
    return b;
}

static int name_ok(const char* s) {
    size_t n = strlen(s);
    for (const char* c = s; *c; c++) if (!(islower((unsigned char)*c) || isdigit((unsigned char)*c) || *c == '-' || *c == '_')) return 0;
    return n && n <= 24;
}

static void manifest(char* t, app_t* a) {
    memset(a, 0, sizeof(*a));
    for (char *l = strtok(t, "\r\n"); l; l = strtok(NULL, "\r\n")) {
        char* v = strchr(l, '=');
        if (!v) continue;
        *v++ = 0;
#define F(k) if (!strcmp(l, #k)) snprintf(a->k, sizeof(a->k), "%s", v)
        F(name); F(title); F(version); F(type); F(description); F(author); F(depends);
#undef F
    }
    if (!a->type[0]) strcpy(a->type, "console");
    if (!a->title[0]) snprintf(a->title, sizeof(a->title), "%s", a->name);
}

static int installed(const char* name, app_t* a) {
    char p[80];
    size_t n;
    if (!name_ok(name)) return 0;
    snprintf(p, sizeof(p), APPS "/%s/manifest", name);
    char* t = slurp(p, &n);
    if (!t) return 0;
    manifest(t, a);
    free(t);
    snprintf(a->name, sizeof(a->name), "%s", name);
    static const char* const kind[] = { "app", "driver" };
    for (int k = 0; k < 2; k++) {
        snprintf(p, sizeof(p), APPS "/%s/%s-i686", name, kind[k]);
        a->i686 |= access(p, F_OK) == 0;
        snprintf(p, sizeof(p), APPS "/%s/%s-x86_64", name, kind[k]);
        a->x86_64 |= access(p, F_OK) == 0;
    }
    return 1;
}

static int has(const char* name, const char* file) {
    char p[80];
    snprintf(p, sizeof(p), APPS "/%s/%s", name, file);
    return access(p, F_OK) == 0;
}

static int by_name(const void* a, const void* b) { return strcmp(((const app_t*)a)->name, ((const app_t*)b)->name); }

static int all_installed(app_t** out) {
    DIR* d = opendir(APPS);
    struct dirent* e;
    int n = 0, cap = 0;
    app_t* l = NULL;
    while (d && (e = readdir(d))) {
        if (n == cap) {
            app_t* m = realloc(l, sizeof(*l) * (size_t)(cap += 64));
            if (!m) break;
            l = m;
        }
        if (installed(e->d_name, &l[n])) n++;
    }
    if (d) closedir(d);
    if (n) qsort(l, (size_t)n, sizeof(*l), by_name);
    *out = l;
    return n;
}

/* ── the repositories ── */

static banana_pkg_t* g_repo;
static int g_nrepo;

static void repo_read(void) {
    enum { MAX = 4096 };
    if (g_repo) return;
    g_repo = calloc(MAX, sizeof(*g_repo));
    g_nrepo = g_repo ? __banana->repo_list(g_repo, MAX) : 0;
    if (g_nrepo < 0) g_nrepo = 0;
}

static const banana_pkg_t* repo_find(const char* name) {
    repo_read();
    for (int i = 0; i < g_nrepo; i++) if (!strcmp(g_repo[i].name, name)) return &g_repo[i];
    return NULL;
}

/* while a change goes on: each step it is at, a line */
static volatile int g_watch;
static void* watch(void* arg) {
    char now[160], last[160] = "";
    (void)arg;
    while (g_watch) {
        now[0] = 0;
        if (__banana->repo_status(now, sizeof(now)) >= 0 && now[0]) {
            /* (a download's status counts: only its beginning) */
            size_t k = strcspn(now, "0123456789%");
            if (k < 8 || strncmp(now, last, k)) { printf("%s\n", now); fflush(stdout); }
            snprintf(last, sizeof(last), "%s", now);
        }
        usleep(100000);
    }
    return NULL;
}
static pthread_t g_thr;
static int g_thr_on;
static void watch_on(void) { g_watch = 1; g_thr_on = pthread_create(&g_thr, NULL, watch, NULL) == 0; }
static void watch_off(void) { g_watch = 0; if (g_thr_on) pthread_join(g_thr, NULL); g_thr_on = 0; }

/* what a change said: green, or red and 1 */
static int said(const char* what, int r, const char* msg) {
    if (r < 0) return fail(what, msg);
    if (!strncmp(me, "apt", 3)) printf("%s%s%s\n", GREEN, msg, PLAIN);
    else printf("pkg: %s\n", msg);
    fflush(stdout);
    return 0;
}

static int is_file(const char* s) { size_t n = strlen(s); return n > 4 && !strcmp(s + n - 4, ".bpk"); }

static int install_file(const char* s) {
    char msg[200] = "", p[PATH_MAX];
    if (!realpath(s, p)) { snprintf(msg, sizeof(msg), "%.120s: %s", s, strerror(errno)); return fail("install", msg); }
    return said("install", __banana->pkg_install(p, msg, sizeof(msg)), msg);
}

static int install_name(const char* s, int again) {
    char msg[200] = "", n[64];
    snprintf(n, sizeof(n), "%s%s", s, again ? " --reinstall" : "");
    if (!name_ok(s)) { snprintf(msg, sizeof(msg), "unknown package %.100s", s); return fail("install", msg); }
    watch_on();
    int r = __banana->repo_install(n, msg, sizeof(msg));
    watch_off();
    return said("install", r, msg);
}

static int remove_name(const char* s) {
    char msg[200] = "";
    return said("remove", __banana->repo_remove(s, msg, sizeof(msg)), msg);
}

/* ── pkg ── */

static void row(const app_t* a) {
    printf("  %-14s %-8s %-7s %s\n", a->name, a->version[0] ? a->version : "-", a->type, a->title);
    if (a->description[0]) printf("                 %s\n", a->description);
}

static int pkg_list(void) {
    app_t* l;
    int n = all_installed(&l);
    if (!n) { puts("no apps installed - `pkg install <file.bpk>` (try /usr/share/extras, or the App Store)"); return 0; }
    printf("  %-14s %-8s %-7s %s\n", "NAME", "VERSION", "TYPE", "TITLE");
    for (int i = 0; i < n; i++) row(&l[i]);
    return 0;
}

static uint32_t rd32(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* a .bpk: "BPK1", count, count x { name[56], offset, size } */
static int pkg_info(const char* s) {
    app_t a;
    if (installed(s, &a)) printf("installed in " APPS "/%s:\n", a.name);
    else {
        FILE* f = fopen(s, "rb");
        uint8_t h[8], e[64];
        struct stat st;
        if (!f || fstat(fileno(f), &st)) return fail("info", strerror(errno));
        if (fread(h, 1, 8, f) != 8 || memcmp(h, "BPK1", 4)) return fail("info", "not a package");
        uint32_t n = rd32(h + 4), off = 0, len = 0;
        int i6 = 0, x6 = 0;
        for (uint32_t i = 0; i < n && fread(e, 1, 64, f) == 64; i++) {
            e[55] = 0;
            const char* k = (const char*)e;
            if (!strcmp(k, "manifest")) { off = rd32(e + 56); len = rd32(e + 60); }
            i6 |= !strcmp(k, "app-i686") || !strcmp(k, "driver-i686");
            x6 |= !strcmp(k, "app-x86_64") || !strcmp(k, "driver-x86_64");
        }
        char* t = len && len < 65536 ? calloc(1, len + 1) : NULL;
        if (!t || fseek(f, (long)off, SEEK_SET) || fread(t, 1, len, f) != len) return fail("info", "the package has no manifest");
        fclose(f);
        manifest(t, &a);
        free(t);
        a.i686 = i6;
        a.x86_64 = x6;
        printf("package %s (%u files, %lld bytes):\n", s, n, (long long)st.st_size);
    }
    row(&a);
    if (a.author[0]) printf("  author: %s\n", a.author);
    printf("  programs: %s%s%s\n", a.i686 ? "i686 " : "", a.x86_64 ? "x86_64" : "", !a.i686 && !a.x86_64 ? "none" : "");
    return 0;
}

/* a file's CRC-32C, as the installer wrote it in .files: 0, or -1 */
static int file_crc(const char* path, uint32_t size, uint32_t* out) {
    static uint32_t T[8][256];
    static uint8_t b[262144];
    if (!T[0][1]) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0x82F63B78u : 0);
            T[0][i] = c;
        }
        for (int k = 1; k < 8; k++) for (int i = 0; i < 256; i++) T[k][i] = T[k - 1][i] >> 8 ^ T[0][T[k - 1][i] & 255];
    }
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    setvbuf(f, NULL, _IONBF, 0);
    uint32_t c = ~0u;
    uint64_t all = 0;
    size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0) {
        const uint8_t* p = b;
        all += n;
        for (; n >= 8; n -= 8, p += 8) {
            uint32_t lo = c ^ rd32(p), hi = rd32(p + 4);
            c = T[7][lo & 255] ^ T[6][lo >> 8 & 255] ^ T[5][lo >> 16 & 255] ^ T[4][lo >> 24] ^
                T[3][hi & 255] ^ T[2][hi >> 8 & 255] ^ T[1][hi >> 16 & 255] ^ T[0][hi >> 24];
        }
        while (n--) c = c >> 8 ^ T[0][(c ^ *p++) & 255];
    }
    int err = ferror(f);
    fclose(f);
    *out = ~c;
    return err || all != size ? -1 : 0;
}

/* how many of its files are missing or changed (the first: in first);
 * -1: no list */
static int damaged(const char* name, char* first, size_t cap) {
    char p[PATH_MAX];
    size_t len;
    int bad_ones = 0;
    snprintf(p, sizeof(p), APPS "/%s/.files", name);
    char* t = slurp(p, &len);
    if (!t) return -1;
    for (char *l = t, *next; *l; l = next) {
        char* e = strchr(l, '\n');
        next = e ? e + 1 : l + strlen(l);
        if (e) *e = 0;
        unsigned crc, size;
        int at = 0;
        uint32_t c;
        if (sscanf(l, "%x %u %n", &crc, &size, &at) != 2 || !at || !l[at]) continue;
        if (l[at] == '/') snprintf(p, sizeof(p), "%s", l + at);
        else snprintf(p, sizeof(p), APPS "/%s/%s", name, l + at);
        if (file_crc(p, size, &c) || c != crc) { if (!bad_ones++) snprintf(first, cap, "%s", l + at); }
    }
    free(t);
    return bad_ones;
}

static int pkg_verify(int argc, char** argv) {
    app_t* l = NULL;
    int n = argc > 2 ? argc - 2 : all_installed(&l), hurt = 0, unknown = 0, rc = 0;
    for (int i = 0; i < n; i++) {
        const char* name = l ? l[i].name : argv[i + 2];
        char first[80] = "", msg[200] = "";
        app_t a;
        if (!installed(name, &a)) {
            struct stat st;
            snprintf(msg, sizeof(msg), APPS "/%.40s", name);
            if (!name_ok(name) || stat(msg, &st)) { printf("  %-14s not installed\n", name); rc = 1; continue; }
        }
        int k = damaged(name, first, sizeof(first));
        if (k < 0) { unknown++; printf("  %-14s no file list (installed by an older Banana OS)\n", name); continue; }
        if (!k) { printf("  %-14s ok\n", name); fflush(stdout); continue; }
        hurt++;
        printf("  %-14s %d file%s damaged or missing (%s)\n", name, k, k == 1 ? "" : "s", first);
        as_root();                                       /* (the repair: from the start again, as root) */
        const banana_pkg_t* r = repo_find(name);
        char again[64];
        snprintf(again, sizeof(again), "%s --reinstall", name);
        if (!r || !(r->flags & BANANA_PKG_AVAILABLE)) { printf("  %-14s install it again: pkg install its .bpk\n", ""); rc = 1; }
        else if (__banana->repo_install(again, msg, sizeof(msg)) < 0) rc = fail("verify", msg);
        else printf("  %-14s repaired: %s\n", "", msg);
        fflush(stdout);
    }
    printf("pkg verify: %d checked, %d damaged%s\n", n, hurt, unknown ? " (some without a file list: reinstall them to get one)" : "");
    return rc;
}

/* an app by its name: its command, or (a desktop app) its window */
static int pkg_run(int argc, char** argv) {
    char p[80], err[160] = "";
    app_t a;
    if (!installed(argv[2], &a)) return fail(argv[2], "not installed");
    snprintf(p, sizeof(p), "/bin/%s", a.name);
    if (strcmp(a.type, "gui")) {
        execv(p, argv + 2);
        snprintf(p, sizeof(p), APPS "/%s/app-x86_64", a.name);
        execv(p, argv + 2);
        return fail(argv[2], strerror(errno));
    }
    return __banana->app_run(a.name, argc - 2, argv + 2, err, sizeof(err)) < 0 ? fail(argv[2], err) : 0;
}

static int pkg_usage(void) {
    fputs("usage: pkg install <file.bpk>...   install (or upgrade) apps\n"
          "       pkg list                    installed apps\n"
          "       pkg info <name|file.bpk>    details\n"
          "       pkg remove <name>...        uninstall\n"
          "       pkg verify [name...]        check the installed files; repair built-in apps\n"
          "       pkg run <name> [args]       run one (or just type its name)\n"
          "       pkg ps                      running apps\n"
          "From repositories: apt update / search / install <name> / upgrade (or the App Store).\n"
          "Apps are built on Linux with the Banana OS SDK (sdk/ in the source tree).\n", stderr);
    return 2;
}

/* ── apt ── */

static void need_lists(void) {
    if (access("/var/lib/pkg/lists", F_OK)) puts("(the package lists were never fetched - run `apt update`)");
}

static int has_word(const char* hay, const char* w) { return strcasestr(hay, w) != NULL; }

static int apt_search(int argc, char** argv) {
    int shown = 0;
    need_lists();
    repo_read();
    for (int i = 0; i < g_nrepo; i++) {
        const banana_pkg_t* p = &g_repo[i];
        int all = p->flags & BANANA_PKG_AVAILABLE;
        for (int a = 2; a < argc; a++)
            if (!has_word(p->name, argv[a]) && !has_word(p->title, argv[a]) && !has_word(p->description, argv[a]) && !has_word(p->category, argv[a])) all = 0;
        if (!all) continue;
        printf("%s%s%s %s%s%s%s\n", GREEN, p->name, PLAIN, p->version, p->flags & BANANA_PKG_INSTALLED ? " [installed" : "",
               p->flags & BANANA_PKG_UPGRADABLE ? ", upgradable" : "", p->flags & BANANA_PKG_INSTALLED ? "]" : "");
        printf("  %s%s%s\n", p->title, p->description[0] ? " - " : "", p->description);
        shown++;
    }
    if (!shown) puts("nothing found");
    return !shown;
}

static int apt_show(const char* name) {
    need_lists();
    const banana_pkg_t* p = repo_find(name);
    char m[96];
    if (!p) { snprintf(m, sizeof(m), "no package %.60s", name); return fail("show", m); }
    printf("Package: %s\nVersion: %s\nTitle: %s\nType: %s\n", p->name, p->version, p->title, p->type);
    if (p->category[0]) printf("Category: %s\n", p->category);
    if (p->author[0]) printf("Author: %s\n", p->author);
    if (p->depends[0]) printf("Depends: %s\n", p->depends);
    if (p->flags & BANANA_PKG_AVAILABLE) printf("Download-Size: %u KB\n", (p->size + 1023) / 1024);
    if (p->description[0]) printf("Description: %s\n", p->description);
    if (p->flags & BANANA_PKG_INSTALLED) printf("Installed: %s%s\n", p->installed, p->flags & BANANA_PKG_AUTO ? " (automatically, for another package)" : "");
    else puts("Installed: no");
    return 0;
}

static int apt_list(const char* opt) {
    int up = !strcmp(opt, "--upgradable"), shown = 0;
    if (!strcmp(opt, "--installed")) {
        app_t* l;
        int n = all_installed(&l);
        for (int i = 0; i < n; i++) printf("%s%s%s %s [installed%s]\n", GREEN, l[i].name, PLAIN, l[i].version, has(l[i].name, ".auto") ? ",automatic" : "");
        if (!n) puts("nothing installed");
        return 0;
    }
    need_lists();
    repo_read();
    for (int i = 0; i < g_nrepo; i++) {
        const banana_pkg_t* p = &g_repo[i];
        if (!(p->flags & BANANA_PKG_AVAILABLE) || (up && !(p->flags & BANANA_PKG_UPGRADABLE))) continue;
        printf("%s%s%s %s", GREEN, p->name, PLAIN, p->version);
        if (p->flags & BANANA_PKG_UPGRADABLE) printf(" [upgradable from: %s]\n", p->installed);
        else puts(p->flags & BANANA_PKG_INSTALLED ? " [installed]" : "");
        shown++;
    }
    if (!shown) puts(up ? "everything is up to date" : "no packages known - apt update");
    return 0;
}

/* what was installed for others, and nothing installed needs any more */
static int apt_autoremove(void) {
    app_t* l;
    int n = all_installed(&l), removed = 0, rc = 0, more = 1;
    char* need = calloc((size_t)n + 1, 1);
    if (!need) return fail("", "out of memory");
    for (int i = 0; i < n; i++) need[i] = !has(l[i].name, ".auto");
    char* seen = calloc((size_t)n + 1, 1);
    while (seen && more) {                               /* what the needed ones need */
        more = 0;
        for (int i = 0; i < n; i++) {
            if (!need[i] || seen[i]) continue;
            seen[i] = 1;
            for (char* w = strtok(l[i].depends, ",|"); w; w = strtok(NULL, ",|")) {
                w += strspn(w, " ");
                size_t k = strcspn(w, " (");
                for (int j = 0; j < n; j++) if (!need[j] && strlen(l[j].name) == k && !strncmp(l[j].name, w, k)) need[j] = more = 1;
            }
        }
    }
    for (int i = 0; seen && i < n; i++) {
        char msg[200] = "";
        if (need[i]) continue;
        printf("Removing %s\n", l[i].name);
        fflush(stdout);
        if (__banana->repo_remove(l[i].name, msg, sizeof(msg)) < 0) rc = fail("", msg);
        else removed++;
    }
    if (removed) printf("%s%d package%s removed%s\n", GREEN, removed, removed == 1 ? "" : "s", PLAIN);
    else if (!rc) puts("nothing to remove");
    return rc;
}

static int apt_sources(void) {
    banana_repo_source_t s[16];
    int n = __banana->repo_sources(s, 16);
    for (int i = 0; i < n && i < 16; i++)
        printf("%d  %s  %s\n", i + 1, s[i].url, s[i].has_key ? "(signed)" : s[i].trusted ? "(trusted, not signed)" : "(no key: ignored)");
    if (n <= 0) puts("no sources");
    puts("(/etc/pkg/sources.list - `apt add-repo <url> key=<key>` adds one, `edit /etc/pkg/sources.list` changes them)");
    return 0;
}

static int apt_add(int argc, char** argv) {
    char msg[200] = "", keys[3 * 65 + 1] = "";
    const char* key = NULL;
    int official = !strcmp(argv[2], "official"), trusted = !strncmp(argv[2], "file://", 7);
    for (int i = 3; i < argc; i++) {
        if (!strncmp(argv[i], "key=", 4)) {                /* (key=A key=B, or key=A,B: signed with either) */
            size_t l = strlen(keys);
            snprintf(keys + l, sizeof(keys) - l, "%s%s", l ? "," : "", argv[i] + 4);
            key = keys;
            trusted = 0;
        }
        else if (!strcmp(argv[i], "trusted")) trusted = 1;
    }
    if (!key && !trusted && !official) return fail("", "a repository on the network needs its key: apt add-repo <url> key=<64 hex digits> (banana-repo key prints it)");
    as_root();
    return said("", __banana->repo_add_source(argv[2], key, trusted, msg, sizeof(msg)), msg);
}

static int apt_remove_source(const char* w) {
    banana_repo_source_t s[16];
    char msg[200] = "";
    if (isdigit((unsigned char)*w)) {
        int n = __banana->repo_sources(s, 16), k = atoi(w);
        if (k < 1 || k > n || k > 16) return fail("", "no such source (apt sources lists them)");
        w = s[k - 1].url;
    }
    as_root();
    return said("", __banana->repo_remove_source(w, msg, sizeof(msg)), msg);
}

static int apt_usage(void) {
    fputs("usage: apt update                       fetch the package lists\n"
          "       apt search <words>               find packages\n"
          "       apt show <name>                  details\n"
          "       apt install <name|file.bpk>...   install (with what it needs) or upgrade\n"
          "       apt reinstall <name>...          download and install it again\n"
          "       apt remove <name>...             uninstall\n"
          "       apt autoremove                   remove what was only needed by removed apps\n"
          "       apt upgrade                      upgrade everything that has a newer version\n"
          "       apt list [--installed|--upgradable]\n"
          "       apt sources                      the repositories (/etc/pkg/sources.list)\n"
          "       apt add-repo <url> [key=<hex>|trusted]   apt remove-repo <url|number>\n"
          "       apt add-repo official            Banana OS's own again (apt remove-repo official: without it)\n"
          "The App Store does the same with the mouse. Make a repository: tools/repo/banana-repo.\n", stderr);
    return 2;
}

static int apt(int argc, char** argv, const char* sub) {
    char msg[200] = "";
    int rc = 0, r;
    if (!strcmp(sub, "update") || !strcmp(sub, "upgrade") || !strcmp(sub, "full-upgrade") || !strcmp(sub, "dist-upgrade")) {
        if (strcmp(sub, "update")) as_root();
        watch_on();
        r = strcmp(sub, "update") ? __banana->repo_upgrade(msg, sizeof(msg)) : __banana->repo_update(msg, sizeof(msg));
        watch_off();
        return said("", r, msg);
    }
    if (!strcmp(sub, "search") && argc > 2) return apt_search(argc, argv);
    if ((!strcmp(sub, "show") || !strcmp(sub, "info") || !strcmp(sub, "policy")) && argc > 2) return apt_show(argv[2]);
    if (!strcmp(sub, "list")) return apt_list(argc > 2 ? argv[2] : "");
    if (!strcmp(sub, "sources")) return apt_sources();
    if (!strcmp(sub, "add-repo") && argc > 2) return apt_add(argc, argv);
    if (!strcmp(sub, "remove-repo") && argc > 2) return apt_remove_source(argv[2]);
    if (!strcmp(sub, "autoremove")) { as_root(); return apt_autoremove(); }
    int in = !strcmp(sub, "install"), again = !strcmp(sub, "reinstall");
    int rm = !strcmp(sub, "remove") || !strcmp(sub, "purge") || !strcmp(sub, "uninstall");
    if (argc < 3 || (!in && !again && !rm)) return apt_usage();
    as_root();
    for (int i = 1; i < argc; i++) {                     /* (-y and such: it never asks anyway) */
        if (argv[i][0] == '-' || argv[i] == sub) continue;
        rc |= rm ? remove_name(argv[i]) : is_file(argv[i]) ? install_file(argv[i]) : install_name(argv[i], again);
    }
    return rc;
}

int main(int argc, char** argv) {
    me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    g_argc = argc;
    g_argv = argv;
    if (isatty(1)) { RED = "\033[1;31m"; GREEN = "\033[1;32m"; PLAIN = "\033[0m"; }
    const char* sub = "";
    for (int i = 1; i < argc && !*sub; i++) if (argv[i][0] != '-') sub = argv[i];
    if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        execl("/bin/help", "help", !strncmp(me, "apt", 3) ? "apt" : "pkg", (char*)NULL);
        return fail("", "cannot show the help");
    }
    if (!strncmp(me, "apt", 3)) return apt(argc, argv, sub);
    static const char* const APT[] = { "update", "upgrade", "search", "show", "autoremove", "sources" };
    for (unsigned i = 0; i < sizeof(APT) / sizeof(APT[0]); i++) if (!strcmp(sub, APT[i])) { me = "apt"; return apt(argc, argv, sub); }
    if (!strcmp(sub, "list") || !strcmp(sub, "ls")) return pkg_list();
    if (!strcmp(sub, "verify") || !strcmp(sub, "check")) return pkg_verify(argc, argv);
    if (!strcmp(sub, "ps")) { execl("/bin/ps", "ps", "-e", (char*)NULL); return fail("ps", strerror(errno)); }
    if (argc < 3) return pkg_usage();
    if (!strcmp(sub, "info")) return pkg_info(argv[2]);
    if (!strcmp(sub, "run")) return pkg_run(argc, argv);
    int in = !strcmp(sub, "install"), rc = 0;
    if (!in && strcmp(sub, "remove") && strcmp(sub, "uninstall")) return pkg_usage();
    as_root();
    for (int i = 2; i < argc; i++) if (argv[i][0] != '-') rc |= in ? install_file(argv[i]) : remove_name(argv[i]);
    return rc;
}
