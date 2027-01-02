/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps, pgrep, pkill, pidof - the processes, from the system's list
 * (banana_api_t's proc_list, API version 30): one program, its name says
 * which. ps takes the usual Unix and BSD forms: ps, ps -e / -A / ax,
 * -f, -l, -j, u / aux, -o FIELDS, -p PIDS, -u USERS, -C NAME, -t TTY, --ppid,
 * --sort, --no-headers.
 * TIME and %CPU: the main thread's. */
#include <banana.h>
#include <ctype.h>
#include <errno.h>
#include <regex.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pwd.h>
#include <sys/resource.h>
#include <utmpx.h>
#include "last.h"

static banana_procinfo_t* g_p;
static int g_n;

static int load(void) {
    if (!BANANA_HAS(__banana, proc_list)) {
        fprintf(stderr, "the system has no process list (Banana OS API 30 needed)\n");
        return -1;
    }
    g_p = calloc(1024, sizeof(*g_p));
    if (!g_p) return -1;
    g_n = __banana->proc_list(g_p, 1024);
    return g_n < 0 ? -1 : 0;
}

static const banana_procinfo_t* by_pid(int pid) {
    for (int i = 0; i < g_n; i++) if (g_p[i].pid == pid) return &g_p[i];
    return NULL;
}

static void tty_name(int t, char* out, size_t cap) {
    if (t >= 0 && (t & BANANA_TTY_CONSOLE)) {
        if ((t & 0xFF) == 64) snprintf(out, cap, "ttyS0");
        else snprintf(out, cap, "tty%d", t & 0xFF);
    }
    else if (t >= 0) snprintf(out, cap, "pts/%d", t);
    else snprintf(out, cap, t == -2 ? "console" : "?");
}

/* the command's name: its first word's last part */
static void comm_of(const banana_procinfo_t* p, char* out, size_t cap) {
    const char* c = p->cmdline[0] ? p->cmdline : p->name;
    if (c[0] == '-' && c[1]) c++;                    /* (a login shell) */
    size_t l = strcspn(c, " ");
    const char* s = c;
    for (size_t i = 0; i < l; i++) if (c[i] == '/') s = c + i + 1;
    size_t n = (size_t)(c + l - s);
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

static void etime(unsigned long long start, char* out, size_t cap) {
    unsigned long long s = ((unsigned long long)banana_ticks() - start) / 1000;
    unsigned d = (unsigned)(s / 86400), h = (unsigned)(s / 3600 % 24), m = (unsigned)(s / 60 % 60), x = (unsigned)(s % 60);
    if (d) snprintf(out, cap, "%u-%02u:%02u:%02u", d, h, m, x);
    else if (h) snprintf(out, cap, "%02u:%02u:%02u", h, m, x);
    else snprintf(out, cap, "%02u:%02u", m, x);
}

/* ── ps ──────────────────────────────────────────────────────────────── */

/* a column: its name, header, width (negative: left-aligned) */
typedef struct { const char* key; const char* head; int w; } col_t;
static const col_t COLS[] = {
    { "pid", "PID", 7 }, { "ppid", "PPID", 7 }, { "pgid", "PGID", 7 }, { "pgrp", "PGRP", 7 }, { "sid", "SID", 7 },
    { "sess", "SESS", 7 }, { "tpgid", "TPGID", 7 }, { "tty", "TTY", -8 }, { "tt", "TT", -8 }, { "stat", "STAT", -4 },
    { "state", "S", -1 }, { "s", "S", -1 }, { "comm", "COMMAND", -15 }, { "ucomm", "COMMAND", -15 },
    { "cmd", "CMD", 0 }, { "args", "COMMAND", 0 }, { "command", "COMMAND", 0 }, { "wchan", "WCHAN", -12 },
    { "rss", "RSS", 6 }, { "rsz", "RSZ", 6 }, { "vsz", "VSZ", 7 }, { "sz", "SZ", 6 }, { "etime", "ELAPSED", 11 },
    { "time", "TIME", 8 }, { "cputime", "TIME", 8 }, { "user", "USER", -8 }, { "euser", "EUSER", -8 },
    { "uid", "UID", 5 }, { "euid", "EUID", 5 }, { "ruid", "RUID", 5 }, { "ruser", "RUSER", -8 }, { "nlwp", "NLWP", 4 }, { "thcount", "THCNT", 5 }, { "pcpu", "%CPU", 4 }, { "%cpu", "%CPU", 4 },
    { "pmem", "%MEM", 4 }, { "%mem", "%MEM", 4 }, { "ni", "NI", 3 }, { "nice", "NI", 3 }, { "pri", "PRI", 3 },
    { "f", "F", 1 }, { "c", "C", 2 }, { "stime", "STIME", -5 }, { "start", "START", -5 }, { "lstart", "STARTED", -24 },
    { "pending", "PENDING", 16 }, { "uip", "UIP", 10 }, { "sched", "T", 1 },
};

static const col_t* col_find(const char* k) {
    for (size_t i = 0; i < sizeof(COLS) / sizeof(COLS[0]); i++) if (!strcmp(COLS[i].key, k)) return &COLS[i];
    return NULL;
}

static unsigned long long g_ram;

/* the owner (effective, or real with real=1) as /proc/PID/status says;
 * 0 (root) for the system's own tasks, which have none */
/* its nice value (0: unknown) */
static int proc_nice(int pid) {
    errno = 0;
    int n = getpriority(PRIO_PROCESS, (id_t)pid);
    return errno ? 0 : n;
}

static unsigned owner_uid(int pid, int real) {
    char path[32], line[128];
    snprintf(path, sizeof path, "/proc/%d/status", pid);
    FILE* f = fopen(path, "r");
    unsigned r = 0, e = 0;
    if (!f) return 0;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "Uid: %u %u", &r, &e) == 2) break;
    fclose(f);
    return real ? r : e;
}

static void user_name(unsigned uid, char* out, size_t cap) {
    struct passwd* pw = getpwuid((uid_t)uid);
    if (pw && pw->pw_name) snprintf(out, cap, "%s", pw->pw_name);
    else snprintf(out, cap, "%u", uid);
}

static void field(const col_t* c, const banana_procinfo_t* p, char* out, size_t cap) {
    const char* k = c->key;
    if (!strcmp(k, "pid")) snprintf(out, cap, "%d", p->pid);
    else if (!strcmp(k, "ppid")) snprintf(out, cap, "%d", p->ppid);
    else if (!strcmp(k, "pgid") || !strcmp(k, "pgrp")) snprintf(out, cap, "%d", p->pgid);
    else if (!strcmp(k, "sid") || !strcmp(k, "sess")) snprintf(out, cap, "%d", p->sid);
    else if (!strcmp(k, "tpgid")) snprintf(out, cap, "%d", p->tty >= 0 ? p->tpgid : -1);
    else if (!strcmp(k, "tty") || !strcmp(k, "tt")) tty_name(p->tty, out, cap);
    else if (!strcmp(k, "stat")) {
        /* the BSD letters: s a session leader, + in its terminal's foreground, l threads */
        snprintf(out, cap, "%c%s%s%s", p->state, p->sid == p->pid ? "s" : "", p->threads > 1 ? "l" : "",
                 p->tty >= 0 && p->tpgid == p->pgid ? "+" : "");
    }
    else if (!strcmp(k, "state") || !strcmp(k, "s")) snprintf(out, cap, "%c", p->state);
    else if (!strcmp(k, "comm") || !strcmp(k, "ucomm")) comm_of(p, out, cap);
    else if (!strcmp(k, "cmd") || !strcmp(k, "args") || !strcmp(k, "command"))
        snprintf(out, cap, "%s%s", p->cmdline[0] ? p->cmdline : p->name, p->state == 'Z' ? " <defunct>" : "");
    else if (!strcmp(k, "wchan")) snprintf(out, cap, "%s", p->state == 'S' && p->wchan[0] ? p->wchan : "-");
    else if (!strcmp(k, "rss") || !strcmp(k, "rsz") || !strcmp(k, "vsz")) snprintf(out, cap, "%llu", p->mem / 1024);
    else if (!strcmp(k, "sz")) snprintf(out, cap, "%llu", p->mem / 4096);
    else if (!strcmp(k, "etime")) etime(p->start_ms, out, cap);
    else if (!strcmp(k, "time") || !strcmp(k, "cputime")) {
        unsigned long long sec = p->cpu_ms / 1000;
        snprintf(out, cap, "%02llu:%02llu:%02llu", sec / 3600, sec / 60 % 60, sec % 60);
    }
    else if (!strcmp(k, "user") || !strcmp(k, "euser")) user_name(owner_uid(p->pid, 0), out, cap);
    else if (!strcmp(k, "ruser")) user_name(owner_uid(p->pid, 1), out, cap);
    else if (!strcmp(k, "uid") || !strcmp(k, "euid")) snprintf(out, cap, "%u", owner_uid(p->pid, 0));
    else if (!strcmp(k, "ruid")) snprintf(out, cap, "%u", owner_uid(p->pid, 1));
    else if (!strcmp(k, "nlwp") || !strcmp(k, "thcount")) snprintf(out, cap, "%u", p->threads);
    else if (!strcmp(k, "pcpu") || !strcmp(k, "%cpu")) snprintf(out, cap, "%u.0", p->cpu_pct);
    else if (!strcmp(k, "pmem") || !strcmp(k, "%mem")) snprintf(out, cap, "%.1f", g_ram ? 100.0 * (double)p->mem / (double)g_ram : 0.0);
    else if (!strcmp(k, "ni") || !strcmp(k, "nice")) snprintf(out, cap, "%d", proc_nice(p->pid));
    else if (!strcmp(k, "pri")) snprintf(out, cap, "%d", 80 + proc_nice(p->pid));
    else if (!strcmp(k, "f")) snprintf(out, cap, "0");
    else if (!strcmp(k, "c")) snprintf(out, cap, "0");
    else if (!strcmp(k, "stime") || !strcmp(k, "start") || !strcmp(k, "lstart")) {
        time_t t = time(NULL) - (time_t)(((unsigned long long)banana_ticks() - p->start_ms) / 1000);
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(out, cap, !strcmp(k, "lstart") ? "%a %b %e %H:%M:%S %Y" : "%H:%M", &tm);
    }
    else if (!strcmp(k, "pending")) snprintf(out, cap, "%016llx", p->sigpending);
    else if (!strcmp(k, "uip")) snprintf(out, cap, "%llx", p->uip);
    else if (!strcmp(k, "sched")) snprintf(out, cap, "%c", p->sched ? p->sched : '-');
    else snprintf(out, cap, "?");
}

/* --sort=KEY,-KEY...: -: from the largest */
static struct { char key[24]; int down; } g_sort[8];
static int g_nsort;
static int sort_by(const char* s) {
    while (*s) {
        size_t n = strcspn(s, ", ");
        int down = *s == '-';
        const char* k = s + (*s == '-' || *s == '+');
        size_t kn = n - (size_t)(k - s);
        if (g_nsort < 8 && kn && kn < sizeof g_sort[0].key) {
            memcpy(g_sort[g_nsort].key, k, kn); g_sort[g_nsort].key[kn] = 0;
            if (!col_find(g_sort[g_nsort].key)) { fprintf(stderr, "ps: unknown sort key: %s\n", g_sort[g_nsort].key); return -1; }
            g_sort[g_nsort++].down = down;
        }
        s += n;
        s += strspn(s, ", ");
    }
    return 0;
}
static int order(const void* pa, const void* pb) {
    const banana_procinfo_t* a = &g_p[*(const int*)pa], *b = &g_p[*(const int*)pb];
    for (int i = 0; i < g_nsort; i++) {
        const char* k = g_sort[i].key;
        long long d;
        if (!strcmp(k, "time") || !strcmp(k, "cputime")) d = (long long)(a->cpu_ms - b->cpu_ms);
        else if (!strcmp(k, "stime") || !strcmp(k, "start") || !strcmp(k, "lstart")) d = (long long)(a->start_ms - b->start_ms);
        else if (!strcmp(k, "etime")) d = (long long)(b->start_ms - a->start_ms);
        else if (!strcmp(k, "pmem") || !strcmp(k, "%mem")) d = (long long)(a->mem - b->mem);
        else {
            char x[200], y[200], *ex, *ey;
            col_t c = { .key = k };
            field(&c, a, x, sizeof x);
            field(&c, b, y, sizeof y);
            double nx = strtod(x, &ex), ny = strtod(y, &ey);
            d = x[0] && y[0] && !*ex && !*ey ? (nx > ny) - (nx < ny) : strcmp(x, y);
        }
        if (d) return (d > 0) == !g_sort[i].down ? 1 : -1;
    }
    return *(const int*)pa - *(const int*)pb;
}

static const char* g_cmd = "ps";                 /* (for its messages) */

/* -u, -U: names or numbers */
static int users_of(const char* s, unsigned* u, int n, int cap) {
    while (*s) {
        char one[64];
        size_t k = strcspn(s, ", ");
        snprintf(one, sizeof one, "%.*s", (int)k, s);
        struct passwd* pw = getpwnam(one);
        char* e;
        unsigned long v = strtoul(one, &e, 10);
        if (!pw && (*e || !one[0])) { fprintf(stderr, "%s: no such user: %s\n", g_cmd, one); return -1; }
        if (n < cap) u[n++] = pw ? (unsigned)pw->pw_uid : (unsigned)v;
        s += k;
        s += strspn(s, ", ");
    }
    return n;
}

/* a list of process numbers */
static int nums_of(const char* s, int* to, int n, int cap) {
    while (*s && n < cap) {
        to[n++] = atoi(s);
        s += strcspn(s, ", ");
        s += strspn(s, ", ");
    }
    return n;
}
static int among(int v, const int* of, int n) {
    for (int k = 0; k < n; k++) if (of[k] == v) return 1;
    return 0;
}

/* -t: pts/0, ttyS0, tty1, with /dev/ or not; a number alone: pts/N; "-": those without one */
static int on_tty(const banana_procinfo_t* p, const char* list) {
    char name[24];
    tty_name(p->tty, name, sizeof name);
    for (const char* s = list; *s; ) {
        char one[32];
        size_t k = strcspn(s, ", ");
        snprintf(one, sizeof one, "%.*s", (int)k, s);
        const char* o = !strncmp(one, "/dev/", 5) ? one + 5 : one;
        if (!strcmp(o, "-") || !strcmp(o, "?") ? p->tty < 0 : !strcmp(o, name) || (isdigit((unsigned char)*o) && !strncmp(name, "pts/", 4) && !strcmp(name + 4, o))) return 1;
        s += k;
        s += strspn(s, ", ");
    }
    return 0;
}

static int ps_main(int argc, char** argv) {
    int all = 0, notty_too = 0, headers = 1;
    const char* fmt = NULL;
    char fmtbuf[512] = "";
    int pids[64], npid = 0;
    const char* ttys = NULL;
    const char* names[16];
    int nname = 0;
    unsigned eu[16], ru[16];
    int neu = 0, nru = 0, parents[16], npar = 0;
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        /* the long names: --sort=KEY or --sort KEY */
        static const char* const LONG[] = { "--sort", "--pid", "--ppid", "--user", "--User", "--format", "--tty" };
        int l = -1;
        for (int k = 0; k < (int)(sizeof LONG / sizeof *LONG); k++) {
            size_t n = strlen(LONG[k]);
            if (!strncmp(a, LONG[k], n) && (!a[n] || a[n] == '=')) l = k;
        }
        char as[600] = "";
        if (l >= 0) {
            const char* v = strchr(a, '=') ? strchr(a, '=') + 1 : i + 1 < argc ? argv[++i] : NULL;
            if (!v) { fprintf(stderr, "ps: %s needs a value\n", a); return 1; }
            if (l == 0) { if (sort_by(v) < 0) return 1; continue; }
            if (l == 2) { for (const char* s = v; *s && npar < 16; ) { parents[npar++] = atoi(s); s += strcspn(s, ", "); s += strspn(s, ", "); } continue; }
            snprintf(as, sizeof as, "-%c%s", "?p?uUot"[l], v);        /* (as its short one) */
            a = strdup(as);                                          /* (-t keeps a piece of it) */
            if (!a) return 1;
        }
        if (!strcmp(a, "--forest") || !strcmp(a, "--cumulative") || !strcmp(a, "--headers")) continue;
        if (!strcmp(a, "--no-headers") || !strcmp(a, "--no-heading")) { headers = 0; continue; }
        if (!strcmp(a, "--help")) {
            printf("usage: ps [-e|-A] [-f] [-l] [-j] [-o FIELDS] [-p PIDS] [-u USERS] [-C NAME] [-t TTY]\n"
                   "          [--ppid PIDS] [--sort [-]FIELD,...] [--no-headers]\n"
                   "       ps [a][x][u]   (BSD: aux, ax, u)\n");
            return 0;
        }
        if (a[0] == '-' && a[1] && a[1] != '-') {
            for (const char* c = a + 1; *c; c++) {
                const char* val = NULL;
                if (strchr("opCtUu", *c)) {
                    val = c[1] ? c + 1 : (i + 1 < argc ? argv[++i] : NULL);
                    if (!val) { fprintf(stderr, "ps: -%c needs a value\n", *c); return 1; }
                }
                switch (*c) {
                case 'e': case 'A': all = 1; notty_too = 1; break;   /* every process */
                case 'a': all = 1; break;
                case 'x': notty_too = 1; break;
                case 'f': fmt = "uid,pid,ppid,c,stime,tty,time,cmd"; break;
                case 'l': fmt = "f,s,uid,pid,ppid,c,pri,ni,sz,wchan,tty,time,comm"; break;
                case 'j': fmt = "pid,pgid,sid,tty,time,comm"; break;
                case 'w': break;
                case 'H': break;
                case 'o':
                    if (strlen(fmtbuf) + strlen(val) + 2 < sizeof(fmtbuf)) {
                        if (fmtbuf[0]) strcat(fmtbuf, ",");
                        strcat(fmtbuf, val);
                    }
                    fmt = fmtbuf;
                    break;
                case 'p':
                    for (char* s = (char*)val; *s && npid < 64; ) { pids[npid++] = atoi(s); s += strcspn(s, ", "); s += strspn(s, ", "); }
                    break;
                case 'C': if (nname < 16) names[nname++] = val; break;
                case 't': ttys = val; break;
                case 'u': if ((neu = users_of(val, eu, neu, 16)) < 0) return 1; break;
                case 'U': if ((nru = users_of(val, ru, nru, 16)) < 0) return 1; break;
                default: fprintf(stderr, "ps: unknown option -%c\n", *c); return 1;
                }
                if (val) break;
            }
            continue;
        }
        /* BSD style: aux, ax, u */
        for (const char* c = a; *c; c++) {
            if (*c == 'a') all = 1;
            else if (*c == 'x') notty_too = 1;
            else if (*c == 'u') fmt = "user,pid,pcpu,pmem,vsz,rss,tty,stat,start,time,command";
            else if (*c == 'j') fmt = "ppid,pid,pgid,sid,tty,tpgid,stat,uid,time,command";
            else if (*c == 'l') fmt = "f,uid,pid,ppid,pri,ni,vsz,rss,wchan,stat,tty,time,command";
            else if (*c == 'w' || *c == 'f' || *c == 'e') {}
            else { fprintf(stderr, "ps: unknown option %c\n", *c); return 1; }
        }
    }
    if (load()) return 1;
    g_ram = (unsigned long long)sysconf(_SC_PHYS_PAGES) * 4096ull;
    if (!fmt) fmt = "pid,tty,time,cmd";
    /* the columns */
    const col_t* cols[32];
    char heads[32][32];
    int nc = 0;
    char buf[512];
    snprintf(buf, sizeof buf, "%s", fmt);
    for (char* t = strtok(buf, ", "); t && nc < 32; t = strtok(NULL, ", ")) {
        char* eq = strchr(t, '=');
        if (eq) *eq = 0;
        const col_t* c = col_find(t);
        if (!c) { fprintf(stderr, "ps: unknown field: %s\n", t); return 1; }
        snprintf(heads[nc], sizeof heads[nc], "%s", eq ? eq + 1 : c->head);
        cols[nc++] = c;
    }
    /* which: mine (my terminal), or what was asked */
    const banana_procinfo_t* me = by_pid(getpid());
    int my_tty = me ? me->tty : -1;
    int show[1024], ns = 0;
    for (int i = 0; i < g_n; i++) {
        const banana_procinfo_t* p = &g_p[i];
        int ok;
        if (npid || nname || neu || nru || npar || ttys) {
            ok = 0;
            for (int k = 0; k < npar; k++) if (p->ppid == parents[k]) ok = 1;
            for (int k = 0; k < neu; k++) if (owner_uid(p->pid, 0) == eu[k]) ok = 1;
            for (int k = 0; k < nru; k++) if (owner_uid(p->pid, 1) == ru[k]) ok = 1;
            for (int k = 0; k < npid; k++) if (p->pid == pids[k]) ok = 1;
            char cm[64];
            comm_of(p, cm, sizeof cm);
            for (int k = 0; k < nname; k++) if (!strcmp(cm, names[k])) ok = 1;
            if (ttys && on_tty(p, ttys)) ok = 1;
        } else if (all && notty_too) ok = 1;
        else if (all) ok = p->tty != -1 || fmt == NULL;
        else if (notty_too) ok = 1;
        else ok = p->tty == my_tty && (my_tty != -1 || p->sid == (me ? me->sid : -1));
        if (ok) show[ns++] = i;
    }
    /* -e / -A: everything (as all && x) */
    if (g_nsort) qsort(show, (size_t)ns, sizeof *show, order);
    /* widths: the header's at least */
    int w[32];
    for (int c = 0; c < nc; c++) {
        int ww = cols[c]->w < 0 ? -cols[c]->w : cols[c]->w;
        int hl = (int)strlen(heads[c]);
        w[c] = ww > hl ? ww : hl;
    }
    int named = 0;                                /* (-o comm= and nothing else: no line for the names) */
    for (int c = 0; c < nc; c++) named |= heads[c][0] != 0;
    for (int r = -1; r < ns; r++) {
        if (r < 0 && (!headers || !named)) continue;
        char line[1024];
        size_t n = 0;
        for (int c = 0; c < nc; c++) {
            char v[200];
            if (r < 0) snprintf(v, sizeof v, "%s", heads[c]);
            else field(cols[c], &g_p[show[r]], v, sizeof v);
            int last = c == nc - 1;
            if (cols[c]->w == 0 || (last && cols[c]->w < 0)) n += (size_t)snprintf(line + n, sizeof line - n, "%s%s", v, last ? "" : " ");
            else if (cols[c]->w < 0) n += (size_t)snprintf(line + n, sizeof line - n, "%-*s ", w[c], v);
            else n += (size_t)snprintf(line + n, sizeof line - n, "%*s%s", w[c], v, last ? "" : " ");
            if (n >= sizeof line) n = sizeof line - 1;
        }
        while (n && line[n - 1] == ' ') line[--n] = 0;
        puts(line);
    }
    return ns ? 0 : 1;                            /* (ps -p PID: is it there?) */
}

/* ── pgrep, pkill, pidof ─────────────────────────────────────────────── */

static int sig_of(const char* s) {
    static const char* const N[] = { "", "HUP", "INT", "QUIT", "ILL", "TRAP", "ABRT", "BUS", "FPE", "KILL", "USR1", "SEGV",
        "USR2", "PIPE", "ALRM", "TERM", "STKFLT", "CHLD", "CONT", "STOP", "TSTP", "TTIN", "TTOU", "URG", "XCPU", "XFSZ",
        "VTALRM", "PROF", "WINCH", "IO", "PWR", "SYS" };
    if (isdigit((unsigned char)*s)) return atoi(s);
    if (!strncmp(s, "SIG", 3)) s += 3;
    for (int i = 1; i < 32; i++) if (!strcmp(s, N[i])) return i;
    return -1;
}

static int pgrep_main(int argc, char** argv, int kill_them) {
    int full = 0, exact = 0, list = 0, listfull = 0, newest = 0, oldest = 0, count = 0, inverse = 0, sig = SIGTERM;
    const char* delim = "\n";
    const char* pat = NULL, *ttys = NULL;
    int parents[16], npar = 0, groups[16], ngr = 0, sessions[16], nses = 0, neu = 0, nru = 0, nocase = 0;
    unsigned eu[16], ru[16];
    g_cmd = kill_them ? "pkill" : "pgrep";
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        static const struct { const char* name; char c, val; } LONG[] = {
            { "--full", 'f', 0 }, { "--exact", 'x', 0 }, { "--list-name", 'l', 0 }, { "--list-full", 'a', 0 }, { "--newest", 'n', 0 },
            { "--oldest", 'o', 0 }, { "--count", 'c', 0 }, { "--inverse", 'v', 0 }, { "--ignore-case", 'i', 0 }, { "--delimiter", 'd', 1 },
            { "--parent", 'P', 1 }, { "--euid", 'u', 1 }, { "--uid", 'U', 1 }, { "--pgroup", 'g', 1 }, { "--session", 's', 1 },
            { "--terminal", 't', 1 }, { "--signal", 'S', 1 } };
        char as[300];
        for (int k = 0; k < (int)(sizeof LONG / sizeof *LONG); k++) {
            size_t n = strlen(LONG[k].name);
            if (strncmp(a, LONG[k].name, n) || (a[n] && a[n] != '=')) continue;
            const char* v = !LONG[k].val ? "" : a[n] ? a + n + 1 : i + 1 < argc ? argv[++i] : "";
            if (LONG[k].val && !*v) { fprintf(stderr, "%s: %s needs a value\n", g_cmd, LONG[k].name); return 2; }
            if (LONG[k].c == 'S') {
                if ((sig = sig_of(v)) < 0) { fprintf(stderr, "%s: unknown signal %s\n", g_cmd, v); return 2; }
                a = NULL;
                break;
            }
            if (LONG[k].c == 's') { nses = nums_of(v, sessions, nses, 16); a = NULL; break; }      /* (pkill's -s is a signal) */
            snprintf(as, sizeof as, "-%c%s", LONG[k].c, v);
            if (!(a = strdup(as))) return 3;
            break;
        }
        if (!a) continue;
        if (!strcmp(a, "--")) { if (i + 1 < argc) pat = argv[++i]; continue; }
        if (a[0] == '-' && a[1]) {
            if (kill_them && (isdigit((unsigned char)a[1]) || (isupper((unsigned char)a[1]) && a[1] != 'P' && a[1] != 'U') ||
                              ((a[1] == 'P' || a[1] == 'U') && isupper((unsigned char)a[2])))) {       /* (-PIPE, -USR1; -P 12, -Uroot) */
                sig = sig_of(a + 1);
                if (sig < 0) { fprintf(stderr, "pkill: unknown signal %s\n", a + 1); return 2; }
                continue;
            }
            for (const char* c = a + 1; *c; c++) {
                const char* val = NULL;
                if (strchr("PuUgtds", *c)) {
                    val = c[1] ? c + 1 : (i + 1 < argc ? argv[++i] : NULL);
                    if (!val) { fprintf(stderr, "%s: -%c needs a value\n", g_cmd, *c); return 2; }
                }
                switch (*c) {
                case 'f': full = 1; break;
                case 'x': exact = 1; break;
                case 'l': list = 1; break;
                case 'a': listfull = 1; break;
                case 'n': newest = 1; break;
                case 'o': oldest = 1; break;
                case 'c': count = 1; break;
                case 'v': inverse = 1; break;
                case 'i': nocase = 1; break;
                case 'd': delim = val; break;
                case 'P': npar = nums_of(val, parents, npar, 16); break;
                case 'g': ngr = nums_of(val, groups, ngr, 16); break;
                case 't': ttys = val; break;
                case 'u': if ((neu = users_of(val, eu, neu, 16)) < 0) return 2; break;
                case 'U': if ((nru = users_of(val, ru, nru, 16)) < 0) return 2; break;
                case 's':
                    if (!kill_them) nses = nums_of(val, sessions, nses, 16);
                    else if ((sig = sig_of(val)) < 0) { fprintf(stderr, "pkill: unknown signal %s\n", val); return 2; }
                    break;
                default: fprintf(stderr, "%s: unknown option -%c\n", g_cmd, *c); return 2;
                }
                if (val) break;
            }
            continue;
        }
        pat = a;
    }
    if (!pat && !npar && !ngr && !nses && !neu && !nru && !ttys) {
        fprintf(stderr, "usage: %s [-flaxnocvi] [-u USERS] [-P PARENTS] [-g GROUPS] [-t TERMINALS] [PATTERN]\n", kill_them ? "pkill [-SIGNAL]" : "pgrep");
        return 2;
    }
    if (load()) return 3;
    regex_t re;
    if (pat && regcomp(&re, pat, REG_EXTENDED | (exact ? 0 : REG_NOSUB) | (nocase ? REG_ICASE : 0))) { fprintf(stderr, "bad pattern: %s\n", pat); return 2; }
    int me = getpid(), found = 0, first = 1;
    const banana_procinfo_t* pick = NULL;
    for (int i = 0; i < g_n; i++) {
        const banana_procinfo_t* p = &g_p[i];
        if (p->pid == me || p->state == 'Z') continue;
        char cm[64];
        comm_of(p, cm, sizeof cm);
        const char* subject = full ? p->cmdline : cm;
        int m = 1;
        if (pat) {
            m = exact ? (full ? !strcmp(p->cmdline, pat) : !strcmp(cm, pat)) : regexec(&re, subject, 0, NULL, 0) == 0;
            if (exact && !full && !m) {
                regmatch_t g;
                m = regexec(&re, subject, 1, &g, 0) == 0 && g.rm_so == 0 && subject[g.rm_eo] == 0;
            }
        }
        if ((npar && !among(p->ppid, parents, npar)) || (ngr && !among(p->pgid, groups, ngr)) || (nses && !among(p->sid, sessions, nses))) m = 0;
        if (ttys && !on_tty(p, ttys)) m = 0;
        int mine = !neu, really = !nru;
        for (int k = 0; k < neu && !mine; k++) mine = owner_uid(p->pid, 0) == eu[k];
        for (int k = 0; k < nru && !really; k++) really = owner_uid(p->pid, 1) == ru[k];
        if (!mine || !really) m = 0;
        if (inverse) m = !m;
        if (!m) continue;
        if (newest || oldest) {
            if (!pick || (newest ? p->start_ms >= pick->start_ms : p->start_ms < pick->start_ms)) pick = p;
            continue;
        }
        found++;
        if (kill_them) { if (kill(p->pid, sig) && errno != ESRCH) fprintf(stderr, "pkill: killing %d: %s\n", p->pid, strerror(errno)); continue; }
        if (count) continue;
        printf("%s%d", first ? "" : delim, p->pid);
        if (listfull) printf(" %s", p->cmdline);
        else if (list) printf(" %s", cm);
        first = 0;
    }
    if (pick) {
        found = 1;
        if (kill_them) kill(pick->pid, sig);
        else if (!count) { printf("%d", pick->pid); if (listfull) printf(" %s", pick->cmdline); else if (list) { char cm[64]; comm_of(pick, cm, sizeof cm); printf(" %s", cm); } first = 0; }
    }
    if (count) printf("%d\n", found);
    else if (!first) printf("\n");
    return found ? 0 : 1;
}

static int pidof_main(int argc, char** argv) {
    int single = 0, first = 1, any = 0;
    if (load()) return 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-s")) { single = 1; continue; }
        for (int k = g_n - 1; k >= 0; k--) {
            char cm[64];
            comm_of(&g_p[k], cm, sizeof cm);
            const char* base = strrchr(argv[i], '/');
            if (strcmp(cm, base ? base + 1 : argv[i]) || g_p[k].state == 'Z') continue;
            printf("%s%d", first ? "" : " ", g_p[k].pid);
            first = 0;
            any = 1;
            if (single) break;
        }
    }
    if (any) printf("\n");
    return any ? 0 : 1;
}

/* ── free and uptime: from /proc (they were the kernel's commands) ── */

static int slurp(const char* path, char* buf, int cap) {
    FILE* f = fopen(path, "r");
    if (!f) return -1;
    int n = (int)fread(buf, 1, (size_t)cap - 1, f);
    fclose(f);
    if (n < 0) n = 0;
    buf[n] = 0;
    return n;
}

/* a "Key:   123 kB" line of /proc/meminfo, in kB (0 if it is not there) */
static unsigned long long mi(const char* text, const char* key) {
    size_t kl = strlen(key);
    for (const char* l = text; l && *l; ) {
        if (!strncmp(l, key, kl) && l[kl] == ':') return strtoull(l + kl + 1, NULL, 10);
        l = strchr(l, '\n');
        if (l) l++;
    }
    return 0;
}

/* 1.2G, 340M, 12K, 512B - like `df -h` */
static void human(unsigned long long b, char* out, size_t cap) {
    static const char unit[] = "BKMGTP";
    int i = 0;
    unsigned long long rem = 0;
    while (b >= 1024 && i < 5) { rem = b & 1023u; b >>= 10; i++; }
    if (i == 0) snprintf(out, cap, "%lluB", b);
    else if (b < 10) snprintf(out, cap, "%llu.%llu%c", b, rem * 10u / 1024u, unit[i]);
    else snprintf(out, cap, "%llu%c", b, unit[i]);
}

/* kB in the unit asked for: shift 10 (KiB), 20 (MiB), 30 (GiB), 0 (bytes), -1 (human) */
static void amount(unsigned long long kb, int shift, char* out, size_t cap) {
    unsigned long long bytes = kb << 10;
    if (shift < 0) human(bytes, out, cap);
    else snprintf(out, cap, "%llu", bytes >> shift);
}

static int free_main(int argc, char** argv) {
    int shift = -1;                                    /* -h: the default */
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-b")) shift = 0;
        else if (!strcmp(argv[i], "-k")) shift = 10;
        else if (!strcmp(argv[i], "-m")) shift = 20;
        else if (!strcmp(argv[i], "-g")) shift = 30;
        else if (!strcmp(argv[i], "-h")) shift = -1;
        else if (!strcmp(argv[i], "--help")) {
            printf("Usage: free [-h|-b|-k|-m|-g]   RAM in use and free (-h: 1.2G style, the default)\n");
            return 0;
        } else {
            fprintf(stderr, "free: unknown option %s (free --help)\n", argv[i]);
            return 1;
        }
    }
    static char m[4096];
    if (slurp("/proc/meminfo", m, sizeof m) <= 0) { fprintf(stderr, "free: cannot read /proc/meminfo\n"); return 1; }
    unsigned long long total = mi(m, "MemTotal"), fr = mi(m, "MemFree"), av = mi(m, "MemAvailable");
    unsigned long long used = mi(m, "Committed_AS"), files = mi(m, "Files");
    char t[24], u[24], f[24], fi[24], a[24];
    amount(total, shift, t, sizeof t);
    amount(used, shift, u, sizeof u);
    amount(fr, shift, f, sizeof f);
    amount(files, shift, fi, sizeof fi);
    amount(av, shift, a, sizeof a);
    printf("               total        used        free       files   available\n");
    printf("Mem:    %12s%12s%12s%12s%12s\n", t, u, f, fi, a);
    /* the swap: app memory compressed in RAM (kernel/zswap.c) */
    int on = (int)mi(m, "ZswapOn");
    unsigned long long dtot = mi(m, "SwapDiskTotal");
    amount(mi(m, "Zswapped"), shift, t, sizeof t);
    amount(mi(m, "Zswap"), shift, u, sizeof u);
    if (dtot) {
        char d[24], dt[24];
        amount(mi(m, "SwapDisk"), shift, d, sizeof d);
        amount(dtot, shift, dt, sizeof dt);
        printf("Swap:   %12s compressed in %s of RAM, %s on the disk (of %s)%s\n", t, u, d, dt, on ? "" : " (off)");
    } else {
        printf("Swap:   %12s compressed in %s of RAM%s\n", t, u, on ? "" : " (off)");
    }
    /* what the numbers mean, when the machine has RAM Banana OS leaves alone */
    char inst[24], tot[24], big[24];
    human(mi(m, "Installed") << 10, inst, sizeof inst);
    human(total << 10, tot, sizeof tot);
    human(mi(m, "LargestFree") << 10, big, sizeof big);
    printf("Installed: %s - Banana OS runs in %s of it (largest free block %s)\n", inst, tot, big);
    return 0;
}

/* "10:12:03 up 2 days,  3:04,  2 users,  load average: 0.10, 0.05, 0.01" */
static int up_line(void) {
    char up[128], la[128], b[3][16] = { "0.00", "0.00", "0.00" };
    if (slurp("/proc/uptime", up, sizeof up) <= 0 || slurp("/proc/loadavg", la, sizeof la) <= 0) {
        fprintf(stderr, "uptime: cannot read /proc\n");
        return 1;
    }
    unsigned long m = strtoul(up, NULL, 10) / 60, days = m / 1440;
    time_t now = time(NULL);
    struct tm tm;
    int n = logged_in();
    localtime_r(&now, &tm);
    sscanf(la, "%15s %15s %15s", b[0], b[1], b[2]);
    printf(" %02d:%02d:%02d up ", tm.tm_hour, tm.tm_min, tm.tm_sec);
    if (days) printf("%lu day%s, ", days, days > 1 ? "s" : "");
    if (m % 1440 >= 60) printf("%2lu:%02lu,  ", m % 1440 / 60, m % 60);
    else printf("%lu min,  ", m % 60);
    printf("%d user%s,  load average: %s, %s, %s\n", n, n == 1 ? "" : "s", b[0], b[1], b[2]);
    return 0;
}

static int uptime_main(int argc, char** argv) {
    if (argc > 1) {
        char up[128];
        const char* a = argv[1];
        if (!strcmp(a, "-p") || !strcmp(a, "--pretty") || !strcmp(a, "-s") || !strcmp(a, "--since")) {
            if (slurp("/proc/uptime", up, sizeof up) <= 0) { fprintf(stderr, "uptime: cannot read /proc\n"); return 1; }
            unsigned long s = strtoul(up, NULL, 10);
            if (a[1] == 's' || !strcmp(a, "--since")) {
                time_t t = time(NULL) - (time_t)s;
                struct tm tm;
                char b[40];
                localtime_r(&t, &tm);
                strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &tm);
                puts(b);
                return 0;
            }
            const struct { unsigned long n; const char* of; } P[] = { { s / 604800, "week" }, { s / 86400 % 7, "day" }, { s / 3600 % 24, "hour" }, { s / 60 % 60, "minute" } };
            int any = 0;
            printf("up");
            for (int i = 0; i < 4; i++)
                if (P[i].n || (i == 3 && !any)) printf("%s %lu %s%s", any++ ? "," : "", P[i].n, P[i].of, P[i].n == 1 ? "" : "s");
            puts("");
            return 0;
        }
        printf("Usage: uptime [-p | -s]   how long it has been running, who is logged in, the load average\n"
               "  -p  in words   -s  since when\n");
        return !strcmp(a, "-h") || !strcmp(a, "--help") ? 0 : 1;
    }
    return up_line();
}

/* since when: 10:12, or Fri10 within a week, or 01Jan27 */
static void since(time_t t, char* out, size_t cap) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, cap, now - t < 43200 ? "%H:%M" : now - t < 6 * 86400 ? "%a%H" : "%d%b%y", &tm);
}

static int w_main(int argc, char** argv) {
    int head = 1;
    const char* only = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--no-header")) head = 0;
        else if (argv[i][0] == '-' && argv[i][1] != 's' && argv[i][1] != 'f' && argv[i][1] != 'u') {
            printf("Usage: w [-h] [USER]   who is logged in and what they run (-h: without the first lines)\n");
            return strcmp(argv[i], "--help") ? 1 : 0;
        } else if (argv[i][0] != '-') only = argv[i];
    }
    if (head) {
        if (up_line()) return 1;
        printf("%-8s %-8s %-16s %-7s %s\n", "USER", "TTY", "FROM", "LOGIN@", "WHAT");
    }
    if (load()) return 1;
    struct utmpx* u;
    setutxent();
    while ((u = getutxent()) != NULL) {
        char user[40], line[40], host[40], at[16], tt[40];
        if (u->ut_type != USER_PROCESS) continue;
        snprintf(user, sizeof user, "%.*s", (int)sizeof u->ut_user, u->ut_user);
        snprintf(line, sizeof line, "%.*s", (int)sizeof u->ut_line, u->ut_line);
        snprintf(host, sizeof host, "%.39s", u->ut_host);
        if (only && strcmp(only, user)) continue;
        since((time_t)u->ut_tv.tv_sec, at, sizeof at);
        /* what its terminal has in front: the newest of the group that reads the keys */
        const banana_procinfo_t* what = NULL;
        for (int i = 0; i < g_n; i++) {
            const banana_procinfo_t* p = &g_p[i];
            if (p->tty < 0 || p->tpgid != p->pgid) continue;
            tty_name(p->tty, tt, sizeof tt);
            if (!strcmp(tt, line) && (!what || p->start_ms > what->start_ms || (p->start_ms == what->start_ms && p->pid > what->pid))) what = p;
        }
        printf("%-8.32s %-8.32s %-16.39s %-7s %.120s\n", user, line, host[0] ? host : "-", at, !strcmp(line, ":0") ? "desktop" : what ? what->cmdline[0] ? what->cmdline : what->name : "-");
    }
    endutxent();
    return 0;
}

int main(int argc, char** argv) {
    const char* me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    if (!strcmp(me, "pgrep")) return pgrep_main(argc, argv, 0);
    if (!strcmp(me, "pkill")) return pgrep_main(argc, argv, 1);
    if (!strcmp(me, "pidof")) return pidof_main(argc, argv);
    if (!strcmp(me, "free")) return free_main(argc, argv);
    if (!strcmp(me, "uptime")) return uptime_main(argc, argv);
    if (!strcmp(me, "w")) return w_main(argc, argv);
    if (!strcmp(me, "last")) return last_main(argc, argv);
    return ps_main(argc, argv);
}
