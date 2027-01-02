/* SPDX-License-Identifier: GPL-3.0-or-later */
/* hwtest: does Banana OS work on this computer? It tries the processors, the
 * memory, the clock, the drives (only read), graphics, sound, the network,
 * keyboard and mouse, lists what has no driver, and writes a report. The report
 * has no serial number, address, network or user name in it; nothing leaves the
 * computer unless the person at it sends it - a QR code, the browser or a USB
 * stick. The boot menu's "Test this computer's hardware" starts it (apps/init). */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <regex.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "qr.h"

#define ISSUES "https://github.com/qcom-toolbox/Banana-OS/issues/new"
#define ONLINE "https://qcom-toolbox.github.io/Banana-Packages/Packages"
enum { OK, WARN, BAD, NOTE };
static const char* const WORD[] = { "ok", "look", "FAILED", "-" };
static const char* const COLOUR[] = { "\033[1;32m", "\033[1;33m", "\033[1;31m", "\033[0;36m" };

static struct { int st; char what[24], text[200]; } g_res[64];
static int  g_n, g_ask, g_tty;
static char g_sys[8192], g_report[65536], g_path[256];
static size_t g_rn;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

static size_t slurp(const char* path, char* b, size_t cap) {
    size_t n = 0;
    ssize_t r;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    while (fd >= 0 && n + 1 < cap && (r = read(fd, b + n, cap - 1 - n)) > 0) n += (size_t)r;
    if (fd >= 0) close(fd);
    b[n] = 0;
    return n;
}

/* what a command says (its errors too); its exit status */
static int run(char* out, size_t cap, const char* fmt, ...) {
    char cmd[512], waste[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    size_t n = 0;
    if (out) out[0] = 0;
    fflush(stdout);
    FILE* p = popen(cmd, "r");
    if (!p) return -1;
    if (out) { n = fread(out, 1, cap - 1, p); out[n] = 0; }
    while (fread(waste, 1, sizeof(waste), p) > 0) {}
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

static void result(int st, const char* what, const char* fmt, ...) {
    if (g_n == (int)(sizeof(g_res) / sizeof(*g_res))) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_res[g_n].text, sizeof(g_res[0].text), fmt, ap);
    va_end(ap);
    g_res[g_n].st = st;
    snprintf(g_res[g_n].what, sizeof(g_res[0].what), "%s", what);
    printf("%s %s%-6s%s %-10s %s\n", g_tty ? "\r\033[K" : "", g_tty ? COLOUR[st] : "", WORD[st], g_tty ? "\033[0m" : "", what, g_res[g_n].text);
    fflush(stdout);
    g_n++;
}
static void doing(const char* what) { if (g_tty) { printf("\r\033[K \033[2m...    %s\033[0m", what); fflush(stdout); } }

/* a value of /proc/sysinfo ("" without one) */
static const char* fact(const char* key) {
    static char v[8][200];
    static int k;
    char *o = v[k++ % 8], want[40];
    snprintf(want, sizeof(want), "\n%s: ", key);
    const char* p = strstr(g_sys, want);
    *o = 0;
    if (p) { p += strlen(want); snprintf(o, sizeof(v[0]), "%.*s", (int)strcspn(p, "\n"), p); }
    return o;
}

/* a key within secs, 0 if none came */
static int key(double secs) {
    struct termios was, raw;
    char c = 0;
    if (tcgetattr(0, &was)) return 0;
    raw = was;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    tcsetattr(0, TCSAFLUSH, &raw);
    struct pollfd p = { 0, POLLIN, 0 };
    if (poll(&p, 1, (int)(secs * 1000)) <= 0 || read(0, &c, 1) != 1) c = 0;
    tcsetattr(0, TCSAFLUSH, &was);
    return (unsigned char)c;
}
static int yes(const char* question) {                 /* 1, 0, -1 no answer */
    printf("\r\033[K \033[1m%s\033[0m [y/n] ", question);
    fflush(stdout);
    int c = tolower(key(20));
    fputs("\r\033[K", stdout);
    return c == 'y' || c == 'o' || c == 'j' || c == 's' ? 1 : c == 'n' ? 0 : -1;   /* (yes, oui, ja, si) */
}

/* ── processors and memory ── */

typedef struct { uint64_t sum; double x; } work_t;
static void* work(void* arg) {
    work_t* w = arg;
    uint64_t a = 88172645463325252ull;
    double x = 0.5;
    for (int i = 0; i < 40000000; i++) { a ^= a << 13; a ^= a >> 7; a ^= a << 17; w->sum += a * 0x9E3779B97F4A7C15ull; x = 3.7 * x * (1 - x); }
    w->x = x;
    return NULL;
}
static void processors(void) {
    int n = (int)sysconf(_SC_NPROCESSORS_ONLN), bad = 0, made = 0, has = atoi(fact("cpu_threads"));
    if (n < 1) n = 1;
    if (n > 256) n = 256;
    doing("the processors compute");
    pthread_t* t = calloc((size_t)n, sizeof(*t));
    work_t *w = calloc((size_t)n, sizeof(*w)), one = { 0, 0 };
    double t0 = now();
    work(&one);
    double alone = now() - t0;
    t0 = now();
    for (; t && w && made < n; made++) if (pthread_create(&t[made], NULL, work, &w[made])) break;
    for (int i = 0; i < made; i++) { pthread_join(t[i], NULL); bad += w[i].sum != one.sum || memcmp(&w[i].x, &one.x, sizeof(double)); }
    double all = now() - t0;
    if (bad || made < n) result(BAD, "processors", "%d of %d gave a wrong result", bad + n - made, n);
    else result(n < has && !strstr(g_sys, "Virtual") ? WARN : OK, "processors", "%d at work, the same result on each; %d times the speed of one%s", n,
                (int)(alone * n / (all > 0.001 ? all : 0.001) + 0.5), n < has ? " (the processor has more)" : "");
    free(t);
    free(w);
}

static void memory(void) {
    unsigned long long total = strtoull(fact("memory_total_kb"), NULL, 10) >> 10, left = strtoull(fact("memory_free_kb"), NULL, 10) >> 10;
    size_t mb = left / 2 < 1024 ? (size_t)left / 2 : 1024, n = (mb << 20) / 8;
    doing("writing and reading memory");
    uint64_t* p = mb ? mmap(NULL, mb << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) : MAP_FAILED;
    if (p == MAP_FAILED) { result(WARN, "memory", "%llu MB; none could be had to try", total); return; }
    size_t wrong = 0;
    double t0 = now();
    int rounds = 0;
    static const uint64_t PAT[] = { 0, ~0ull, 0x5555555555555555ull, 0xAAAAAAAAAAAAAAAAull, 0x9E3779B97F4A7C15ull };
    for (; rounds < 5 && (rounds < 2 || now() - t0 < 12); rounds++) {
        volatile uint64_t* v = p;
        for (size_t i = 0; i < n; i++) v[i] = PAT[rounds] ^ (rounds == 4 ? i * 0x2545F4914F6CDD1Dull : 0);
        for (size_t i = 0; i < n; i++) wrong += v[i] != (PAT[rounds] ^ (rounds == 4 ? i * 0x2545F4914F6CDD1Dull : 0));
    }
    munmap(p, mb << 20);
    if (wrong) result(BAD, "memory", "%llu MB; %zu wrong words in the %zu MB tried", total, wrong, mb);
    else result(OK, "memory", "%llu MB; %zu MB written and read back %d times", total, mb, rounds);
}

static int clock_chip(void) {
    char b[8192];
    int h, m, s;
    slurp("/proc/sysinfo", b, sizeof(b));
    const char* p = strstr(b, "\nrtc: ");
    return p && sscanf(p + 6, "%d:%d:%d", &h, &m, &s) == 3 ? h * 3600 + m * 60 + s : -1;
}
static void clocks(void) {
    doing("the clock");
    int a = clock_chip(), b = a;
    if (a < 0) { result(WARN, "clock", "no clock chip that can be read"); return; }
    double t0 = now();
    while (now() - t0 < 3 && (b = clock_chip()) == a) usleep(20000);      /* (from one tick of it...) */
    double t1 = now();
    while (now() - t1 < 6 && (clock_chip() - b + 86400) % 86400 < 3) usleep(20000);      /* (...to three later) */
    double took = now() - t1;
    if (a == b) result(BAD, "clock", "the clock chip stands still");
    else result(took > 2.7 && took < 3.3 ? OK : BAD, "clock", "3 seconds of the clock chip are %.2f of the system", took);
}

/* ── drives: read only; as root (hwtest --drives) ── */

static int read_drives(void) {
    FILE* f = fopen("/proc/block", "r");
    static char b[1 << 20];
    char l[512], name[40], kind[16];
    unsigned long long size;
    while (f && fgets(l, sizeof(l), f)) {
        if (sscanf(l, "%39s %llu %15s", name, &size, kind) != 3 || strcmp(kind, "disk")) continue;
        char p[60];
        snprintf(p, sizeof(p), "/dev/%s", name);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) { printf("%s error %s\n", name, strerror(errno)); continue; }
        long long got = 0;
        double t0 = now();
        ssize_t r = 0;
        while (got < 256ll << 20 && now() - t0 < 4 && (r = read(fd, b, sizeof(b))) > 0) got += r;
        double t = now() - t0;
        int err = errno;
        if (r < 0) printf("%s error %s after %lld MB\n", name, strerror(err), got >> 20);
        else if (got) printf("%s read %lld MB of %lld in %.3f\n", name, got >> 20, (long long)size >> 20, t);
        close(fd);
    }
    if (f) fclose(f);
    return 0;
}
static void drives(void) {
    char b[4096], name[40], how[8];
    doing("reading from the drives (nothing is written)");
    if (g_tty && geteuid()) fputs("\r\033[K", stdout);
    int rc = geteuid() ? run(b, sizeof(b), "doas /bin/hwtest --drives 2> /dev/null") : run(b, sizeof(b), "/bin/hwtest --drives");
    int n = 0;
    for (char* l = strtok(b, "\n"); l; l = strtok(NULL, "\n")) {
        long long mb, of;
        double t;
        if (sscanf(l, "%39s %7s", name, how) != 2) continue;
        n++;
        if (sscanf(l, "%*s read %lld MB of %lld in %lf", &mb, &of, &t) == 3) result(OK, name, "%lld GB, reads %.0f MB/s", (of + 512) >> 10, (double)mb / (t > 0.001 ? t : 0.001));
        else result(BAD, name, "%.150s", l + strlen(name) + 1);
    }
    if (!n) result(rc ? NOTE : WARN, "drives", rc ? "not tried (an administrator's right is needed)" : "none found");
}

/* ── graphics, sound, network, input ── */

static void graphics(void) {
    const char *g = fact("gpu"), *d = fact("gpu_driver"), *r = fact("resolution");
    if (!*r) result(WARN, "graphics", "text mode only: no screen memory from the firmware");
    else if (*d) result(OK, "graphics", "%s, driver %s, %s", g, d, r);
    else result(WARN, "graphics", "no driver: the firmware's picture, %s", r);
}

static void sound(void) {
    char b[4096], c[80] = "";
    slurp("/proc/sound", b, sizeof(b));
    const char* p = strstr(b, "sound card: ");
    if (p) snprintf(c, sizeof(c), "%.*s", (int)strcspn(p + 12, "\n"), p + 12);
    if (!p || !strstr(b, "\noutput:") ) { result(NOTE, "sound", "no sound card with a driver"); return; }
    doing("a tone");
    double t0 = now();
    int rc = run(NULL, 0, "/bin/beep 440 700 > /dev/null 2>&1");
    double t = now() - t0;
    slurp("/proc/sound", b, sizeof(b));
    if (rc || t > 5 || strstr(b, "stands still")) { result(BAD, "sound", "%s: the card does not play (%.1f s for a tone of 0.7)", c, t); return; }
    int heard = g_ask ? yes("Did you hear a tone?") : -1;
    result(heard ? OK : BAD, "sound", "%s: %s", c, heard > 0 ? "heard" : heard ? "it plays (nobody said whether it was heard)" : "it plays, but was not heard");
}

static void network(void) {
    static char b[16384];
    char gw[40] = "", o[256];
    int cards = 0;
    for (int i = 0; i < 40; i++) {                        /* (started a moment ago: the address may still come) */
        slurp("/proc/net/interfaces", b, sizeof(b));
        const char* p = strstr(b, "gateway ");
        if (p && sscanf(p + 8, "%39[0-9.]", gw) == 1 && strcmp(gw, "0.0.0.0")) break;
        gw[0] = 0;
        if (strstr(b, "cards: 0") || !strstr(b, "RUNNING")) break;
        doing("waiting for an address");
        usleep(250000);
    }
    for (char* l = strstr(b, ": flags=<"); l; l = strstr(l + 1, ": flags=<")) {
        char *s = l, model[90] = "a card";
        while (s > b && s[-1] != '\n') s--;
        const char *m = strstr(l, "  ether "), *e = strchr(l, '\n');
        if (m && (m = strchr(m, '('))) snprintf(model, sizeof(model), "%.*s", (int)strcspn(m + 1, "\n"), m + 1);
        char* irq = strstr(model, ", irq ");
        if (irq) *irq = 0; else if (*model && model[strlen(model) - 1] == ')') model[strlen(model) - 1] = 0;
        char nm[16];
        snprintf(nm, sizeof(nm), "%.*s", (int)(l - s), s);
        int up = e && strstr(l, "RUNNING") && strstr(l, "RUNNING") < e;
        result(up ? OK : NOTE, nm, "%s: %s", model, up ? "connected" : "no cable or network");
        cards++;
    }
    if (!cards) { result(WARN, "network", "no network card with a driver"); return; }
    if (!gw[0]) { result(strstr(b, "RUNNING") ? BAD : NOTE, "network", strstr(b, "RUNNING") ? "connected, but no address came" : "not connected"); return; }
    doing("the network");
    int near = run(NULL, 0, "/bin/ping -c 2 -W 2 %s > /dev/null 2>&1", gw);
    double kb = 0;
    int code = 0;
    run(o, sizeof(o), "/bin/curl -sS -L -m 15 -o /dev/null -w '%%{http_code} %%{speed_download}' " ONLINE " 2>&1");
    if (sscanf(o, "%d %lf", &code, &kb) == 2 && code == 200) result(OK, "internet", "an address, names and HTTPS work");
    else result(BAD, "internet", "%s, a page over HTTPS does not come: %.90s", near ? "the router does not answer a ping" : "the router answers", o);
}

static unsigned long pointer_sum(void) {
    char b[8192];
    unsigned long h = 5381;
    slurp("/proc/pointers", b, sizeof(b));
    for (const char* p = b; *p; p++) h = h * 33 ^ (unsigned char)*p;
    return h;
}
static void input(void) {
    if (!g_ask) { result(NOTE, "input", "not asked"); return; }
    printf("\r\033[K \033[1mPress a letter on the keyboard.\033[0m ");
    fflush(stdout);
    int k = key(20);
    fputs("\r\033[K", stdout);
    result(k ? OK : BAD, "keyboard", k ? "a key came" : "no key came in 20 seconds");
    printf("\r\033[K \033[1mMove the mouse or a finger on the touchpad.\033[0m ");
    fflush(stdout);
    unsigned long was = pointer_sum();
    int moved = 0;
    for (double t0 = now(); now() - t0 < 15 && !moved; usleep(100000)) moved = pointer_sum() != was;
    fputs("\r\033[K", stdout);
    result(moved ? OK : WARN, "pointer", moved ? "it moves" : "nothing moved in 15 seconds");
}

/* ── the report ── */

static void add(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(g_report + g_rn, sizeof(g_report) - g_rn, fmt, ap);
    va_end(ap);
    if (n > 0) g_rn += (size_t)n < sizeof(g_report) - g_rn ? (size_t)n : sizeof(g_report) - g_rn - 1;
}

/* a line without what says whose computer it is: addresses, serial numbers,
 * the names of networks, of users and of the computer */
static void clean(const char* in, char* out, size_t cap) {
    static regex_t re[4];
    static const char* const PAT[] = {
        "([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}", "([0-9]{1,3}\\.){3}[0-9]{1,3}",
        "[0-9A-Fa-f]{0,4}(:[0-9A-Fa-f]{0,4}){3,7}", "([Ss]erial|SERIAL|S/N|SSID|ssid|UUID|uuid|GUID|guid)[^ ]* *[:=]? *[^ ,;)]+" };
    static const char* const PUT[] = { "[mac]", "[ip]", "[ip]", "[removed]" };
    static int ready;
    char a[512], b[512], host[80] = "";
    if (!ready) for (ready = 1; ready <= 4; ready++) regcomp(&re[ready - 1], PAT[ready - 1], REG_EXTENDED);
    snprintf(a, sizeof(a), "%s", in);
    for (int k = 0; k < 4; k++) {
        regmatch_t m;
        size_t from = 0;
        for (int i = 0; i < 16 && !regexec(&re[k], a + from, 1, &m, from ? REG_NOTBOL : 0); i++) {
            size_t s = from + (size_t)m.rm_so, e = from + (size_t)m.rm_eo;
            if (e == s) break;
            snprintf(b, sizeof(b), "%.*s%s%s", (int)s, a, PUT[k], a + e);
            strcpy(a, b);
            from = s + strlen(PUT[k]);
            if (from >= strlen(a)) break;
        }
    }
    struct passwd* pw = getpwuid(getuid());
    gethostname(host, sizeof(host));
    const char* names[] = { host, pw ? pw->pw_name : "" };
    for (int k = 0; k < 2; k++) {
        size_t l = strlen(names[k]);
        if (l < 3 || !strcmp(names[k], "banana") || !strcmp(names[k], "banana-os") || !strcmp(names[k], "root")) continue;
        for (char* p; (p = strstr(a, names[k]));) { snprintf(b, sizeof(b), "%.*s[name]%s", (int)(p - a), a, p + l); strcpy(a, b); if (strstr("[name]", names[k])) break; }
    }
    snprintf(out, cap, "%s", a);
}

static void file_part(const char* title, const char* path) {
    static char b[32768];
    char c[512];
    if (!slurp(path, b, sizeof(b))) return;
    add("\n== %s ==\n", title);
    for (char* l = strtok(b, "\n"); l; l = strtok(NULL, "\n")) { clean(l, c, sizeof(c)); add("%s\n", c); }
}

static int devices(int print) {
    static char b[65536];
    int none = 0;
    slurp("/proc/devscan", b, sizeof(b));
    if (print) add("\n== Devices ==\n");
    for (char *l = b, *next; *l; l = next) {
        char *e = strchr(l, '\n'), *f[8] = { 0 }, c[512];
        next = e ? e + 1 : l + strlen(l);
        if (e) *e = 0;
        if (strncmp(l, "dev ", 4)) continue;
        int st = 0, n = 0;
        sscanf(l, "dev %*d %d", &st);
        for (char* p = l; n < 8 && p; n++) { f[n] = p; if ((p = strchr(p, '\t'))) *p++ = 0; }
        if (n < 6) continue;
        none += st == 2;
        if (!print) continue;
        snprintf(c, sizeof(c), "%s %s  [%s]  %s", st == 2 ? "!" : " ", f[1], f[5], st == 2 ? "no driver" : *f[2] ? f[2] : "(needs none)");
        clean(c, c, sizeof(c));
        add("%s\n", c);
    }
    return none;
}

static void trouble(void) {
    static const char* const WORDS[] = { "error", "fail", "timeout", "timed out", "stuck", "refused", "fault", "unsupported", "not supported", "no answer", "stands still", "reset" };
    static char b[262144];
    char c[512], low[512];
    int n = 0;
    run(b, sizeof(b), "/bin/dmesg 2> /dev/null");
    add("\n== What the kernel complained about ==\n");
    for (char* l = strtok(b, "\n"); l && n < 60; l = strtok(NULL, "\n")) {
        snprintf(low, sizeof(low), "%s", l);
        for (char* p = low; *p; p++) *p = (char)tolower((unsigned char)*p);
        int hit = 0;
        for (size_t i = 0; i < sizeof(WORDS) / sizeof(*WORDS); i++) hit |= strstr(low, WORDS[i]) != NULL;
        if (!hit) continue;
        clean(l, c, sizeof(c));
        add("%s\n", c);
        n++;
    }
    if (!n) add("(nothing)\n");
}

static void write_report(void) {
    char day[32], home[200];
    time_t t = time(NULL);
    strftime(day, sizeof(day), "%Y-%m-%d", gmtime(&t));
    g_rn = 0;
    add("Banana OS hardware report, %s\n(no serial numbers, addresses, network or user names)\n\n", day);
    static const char* const KEYS[] = { "machine", "machine_version", "board", "firmware", "boot", "cpu", "cpu_threads", "memory_total_kb", "gpu", "gpu_driver", "resolution", "build" };
    for (size_t i = 0; i < sizeof(KEYS) / sizeof(*KEYS); i++) if (*fact(KEYS[i])) { char c[300]; clean(fact(KEYS[i]), c, sizeof(c)); add("%s: %s\n", KEYS[i], c); }
    add("\n== Results ==\n");
    for (int i = 0; i < g_n; i++) add("%-6s %-10s %s\n", WORD[g_res[i].st], g_res[i].what, g_res[i].text);
    devices(1);
    file_part("Graphics", "/proc/graphics");
    file_part("Sound", "/proc/sound");
    file_part("Input", "/proc/pointers");
    file_part("Camera", "/proc/camera");
    file_part("Sensors", "/proc/sensors");
    file_part("Battery and power", "/proc/hw/laptop");
    file_part("Start-up", "/proc/boottime");
    trouble();
    if (!g_path[0]) {
        const char* h = getenv("HOME");
        snprintf(home, sizeof(home), "%s", h && *h ? h : "/tmp");
        snprintf(g_path, sizeof(g_path), "%s/hardware-report.txt", home);
    }
    FILE* f = fopen(g_path, "w");
    if (!f || fwrite(g_report, 1, g_rn, f) != g_rn || fclose(f)) { fprintf(stderr, "hwtest: %s: %s\n", g_path, strerror(errno)); g_path[0] = 0; }
}

/* ── sending it: only when asked ── */

static size_t encode(char* o, size_t n, size_t cap, const char* s, size_t room) {
    for (size_t used = 0; *s && n + 4 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        int plain = isalnum(c) || strchr("-_.~:/", c) != NULL;
        size_t k = plain || c == ' ' ? 1 : 3;
        if (used + k > room) break;
        used += k;
        if (c == ' ') o[n++] = '+'; else if (plain) o[n++] = (char)c; else n += (size_t)sprintf(o + n, "%%%02X", c);
    }
    o[n] = 0;
    return n;
}

/* the results in a line: what is not well, then what is */
static void short_text(char* o, size_t cap) {
    static const struct { int st; const char* say; } PART[] = { { BAD, "FAILED:" }, { WARN, "look at:" }, { OK, "ok:" } };
    const char* b = strstr(fact("build"), "build ");
    size_t n = (size_t)snprintf(o, cap, "%.*s", b ? (int)(6 + strcspn(b + 6, " ")) : 0, b ? b : "");
    for (int k = 0; k < 3; k++) {
        int any = 0;
        for (int i = 0; i < g_n && n + 48 < cap; i++) {
            if (g_res[i].st != PART[k].st) continue;
            n += (size_t)snprintf(o + n, cap - n, "%s%s %s", any ? "" : ". ", any ? "" : PART[k].say, g_res[i].what);
            any = 1;
        }
    }
}

static void title(char* o, size_t cap) { snprintf(o, cap, "Hardware: %.70s", *fact("machine") ? fact("machine") : fact("cpu")); }

static void qr_show(void) {
    static qr_t q;
    char u[400], t[100], s[300];
    title(t, sizeof(t));
    short_text(s, sizeof(s));
    size_t n = (size_t)snprintf(u, sizeof(u), ISSUES "?title=");
    n = encode(u, n, sizeof(u), t, 90);
    n += (size_t)snprintf(u + n, sizeof(u) - n, "&body=");
    encode(u, n, sizeof(u), s, 270 - n);
    if (qr_make(&q, u)) { puts("(too long for a QR code)"); return; }
    /* two rows of the code in a line of text: the upper half block */
    for (int y = -2; y < q.n + 2; y += 2) {
        fputs("  ", stdout);
        for (int x = -2; x < q.n + 2; x++) {
            int a = x >= 0 && x < q.n && y >= 0 && y < q.n && q.m[y][x], b = x >= 0 && x < q.n && y + 1 >= 0 && y + 1 < q.n && q.m[y + 1][x];
            printf("\033[%d;%dm\342\226\200", a ? 30 : 97, b ? 40 : 107);
        }
        puts("\033[0m");
    }
    puts("Scan it with a phone: it opens a new report on GitHub with the results in short. You\nsee it, and send it, there (a GitHub account is needed).");
}

static void browser(void) {
    static char u[9000];
    char t[100];
    title(t, sizeof(t));
    size_t n = (size_t)snprintf(u, sizeof(u), ISSUES "?title=");
    n = encode(u, n, sizeof(u), t, 200);
    n += (size_t)snprintf(u + n, sizeof(u) - n, "&body=%%60%%60%%60%%0A");
    size_t was = n;
    n = encode(u, n, sizeof(u), g_report, 6500);
    snprintf(u + n, sizeof(u) - n, "%%0A%%60%%60%%60%s", n - was >= 6490 ? "%0A(cut+here:+the+whole+report+is+in+hardware-report.txt)" : "");
    if (strcmp(fact("desktop"), "on")) { puts("The browser needs the desktop: type startx, then hwtest --send there."); return; }
    pid_t p = fork();
    if (!p) { setsid(); int z = open("/dev/null", O_RDWR); dup2(z, 0); dup2(z, 1); dup2(z, 2); execl("/bin/browser", "browser", u, (char*)NULL); _exit(127); }
    puts(p > 0 ? "The browser opens a new report on GitHub, filled in. You see it, and send it, there." : "The browser does not start.");
}

static void usb_stick(void) {
    static char b[8192];
    char c[600];
    slurp("/proc/mounts", b, sizeof(b));
    for (char* l = strtok(b, "\n"); l; l = strtok(NULL, "\n")) {
        char at[200];
        if (sscanf(l, "%*s %199s", at) != 1 || (strncmp(at, "/mnt/", 5) && strncmp(at, "/media/", 7))) continue;
        if (run(NULL, 0, "cp '%s' '%s/hardware-report.txt' 2> /dev/null || doas cp '%s' '%s/hardware-report.txt'", g_path, at, g_path, at)) continue;
        sync();
        snprintf(c, sizeof(c), "Saved as hardware-report.txt on %s.", at);
        puts(c);
        return;
    }
    puts("No USB stick that can be written to.");
}

static void offer(void) {
    for (;;) {
        printf("\nNothing has been sent. To help Banana OS run on this kind of computer, you can:\n"
               "  \033[1ms\033[0m  see the whole report     \033[1mq\033[0m  send the results from a phone (QR code)\n"
               "  \033[1mb\033[0m  send it in the browser   \033[1mu\033[0m  save it on a USB stick\n"
               "  \033[1mEnter\033[0m  leave it at that\n> ");
        fflush(stdout);
        int c = tolower(key(600));
        putchar('\n');
        if (c == 's') run(NULL, 0, "less '%s' > /dev/tty 2>&1", g_path);
        else if (c == 'q') qr_show();
        else if (c == 'b') browser();
        else if (c == 'u') usb_stick();
        else return;
    }
}

/* the results of a report written before (--send) */
static int reread(void) {
    const char* h = getenv("HOME");
    if (!g_path[0]) snprintf(g_path, sizeof(g_path), "%s/hardware-report.txt", h && *h ? h : "/tmp");
    if (!(g_rn = slurp(g_path, g_report, sizeof(g_report)))) { fprintf(stderr, "hwtest: no report yet: run hwtest\n"); return 1; }
    const char* l = strstr(g_report, "== Results ==\n");
    for (l = l ? l + 14 : NULL; l && *l && *l != '\n' && g_n < 64; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
        char w[8];
        if (sscanf(l, "%7s %23s %199[^\n]", w, g_res[g_n].what, g_res[g_n].text) < 2) break;
        g_res[g_n].st = NOTE;
        for (int k = 0; k < 4; k++) if (!strcmp(w, WORD[k])) g_res[g_n].st = k;
        g_n++;
    }
    return 0;
}

int main(int argc, char** argv) {
    int ask = 1, send = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--drives")) return read_drives();
        else if (!strcmp(argv[i], "-n") || !strcmp(argv[i], "--no-questions")) ask = 0;
        else if (!strcmp(argv[i], "--send")) send = 1;
        else if (!strcmp(argv[i], "--help")) { execl("/bin/help", "help", "hwtest", (char*)NULL); return 1; }
        else if (argv[i][0] != '-' && !g_path[0]) snprintf(g_path, sizeof(g_path), "%s", argv[i]);
        else { fprintf(stderr, "usage: hwtest [-n] [--send] [REPORT]\n"); return 2; }
    }
    signal(SIGPIPE, SIG_IGN);
    g_tty = isatty(1);
    g_ask = ask && g_tty && isatty(0);
    g_sys[0] = '\n';
    slurp("/proc/sysinfo", g_sys + 1, sizeof(g_sys) - 1);
    if (send) {
        if (reread()) return 1;
        if (g_ask) offer(); else qr_show();
        return 0;
    }
    printf("\n%sBanana OS on this computer%s   (about a minute; the drives are only read)\n", g_tty ? "\033[1;33m" : "", g_tty ? "\033[0m" : "");
    if (*fact("machine")) printf("%s\n", fact("machine"));
    printf("%s, %s, %s\n\n", fact("cpu"), fact("boot"), fact("build"));
    processors();
    memory();
    clocks();
    drives();
    graphics();
    network();
    sound();
    input();
    int none = devices(0), bad = 0, look = 0;
    result(none ? WARN : OK, "devices", none ? "%d without a driver (devmgr problems lists them)" : "every one has a driver, or needs none", none);
    for (int i = 0; i < g_n; i++) { bad += g_res[i].st == BAD; look += g_res[i].st == WARN; }
    write_report();
    printf("\n%d failed, %d to look at.%s%s\n", bad, look, g_path[0] ? " The report: " : "", g_path);
    if (g_ask && g_path[0]) offer();
    return bad ? 1 : 0;
}
