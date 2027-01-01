/* SPDX-License-Identifier: GPL-3.0-or-later */
/* crontab, and at with batch, atq and atrm: what they say to crond (cron.h). */
#include "cron.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

const char* cron_me = "cron";
extern char** environ;

int write_all(int fd, const void* p, size_t n) {
    const char* s = p;
    while (n) {
        ssize_t k = write(fd, s, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        s += k;
        n -= (size_t)k;
    }
    return 0;
}

char* read_all(int fd, size_t max, size_t* n) {
    size_t cap = 4096, got = 0;
    char* b = malloc(cap + 1);
    while (b) {
        if (got == cap) {
            char* g = realloc(b, (cap *= 2) + 1);
            if (!g) break;
            b = g;
        }
        ssize_t k = read(fd, b + got, cap - got);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) break;
        if (k == 0) { b[got] = 0; *n = got; return b; }
        got += (size_t)k;
        if (got > max) break;
    }
    free(b);
    return NULL;
}

int cron_ask(const char* line, const char* data, size_t n, char** answer, size_t* len) {
    struct sockaddr_un sa = { .sun_family = AF_UNIX, .sun_path = CRON_SOCK };
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0 || connect(s, (struct sockaddr*)&sa, sizeof(sa)) != 0) {
        fprintf(stderr, "%s: the service that runs scheduled tasks does not answer (doas service crond start)\n", cron_me);
        if (s >= 0) close(s);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);                                  /* (it may say no before it has read everything) */
    if (write_all(s, line, strlen(line)) == 0 && write_all(s, "\n", 1) == 0) write_all(s, data, n);
    shutdown(s, SHUT_WR);
    size_t got = 0;
    char* a = read_all(s, 2 * JOB_MAX, &got);
    close(s);
    char* e = a ? strchr(a, '\n') : NULL;
    if (!e) { fprintf(stderr, "%s: no answer\n", cron_me); free(a); return 1; }
    if (strncmp(a, "ok", 2)) { fprintf(stderr, "%s: %.*s\n", cron_me, (int)(e - a), a); free(a); return 1; }
    if (answer) { *answer = a; *len = got; } else free(a);
    return 0;
}

/* ── crontab ── */

static int tab_usage(void) {
    fputs("usage: crontab [-u user] [file]\n       crontab [-u user] -e | -l | -r\n", stderr);
    return 2;
}

static int tab_put(const char* user, int fd, const char* name) {
    size_t n;
    char line[ASK_MAX], *t = read_all(fd, TAB_MAX, &n);
    if (!t) { fprintf(stderr, "%s: %s: %s\n", cron_me, name, errno ? strerror(errno) : "too long"); return 1; }
    snprintf(line, sizeof(line), "tab-put %s %zu", user, n);
    int r = cron_ask(line, t, n, NULL, NULL);
    free(t);
    return r;
}

static int edit(const char* path) {
    const char* ed = getenv("VISUAL");
    if (!ed || !*ed) ed = getenv("EDITOR");
    if (!ed || !*ed) ed = access("/bin/nano", X_OK) == 0 ? "nano" : "vi";
    pid_t pid = fork();
    if (pid == 0) {
        char cmd[600];
        snprintf(cmd, sizeof(cmd), "%s \"$1\"", ed);           /* (EDITOR may have words of its own) */
        execl("/bin/sh", "sh", "-c", cmd, "sh", path, (char*)NULL);
        _exit(127);
    }
    int st;
    if (pid < 0) return -1;
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}

static int tab_edit(const char* user) {
    static const char NEW[] = "# minute hour day month weekday command\n"
                              "# At 7:30, Monday to Friday:\n"
                              "# 30 7 * * 1-5 $HOME/wake-up.sh\n"
                              "# Every ten minutes:\n"
                              "# */10 * * * * date >> /tmp/dates\n";
    char line[ASK_MAX], tmp[] = "/tmp/crontab.XXXXXX", *a = NULL;
    size_t n = 0;
    const char* text = NEW;
    snprintf(line, sizeof(line), "tab-get %s", user);
    int null = open("/dev/null", O_WRONLY | O_CLOEXEC), err = dup(2);          /* ("no crontab": a new one) */
    if (null >= 0 && err >= 0) dup2(null, 2);
    int none = cron_ask(line, NULL, 0, &a, &n);
    if (err >= 0) { dup2(err, 2); close(err); }
    if (null >= 0) close(null);
    if (!none) { text = strchr(a, '\n') + 1; n -= (size_t)(text - a); } else n = sizeof(NEW) - 1;
    int fd = mkstemp(tmp), r = 1;
    if (fd < 0 || write_all(fd, text, n) != 0) { fprintf(stderr, "%s: %s: %s\n", cron_me, tmp, strerror(errno)); if (fd >= 0) { close(fd); unlink(tmp); } free(a); return 1; }
    close(fd);
    for (;;) {
        if (edit(tmp) != 0) { fprintf(stderr, "%s: the editor failed, nothing is changed\n", cron_me); break; }
        size_t m;
        if ((fd = open(tmp, O_RDONLY | O_CLOEXEC)) < 0) break;
        char* now = read_all(fd, TAB_MAX, &m);
        close(fd);
        if (now && m == n && !memcmp(now, text, n)) { fprintf(stderr, "%s: no changes\n", cron_me); free(now); r = 0; break; }
        free(now);
        fd = open(tmp, O_RDONLY | O_CLOEXEC);
        errno = 0;
        r = fd < 0 ? 1 : tab_put(user, fd, tmp);
        if (fd >= 0) close(fd);
        if (!r) { fprintf(stderr, "%s: installed\n", cron_me); break; }
        if (!isatty(0)) break;
        fputs("Edit it again? [Y/n] ", stderr);
        char in[16];
        if (!fgets(in, sizeof(in), stdin) || tolower((unsigned char)in[0]) == 'n') break;
    }
    unlink(tmp);
    free(a);
    return r;
}

int crontab_main(int argc, char** argv) {
    const char* user = "-";
    int c, what = 0;
    char line[ASK_MAX];
    cron_me = "crontab";
    while ((c = getopt(argc, argv, "u:elr")) != -1) {
        if (c == 'u') user = optarg;
        else if (c == '?' || what) return tab_usage();
        else what = c;
    }
    if (strlen(user) > 32 || strpbrk(user, " \t\n") || !*user) { fprintf(stderr, "crontab: there is no user %s\n", user); return 1; }
    if (argc - optind > !what) return tab_usage();
    if (what == 'e') return tab_edit(user);
    if (what == 'r') { snprintf(line, sizeof(line), "tab-del %s", user); return cron_ask(line, NULL, 0, NULL, NULL); }
    if (what == 'l') {
        char* a;
        size_t n;
        snprintf(line, sizeof(line), "tab-get %s", user);
        if (cron_ask(line, NULL, 0, &a, &n) != 0) return 1;
        char* t = strchr(a, '\n') + 1;
        int r = write_all(1, t, n - (size_t)(t - a)) != 0;
        free(a);
        return r;
    }
    const char* f = optind < argc ? argv[optind] : "-";
    errno = 0;
    if (!strcmp(f, "-")) return tab_put(user, 0, "stdin");
    int fd = open(f, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { fprintf(stderr, "crontab: %s: %s\n", f, strerror(errno)); return 1; }
    return tab_put(user, fd, f);
}

/* ── at ── */

static int at_usage(void) {
    fputs("usage: at [-m] [-f file] [-q queue] time [day] [+ n minutes|hours|days|weeks|months]\n"
          "       at [-m] [-f file] [-q queue] -t [[CC]YY]MMDDhhmm[.SS]\n"
          "       at -l [job...]   (atq)     at -r job...   (atrm)     at -c job...\n"
          "       batch\n"
          "The commands are read from the terminal (Ctrl+D ends them), or from the file.\n"
          "For example: at 17:30 tomorrow, at noon fri, at now + 2 hours\n", stderr);
    return 2;
}

static void quoted(FILE* f, const char* s) {
    fputc('\'', f);
    for (; *s; s++) if (*s == '\'') fputs("'\\''", f); else fputc(*s, f);
    fputc('\'', f);
}

/* what the job finds as it is here: the variables, the mask, the folder */
static void surroundings(FILE* f) {
    static const char* const NOT[] = { "TERM", "DISPLAY", "_", "SHELLOPTS", "BASHOPTS", "BASH_VERSINFO", "EUID", "UID", "PPID", "GROUPS", "PWD", "OLDPWD", "SHLVL" };
    for (char** e = environ; *e; e++) {
        size_t n = strcspn(*e, "="), i = 0;
        int skip = !(*e)[n] || !(isalpha((unsigned char)**e) || **e == '_');
        for (; i < n && !skip; i++) skip = !(isalnum((unsigned char)(*e)[i]) || (*e)[i] == '_');
        for (i = 0; i < sizeof(NOT) / sizeof(NOT[0]); i++) skip |= strlen(NOT[i]) == n && !strncmp(*e, NOT[i], n);
        if (skip) continue;
        fprintf(f, "%.*s=", (int)n, *e);
        quoted(f, *e + n + 1);
        fprintf(f, "; export %.*s\n", (int)n, *e);
    }
    mode_t m = umask(0);
    umask(m);
    fprintf(f, "umask %03o\n", (unsigned)m);
    char* d = getcwd(NULL, 0);
    if (d) {
        fputs("cd ", f);
        quoted(f, d);
        fputs(" || { echo 'the folder of this job is gone' >&2; exit 1; }\n", f);
        free(d);
    }
}

static void say_when(time_t t, char* b, size_t cap) {
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(b, cap, "%a %b %e %H:%M:%S %Y", &tm);
}

static int at_list(char** ids, int n, int queue) {
    char *a, when[40];
    size_t len;
    int all = geteuid() == 0, r = 0;
    if (cron_ask("at-list", NULL, 0, &a, &len) != 0) return 1;
    for (int i = 0; i < (n ? n : 1); i++) {
        int seen = 0;
        char* copy = strdup(strchr(a, '\n') + 1);
        for (char* l = strtok(copy, "\n"); l; l = strtok(NULL, "\n")) {
            long id;
            long long t;
            char q, user[40];
            if (sscanf(l, "%ld %lld %c %39s", &id, &t, &q, user) != 4 || (queue && q != queue) || (n && id != atol(ids[i]))) continue;
            seen = 1;
            say_when((time_t)t, when, sizeof(when));
            if (all) printf("%ld\t%s %c %s\n", id, when, q, user);
            else printf("%ld\t%s\n", id, when);
        }
        free(copy);
        if (n && !seen) { fprintf(stderr, "%s: there is no job %s\n", cron_me, ids[i]); r = 1; }
    }
    free(a);
    return r;
}

int at_main(int argc, char** argv) {
    const char *n = strrchr(argv[0], '/'), *file = NULL, *stamp = NULL;
    int c, what = 0, mail = 0, queue = 0;
    char line[ASK_MAX], err[200];
    cron_me = n ? n + 1 : argv[0];
    int batch = !strcmp(cron_me, "batch");
    if (!strcmp(cron_me, "atq")) what = 'l';
    if (!strcmp(cron_me, "atrm")) what = 'r';
    while ((c = getopt(argc, argv, "+mf:q:t:lrdc")) != -1) {
        if (c == 'm') mail = 1;
        else if (c == 'f') file = optarg;
        else if (c == 'q') { queue = (unsigned char)*optarg; if (!isalpha(queue) || optarg[1]) return at_usage(); }
        else if (c == 't') stamp = optarg;
        else if (c == '?') return at_usage();
        else what = c == 'd' ? 'r' : c;
    }
    argv += optind;
    argc -= optind;
    if (what == 'l') return at_list(argv, argc, queue);
    if (what) {
        int r = 0;
        if (!argc) return at_usage();
        for (int i = 0; i < argc; i++) {
            char* a = NULL;
            size_t len;
            if (strlen(argv[i]) > 18 || strspn(argv[i], "0123456789") != strlen(argv[i])) { fprintf(stderr, "%s: there is no job %s\n", cron_me, argv[i]); r = 1; continue; }
            snprintf(line, sizeof(line), "%s %s", what == 'c' ? "at-get" : "at-del", argv[i]);
            if (cron_ask(line, NULL, 0, &a, &len) != 0) { r = 1; continue; }
            char* t = strchr(a, '\n') + 1;
            if (what == 'c') r |= write_all(1, t, len - (size_t)(t - a)) != 0;
            free(a);
        }
        return r;
    }

    time_t now = time(NULL), when = now;
    if (batch) { if (argc) return at_usage(); queue = queue ? queue : 'b'; mail = 1; }
    else if (stamp) {
        if (argc || when_stamp(stamp, now, &when) != 0) { fprintf(stderr, "at: that is not a time: %s\n", stamp); return 1; }
        if (when < now - 60) { fputs("at: that time has passed\n", stderr); return 1; }
    } else {
        char words[300] = "";
        if (!argc) return at_usage();
        for (int i = 0; i < argc; i++) snprintf(words + strlen(words), sizeof(words) - strlen(words), "%s%s", i ? " " : "", argv[i]);
        if (when_parse(words, now, &when, err, sizeof(err)) != 0) { fprintf(stderr, "at: %s\n", err); return 1; }
    }
    if (file && !freopen(file, "r", stdin)) { fprintf(stderr, "%s: %s: %s\n", cron_me, file, strerror(errno)); return 1; }

    char *script = NULL, at[40];
    size_t len = 0;
    FILE* f = open_memstream(&script, &len);
    if (!f) { fprintf(stderr, "%s: %s\n", cron_me, strerror(errno)); return 1; }
    surroundings(f);
    say_when(when, at, sizeof(at));
    int tty = isatty(0), last = '\n';
    if (tty) fprintf(stderr, "%s, with /bin/sh. Ctrl+D ends the commands.\n%s> ", at, cron_me);
    for (size_t k = 0; (c = getchar()) != EOF; last = c) {
        if (++k > JOB_MAX - 65536) { fprintf(stderr, "%s: that job is too long\n", cron_me); return 1; }
        fputc(c, f);
        if (tty && c == '\n') fprintf(stderr, "%s> ", cron_me);
    }
    if (tty) fputs("\n", stderr);
    if (last != '\n') fputc('\n', f);
    fclose(f);
    snprintf(line, sizeof(line), "at-put %lld %c %d %zu", (long long)when, queue ? queue : 'a', mail, len);
    char* a;
    size_t k;
    if (cron_ask(line, script, len, &a, &k) != 0) return 1;
    fprintf(stderr, "job %ld at %s\n", atol(a + 3), at);
    return 0;
}
