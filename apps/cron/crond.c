/* SPDX-License-Identifier: GPL-3.0-or-later */
/* crond: runs the tasks of the crontabs and of `at` at their time, and does
 * what the commands ask (cron.h). One process, asleep but for a look a
 * minute; a request and a task are each a process of their own. */
#include "cron.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define PIDFILE   "/run/crond.pid"
#define REBOOTED  "/run/crond.boot"        /* the start of the computer whose @reboot is done */
#define MAXRUN    64                       /* tasks at once */
#define MAXASK    16
#define MAIL_MAX  (1024 * 1024)            /* of what a task printed */
#define BOX_MAX   (16 * 1024 * 1024)
#define PER_USER  200                      /* jobs of `at` waiting */
#define SLEEP     15000                    /* ms at most between two looks at the clock */
#define LATE      180                      /* the clock jumped, or the computer slept: what it missed in this many minutes is done, once */

typedef struct { char user[33]; tab_t t; } table_t;
typedef struct { long id; time_t when; uid_t uid; gid_t gid; char queue; int mail; } job_t;
typedef struct { pid_t pid; int out, always; char user[33], to[33], what[120]; } run_t;

static table_t* g_tab;
static int      g_ntab;
static uint64_t g_seen;                    /* the tables' names, sizes and times when they were read */
static job_t*   g_job;
static int      g_njob;
static run_t    g_run[MAXRUN];
static pid_t    g_ask[MAXASK];
static volatile sig_atomic_t g_end;
static int      g_wake[2];

static void logf_(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char* fmt, ...) {
    char b[600], when[32];
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S ", &tm);
    int n = snprintf(b, sizeof(b), "%s", when);
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(b + n, sizeof(b) - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(b) - 2) n = (int)sizeof(b) - 2;
    b[n++] = '\n';
    write_all(2, b, (size_t)n);
}

/* 1 the first time since the computer started */
static int first_time(void) {
    char id[64] = "", was[64] = "";
    int fd = open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { if (read(fd, id, sizeof(id) - 1) < 0) id[0] = 0; close(fd); }
    if ((fd = open(REBOOTED, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644)) < 0) return 0;
    if (read(fd, was, sizeof(was) - 1) < 0) was[0] = 0;
    int first = strcmp(id, was) != 0;
    if (first && lseek(fd, 0, SEEK_SET) == 0 && ftruncate(fd, 0) == 0) write_all(fd, id, strlen(id));
    close(fd);
    return first;
}

static char* file_text(const char* path, size_t max, struct stat* st) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return NULL;
    char* b = NULL;
    size_t n;
    if (fstat(fd, st) == 0 && S_ISREG(st->st_mode)) b = read_all(fd, max, &n);
    close(fd);
    return b;
}

/* ── mail: a mailbox is a file of its user's ── */

static int deliver(const char* to, const char* from, const char* subject, const char* body, size_t n) {
    struct passwd* pw = getpwnam(to);
    if (!pw) return -1;
    char path[96], host[65] = "banana-os", when[64], date[64];
    snprintf(path, sizeof(path), CRON_MAIL "/%s", pw->pw_name);
    int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    struct stat st;
    if (flock(fd, LOCK_EX) != 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > BOX_MAX) { close(fd); return -1; }
    if (fchown(fd, pw->pw_uid, pw->pw_gid) != 0) { close(fd); return -1; }
    gethostname(host, sizeof(host) - 1);
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(when, sizeof(when), "%a %b %e %H:%M:%S %Y", &tm);
    strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S %z", &tm);
    FILE* f = fdopen(fd, "a");
    if (!f) { close(fd); return -1; }
    fprintf(f, "From %s %s\nFrom: %s@%s\nTo: %s@%s\nDate: %s\nSubject: ", from, when, from, host, pw->pw_name, host, date);
    for (const char* s = subject; *s; s++) fputc((unsigned char)*s < ' ' ? ' ' : *s, f);
    fputs("\nContent-Type: text/plain; charset=UTF-8\n\n", f);
    for (size_t i = 0; i < n;) {                               /* (a line that begins with "From " would begin a message) */
        const char* e = memchr(body + i, '\n', n - i);
        size_t l = e ? (size_t)(e - (body + i)) + 1 : n - i;
        size_t q = i;
        while (q < n && body[q] == '>') q++;
        if (n - q >= 5 && !memcmp(body + q, "From ", 5)) fputc('>', f);
        fwrite(body + i, 1, l, f);
        i += l;
    }
    if (n && body[n - 1] != '\n') fputc('\n', f);
    fputc('\n', f);
    return fclose(f) == 0 ? 0 : -1;
}

/* ── running ── */

static char** with(char** env, int* n, const char* fmt, ...) {
    char b[4200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    size_t name = strcspn(b, "=");
    for (int i = 0; i < *n; i++) if (!strncmp(env[i], b, name + 1)) { env[i] = strdup(b); return env; }
    char** v = realloc(env, (size_t)(*n + 2) * sizeof(*v));
    if (!v) _exit(127);
    v[*n] = strdup(b);
    v[++*n] = NULL;
    return v;
}

/* cmd: for the shell; or in: a file the shell reads, where it stands. t, nset: the table's settings before it */
static void run(const char* user, const char* cmd, const char* input, int in, const tab_t* t, int nset, int always, const char* what) {
    run_t* r = NULL;
    for (int i = 0; i < MAXRUN && !r; i++) if (!g_run[i].pid) r = &g_run[i];
    if (!r) { logf_("(%s) too many tasks at once, not run: %s", user, what); return; }
    struct passwd* pw = getpwnam(user);
    if (!pw) { logf_("(%s) there is no such user, not run: %s", user, what); return; }
    snprintf(r->to, sizeof(r->to), "%s", user);
    for (int i = 0; i < nset; i++) if (!strncmp(t->env[i], "MAILTO=", 7)) snprintf(r->to, sizeof(r->to), "%s", t->env[i] + 7);
    char tmp[] = "/var/spool/cron/out.XXXXXX";
    int out = mkostemp(tmp, O_CLOEXEC | O_APPEND);
    if (out >= 0) unlink(tmp);
    int feed = -1;
    if (input && *input) {                                     /* what follows the % */
        char tin[] = "/var/spool/cron/in.XXXXXX";
        if ((feed = mkostemp(tin, O_CLOEXEC)) >= 0) {
            unlink(tin);
            write_all(feed, input, strlen(input));
            write_all(feed, "\n", 1);
            lseek(feed, 0, SEEK_SET);
        }
    }
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        setsid();
        int zero = in >= 0 ? in : feed >= 0 ? feed : open("/dev/null", O_RDONLY);
        if (out < 0) out = open("/dev/null", O_WRONLY);
        dup2(zero, 0);
        dup2(out, 1);
        dup2(out, 2);
        if (initgroups(pw->pw_name, pw->pw_gid) != 0 || setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0) _exit(126);
        char** env = NULL;
        int n = 0;
        env = with(env, &n, "PATH=/usr/local/bin:/bin:/usr/bin:/sbin:/usr/sbin");
        env = with(env, &n, "SHELL=/bin/sh");
        env = with(env, &n, "HOME=%s", pw->pw_dir);
        env = with(env, &n, "LANG=C.UTF-8");
        for (int i = 0; i < nset; i++) env = with(env, &n, "%s", t->env[i]);
        env = with(env, &n, "LOGNAME=%s", pw->pw_name);        /* (not theirs to say) */
        env = with(env, &n, "USER=%s", pw->pw_name);
        const char *sh = "/bin/sh", *home = pw->pw_dir;
        for (int i = 0; i < n; i++) {
            if (!strncmp(env[i], "SHELL=", 6)) sh = env[i] + 6;
            if (!strncmp(env[i], "HOME=", 5)) home = env[i] + 5;
        }
        if (chdir(home) != 0 && chdir("/") != 0) _exit(126);
        if (cmd) execle(sh, sh, "-c", cmd, (char*)NULL, env);
        else execle("/bin/sh", "sh", (char*)NULL, env);
        dprintf(2, "%s: %s\n", cmd ? sh : "/bin/sh", strerror(errno));
        _exit(127);
    }
    if (feed >= 0) close(feed);
    if (pid < 0) {
        logf_("(%s) no process for: %s (%s)", user, what, strerror(errno));
        if (out >= 0) close(out);
        return;
    }
    r->pid = pid;
    r->out = out;
    r->always = always;
    snprintf(r->user, sizeof(r->user), "%s", user);
    snprintf(r->what, sizeof(r->what), "%s", what);
    for (char* c = r->what; *c; c++) if (*c == '\n') *c = ' ';
    logf_("(%s) %d: %s", user, (int)pid, r->what);
}

static void ended(run_t* r, int st) {
    struct stat s;
    if (WIFSIGNALED(st)) logf_("(%s) %d: ended by signal %d", r->user, (int)r->pid, WTERMSIG(st));
    else if (WEXITSTATUS(st)) logf_("(%s) %d: exit code %d", r->user, (int)r->pid, WEXITSTATUS(st));
    if (r->out >= 0) {
        if (r->to[0] && fstat(r->out, &s) == 0 && (s.st_size || r->always)) {
            size_t n = s.st_size > MAIL_MAX ? MAIL_MAX : (size_t)s.st_size, got = 0;
            char* b = malloc(n + 1);
            while (b && got < n) {
                ssize_t k = pread(r->out, b + got, n - got, (off_t)got);
                if (k <= 0) break;
                got += (size_t)k;
            }
            char subject[160];
            snprintf(subject, sizeof(subject), "%s: %s", r->user, r->what);
            if (!b || deliver(r->to, "cron", subject, b, got) != 0) logf_("(%s) %d: what it printed could not be put in the mailbox of %s", r->user, (int)r->pid, r->to);
            free(b);
        }
        close(r->out);
    }
    memset(r, 0, sizeof(*r));
}

/* ── the tables ── */

static void mix(uint64_t* h, const char* name, const struct stat* st) {
    uint64_t v[4] = { (uint64_t)st->st_mtim.tv_sec, (uint64_t)st->st_mtim.tv_nsec, (uint64_t)st->st_size, (uint64_t)st->st_ino ^ (uint64_t)st->st_mode << 40 ^ (uint64_t)st->st_uid << 20 };
    for (; *name; name++) *h = (*h ^ (unsigned char)*name) * 1099511628211ull;
    for (int i = 0; i < 4; i++) *h = (*h ^ v[i]) * 1099511628211ull;
}

/* every table there is: what it is called with (path, user or NULL: the system's) */
static void each(void (*f)(const char* path, const char* user, void* arg), void* arg) {
    static const char* const DIRS[] = { CRON_TABS, "/etc/cron.d" };
    f("/etc/crontab", NULL, arg);
    for (int i = 0; i < 2; i++) {
        DIR* d = opendir(DIRS[i]);
        if (!d) continue;
        for (struct dirent* e; (e = readdir(d));) {
            char path[320];
            size_t n = strlen(e->d_name);
            if (e->d_name[0] == '.' || e->d_name[n - 1] == '~' || (i && strchr(e->d_name, '.'))) continue;
            snprintf(path, sizeof(path), "%s/%s", DIRS[i], e->d_name);
            f(path, i ? NULL : e->d_name, arg);
        }
        closedir(d);
    }
}

static void look(const char* path, const char* user, void* h) {
    struct stat st;
    (void)user;
    if (stat(path, &st) == 0) mix(h, path, &st);
}

static void load_one(const char* path, const char* user, void* arg) {
    struct stat st;
    char err[120];
    (void)arg;
    char* text = file_text(path, TAB_MAX, &st);
    if (!text) return;
    table_t t;
    memset(&t, 0, sizeof(t));
    if (user && !getpwnam(user)) { free(text); return; }
    if (!user && (st.st_uid != 0 || (st.st_mode & 022))) logf_("%s: left alone, it is not only root's to write", path);
    else if (tab_parse(&t.t, text, !user, err, sizeof(err)) != 0) logf_("%s: %s: left alone", path, err);
    else {
        if (user) snprintf(t.user, sizeof(t.user), "%s", user);
        table_t* g = realloc(g_tab, (size_t)(g_ntab + 1) * sizeof(*g));
        if (g) { g_tab = g; g_tab[g_ntab++] = t; } else tab_free(&t.t);
    }
    free(text);
}

static void tables(void) {
    uint64_t h = 1469598103934665603ull;
    each(look, &h);
    if (h == g_seen) return;
    g_seen = h;
    for (int i = 0; i < g_ntab; i++) tab_free(&g_tab[i].t);
    g_ntab = 0;
    each(load_one, NULL);
}

static void run_entry(const table_t* t, const entry_t* e) {
    run(t->user[0] ? t->user : e->user, e->cmd, e->input, -1, &t->t, e->env, 0, e->cmd);
}

/* the minutes from..to (one, as a rule): each entry once */
static void minutes(time_t from, time_t to) {
    for (int i = 0; i < g_ntab; i++)
        for (int k = 0; k < g_tab[i].t.n; k++)
            for (time_t m = from; m <= to; m++) {
                struct tm tm;
                time_t s = m * 60;
                localtime_r(&s, &tm);
                if (tab_due(&g_tab[i].t.e[k], &tm)) { run_entry(&g_tab[i], &g_tab[i].t.e[k]); break; }
            }
}

/* ── at's jobs: "#at TIME UID GID QUEUE MAIL", then the script ── */

static int job_head(int fd, job_t* j, size_t* head) {
    char b[160];
    ssize_t n = pread(fd, b, sizeof(b) - 1, 0);
    if (n <= 0) return -1;
    b[n] = 0;
    char* e = strchr(b, '\n');
    long long t;
    unsigned u, g;
    if (!e || sscanf(b, "#at %lld %u %u %c %d", &t, &u, &g, &j->queue, &j->mail) != 5) return -1;
    j->when = (time_t)t;
    j->uid = u;
    j->gid = g;
    if (head) *head = (size_t)(e - b) + 1;
    return 0;
}

static int job_open(long id, job_t* j, size_t* head) {
    char path[64];
    snprintf(path, sizeof(path), CRON_AT "/%ld", id);
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    j->id = id;
    if (job_head(fd, j, head) != 0) { close(fd); return -1; }
    return fd;
}

static int by_time(const void* a, const void* b) {
    const job_t *x = a, *y = b;
    return x->when != y->when ? (x->when < y->when ? -1 : 1) : x->id < y->id ? -1 : x->id > y->id;
}

static void jobs(void) {
    g_njob = 0;
    DIR* d = opendir(CRON_AT);
    if (!d) return;
    for (struct dirent* e; (e = readdir(d));) {
        char* end;
        long id = strtol(e->d_name, &end, 10);
        job_t j;
        if (*end || id <= 0) continue;
        int fd = job_open(id, &j, NULL);
        if (fd < 0) continue;
        close(fd);
        job_t* g = realloc(g_job, (size_t)(g_njob + 1) * sizeof(*g));
        if (!g) break;
        g_job = g;
        g_job[g_njob++] = j;
    }
    closedir(d);
    qsort(g_job, (size_t)g_njob, sizeof(*g_job), by_time);
}

static int busy(void) {                                        /* (batch waits for less than this) */
    double l[1];
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return getloadavg(l, 1) == 1 && l[0] > 0.8 * (double)(n < 1 ? 1 : n);
}

static void jobs_due(time_t now) {
    int ran = 0, free_ = 0;
    for (int i = 0; i < MAXRUN; i++) free_ += !g_run[i].pid;
    for (int i = 0; i < g_njob && g_job[i].when <= now && free_ > 0; i++) {
        job_t j = g_job[i];
        size_t head;
        char path[64], what[40];
        if (j.queue == 'b' && (ran || busy())) continue;      /* (one at a time) */
        int fd = job_open(j.id, &j, &head);
        snprintf(path, sizeof(path), CRON_AT "/%ld", j.id);
        unlink(path);
        ran = 1;
        if (fd < 0) continue;
        struct passwd* pw = getpwuid(j.uid);
        snprintf(what, sizeof(what), "at job %ld", j.id);
        if (pw && lseek(fd, (off_t)head, SEEK_SET) >= 0) { run(pw->pw_name, NULL, NULL, fd, NULL, 0, j.mail, what); free_--; }
        close(fd);
    }
    if (ran) jobs();
}

/* ── requests (in a process of their own) ── */

static void answer(int fd, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void answer(int fd, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vdprintf(fd, fmt, ap);
    va_end(ap);
}

static int listed(const char* path, const char* user) {       /* 1, 0, or -1: no such file */
    struct stat st;
    char* t = file_text(path, 65536, &st);
    if (!t) return -1;
    int r = 0;
    for (char* w = strtok(t, " \t\r\n"); w && !r; w = strtok(NULL, " \t\r\n")) r = !strcmp(w, user);
    free(t);
    return r;
}
static int allowed(const char* what, uid_t uid, const char* user) {
    char p[40];
    if (uid == 0) return 1;
    snprintf(p, sizeof(p), "/etc/%s.allow", what);
    int a = listed(p, user);
    if (a >= 0) return a;
    snprintf(p, sizeof(p), "/etc/%s.deny", what);
    return listed(p, user) <= 0;
}

/* the line, then n more bytes */
static int read_line(int fd, char* b, size_t cap) {
    size_t n = 0;
    while (n < cap - 1) {
        if (read(fd, b + n, 1) != 1) return -1;
        if (b[n] == '\n') { b[n] = 0; return 0; }
        n++;
    }
    return -1;
}
static char* read_n(int fd, size_t n) {
    char* b = malloc(n + 1);
    size_t got = 0;
    while (b && got < n) {
        ssize_t k = read(fd, b + got, n - got);
        if (k <= 0) { free(b); return NULL; }
        got += (size_t)k;
    }
    if (b) b[n] = 0;
    return b;
}

static int put(const char* path, const char* head, const char* data, size_t n, int fresh) {
    char tmp[80];
    snprintf(tmp, sizeof(tmp), "%s", fresh ? path : CRON_TABS "/.new.XXXXXX");
    int fd = fresh ? open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600) : mkostemp(tmp, O_CLOEXEC);
    if (fd < 0) return -1;
    int bad = write_all(fd, head, strlen(head)) | write_all(fd, data, n) | fsync(fd);
    bad |= close(fd);
    if (!bad && !fresh) bad = rename(tmp, path);
    if (bad) unlink(tmp);
    return bad ? -1 : 0;
}

static void serve(int fd) {
    struct ucred c;
    socklen_t cl = sizeof(c);
    char line[ASK_MAX], op[16], a[40] = "", b[40] = "", me[33], user[33], path[96];
    alarm(20);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &c, &cl) != 0 || read_line(fd, line, sizeof(line)) != 0) return;
    struct passwd* pw = getpwuid(c.uid);
    if (!pw || strlen(pw->pw_name) >= sizeof(me)) { answer(fd, "you are not a user of this computer\n"); return; }
    strcpy(me, pw->pw_name);
    gid_t gid = pw->pw_gid;
    int words = sscanf(line, "%15s %39s %39s", op, a, b);
    if (words < 1) return;

    if (!strncmp(op, "tab-", 4)) {
        if (!allowed("cron", c.uid, me)) { answer(fd, "you may not use crontab (/etc/cron.allow, /etc/cron.deny)\n"); return; }
        snprintf(user, sizeof(user), "%s", a[0] && strcmp(a, "-") ? a : me);
        if (strcmp(user, me) && c.uid != 0) { answer(fd, "only root changes the table of another user\n"); return; }
        if (!getpwnam(user) || strchr(user, '/') || user[0] == '.') { answer(fd, "there is no user %s\n", user); return; }
        snprintf(path, sizeof(path), CRON_TABS "/%s", user);
        if (!strcmp(op, "tab-get")) {
            struct stat st;
            char* t = file_text(path, TAB_MAX, &st);
            if (!t) { answer(fd, "no crontab for %s\n", user); return; }
            answer(fd, "ok\n");
            write_all(fd, t, strlen(t));
        } else if (!strcmp(op, "tab-del")) {
            if (unlink(path) != 0) { answer(fd, "no crontab for %s\n", user); return; }
            logf_("(%s) the crontab of %s is gone", me, user);
            answer(fd, "ok\n");
        } else if (!strcmp(op, "tab-put")) {
            size_t n = strtoul(b, NULL, 10);
            char err[120], *t = n <= TAB_MAX ? read_n(fd, n) : NULL;
            tab_t tab;
            if (!t) { answer(fd, "that table is too long\n"); return; }
            if (strlen(t) != n) { answer(fd, "that is not text\n"); return; }
            if (n && t[n - 1] != '\n') { answer(fd, "the last line has no end\n"); return; }
            if (tab_parse(&tab, t, 0, err, sizeof(err)) != 0) { answer(fd, "%s\n", err); return; }
            if (put(path, "", t, n, 0) != 0) { answer(fd, "it could not be saved: %s\n", strerror(errno)); return; }
            logf_("(%s) new crontab for %s", me, user);
            answer(fd, "ok\n");
        }
        return;
    }
    if (!strcmp(op, "mail")) {
        size_t n = strtoul(b, NULL, 10);
        char* t = n <= MAIL_MAX ? read_n(fd, n) : NULL;       /* the subject's line, then the text */
        char* e = t ? strchr(t, '\n') : NULL;
        if (!e) { answer(fd, "that message is too long\n"); return; }
        *e = 0;
        if (!getpwnam(a)) { answer(fd, "there is no user %s\n", a); return; }
        if (deliver(a, me, t, e + 1, n - (size_t)(e + 1 - t)) != 0) { answer(fd, "the mailbox of %s is full\n", a); return; }
        answer(fd, "ok\n");
        return;
    }
    if (strncmp(op, "at-", 3)) { answer(fd, "what?\n"); return; }
    if (!allowed("at", c.uid, me)) { answer(fd, "you may not use at (/etc/at.allow, /etc/at.deny)\n"); return; }
    if (!strcmp(op, "at-list")) {
        answer(fd, "ok\n");
        for (int i = 0; i < g_njob; i++) {
            job_t j;
            int f = job_open(g_job[i].id, &j, NULL);
            if (f < 0) continue;
            close(f);
            struct passwd* p = getpwuid(j.uid);
            if (c.uid == 0 || c.uid == j.uid) answer(fd, "%ld %lld %c %s\n", j.id, (long long)j.when, j.queue, p ? p->pw_name : "?");
        }
        return;
    }
    if (!strcmp(op, "at-put")) {
        long long when;
        char q;
        int mail, mine = 0;
        size_t n;
        if (sscanf(line, "at-put %lld %c %d %zu", &when, &q, &mail, &n) != 4 || !((q >= 'a' && q <= 'z') || (q >= 'A' && q <= 'Z'))) return;
        char* t = n <= JOB_MAX ? read_n(fd, n) : NULL;
        if (!t) { answer(fd, "that job is too long\n"); return; }
        for (int i = 0; i < g_njob; i++) mine += g_job[i].uid == c.uid;
        if (mine >= PER_USER && c.uid) { answer(fd, "%d jobs of yours wait already\n", mine); return; }
        char head[120];
        snprintf(head, sizeof(head), "#at %lld %u %u %c %d\n", when, (unsigned)c.uid, (unsigned)gid, q, mail != 0);
        long id = 0;
        struct stat st;
        char* last = file_text(CRON_AT "/.last", 64, &st);     /* (a number is not given twice) */
        if (last) id = atol(last);
        if (id < 0 || id > 99999999) id = 0;
        for (int i = 0; i < g_njob; i++) if (g_job[i].id > id) id = g_job[i].id;
        for (int tries = 0; tries < 1000; tries++) {          /* (two at once: the second takes the next number) */
            snprintf(path, sizeof(path), CRON_AT "/%ld", ++id);
            if (put(path, head, t, n, 1) == 0) {
                int l = open(CRON_AT "/.last", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                if (l >= 0) { dprintf(l, "%ld\n", id); close(l); }
                answer(fd, "ok %ld\n", id);
                logf_("(%s) new at job %ld", me, id);
                return;
            }
            if (errno != EEXIST) break;
        }
        answer(fd, "it could not be saved: %s\n", strerror(errno));
        return;
    }
    job_t j;
    size_t head;
    long id = strtol(a, NULL, 10);
    int f = job_open(id, &j, &head);
    if (f < 0) { answer(fd, "there is no job %s\n", a); return; }
    if (c.uid != 0 && c.uid != j.uid) { answer(fd, "job %ld is not yours\n", id); return; }
    if (!strcmp(op, "at-get")) {
        size_t n;
        lseek(f, (off_t)head, SEEK_SET);
        char* t = read_all(f, JOB_MAX + 1, &n);
        answer(fd, "ok\n");
        if (t) write_all(fd, t, n);
    } else if (!strcmp(op, "at-del")) {
        snprintf(path, sizeof(path), CRON_AT "/%ld", id);
        unlink(path);
        logf_("(%s) at job %ld is gone", me, id);
        answer(fd, "ok\n");
    }
}

static void on_signal(int sig) {
    int e = errno;
    if (sig != SIGCHLD) g_end = 1;
    (void)!write(g_wake[1], "", 1);
    errno = e;
}

static void folder(const char* path, mode_t mode) {
    char b[80];
    snprintf(b, sizeof(b), "%s", path);
    for (char* s = b + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(b, 0755); *s = '/'; }
    mkdir(b, mode);
    if (chown(b, 0, 0) != 0 || chmod(b, mode) != 0) logf_("%s: %s", b, strerror(errno));
}

int crond_main(int argc, char** argv) {
    (void)argc; (void)argv;
    if (geteuid() != 0) { fputs("crond: only the system starts it (doas service crond start)\n", stderr); return 1; }
    umask(022);
    folder(CRON_TABS, 0700);
    folder(CRON_AT, 0700);
    folder(CRON_MAIL, 0755);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct sockaddr_un sa = { .sun_family = AF_UNIX, .sun_path = CRON_SOCK };
    unlink(CRON_SOCK);
    if (s < 0 || bind(s, (struct sockaddr*)&sa, sizeof(sa)) != 0 || listen(s, 16) != 0 || chmod(CRON_SOCK, 0666) != 0 || pipe2(g_wake, O_CLOEXEC | O_NONBLOCK) != 0) {
        logf_("crond: %s: %s", CRON_SOCK, strerror(errno));
        return 1;
    }
    struct sigaction act = { .sa_handler = on_signal, .sa_flags = SA_RESTART };
    sigaction(SIGCHLD, &act, NULL);
    sigaction(SIGTERM, &act, NULL);
    sigaction(SIGINT, &act, NULL);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    tables();
    jobs();
    int fd = open(PIDFILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) { dprintf(fd, "%d\n", (int)getpid()); close(fd); }
    if (first_time()) {
        for (int i = 0; i < g_ntab; i++)
            for (int k = 0; k < g_tab[i].t.n; k++) if (g_tab[i].t.e[k].reboot) run_entry(&g_tab[i], &g_tab[i].t.e[k]);
    }
    time_t last = time(NULL) / 60;
    while (!g_end) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        time_t now = ts.tv_sec, m = now / 60;
        if (m != last) {
            tables();
            tzset();                                           /* (another time zone, maybe) */
            if (m > last && m - last <= LATE) minutes(last + 1, m);
            else minutes(m, m);                                /* (the clock was set) */
            last = m;
        }
        jobs_due(now);
        long long wait = (60 - now % 60) * 1000ll;             /* until the next minute, or a job of at's before */
        for (int i = 0; i < g_njob; i++) {
            if (g_job[i].when <= now) continue;
            if ((g_job[i].when - now) * 1000ll < wait) wait = (g_job[i].when - now) * 1000ll;
            break;
        }
        wait -= ts.tv_nsec / 1000000;
        if (wait > SLEEP) wait = SLEEP;                        /* (the clock may be set meanwhile: nothing says so) */
        int asking = 0;
        for (int i = 0; i < MAXASK; i++) asking += g_ask[i] != 0;
        struct pollfd p[2] = { { .fd = g_wake[0], .events = POLLIN }, { .fd = s, .events = POLLIN } };
        poll(p, asking < MAXASK ? 2 : 1, wait < 1 ? 1 : (int)wait);
        char junk[64];
        while (read(g_wake[0], junk, sizeof(junk)) > 0) {}
        int st, asked = 0;
        for (pid_t pid; (pid = waitpid(-1, &st, WNOHANG)) > 0;) {
            for (int i = 0; i < MAXASK; i++) if (g_ask[i] == pid) { g_ask[i] = 0; asked = 1; }
            for (int i = 0; i < MAXRUN; i++) if (g_run[i].pid == pid) ended(&g_run[i], st);
        }
        if (asked) { tables(); jobs(); }
        int c;
        while (asking < MAXASK && (c = accept4(s, NULL, NULL, SOCK_CLOEXEC)) >= 0) {
            pid_t pid = fork();
            if (pid == 0) {
                signal(SIGCHLD, SIG_DFL);
                signal(SIGTERM, SIG_DFL);
                serve(c);
                shutdown(c, SHUT_RDWR);
                _exit(0);
            }
            close(c);
            if (pid > 0) { asking++; for (int i = 0; i < MAXASK; i++) if (!g_ask[i]) { g_ask[i] = pid; break; } }
        }
    }
    unlink(CRON_SOCK);
    unlink(PIDFILE);
    return 0;
}
