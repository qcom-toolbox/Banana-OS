/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The desktop's commands: its windows (files, settings, browser...), its
 * settings (theme, wallpaper, language, resolution...), the clipboard, and
 * the orders its own apps give (deskctl, sysconf, sysadm...). The state is
 * read from /proc/sysconf; a change is an order to /proc/deskctl
 * (kernel/deskctl.h), which says how it went. */
#include <banana.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define DESK "/proc/deskctl"
#define PATHS 512

static const char* me;
static int g_argc;
static char** g_argv;
static char g_said[16384];                       /* what the last order said */

static int fail(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static int fail(const char* fmt, ...) {
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "%s: ", me);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return 1;
}
static int usage(const char* s) { fflush(stdout); fprintf(stderr, "usage: %s\n", s); return 2; }

/* ── orders ── */

static int order_line(const char* line) {
    int fd = open(DESK, O_WRONLY);
    g_said[0] = 0;
    if (fd < 0) return -1;
    ssize_t w = write(fd, line, strlen(line));
    int e = errno;
    close(fd);
    fd = open(DESK, O_RDONLY);
    if (fd >= 0) {
        size_t n = 0;
        ssize_t r;
        while (n < sizeof(g_said) - 1 && (r = read(fd, g_said + n, sizeof(g_said) - 1 - n)) > 0) n += (size_t)r;
        g_said[n] = 0;
        close(fd);
    }
    errno = e;
    return w < 0 ? -1 : 0;
}

/* the words as one line; those with spaces in quotes. -1: they cannot be told apart */
static int join(char* line, size_t cap, int n, const char* const* w) {
    size_t k = 0;
    for (int i = 0; i < n; i++) {
        const char* s = w[i];
        int dq = strchr(s, '"') != NULL, sq = strchr(s, '\'') != NULL, q = !*s || dq || sq || strpbrk(s, " \t");
        if (dq && sq) { errno = EINVAL; return -1; }
        for (const char* c = s; *c; c++) if ((unsigned char)*c < ' ') { errno = EINVAL; return -1; }
        const char* m = !q ? "" : dq ? "'" : "\"";
        k += (size_t)snprintf(line + k, cap - k, "%s%s%s%s", i ? " " : "", m, s, m);
        if (k >= cap) { errno = E2BIG; return -1; }
    }
    return 0;
}

/* order("sysconf", "theme", "apply", "3", NULL): 0 if it was done ("ok") */
static int order(const char* first, ...) {
    const char* w[12];
    int n = 0;
    va_list ap;
    va_start(ap, first);
    for (const char* s = first; s && n < 12; s = va_arg(ap, const char*)) w[n++] = s;
    va_end(ap);
    char line[1024];
    g_said[0] = 0;
    if (join(line, sizeof(line), n, w) != 0 || order_line(line) != 0) {
        if (!g_said[0]) snprintf(g_said, sizeof(g_said), "%s", strerror(errno));
        return -1;
    }
    return strncmp(g_said, "ok", 2) ? -1 : 0;
}

/* why the last order failed: without the name of what was asked ("sysconf: ") */
static int refused(void) {
    char* s = g_said;
    s[strcspn(s, "\n")] = 0;
    char* colon = strstr(s, ": ");
    if (colon && (!strncmp(s, "sysconf", 7) || !strncmp(s, "sysadm", 6))) s = colon + 2;
    return fail("%s", *s ? s : "the desktop did not answer");
}

static int has_terminal(void) {
    int fd = open("/dev/tty", O_RDWR);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

/* not root, in a terminal: the whole command again, by doas. An app of the
 * desktop's goes on: the desktop asks */
static int as_root(void) {
    if (geteuid() == 0 || !has_terminal()) return 0;
    char** a = calloc((size_t)g_argc + 2, sizeof(*a));
    char self[40];
    if (!a) return fail("out of memory");
    snprintf(self, sizeof(self), "/bin/%s", me);
    a[0] = "doas";
    a[1] = self;
    for (int i = 1; i < g_argc; i++) a[i + 1] = g_argv[i];
    fflush(stdout);
    execv("/bin/doas", a);
    return fail("cannot run doas");
}

/* a command the desktop answers itself; an answer that begins with its
 * name ("files: no such folder") or "usage:" is a refusal */
static int pass(int argc, char** argv, int answers) {
    char line[1024];
    const char* w[64];
    int n = 0;
    w[n++] = me;
    for (int i = 1; i < argc && n < 64; i++) w[n++] = argv[i];
    if (argc > 64 || join(line, sizeof(line), n, w) != 0) return fail("these words cannot be passed on: %s", argc > 64 ? "too many" : strerror(errno));
    int r = order_line(line), e = errno;
    size_t k = strlen(me);
    int bad = !answers && ((!strncmp(g_said, me, k) && g_said[k] == ':') || !strncmp(g_said, "usage:", 6));
    if (r != 0 && !g_said[0]) return fail("%s", strerror(e));
    fflush(stdout);
    fputs(g_said, bad ? stderr : stdout);
    return r != 0 || bad;
}

/* ── the state: /proc/sysconf's lines, "kind rest" ── */

static char* g_state;
static int load(void) {
    if (g_state) return 1;
    int fd = open("/proc/sysconf", O_RDONLY);
    size_t cap = 65536, n = 0;
    char* b = malloc(cap);
    ssize_t r;
    if (fd < 0 || !b) { fail("cannot read the desktop's settings"); return 0; }
    while ((r = read(fd, b + n, cap - n - 1)) > 0) {
        n += (size_t)r;
        if (n + 1 == cap) { char* m = realloc(b, cap *= 2); if (!m) break; b = m; }
    }
    close(fd);
    b[n] = 0;
    for (char* s = b; *s; s++) if (*s == '\n') *s = 0;
    b[n] = 0;
    g_state = b;
    char* end = b + n;
    *end = 0;
    if (n + 1 < cap) end[1] = 0;
    return 1;
}
static void reload(void) { free(g_state); g_state = NULL; load(); }

static const char* find(const char* kind, int i) {
    size_t k = strlen(kind);
    if (!g_state) return NULL;
    for (const char* s = g_state; *s; s += strlen(s) + 1)
        if (!strncmp(s, kind, k) && (s[k] == ' ' || s[k] == '\t') && i-- == 0) return s + k + (s[k] == ' ');
    return NULL;
}
/* the t-th field after a tab (1: the first), "" if there is none */
static const char* tab(const char* l, int t, char* out, size_t cap) {
    out[0] = 0;
    for (; l && t > 0; t--) { l = strchr(l, '\t'); if (l) l++; }
    if (l) snprintf(out, cap, "%.*s", (int)strcspn(l, "\t"), l);
    return out;
}

/* a number, all of it; -1 */
static int number(const char* s) {
    char* e;
    long v = strtol(s, &e, 10);
    return *s && !*e && v >= 0 && v < 1000000 ? (int)v : -1;
}

/* a state line that is one number: "desk 1" */
static int num(const char* kind, int none) {
    const char* v = find(kind, 0);
    return v ? atoi(v) : none;
}

/* the words from a on, one space between: "wallpaper preset Forest Night" */
static const char* words(int argc, char** argv, int a) {
    static char w[128];
    w[0] = 0;
    for (int i = a; i < argc; i++) {
        size_t k = strlen(w);
        snprintf(w + k, sizeof(w) - k, "%s%s", i > a ? " " : "", argv[i]);
    }
    return w;
}

static const char* home(void) {
    const char* h = getenv("HOME");
    if (h && *h) return h;
    struct passwd* p = getpwuid(getuid());
    return p && p->pw_dir ? p->pw_dir : "/";
}

/* from the root: the desktop does not know this program's folder */
static const char* absolute(const char* p, char* out, size_t cap) {
    char cwd[PATHS];
    if (p[0] == '/') snprintf(out, cap, "%s", p);
    else if (p[0] == '~' && (!p[1] || p[1] == '/')) snprintf(out, cap, "%s%s", home(), p + 1);
    else if (!getcwd(cwd, sizeof(cwd))) snprintf(out, cap, "/%s", p);
    else if (!strcmp(p, ".")) snprintf(out, cap, "%s", cwd);
    else snprintf(out, cap, "%s%s%s", cwd, cwd[1] ? "/" : "", p);
    size_t n = strlen(out);
    while (n > 1 && out[n - 1] == '/') out[--n] = 0;
    return out;
}

/* ── theme ── */

typedef struct { int i, cur, light; unsigned accent, shade[8]; char name[48], author[48], path[PATHS], wall[128]; } th_t;
static const char* const SHADES[8] = { "shadow", "base", "surface", "raised", "line", "text_dim", "text", "bright" };

static int theme_at(int i, th_t* t) {
    const char* l = find("th", i);
    char b[8];
    memset(t, 0, sizeof(*t));
    if (!l) return 0;
    unsigned* s = t->shade;
    sscanf(l, "%d %d %x %x %x %x %x %x %x %x %x", &t->i, &t->cur, &t->accent, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &s[6], &s[7]);
    tab(l, 1, t->name, sizeof(t->name));
    t->light = atoi(tab(l, 2, b, sizeof(b)));
    tab(l, 3, t->author, sizeof(t->author));
    tab(l, 4, t->path, sizeof(t->path));
    tab(l, 5, t->wall, sizeof(t->wall));
    return 1;
}
static int theme_named(const char* name, th_t* t) {
    for (int i = 0; theme_at(i, t); i++) if (name ? !strcasecmp(t->name, name) : t->cur) return 1;
    return 0;
}

static int light_of(unsigned c) { return (int)(((c >> 16 & 255) * 299 + (c >> 8 & 255) * 587 + (c & 255) * 114) / 1000); }
/* how readable a text is: the gap of lightness between two shades */
static void contrast(const char* what, unsigned a, unsigned b, int min) {
    int d = abs(light_of(a) - light_of(b));
    if (d < min) printf("  warning: %s are close (lightness %d apart, %d+ reads well)\n", what, d, min);
}

static int do_theme(int argc, char** argv) {
    static th_t t;
    const char* sub = argc > 1 ? argv[1] : "";
    char path[PATHS];
    if (!load()) return 1;
    if (!*sub || !strcmp(sub, "list")) {
        for (int i = 0; theme_at(i, &t); i++)
            printf("%c %-16s %-5s %s\n", t.cur ? '*' : ' ', t.name, t.light ? "light" : "dark", t.path[0] ? t.path : "built in");
        if (!*sub) puts("theme set NAME | show NAME | install FILE | new NAME | check FILE   (help theme)");
        return 0;
    }
    if (!strcmp(sub, "set") || !strcmp(sub, "use")) {
        if (argc < 3) return usage("theme set NAME");
        if (!theme_named(words(argc, argv, 2), &t)) return fail("no theme '%s' (theme list)", words(argc, argv, 2));
        char n[12];
        snprintf(n, sizeof(n), "%d", t.i);
        if (order("sysconf", "theme", "apply", n, NULL) != 0) return refused();
        printf("Theme: %s\n", t.name);
        return 0;
    }
    if (!strcmp(sub, "taskmgr")) {                  /* (it had looks to choose from: it has its own now) */
        puts("Task Manager has one look now - its own; themes colour it like the rest");
        return 0;
    }
    if (!strcmp(sub, "show")) {
        if (!theme_named(argc > 2 ? words(argc, argv, 2) : NULL, &t)) return fail("no such theme (theme list)");
        printf("%s - %s theme%s%s%s\n", t.name, t.light ? "a light" : "a dark", t.author[0] ? ", by " : "", t.author, t.path[0] ? "" : " (built in)");
        for (int k = 0; k < 8; k++) printf("  %-9s #%06X\n", SHADES[k], t.shade[k]);
        printf("  %-9s #%06X\n", "accent", t.accent);
        if (t.wall[0]) printf("  wallpaper %s\n", t.wall);
        return 0;
    }
    if (!strcmp(sub, "install")) {                  /* for everyone: /usr/share/themes */
        if (argc != 3) return usage("theme install FILE.theme | FILE.btheme");
        absolute(argv[2], path, sizeof(path));
        if (access(path, R_OK) != 0) return fail("%s: %s", argv[2], strerror(errno));
        if (as_root()) return 1;
        if (order("sysconf", "theme", "add", path, NULL) != 0) return refused();
        g_said[strcspn(g_said, "\n")] = 0;
        printf("Installed %s - theme set %s to use it\n", g_said + 3, g_said + 3);
        return 0;
    }
    if (!strcmp(sub, "new")) {
        char file[PATHS], n[12];
        if (argc < 3 || argc > 4) return usage("theme new NAME [FILE]   (a copy of the current theme to change)");
        if (argc > 3) snprintf(file, sizeof(file), "%s", argv[3]);
        else snprintf(file, sizeof(file), "%s.theme", argv[2]);
        absolute(file, path, sizeof(path));
        if (!theme_named(NULL, &t)) return fail("no theme in use");
        snprintf(n, sizeof(n), "%d", t.i);
        if (order("sysconf", "theme", "export", n, path, argv[2], NULL) != 0) return refused();
        printf("Wrote %s - edit its colours, then: theme install %s\n", path, file);
        return 0;
    }
    if (!strcmp(sub, "check")) {
        if (argc != 3) return usage("theme check FILE.theme");
        absolute(argv[2], path, sizeof(path));
        if (order("sysconf", "theme", "check", path, NULL) != 0) return refused();
        unsigned* s = t.shade;
        g_said[strcspn(g_said, "\n")] = 0;
        if (sscanf(g_said, "ok %x %x %x %x %x %x %x %x %x", &t.accent, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &s[6], &s[7]) != 9) return refused();
        printf("%s: good - %s\n", path, tab(g_said, 1, t.name, sizeof(t.name)));
        contrast("text and base", s[6], s[1], 120);
        contrast("text and surface", s[6], s[2], 110);
        contrast("text and raised", s[6], s[3], 90);
        contrast("text_dim and surface", s[5], s[2], 55);
        return 0;
    }
    return usage("theme [list | set NAME | show [NAME] | install FILE | new NAME [FILE] | check FILE]");
}

/* ── language ── */

static int do_language(int argc, char** argv) {
    char code[16], name[48];
    if (!load()) return 1;
    if (argc == 2) {
        const char* l;
        for (int i = 0; (l = find("lang", i)); i++) {
            tab(l, 1, code, sizeof(code));
            tab(l, 2, name, sizeof(name));
            if (strcasecmp(argv[1], code) && strcasecmp(argv[1], name)) continue;
            if (order("sysconf", "language", code, NULL) != 0) return refused();
            printf("Language: %s\n", name);
            return 0;
        }
    }
    if (argc != 1) return usage("language [en | fr | de | it | rm]");
    for (int pass = 0; pass < 2; pass++) {
        const char* l;
        for (int i = 0; (l = find("lang", i)); i++) {
            int n = 0, cur = 0;
            sscanf(l, "%d %d", &n, &cur);
            tab(l, 1, code, sizeof(code));
            tab(l, 2, name, sizeof(name));
            if (!pass) { if (cur) printf("Language: %s (%s)\n", name, code); }
            else printf("%c %s  %s\n", cur ? '*' : ' ', code, name);
        }
    }
    return 0;
}

/* ── wallpaper ── */

static const char* const MODES[4] = { "fill", "fit", "stretch", "center" };

static int preset_named(const char* s, char* name, size_t cap) {
    const char* l;
    int want = number(s);                            /* (1: the first, as `wallpaper list` numbers them) */
    for (int i = 0; (l = find("wpp", i)); i++) {
        tab(l, 1, name, cap);
        if (want == i + 1 || !strcasecmp(name, s)) return i;
    }
    /* the beginning of a name does, if only one has it */
    int hit = -1;
    for (int i = 0; (l = find("wpp", i)); i++) {
        char n[64];
        tab(l, 1, n, sizeof(n));
        if (*s && !strncasecmp(n, s, strlen(s))) { if (hit >= 0) return -1; hit = i; snprintf(name, cap, "%s", n); }
    }
    return hit;
}

static void wallpaper_now(void) {
    int p = 0, m = 0;
    char f[PATHS] = "", n[64] = "";
    const char* l = find("wp", 0);
    if (l) { sscanf(l, "%d %d", &p, &m); tab(l, 1, f, sizeof(f)); }
    if (f[0]) printf("Current wallpaper: %s (%s)\n", f, MODES[m & 3]);
    else printf("Current wallpaper: %s (built-in)\n", tab(find("wpp", p), 1, n, sizeof(n)));
}

static int wallpaper_preset_set(int p) {
    char n[12];
    snprintf(n, sizeof(n), "%d", p);
    if (order("sysconf", "wallpaper", "preset", n, NULL) != 0) return refused();
    reload();
    wallpaper_now();
    return 0;
}

static int wallpaper_file(const char* path, int mode) {
    char m[4];
    snprintf(m, sizeof(m), "%d", mode);
    printf("Decoding %s...\n", path);
    fflush(stdout);
    if (order("sysconf", "wallpaper", "file", path, m, NULL) != 0) return refused();
    const char* on = find("desk", 0);
    printf("Wallpaper set: %s (%s)%s\n", path, MODES[mode], on && atoi(on) ? "" : " - run `startx` to see it");
    return 0;
}

static int is_picture(const char* n) {
    const char* e = strrchr(n, '.');
    static const char* const E[] = { "png", "jpg", "jpeg", "bmp", "gif", "webp" };
    for (unsigned i = 0; e && i < sizeof(E) / sizeof(E[0]); i++) if (!strcasecmp(e + 1, E[i])) return 1;
    return 0;
}

static int mode_named(const char* s) {
    for (int i = 0; i < 4; i++) if (!strcasecmp(s, MODES[i])) return i;
    return -1;
}

/* the picture at url, by curl, into ~/Pictures */
static int wallpaper_url(const char* url, int mode) {
    char dir[PATHS], path[PATHS + 80], name[72];
    const char* p = strstr(url, "://");
    p = p ? strchr(p + 3, '/') : strchr(url, '/');
    size_t n = p ? strcspn(p, "?#") : 0;
    while (n && p[n - 1] == '/') n--;
    const char* s = p ? p + n : NULL;
    while (s && s > p && s[-1] != '/') s--;
    snprintf(name, sizeof(name) - 5, "%.*s", s ? (int)(p + n - s) : 0, s ? s : "");
    for (char* c = name; *c; c++) if (*c == '%' || *c == '"' || *c == '\'' || (unsigned char)*c < ' ') *c = '_';
    if (!name[0] || name[0] == '.') snprintf(name, sizeof(name), "download");
    if (!is_picture(name)) strcat(name, ".jpg");               /* (".../photo?w=1920": what it is shows when it is read) */
    snprintf(dir, sizeof(dir), "%s/Pictures", home());
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) return fail("%s: %s", dir, strerror(errno));
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        execl("/bin/curl", "curl", "-f", "-L", "-o", path, url, (char*)NULL);
        _exit(127);
    }
    int st = 1;
    if (pid < 0 || waitpid(pid, &st, 0) != pid || st != 0) { unlink(path); return fail("the picture could not be downloaded"); }
    return wallpaper_file(path, mode);
}

static int do_wallpaper(int argc, char** argv) {
    static const char HELP[] =
        "usage: wallpaper                       show the current wallpaper\n"
        "       wallpaper list                  built-in presets + your ~/Pictures\n"
        "       wallpaper <image> [mode]        use a PNG/JPEG/BMP/GIF file\n"
        "       wallpaper url <URL> [mode]      download to ~/Pictures and use it\n"
        "       wallpaper preset <name|number>  use a built-in wallpaper\n"
        "       wallpaper reset                 back to the default\n"
        "  mode: fill (default, crop to cover) | fit (letterbox) | stretch | center\n";
    char name[64], path[PATHS];
    const char* l;
    if (!load()) return 1;
    if (!(l = find("screen", 0)) || !atoi(l)) return fail("no graphical framebuffer - wallpapers need the GUI mode");
    if (argc < 2) { wallpaper_now(); printf("\n%s", HELP); return 0; }
    const char* a = argv[1];
    if (!strcmp(a, "-h") || !strcmp(a, "help")) { fputs(HELP, stdout); return 0; }
    if (!strcmp(a, "list")) {
        int cur = -1, m = 0;
        char file[PATHS] = "";
        if ((l = find("wp", 0))) { sscanf(l, "%d %d", &cur, &m); tab(l, 1, file, sizeof(file)); }
        puts("Built-in presets:");
        for (int i = 0; (l = find("wpp", i)); i++)
            printf("  %2d  %s%s\n", i + 1, tab(l, 1, name, sizeof(name)), i == cur && !file[0] ? "   <- current" : "");
        char dir[PATHS];
        snprintf(dir, sizeof(dir), "%s/Pictures", home());
        printf("Your pictures (%s):\n", dir);
        struct dirent** e = NULL;
        int n = scandir(dir, &e, NULL, alphasort), shown = 0;
        for (int i = 0; i < n; i++) {
            struct stat st;
            snprintf(path, sizeof(path), "%s/%s", dir, e[i]->d_name);
            if (is_picture(e[i]->d_name) && stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
                printf("      %-32s %8lld bytes%s\n", e[i]->d_name, (long long)st.st_size, !strcmp(path, file) ? "   <- current" : "");
                shown++;
            }
            free(e[i]);
        }
        free(e);
        if (!shown) puts("      (none yet - try: wallpaper url https://.../picture.jpg)");
        return 0;
    }
    if (!strcmp(a, "reset")) return (l = find("wpdef", 0)) ? wallpaper_preset_set(atoi(l)) : fail("no default");
    if (!strcmp(a, "preset")) {
        if (argc < 3) return fail("which preset? see: wallpaper list");
        int p = preset_named(words(argc, argv, 2), name, sizeof(name));
        return p < 0 ? fail("no such preset (see: wallpaper list)") : wallpaper_preset_set(p);
    }
    int url = !strcmp(a, "url"), mode = 0;
    if (url && argc < 3) return usage("wallpaper url <URL> [mode]");
    if (argc > 2 + url && (mode = mode_named(argv[2 + url])) < 0) return fail("mode must be fill, fit, stretch or center");
    if (url) return argv[2][0] == '-' ? fail("not an address: %s", argv[2]) : wallpaper_url(argv[2], mode);
    /* a bare name also finds pictures in ~/Pictures, then the presets */
    absolute(a, path, sizeof(path));
    if (access(path, F_OK) != 0 && !strchr(a, '/')) {
        snprintf(path, sizeof(path), "%s/Pictures/%s", home(), a);
        if (access(path, F_OK) != 0) {
            int p = preset_named(a, name, sizeof(name));
            if (p >= 0) return wallpaper_preset_set(p);
        }
    }
    if (access(path, R_OK) != 0) return fail(errno == EACCES ? "cannot read %s" : "no such file: %s", a);
    return wallpaper_file(path, mode);
}

/* ── the screen ── */

static int do_resolution(int argc, char** argv) {
    unsigned w = 0, h = 0;
    int now = 0, end = 0;
    if (!load()) return 1;
    const char* l = find("screen", 0);
    if (!l || sscanf(l, "%u %u %d", &w, &h, &now) != 3 || !w) return fail("no graphical screen");
    const char* kind = now ? "mode" : "bmode";
    if (argc < 2) {
        printf("resolution: %ux%u\n", w, h);
        if (!find(kind, 0)) { puts("(this display stays at this mode)"); return 0; }
        fputs(now ? "modes:" : "at the next start (resolution WxH | auto):", stdout);
        for (int i = 0; (l = find(kind, i)); i++) if (sscanf(l, "%u %u", &w, &h) == 2) printf(" %ux%u", w, h);
        putchar('\n');
        return 0;
    }
    int is_auto = !strcmp(argv[1], "auto");
    if (argc != 2 || (!is_auto && (sscanf(argv[1], "%u%*1[xX]%u%n", &w, &h, &end) != 2 || argv[1][end] || !w || !h)))
        return usage("resolution [WIDTHxHEIGHT | auto]");
    if (is_auto) { if (now) return fail("auto is for the boot loader's sizes"); w = h = 0; }
    char ws[12], hs[12];
    snprintf(ws, sizeof(ws), "%u", w);
    snprintf(hs, sizeof(hs), "%u", h);
    if (order("sysconf", "screen", now ? "mode" : "boot", ws, hs, NULL) != 0) return refused();
    if (now) printf("resolution: %ux%u\n", w, h);
    else if (w) printf("resolution: %ux%u from the next start\n", w, h);
    else puts("resolution: automatic from the next start");
    return 0;
}

static int backlight(void) {
    int v = -1;
    const char* l = find("pw", 0);
    if (l) sscanf(l, "%*d %*d %*d %*d %*d %*d %*d %d", &v);
    return v;
}

/* the panel's firmware is still at the last change */
static int backlight_pending(void) {
    int v[7] = { 0 };
    const char* l = find("pw", 0);
    return l && sscanf(l, "%d %d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) == 7 && v[6];
}

static int do_brightness(int argc, char** argv) {
    if (!load()) return 1;
    int cur = backlight();
    if (cur < 0) return fail("this display has no backlight Banana OS can set");
    if (argc > 1) {
        int v = number(argv[1]);
        if (argc != 2 || v < 0) return usage("brightness [0-100]");
        char d[12];
        snprintf(d, sizeof(d), "%d", (v > 100 ? 100 : v) - cur);
        if (order("sysconf", "backlight", d, NULL) != 0) return refused();
        for (int i = 0; reload(), i < 40 && backlight_pending(); i++) usleep(50000);
        cur = backlight();
    }
    printf("brightness: %d%%\n", cur);
    return 0;
}

/* ── the keyboard ── */

static void layouts(FILE* to) {
    char n[32];
    const char* l;
    fputs("Available: ", to);
    for (int i = 0; (l = find("kb", i)); i++) fprintf(to, "%s%s", i ? ", " : "", tab(l, 1, n, sizeof(n)));
    fputc('\n', to);
}

static int do_keyboardctl(int argc, char** argv) {
    char n[32];
    if (!load()) return 1;
    if (argc < 2) {
        printf("Current layout: %s\n", tab(find("kbcur", 0), 1, n, sizeof(n)));
        layouts(stdout);
        puts("Usage: keyboardctl <layout>  (alias: loadctl)");
        return 0;
    }
    if (argc > 2) return usage("keyboardctl <layout>");
    if (order("sysconf", "keyboard", argv[1], NULL) != 0) {
        if (strstr(g_said, "no layout")) { fail("unknown layout: %s", argv[1]); layouts(stderr); return 1; }
        return refused();
    }
    reload();
    printf("Keyboard layout set to: %s\n", tab(find("kbcur", 0), 1, n, sizeof(n)));
    return 0;
}

/* ── administrators ── */

static int do_elevation(int argc, char** argv) {
    static const char U[] = "elevation [password on|off] [remember <minutes 0-60>] | elevation test";
    if (argc == 2 && !strcmp(argv[1], "test")) {
        puts("elevation: asking on the desktop...");
        fflush(stdout);
        order("elevation", "test", NULL);              /* ("...asking", then what was answered) */
        int ok = strstr(g_said, ": allowed") != NULL;
        puts(ok ? "elevation: allowed" : "elevation: refused (or no desktop)");
        return !ok;
    }
    if (argc % 2 == 0) return usage(U);
    for (int i = 1; i < argc; i += 2)
        if (strcmp(argv[i], "password") ? strcmp(argv[i], "remember") || number(argv[i + 1]) < 0 || number(argv[i + 1]) > 60
                                        : strcmp(argv[i + 1], "on") && strcmp(argv[i + 1], "off")) return usage(U);
    if (argc > 1 && as_root()) return 1;
    for (int i = 1; i < argc; i += 2)
        if (order("sysadm", "elevate", argv[i][0] == 'p' ? "password" : "minutes", argv[i][0] != 'p' ? argv[i + 1] : !strcmp(argv[i + 1], "on") ? "1" : "0", NULL) != 0)
            return refused();
    int pw = 0, min = 0;
    if (!load()) return 1;
    const char* l = find("elev", 0);
    if (l) sscanf(l, "%d %d", &pw, &min);
    printf("desktop prompt: %s; remembered for %d minute%s%s\n", pw ? "the password" : "Yes / No (an administrator)", min, min == 1 ? "" : "s",
           min ? "" : " (asked every time)");
    return 0;
}

static int do_homecompat(int argc, char** argv) {
    int on = argc == 2 && !strcmp(argv[1], "on"), off = argc == 2 && !strcmp(argv[1], "off");
    int skip = argc == 3 && !strcmp(argv[1], "skip"), un = argc == 3 && !strcmp(argv[1], "unskip");
    if (argc > 1 && !on && !off && !skip && !un) return usage("homecompat [on|off] | homecompat skip|unskip <app>");
    if (argc > 1 && as_root()) return 1;
    if (on || off) { if (order("sysadm", "homeredirect", on ? "1" : "0", NULL) != 0) return refused(); }
    else if (argc > 1 && order("sysadm", "homeskip", argv[2], skip ? "1" : "0", NULL) != 0) return refused();
    if (!load()) return 1;
    int st = 0;
    char list[256];
    const char* l = find("elev", 0);
    if (l) sscanf(l, "%*d %*d %d", &st);
    printf("homecompat: %s\n", st ? "on - an older app run by another user than banana finds that user's home in /home/banana"
                                  : "off - older apps get /home/banana as it is");
    tab(find("homeskip", 0), 1, list, sizeof(list));
    printf("            not for: %s\n", list[0] ? list : "(none)");
    return 0;
}

/* ── the clipboard ── */

static int do_clip(int argc, char** argv) {
    if (argc < 2) return usage("clip TEXT (copy it) | clip -p (print the clipboard) | clip -l (the history, Win+V) | clip -c (clear it)");
    if (argc == 2 && (!strcmp(argv[1], "-l") || !strcmp(argv[1], "-c"))) return pass(argc, argv, 1);
    if (argc == 2 && !strcmp(argv[1], "-p")) {
        unsigned long n = 0;
        const char* s = __banana->clipboard_get(&n);
        if (!s) n = 0;
        fwrite(s, 1, n, stdout);
        if (n && s[n - 1] != '\n') putchar('\n');
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "-")) {                 /* what comes on its input */
        size_t n = 0, cap = 65536;
        char* b = malloc(cap);
        for (size_t r; b && (r = fread(b + n, 1, cap - n, stdin)) > 0; ) if ((n += r) == cap) b = realloc(b, cap *= 2);
        if (!b) return fail("out of memory");
        __banana->clipboard_set(b, n);
        return 0;
    }
    size_t n = 0;
    for (int i = 1; i < argc; i++) n += strlen(argv[i]) + 1;
    char* b = malloc(n + 1);
    if (!b) return fail("out of memory");
    b[0] = 0;
    for (int i = 1; i < argc; i++) { if (i > 1) strcat(b, " "); strcat(b, argv[i]); }
    __banana->clipboard_set(b, strlen(b));
    return 0;
}

/* ── the shell of the Terminal ── */

static int do_chsh(int argc, char** argv) {
    char now[32];
    if (!load()) return 1;
    if (argc < 2) {
        printf("Default terminal shell: %s\n", tab(find("shell", 0), 1, now, sizeof(now)));
        puts("Usage: chsh <sh|bash|zsh>");
        return 0;
    }
    int i = argc > 2 && !strcmp(argv[1], "-s") ? 2 : 1;
    const char* n = !strncmp(argv[i], "/bin/", 5) ? argv[i] + 5 : argv[i];
    if (argc != i + 1 || (strcmp(n, "sh") && strcmp(n, "bash") && strcmp(n, "zsh"))) return fail("choose sh, bash or zsh");
    if (order("sysconf", "shell", n, NULL) != 0) return refused();
    printf("Default terminal shell set to: %s\nNew Terminal windows and tabs use it; existing shells keep running.\n", n);
    return 0;
}

/* ── windows ── */

/* files [FOLDER | --thispc], notepad [FILE] */
static int do_open(int argc, char** argv) {
    static char path[PATHS];
    if (argc > 2) return usage(!strcmp(me, "files") ? "files [FOLDER | --thispc]" : "notepad [FILE]");
    char* a[3] = { argv[0], argc > 1 ? argv[1] : NULL, NULL };
    if (argc > 1 && strcmp(argv[1], "--thispc")) {
        struct stat st;
        a[1] = (char*)absolute(argv[1], path, sizeof(path));
        if (!strcmp(me, "files") && (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))) return fail("no such folder");
    }
    return pass(argc, a, 0);
}

static int do_browser(int argc, char** argv) {
    int ask = argc == 2 && !strcmp(argv[1], "--engine");
    /* a file by its name: from the root */
    static char path[PATHS + 8];
    char* a[8];
    if (argc > 7) return usage("browser [--classic] [address]");
    for (int i = 0; i <= argc; i++) a[i] = argv[i];
    if (argc > 1 && a[argc - 1][0] != '-' && a[argc - 1][0] != '/' && !strstr(a[argc - 1], "://") && access(a[argc - 1], F_OK) == 0)
        a[argc - 1] = (char*)absolute(a[argc - 1], path, sizeof(path));
    return pass(argc, a, ask);
}

static int do_screenshot(int argc, char** argv) {
    static char path[PATHS];
    if (argc > 2 || (argc == 2 && argv[1][0] == '-')) return usage("screenshot [FOLDER]");
    char* a[3] = { argv[0], argc > 1 ? (char*)absolute(argv[1], path, sizeof(path)) : NULL, NULL };
    return pass(argc, a, 0);
}

static int do_admin(int argc, char** argv) {
    static char path[PATHS];
    char* a[64];
    if (argc > 1 && as_root()) return 1;
    if (argc > 63) return fail("too many words");
    for (int i = 0; i <= argc; i++) a[i] = argv[i];
    if (!strcmp(me, "fileop") && argc == 2) a[1] = (char*)absolute(argv[1], path, sizeof(path));
    return pass(argc, a, 0);
}

static int do_pass(int argc, char** argv) { return pass(argc, argv, 0); }

/* ── the desktop itself, and the apps opened by their name ── */

/* the terminal this runs in belongs to the computer's own screen (or is the
 * serial line): not SSH, not one of the desktop's windows */
static int own_console(void) {
    char t[64] = "";
    ssize_t n = readlink("/proc/self/fd/0", t, sizeof(t) - 1);
    if (n > 0) t[n] = 0;
    return strncmp(t, "/dev/pts/", 9) != 0;
}

static int do_startx(int argc, char** argv) {
    int up = !strcmp(me, "startx") || !strcmp(me, "start");
    (void)argv;
    if (argc > 1) return usage(me);
    if (!load()) return 1;
    int on = num("desk", 0);
    if (!own_console()) {
        if (getenv("SSH_CONNECTION")) return fail("not over SSH - the desktop belongs to the computer's own screen");
        if (up && on) return fail("the desktop is already running (this is one of its windows)");
        if (!up) return fail("not from a desktop window - use Start > Shut down > Exit to the shell");
    }
    if (order_line(up ? "startx" : "stopx") != 0) { if (!g_said[0]) return fail("%s", strerror(errno)); fputs(g_said, stderr); return 1; }
    fputs(g_said, stdout);
    return strstr(g_said, up ? "GUI enabled" : "GUI disabled") ? 0 : 1;
}

/* store, code [FILE], writer [FILE], music [FILE...]: the app, on its own - the terminal is
 * free again at once, and may be closed */
static int do_app(int argc, char** argv) {
    char prog[64], e = 0;
    int p[2];
    snprintf(prog, sizeof(prog), "/apps/%s/app-x86_64", me);
    if (access(prog, X_OK) != 0) return fail("not installed - the App Store has it (pkg install %s)", me);
    if (!load()) return 1;
    if (!num("desk", 0)) return fail("a desktop app - start the desktop first (startx)");
    if (pipe(p) != 0) return fail("%s", strerror(errno));
    fcntl(p[1], F_SETFD, FD_CLOEXEC);
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) return fail("%s", strerror(errno));
    if (pid == 0) {
        close(p[0]);
        setsid();
        int z = open("/dev/null", O_RDWR);
        for (int i = 0; i < 3 && z >= 0; i++) dup2(z, i);
        if (z > 2) close(z);
        argv[0] = (char*)me;
        argv[argc] = NULL;
        execv(prog, argv);
        e = (char)errno;
        if (write(p[1], &e, 1) < 0) {}
        _exit(127);
    }
    close(p[1]);
    ssize_t n = read(p[0], &e, 1);
    close(p[0]);
    return n == 1 ? fail("%s", strerror(e)) : 0;
}

/* ── */

static const struct { const char* name; int (*run)(int, char**); } CMDS[] = {
    { "theme", do_theme }, { "language", do_language }, { "wallpaper", do_wallpaper }, { "resolution", do_resolution },
    { "brightness", do_brightness }, { "keyboardctl", do_keyboardctl }, { "loadctl", do_keyboardctl },
    { "elevation", do_elevation }, { "homecompat", do_homecompat }, { "clip", do_clip }, { "chsh", do_chsh },
    { "files", do_open }, { "notepad", do_open }, { "browser", do_browser }, { "screenshot", do_screenshot },
    { "sysadm", do_admin }, { "fileop", do_admin },
    { "deskctl", do_pass }, { "taskctl", do_pass }, { "guikeys", do_pass }, { "sysconf", do_pass }, { "notify", do_pass }, { "sysinstall", do_pass },
    { "apps", do_pass }, { "settings", do_pass }, { "installer", do_pass }, { "taskmgr", do_pass },
    { "diskmgmt.msc", do_pass }, { "devmgmt.msc", do_pass },
    { "startx", do_startx }, { "stopx", do_startx }, { "start", do_startx }, { "stop", do_startx },
    { "store", do_app }, { "code", do_app }, { "mediaplayer", do_app }, { "music", do_app }, { "amethyst", do_app },
    { "sheets", do_app }, { "writer", do_app }, { "printgui", do_app },
};

int main(int argc, char** argv) {
    const char* s = strrchr(argv[0], '/');
    me = s ? s + 1 : argv[0];
    if (!strncmp(me, "app-", 4) || !strcmp(me, "desktools")) {        /* desktools COMMAND ... */
        if (argc < 2) { fputs("usage: desktools COMMAND [ARGS]\n", stderr); return 2; }
        argv++;
        argc--;
        me = argv[0];
    }
    g_argc = argc;
    g_argv = argv;
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        execl("/bin/help", "help", me, (char*)NULL);
        return fail("cannot run help");
    }
    for (unsigned i = 0; i < sizeof(CMDS) / sizeof(CMDS[0]); i++)
        if (!strcmp(me, CMDS[i].name)) return CMDS[i].run(argc, argv);
    return fail("not a command of the desktop's");
}
