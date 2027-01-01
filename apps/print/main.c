/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lp, lpstat, cancel (POSIX and what came with them) and printers */
#include "print.h"
#include <errno.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const char* g_me;

static int fail(const char* what) { fprintf(stderr, "%s: %s\n", g_me, what); return 1; }

/* ── lp ── */

static int lp_usage(void) {
    fprintf(stderr, "usage: lp [-c] [-d printer] [-n copies] [-o option]... [-P pages] [-t title] [-msw] [file...]\n"
                    "options: landscape, duplex, mono, color, draft, high, a4, letter, media=..., sides=..., raw\n");
    return 1;
}

/* after the job: until the printer has done it, without the terminal waiting */
static void tell_later(const printer_t* p, const int* ids, int n, int mail, int terminal) {
    char err[256], text[256];
    if (fork() != 0) return;
    setsid();
    int bad = 0, state = 9;
    for (int i = 0; i < n; i++) {
        for (int lost = 0; (state = job_state(p, ids[i], err, sizeof(err))) < 7; sleep(state < 0 ? 15 : 3)) if (state < 0 && ++lost > 20) break;
        if (state != 9) { bad = state; break; }
    }
    snprintf(text, sizeof(text), "%s-%d: %s", p->name, ids[0], !bad ? "printed" : bad == 7 ? "cancelled" : bad == 8 ? "the printer gave it up" : "the printer does not answer any more");
    FILE* t = terminal ? fopen("/dev/tty", "w") : NULL;
    if (t) { fprintf(t, "\r\nlp: %s\r\n", text); fclose(t); } else if (terminal) mail = 1;      /* (logged out: by mail, as POSIX has it) */
    struct passwd* pw = mail ? getpwuid(getuid()) : NULL;
    if (pw) {
        int fd[2];
        if (pipe(fd) == 0) {
            if (fork() == 0) {
                dup2(fd[0], 0);
                close(fd[0]);
                close(fd[1]);
                execlp("mail", "mail", "-s", text, pw->pw_name, (char*)NULL);
                _exit(1);
            }
            close(fd[0]);
            dprintf(fd[1], "%s\n", text);
            close(fd[1]);
        }
    }
    _exit(0);
}

static int lp_main(int argc, char** argv) {
    options_t o;
    printer_t p;
    caps_t caps;
    const char *want = NULL, *title = NULL;
    char err[320];
    int c, silent = 0, mail = 0, terminal = 0;
    memset(&o, 0, sizeof(o));
    o.copies = 1;
    while ((c = getopt(argc, argv, "cd:mn:o:P:st:w")) != -1) {
        if (c == 'd') want = optarg;
        else if (c == 'n') { char b[40]; snprintf(b, sizeof(b), "copies=%.30s", optarg); if (option_set(&o, b, err, sizeof(err))) return fail("-n: 1 to 9999 copies"); }
        else if (c == 'P') { char b[60]; snprintf(b, sizeof(b), "pages=%.50s", optarg); if (option_set(&o, b, err, sizeof(err))) return fail(err); }
        else if (c == 'o') {                             /* (several in one: -o "duplex mono") */
            char b[400], *save = NULL;
            snprintf(b, sizeof(b), "%s", optarg);
            for (char* t = strtok_r(b, " ,", &save); t; t = strtok_r(NULL, " ,", &save)) if (option_set(&o, t, err, sizeof(err))) return fail(err);
        } else if (c == 't') title = optarg;
        else if (c == 's') silent = 1;
        else if (c == 'm') mail = 1;
        else if (c == 'w') terminal = 1;
        else if (c != 'c') return lp_usage();            /* -c: the files are always read before lp ends */
    }
    if (title) snprintf(o.title, sizeof(o.title), "%.199s", title);
    if (printer_choose(want, &p, err, sizeof(err)) != 0) return fail(err);
    if (printer_ask(p.uri, &caps, err, sizeof(err)) != 0) { fprintf(stderr, "lp: %s: %s\n", p.name, err); return 1; }
    if (caps.refuses) { fprintf(stderr, "lp: %s does not take jobs now\n", p.name); return 1; }
    if (o.sides > 1 && !caps.long_edge && !caps.short_edge) { fprintf(stderr, "lp: %s prints on one side only\n", p.name); return 1; }
    if (o.color == 1 && !caps.color) { fprintf(stderr, "lp: %s has no colors\n", p.name); return 1; }
    int n = argc - optind, rc = 0, k = 0, stdin_read = 0;
    if (!n) n = 1;
    static document_t* d;
    static int* ids;
    d = (document_t*)calloc((size_t)n, sizeof(document_t));
    ids = (int*)calloc((size_t)n, sizeof(int));
    if (!d || !ids) return fail("no memory");
    for (int i = 0; i < n; i++) {
        const char *path = optind < argc ? argv[optind + i] : "-", *base = strrchr(path, '/');
        struct stat st;
        FILE* f = NULL;
        if (!strcmp(path, "-")) { if (!stdin_read) { stdin_read = 1; f = stdin; } else { fail("standard input was printed already"); rc = 1; continue; } }
        else if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) { fprintf(stderr, "lp: %s is a folder\n", path); rc = 1; continue; }
        else if (!(f = fopen(path, "rb"))) { fprintf(stderr, "lp: %s: %s\n", path, strerror(errno)); rc = 1; continue; }
        if (document_open(f, f == stdin ? "(stdin)" : base ? base + 1 : path, &caps, &o, &d[k], err, sizeof(err)) != 0) { fail(err); rc = 1; continue; }
        k++;
    }
    if (!k) return 1;
    int jobs = job_send(&p, &caps, &o, d, k, ids, err, sizeof(err));
    if (jobs < 0) { fprintf(stderr, "lp: %s: %s\n", p.name, err); return 1; }
    for (int i = 0; i < jobs && !silent; i++) printf("request id is %s-%d (%d file%s)\n", p.name, ids[i], jobs == 1 ? k : 1, jobs == 1 && k > 1 ? "s" : "");
    char why[120];
    if (caps.reasons[0] && caps.state == 5) fprintf(stderr, "lp: %s has stopped: %s\n", p.name, reason_text(caps.reasons, why, sizeof(why)));
    fflush(stdout);
    if (mail || terminal) tell_later(&p, ids, jobs, mail, terminal);
    return rc;
}

/* ── lpstat ── */

static void state_line(const printer_t* p, int more) {
    caps_t c;
    char err[256], why[120];
    if (printer_ask(p->uri, &c, err, sizeof(err)) != 0) { printf("printer %s: %s\n", p->name, err); return; }
    printf("printer %s %s", p->name, c.refuses ? "takes no jobs" : c.state == 4 ? "is printing" : c.state == 5 ? "has stopped" : "is idle");
    if (c.jobs) printf(", %d job%s", c.jobs, c.jobs > 1 ? "s" : "");
    if (c.reasons[0]) printf(" (%s)", reason_text(c.reasons, why, sizeof(why)));
    printf("\n");
    if (!more) return;
    if (c.make[0] || c.info[0]) printf("\tmodel: %s\n", c.make[0] ? c.make : c.info);
    if (c.where[0]) printf("\tplace: %s\n", c.where);
    printf("\taddress: %s\n\tpaper: %s\n\tprints: %s, %s%s\n", p->uri, c.paper[0] ? c.paper : "not said",
           c.color ? "color" : "black and white", c.long_edge || c.short_edge ? "both sides" : "one side", printer_prints(&c, 0) > 0 ? "" : raster_can(&c) ? " (apt install mupdf, to print on it)" : " (takes no PDF)");
}

static int lpstat_main(int argc, char** argv) {
    printers_t l;
    int c, all = 0, state = 0, usual = 0, where = 0, found = 0, more = 0, done = 0, jobs = 0, rc = 0;
    while ((c = getopt(argc, argv, "adeloptvW:")) != -1) {
        if (c == 'p' || c == 'a') state = 1;
        else if (c == 'd') usual = 1;
        else if (c == 'v') where = 1;
        else if (c == 'e') found = 1;
        else if (c == 'l') more = 1;
        else if (c == 'o') jobs = all = 1;
        else if (c == 't') state = usual = where = jobs = all = 1;
        else if (c == 'W' && (!strcmp(optarg, "completed") || !strcmp(optarg, "not-completed"))) { done = optarg[0] == 'c'; jobs = 1; }
        else { fprintf(stderr, "usage: lpstat [-adelopt] [-v] [-W completed] [printer...]\n"); return 1; }
    }
    if (!state && !usual && !where && !found) jobs = 1;
    printers_read(&l);
    if (optind < argc) {                                 /* those named */
        printers_t some = { .n = 0 };
        for (int i = optind; i < argc && some.n < PRINTERS_MAX; i++) {
            char err[320];
            if (printer_choose(argv[i], &some.p[some.n], err, sizeof(err)) != 0) { fail(err); rc = 1; } else some.n++;
        }
        memcpy(some.usual, l.usual, sizeof(some.usual));
        l = some;
        all = 1;
    }
    if (usual) { if (l.usual[0]) printf("usual printer: %s\n", l.usual); else printf("no usual printer\n"); }
    if (where) for (int i = 0; i < l.n; i++) printf("address of %s: %s\n", l.p[i].name, l.p[i].uri);
    if (state) for (int i = 0; i < l.n; i++) state_line(&l.p[i], more);
    if (found) {
        static found_t f[PRINTERS_MAX];
        int n = mdns_printers(f, PRINTERS_MAX, 2400, getenv("PRINTERS_ASK"));
        for (int i = 0; i < l.n; i++) printf("%s\n", l.p[i].name);
        for (int i = 0; i < n; i++) {
            char name[64];
            int known = 0;
            printer_name(&f[i], name, sizeof(name));
            for (int k = 0; k < l.n; k++) known |= !strcasecmp(l.p[k].name, name) || !strcmp(l.p[k].uri, f[i].uri);
            if (!known) printf("%s\n", name);
        }
    }
    if (jobs) for (int i = 0; i < l.n; i++) {
        static job_t j[200];
        static const char* const STATE[] = { "", "", "", "waiting", "held", "printing", "stopped", "cancelled", "failed", "printed" };
        char err[256], id[90];
        int n = jobs_read(&l.p[i], !all, done, j, 200, err, sizeof(err));
        if (n < 0) { fprintf(stderr, "lpstat: %s: %s\n", l.p[i].name, err); rc = 1; continue; }
        for (int k = 0; k < n; k++) {
            snprintf(id, sizeof(id), "%s-%d", l.p[i].name, j[k].id);
            printf("%-24s %-12s %7d KB  %-9s %s\n", id, j[k].user, j[k].kb,
                   j[k].state >= 3 && j[k].state <= 9 ? STATE[j[k].state] : "", j[k].title);
        }
    }
    return rc;
}

/* ── cancel ── */

static int cancel_main(int argc, char** argv) {
    int c, all = 0, rc = 0;
    char err[320];
    while ((c = getopt(argc, argv, "a")) != -1) if (c == 'a') all = 1; else { argc = 0; break; }
    if (argc <= optind && !all) { fprintf(stderr, "usage: cancel [-a] id... (an id is NAME-NUMBER, as lp says it and lpstat lists it; -a: all of one's own)\n"); return 1; }
    printers_t l;
    printers_read(&l);
    for (int i = 0; all && i < l.n; i++) {
        static job_t j[200];
        if (argc > optind && strcasecmp(argv[optind], l.p[i].name)) continue;
        int n = jobs_read(&l.p[i], 1, 0, j, 200, err, sizeof(err));
        if (n < 0) { fprintf(stderr, "cancel: %s: %s\n", l.p[i].name, err); rc = 1; }
        for (int k = 0; k < n; k++) if (job_cancel(&l.p[i], j[k].id, err, sizeof(err)) != 0) { fprintf(stderr, "cancel: %s-%d: %s\n", l.p[i].name, j[k].id, err); rc = 1; }
    }
    for (int i = optind; !all && i < argc; i++) {
        char name[420], *dash, *end;
        printer_t p;
        snprintf(name, sizeof(name), "%s", argv[i]);
        dash = strrchr(name, '-');
        long id = dash ? strtol(dash + 1, &end, 10) : 0;
        if (!dash || id <= 0 || id > 0x7FFFFFFF || *end) { fprintf(stderr, "cancel: %s is not a job's id (NAME-NUMBER)\n", argv[i]); rc = 1; continue; }
        *dash = 0;
        if (printer_choose(name, &p, err, sizeof(err)) != 0) { fail(err); rc = 1; continue; }
        if (job_cancel(&p, (int)id, err, sizeof(err)) != 0) { fprintf(stderr, "cancel: %s: %s\n", argv[i], err); rc = 1; }
    }
    return rc;
}

/* ── printers ── */

static int printers_main(int argc, char** argv) {
    char err[320], name[64];
    const char* what = argc > 1 ? argv[1] : "list";
    printers_t l;
    int rc = -1;
    if (!strcmp(what, "list") && argc <= 2) {
        printers_read(&l);
        if (!l.n) printf("No printer has been added. `printers find` looks for those of this network.\n");
        for (int i = 0; i < l.n; i++) printf("%-24s %s%s%s\n", l.p[i].name, l.p[i].uri, strcasecmp(l.p[i].name, l.usual) ? "" : "  (the usual one)", l.p[i].mine ? "" : "  (everybody's)");
        return 0;
    }
    if (!strcmp(what, "find") && argc <= 3) {
        static found_t f[PRINTERS_MAX];
        int n = mdns_printers(f, PRINTERS_MAX, 3000, argc == 3 ? argv[2] : getenv("PRINTERS_ASK"));
        if (n < 0) return fail("no network");
        if (!n) { printf("No printer has answered. One that does not say it is there: printers add NAME ipp://ADDRESS/ipp/print\n"); return 1; }
        for (int i = 0; i < n; i++) {
            printer_name(&f[i], name, sizeof(name));
            printf("%-24s %s\n", name, f[i].uri);
            if (f[i].make[0]) printf("%-24s %s", "", f[i].make);
            if (f[i].where[0]) printf("%s%s", f[i].make[0] ? ", " : "", f[i].where);
            if (f[i].make[0] || f[i].where[0]) printf("\n");
        }
        return 0;
    }
    if (!strcmp(what, "add") && (argc == 3 || argc == 4)) {
        printer_t p;
        caps_t c;
        if (argc == 4) { snprintf(p.name, sizeof(p.name), "%s", argv[2]); snprintf(p.uri, sizeof(p.uri), "%s", argv[3]); if (strlen(argv[2]) >= sizeof(p.name)) return fail("the name is too long"); }
        else if (printer_choose(argv[2], &p, err, sizeof(err)) != 0) return fail(err);        /* (one that was found) */
        if (printers_add(p.name, p.uri, err, sizeof(err)) != 0) return fail(err);
        if (printer_ask(p.uri, &c, err, sizeof(err)) != 0) printf("%s is added, but does not answer: %s\n", p.name, err);
        else printf("%s is added: %s\n", p.name, c.make[0] ? c.make : "it answers");
        return 0;
    }
    if (!strcmp(what, "remove") && argc == 3) rc = printers_remove(argv[2], err, sizeof(err));
    else if (!strcmp(what, "usual") && argc == 3) rc = printers_usual(argv[2], err, sizeof(err));
    else {
        fprintf(stderr, "usage: printers [list]\n       printers find [ADDRESS]\n       printers add NAME [ipp://ADDRESS/ipp/print]\n       printers remove NAME\n"
                        "       printers usual NAME\n(as root: for everybody)\n");
        return 1;
    }
    return rc ? fail(err) : 0;
}

int main(int argc, char** argv) {
    const char* b = strrchr(argv[0], '/');
    g_me = b ? b + 1 : argv[0];
    return !strcmp(g_me, "lpstat") ? lpstat_main(argc, argv) : !strcmp(g_me, "cancel") ? cancel_main(argc, argv)
         : !strcmp(g_me, "printers") ? printers_main(argc, argv) : (g_me = "lp", lp_main(argc, argv));
}
