/* SPDX-License-Identifier: GPL-3.0-or-later */
/* init: process 1 of Banana OS, in ring 3 (docs/ABI.md, step 5). The kernel
 * starts it at boot, and again if it ever ends. It
 *   - is the parent of every process whose own parent ended, and takes the
 *     status of those that end;
 *   - starts the services /etc/rc.conf asks for (sshd=yes, sshd_port=22)
 *     and those whose file says `always` (dhcpc), but for dhcpc=no there,
 *     watches them, and starts one again that ended by itself (1 s later,
 *     then 2, 4... up to a minute);
 *   - does what it is asked: /run/init/NAME.want holds "ID up PORT" or
 *     "ID down", and a SIGHUP says to look. /run/init/NAME.state answers:
 *     "ID STATE PID PORT RESTARTS MESSAGE" (starting, up, down, failed,
 *     waiting: ended, started again soon). Only root can ask;
 *   - runs a login shell on each console that wants one: /run/init/consoles
 *     has "UID tty1 ttyS0" (kernel/vcons.c writes it, then a SIGHUP), and
 *     starts it again when it ends. If bash cannot run on tty1 or ttyS0,
 *     /run/init/consoles.broken says why: the kernel's own shell takes over;
 *   - on SIGTERM (the machine goes off) stops them all, then makes
 *     /run/init/down.
 *   - on SIGUSR2 (`service init restart`) ends: the kernel starts the init
 *     there is now, which takes the running services over.
 * What a service is: /etc/init.d/NAME.svc, else /apps/init/NAME.svc.
 *
 * The same program is `service`: service [NAME status|start|stop|restart]. */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>
#include "../terminal/termcap.h"
#include "image.h"

#define RUN     "/run/init"
#define RC_CONF "/etc/rc.conf"
#define LOG     "/var/log/init.log"
#define MAXSVC  16
#define MAXARG  24
#define STOP_MS 10000           /* SIGTERM, then this long, then SIGKILL */

enum { DOWN, STARTING, UP, STOPPING, WAITING, FAILED };
static const char* const STATE[] = { "down", "starting", "up", "stopping", "waiting", "failed" };

typedef struct {
    char name[32];
    int  st;
    int  want_up;               /* after STOPPING: start it (a restart, another port) */
    char id[32];                /* the request being answered */
    int  pid, port, restarts, backoff;
    long long t;                /* when this state began; WAITING: when to start */
    char msg[160];
    /* its file */
    char user[32], ready[128], log[128], path[128];
    int  ready_ms;
    int  once;                  /* it does a piece of work and ends: it is down then, not started again */
    char argbuf[512];
    char* argv[MAXARG];
} svc_t;

static svc_t g_svc[MAXSVC];
static int   g_n, g_off;
static volatile sig_atomic_t g_hup = 1, g_term, g_chld, g_again;

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void logf_(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char* fmt, ...) {
    char b[400], when[32];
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
    struct stat st;
    int fd = open(LOG, O_WRONLY | O_CREAT | O_APPEND | (stat(LOG, &st) == 0 && st.st_size > 256 * 1024 ? O_TRUNC : 0), 0644);
    if (fd < 0) return;
    if (write(fd, b, (size_t)n) < 0) {}
    close(fd);
}

/* (image.c's: ../repod/files.h) */
void sys_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void sys_log(const char* fmt, ...) {
    char line[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    logf_("%s", line);
}

static int read_file(const char* path, char* b, int cap) {
    int fd = open(path, O_RDONLY), n = 0, r;
    if (fd < 0) return -1;
    while (n < cap - 1 && (r = (int)read(fd, b + n, (size_t)(cap - 1 - n))) > 0) n += r;
    close(fd);
    b[n] = 0;
    return n;
}

/* a whole file at once: whoever reads it sees the old one or the new one */
static int put_file(const char* path, const char* text) {
    char tmp[200];
    snprintf(tmp, sizeof(tmp), "%s.%d", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    int n = (int)strlen(text), ok = write(fd, text, (size_t)n) == n;
    close(fd);
    if (!ok || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

static void mkdirs(const char* path) {
    char b[200];
    snprintf(b, sizeof(b), "%s", path);
    for (char* p = b + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(b, 0755); *p = '/'; }
    mkdir(b, 0755);
}

/* NAME=VALUE of /etc/rc.conf, quotes off; 1 if there */
static int rc_get(const char* key, char* out, int cap) {
    static char b[8192];
    if (read_file(RC_CONF, b, sizeof(b)) < 0) return 0;
    size_t kl = strlen(key);
    int found = 0;
    for (char *s = b, *e; s && *s; s = e) {
        e = strchr(s, '\n');
        if (e) *e++ = 0;
        while (*s == ' ' || *s == '\t') s++;
        if (strncmp(s, key, kl) || s[kl] != '=') continue;
        s += kl + 1;
        if (*s == '"' || *s == '\'') s++;
        snprintf(out, (size_t)cap, "%.*s", (int)strcspn(s, "\"' \t\r#"), s);
        found = 1;
    }
    return found;
}

static int name_ok(const char* n) {
    if (!*n || strlen(n) >= 32) return 0;
    for (; *n; n++) if (!isalnum((unsigned char)*n) && *n != '-' && *n != '_') return 0;
    return 1;
}

static int svc_file(const char* name, char* out, int cap) {
    snprintf(out, (size_t)cap, "/etc/init.d/%s.svc", name);
    if (access(out, R_OK) == 0) return 1;
    snprintf(out, (size_t)cap, "/apps/init/%s.svc", name);
    return access(out, R_OK) == 0;
}

/* the port rc.conf has for it, else its file's `port` */
static int default_port(const char* name) {
    char key[48], v[16], path[128];
    static char b[4096];
    snprintf(key, sizeof(key), "%s_port", name);
    if (rc_get(key, v, sizeof(v)) && atoi(v) > 0 && atoi(v) < 65536) return atoi(v);
    if (svc_file(name, path, sizeof(path)) && read_file(path, b, sizeof(b)) > 0) {
        char* p = !strncmp(b, "port ", 5) ? b : strstr(b, "\nport ");
        if (p) return atoi(p + (*p == '\n' ? 6 : 5));
    }
    return 0;
}

/* started at boot: /etc/rc.conf has it on, or its file says `always` and
 * /etc/rc.conf does not have it off */
static int at_boot(const char* name) {
    char v[16], path[128];
    static char b[4096];
    if (rc_get(name, v, sizeof(v))) return !strcasecmp(v, "yes");
    if (!svc_file(name, path, sizeof(path)) || read_file(path, b, sizeof(b)) <= 0) return 0;
    return !strncmp(b, "always\n", 7) || strstr(b, "\nalways\n") != NULL;
}

/* ── the services ───────────────────────────────────────────────────── */

static void tell(svc_t* s) {
    char path[80], b[300];
    snprintf(path, sizeof(path), RUN "/%s.state", s->name);
    snprintf(b, sizeof(b), "%s %s %d %d %d %s\n", s->id[0] ? s->id : "-", STATE[s->st], s->pid, s->port, s->restarts, s->msg);
    put_file(path, b);
}

static void set(svc_t* s, int st, const char* msg) {
    s->st = st;
    s->t = now_ms();
    snprintf(s->msg, sizeof(s->msg), "%s", msg ? msg : "");
    tell(s);
}

static svc_t* svc(const char* name) {
    for (int i = 0; i < g_n; i++) if (!strcmp(g_svc[i].name, name)) return &g_svc[i];
    if (g_n >= MAXSVC || !name_ok(name)) return NULL;
    svc_t* s = &g_svc[g_n++];
    memset(s, 0, sizeof(*s));
    snprintf(s->name, sizeof(s->name), "%s", name);
    return s;
}

static int split(char* line, char** v, int cap) {
    int n = 0;
    while (n < cap - 1) {
        while (*line == ' ' || *line == '\t') line++;
        if (!*line) break;
        if (line[0] == '"' && line[1] == '"') { v[n++] = line + 2; line += 2; if (*line) *line++ = 0; continue; }
        v[n++] = line;
        while (*line && *line != ' ' && *line != '\t') line++;
        if (*line) *line++ = 0;
    }
    v[n] = NULL;
    return n;
}

static void owned(const char* path, const char* mode, const char* user) {
    struct passwd* pw = user ? getpwnam(user) : NULL;
    if (user && !pw) logf_("%s: no user %s", path, user);
    if (chown(path, pw ? pw->pw_uid : 0, pw ? pw->pw_gid : 0) != 0) {}
    if (mode) chmod(path, (mode_t)strtol(mode, NULL, 8));
}

static int copy(const char* from, const char* to) {
    int in = open(from, O_RDONLY), r;
    if (in < 0) return -1;
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) { close(in); return -1; }
    char b[4096];
    while ((r = (int)read(in, b, sizeof(b))) > 0) if (write(out, b, (size_t)r) != r) { r = -1; break; }
    close(in);
    close(out);
    return r;
}

static int dir_empty(const char* path) {
    DIR* d = opendir(path);
    if (!d) return 0;
    struct dirent* e;
    int n = 0;
    while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    closedir(d);
    return n == 0;
}

/* signals as a new program wants them */
static void child_signals(void) {
    sigset_t none;
    signal(SIGHUP, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGUSR2, SIG_DFL);
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
}

static void child_files(const char* log) {
    int fd = open("/dev/null", O_RDWR), l = log && *log ? open(log, O_WRONLY | O_CREAT | O_APPEND, 0644) : -1;
    if (l < 0) l = fd;
    dup2(fd, 0);
    dup2(l, 1);
    dup2(l, 2);
    if (l > 2) close(l);
    if (fd > 2) close(fd);
}

static void con_wanted(void);
static int  con_run(void);

/* runs a command to its end; its exit status. The consoles' shells do not
 * wait for it (ssh-keygen takes seconds at the first start) */
static int run(const char* path, char** argv) {
    int st = -1;
    pid_t p = fork();
    if (p < 0) return -1;
    if (!p) {
        child_signals();
        child_files(LOG);
        execv(path, argv);
        _exit(127);
    }
    for (pid_t r; (r = waitpid(p, &st, WNOHANG)) == 0 || (r < 0 && errno == EINTR);) {
        if (!g_off) { con_wanted(); con_run(); }
        usleep(20000);
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

/* Reads the service's file and does what it asks before a start. fresh:
 * asked for (its `fresh` logs begin again). 0, or -1 with s->msg */
static int prepare(svc_t* s, int fresh) {
    static char b[4096];
    char path[128], *v[MAXARG];
    snprintf(s->user, sizeof(s->user), "root");
    s->ready[0] = s->log[0] = s->path[0] = 0;
    s->argv[0] = NULL;
    s->ready_ms = 15000;
    s->once = 0;
    if (!svc_file(s->name, path, sizeof(path)) || read_file(path, b, sizeof(b)) <= 0) {
        snprintf(s->msg, sizeof(s->msg), "no such service");
        return -1;
    }
    for (char *l = b, *e; l && *l; l = e) {
        e = strchr(l, '\n');
        if (e) *e++ = 0;
        if (*l == '#') continue;
        if (!strcmp(l, "once")) { s->once = 1; continue; }
        if (!strncmp(l, "exec ", 5)) {                  /* exec PROGRAM ARGV0 ARGS..., %p the port */
            int o = 0, cap = (int)sizeof(s->argbuf);
            for (char* p = l + 5; *p && o < cap - 8; p++) {
                if (p[0] == '%' && p[1] == 'p') { o += snprintf(s->argbuf + o, (size_t)(cap - o), "%d", s->port); p++; }
                else s->argbuf[o++] = *p;
            }
            s->argbuf[o] = 0;
            if (split(s->argbuf, v, MAXARG) < 2) continue;
            snprintf(s->path, sizeof(s->path), "%s", v[0]);
            memcpy(s->argv, v + 1, sizeof(char*) * (MAXARG - 1));
            /* (an argument with a space in it: '_' stands for it in "Listen_%p") */
            for (int i = 1; s->argv[i]; i++) if (!strncmp(s->argv[i], "Listen_", 7)) s->argv[i][6] = ' ';
            continue;
        }
        int n = split(l, v, MAXARG);
        if (n < 2) continue;
        if (!strcmp(v[0], "need") && access(v[1], X_OK) != 0) {
            snprintf(s->msg, sizeof(s->msg), "%s is not installed (%s)", n > 2 ? v[2] : s->name, v[1]);
            return -1;
        }
        if (!strcmp(v[0], "user")) snprintf(s->user, sizeof(s->user), "%s", v[1]);
        else if (!strcmp(v[0], "ready")) { snprintf(s->ready, sizeof(s->ready), "%s", v[1]); if (n > 2) s->ready_ms = atoi(v[2]) * 1000; }
        else if (!strcmp(v[0], "dir")) { mkdirs(v[1]); if (n > 2) owned(v[1], v[2], n > 3 ? v[3] : NULL); }
        else if (!strcmp(v[0], "log") || !strcmp(v[0], "fresh")) {      /* log|fresh PATH MODE USER */
            int again = !strcmp(v[0], "fresh") && fresh;
            if (again || access(v[1], F_OK) != 0) {
                int fd = open(v[1], O_WRONLY | O_CREAT | O_TRUNC, 0600);
                if (fd >= 0) close(fd);
                owned(v[1], n > 2 ? v[2] : "0644", n > 3 ? v[3] : NULL);
            }
            if (!s->log[0]) snprintf(s->log, sizeof(s->log), "%s", v[1]);
        }
        else if (!strcmp(v[0], "new") && n > 2) { if (access(v[1], F_OK) != 0) copy(v[2], v[1]); }     /* new PATH FROM */
        else if (!strcmp(v[0], "welcome") && n > 3) {                   /* welcome FOLDER NAME FROM: when it is empty */
            if (dir_empty(v[1])) { char t[200]; snprintf(t, sizeof(t), "%s/%s", v[1], v[2]); copy(v[3], t); }
        }
        else if (!strcmp(v[0], "make") && n > 3 && access(v[1], F_OK) != 0) {     /* make PATH PROGRAM ARGV... */
            int rc = run(v[2], v + 3);
            if (rc != 0 || access(v[1], F_OK) != 0) {
                snprintf(s->msg, sizeof(s->msg), "could not make %s (%s: %d)", v[1], v[3], rc);
                return -1;
            }
        }
        else if (!strcmp(v[0], "mode") && n > 2) { if (access(v[1], F_OK) == 0) owned(v[1], v[2], n > 3 ? v[3] : NULL); }
    }
    if (!s->path[0]) { snprintf(s->msg, sizeof(s->msg), "%s has no exec line", path); return -1; }
    return 0;
}

static void last_line(const char* path, char* out, int cap) {
    char b[1024];
    out[0] = 0;
    int fd = *path ? open(path, O_RDONLY) : -1;
    if (fd < 0) return;
    off_t end = lseek(fd, 0, SEEK_END);
    lseek(fd, end > (off_t)sizeof(b) - 1 ? end - ((off_t)sizeof(b) - 1) : 0, SEEK_SET);
    int n = (int)read(fd, b, sizeof(b) - 1);
    close(fd);
    while (n > 0 && isspace((unsigned char)b[n - 1])) n--;
    if (n <= 0) return;
    b[n] = 0;
    char* l = strrchr(b, '\n');
    snprintf(out, (size_t)cap, "%s", l ? l + 1 : b);
}

static void start(svc_t* s, int fresh) {
    s->pid = 0;
    if (prepare(s, fresh) != 0) {
        char m[160];
        snprintf(m, sizeof(m), "%s", s->msg);
        logf_("%s: %s", s->name, m);
        set(s, FAILED, m);
        return;
    }
    struct passwd* pw = getpwnam(s->user);
    if (!pw) { snprintf(s->msg, sizeof(s->msg), "no user %s", s->user); logf_("%s: %s", s->name, s->msg); char m[160]; strcpy(m, s->msg); set(s, FAILED, m); return; }
    if (s->ready[0]) unlink(s->ready);
    pid_t p = fork();
    if (p < 0) { set(s, FAILED, strerror(errno)); return; }
    if (!p) {
        setsid();
        child_signals();
        child_files(s->log);
        if (chdir("/") != 0) {}
        umask(022);
        if (pw->pw_uid && (initgroups(s->user, pw->pw_gid) != 0 || setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0)) _exit(126);
        execv(s->path, s->argv);
        _exit(127);
    }
    s->pid = p;
    set(s, s->once ? UP : STARTING, "");
}

static void stop(svc_t* s) {
    if (s->pid > 0) kill(s->pid, SIGTERM);
    set(s, STOPPING, "");
}

/* its process ended */
static void ended(svc_t* s, int st) {
    char why[160], line[120];
    int pid = s->pid;
    if (WIFSIGNALED(st)) snprintf(why, sizeof(why), "ended by signal %d", WTERMSIG(st));
    else snprintf(why, sizeof(why), "ended (exit status %d)", WEXITSTATUS(st));
    s->pid = 0;
    if (s->st == STOPPING) {
        logf_("%s: stopped", s->name);
        if (s->want_up) { s->want_up = 0; start(s, 1); }
        else set(s, DOWN, "");
        return;
    }
    kill(-pid, SIGKILL);                                /* (what it left of its own: they keep its port) */
    last_line(s->log, line, sizeof(line));
    if (s->once) {
        logf_("%s: %s", s->name, why);
        if (WIFEXITED(st) && !WEXITSTATUS(st)) set(s, DOWN, "");
        else set(s, FAILED, line[0] ? line : why);
        return;
    }
    if (s->st == STARTING && !s->restarts) {            /* asked for, and it does not start: said, not tried again */
        logf_("%s: does not start: %s - %s", s->name, why, line);
        set(s, FAILED, line[0] ? line : why);
        return;
    }
    if (s->st == UP && now_ms() - s->t > 60000) s->backoff = 0;
    s->backoff = s->backoff ? (s->backoff < 30 ? s->backoff * 2 : 60) : 1;
    s->restarts++;
    logf_("%s: process %d %s - started again in %d s", s->name, pid, why, s->backoff);
    set(s, WAITING, why);
    s->t = now_ms() + s->backoff * 1000;
}

/* ── the consoles' shells ───────────────────────────────────────────── */

/* who is logged in, for `who` and the like: /var/run/utmp (sshd adds its own).
 * line: the console's name, or ":0", the desktop */
#define UTMP "/var/run/utmp"
#define WTMP "/var/log/wtmp"                 /* ... and was, for `last`: the C library adds each record (pututxline) */
static void log_in(const char* line, int pid, uid_t uid, int in) {
    struct utmpx u;
    struct timeval tv;
    struct passwd* pw = in ? getpwuid(uid) : NULL;
    size_t n = strlen(line);
    memset(&u, 0, sizeof(u));
    u.ut_type = in ? USER_PROCESS : DEAD_PROCESS;
    u.ut_pid = pid;
    snprintf(u.ut_line, sizeof(u.ut_line), "%s", line);
    memcpy(u.ut_id, line + (n > sizeof(u.ut_id) ? n - sizeof(u.ut_id) : 0), n > sizeof(u.ut_id) ? sizeof(u.ut_id) : n);
    if (pw) snprintf(u.ut_user, sizeof(u.ut_user), "%s", pw->pw_name);
    gettimeofday(&tv, NULL);
    u.ut_tv.tv_sec = tv.tv_sec;
    u.ut_tv.tv_usec = tv.tv_usec;
    setutxent();
    pututxline(&u);
    endutxent();
}

static void log_system(int type, const char* user, time_t t) {
    struct utmpx u;
    struct utsname un;
    memset(&u, 0, sizeof(u));
    u.ut_type = (short)type;
    strcpy(u.ut_line, "~");
    strcpy(u.ut_id, "~~");
    strcpy(u.ut_user, user);
    if (uname(&un) == 0) snprintf(u.ut_host, sizeof(u.ut_host), "%s", un.release);
    u.ut_tv.tv_sec = t;
    setutxent();
    pututxline(&u);
    endutxent();
}

/* the computer started: nobody is logged in */
static void log_boot(void) {
    struct timeval tv;
    struct timespec up;
    struct stat st;
    mkdirs("/var/log");
    if (stat(WTMP, &st) == 0 && st.st_size > 1 << 20) rename(WTMP, WTMP ".1");
    if (stat(WTMP, &st) != 0) { put_file(WTMP, ""); chmod(WTMP, 0644); }
    mkdirs("/var/run");
    put_file(UTMP, "");
    chmod(UTMP, 0644);
    gettimeofday(&tv, NULL);
    clock_gettime(CLOCK_BOOTTIME, &up);
    log_system(BOOT_TIME, "reboot", tv.tv_sec - up.tv_sec);
}

#define SHELL "/bin/bash"
typedef struct {
    char tty[8];
    int  pid, want, quick;      /* quick: shells in a row that ended right after they started */
    long long t, next;          /* when it started; when it may start again */
} con_t;
static con_t g_con[8];
static int   g_ncon, g_con_broken;
static uid_t g_con_uid, g_desk_uid;
static int   g_desk;            /* the desktop is on, g_desk_uid's */

static con_t* con(const char* tty) {
    for (int i = 0; i < g_ncon; i++) if (!strcmp(g_con[i].tty, tty)) return &g_con[i];
    if (g_ncon >= (int)(sizeof(g_con) / sizeof(g_con[0])) || strlen(tty) >= sizeof(g_con[0].tty) || !name_ok(tty)) return NULL;
    con_t* c = &g_con[g_ncon++];
    memset(c, 0, sizeof(*c));
    strcpy(c->tty, tty);
    return c;
}

/* which runs where: for the next init, should this one end */
static void con_note(void) {
    char b[256];
    int n = 0;
    b[0] = 0;
    for (int i = 0; i < g_ncon; i++) if (g_con[i].pid) n += snprintf(b + n, sizeof(b) - (size_t)n, "%s %d\n", g_con[i].tty, g_con[i].pid);
    put_file(RUN "/consoles.run", b);
}

/* started by the boot menu's "Test this computer's hardware": the first shell
 * on the screen runs it (apps/hwtest), once */
static int hw_test(const char* tty) {
    static int done;
    char b[512];
    if (done || strcmp(tty, "tty1") || read_file("/proc/cmdline", b, sizeof(b)) <= 0 || !strstr(b, " hwtest")) return 0;
    return done = 1;
}

static void con_child(const char* tty, int test) {
    char path[24], home[128], user[64], logname[64], shell[] = "SHELL=" SHELL;
    char* env[] = { home, user, logname, "PATH=/usr/local/bin:/bin:/usr/bin:/apps", "CONFIG_SITE=/apps/libc-dev/config.site", "LANG=C.UTF-8", shell, "TMPDIR=/tmp",
                    "TERM=xterm-256color", "TERMCAP=" TERMCAP_XTERM, NULL };
    char* argv[] = { "-bash", NULL, NULL, NULL };       /* (a login shell: /etc/profile, ~/.bash_profile) */
    if (test) { argv[1] = "-c"; argv[2] = "/bin/hwtest; exec " SHELL " -l"; }
    struct passwd* pw = getpwuid(g_con_uid);
    snprintf(path, sizeof(path), "/dev/%s", tty);
    setsid();
    child_signals();
    int fd = open(path, O_RDWR | O_NOCTTY);
    if (pw && (chown(path, pw->pw_uid, pw->pw_gid) != 0 || chmod(path, 0600) != 0)) {}     /* (an older kernel: nobody's) */
    if (fd < 0 || ioctl(fd, TIOCSCTTY, 1) != 0) _exit(125);
    for (int i = 0; i < 3; i++) dup2(fd, i);
    if (fd > 2) close(fd);
    snprintf(home, sizeof(home), "HOME=%s", pw && pw->pw_dir[0] ? pw->pw_dir : "/");
    snprintf(user, sizeof(user), "USER=%s", pw ? pw->pw_name : "?");
    snprintf(logname, sizeof(logname), "LOGNAME=%s", pw ? pw->pw_name : "?");
    umask(022);
    if (!pw || initgroups(pw->pw_name, pw->pw_gid) != 0 || setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0) _exit(126);
    if (chdir(home + 5) != 0 && chdir("/") != 0) {}
    execve(SHELL, argv, env);
    dprintf(2, "init: cannot start %s: %s\r\n", SHELL, strerror(errno));
    _exit(127);
}

static void con_start(con_t* c) {
    int test = hw_test(c->tty);
    pid_t p = fork();
    if (!p) con_child(c->tty, test);
    c->t = now_ms();
    if (p < 0) { logf_("%s: %s", c->tty, strerror(errno)); c->next = c->t + 5000; return; }
    c->pid = p;
    log_in(c->tty, p, g_con_uid, 1);
    con_note();
}

/* its shell ended: another at once, unless they keep ending right away (a
 * broken ~/.bashrc...) */
static void con_ended(con_t* c, int st) {
    long long t = now_ms();
    char path[24], why[96];
    int first = !strcmp(c->tty, "tty1") || !strcmp(c->tty, "ttyS0");
    log_in(c->tty, c->pid, 0, 0);
    c->pid = 0;
    c->quick = t - c->t < 2000 ? c->quick + 1 : 0;
    c->next = c->quick >= 3 ? t + 10000 : t;
    con_note();
    snprintf(path, sizeof(path), "/dev/%s", c->tty);
    int fd = open(path, O_RDWR | O_NOCTTY);
    if (fd >= 0) {
        tcflush(fd, TCIFLUSH);
        if (c->quick >= 3) dprintf(fd, "\r\ninit: the shell keeps ending - starting it again in 10 seconds\r\n");
        close(fd);
    }
    if (c->quick < 3) return;
    if (WIFEXITED(st) && WEXITSTATUS(st) >= 125 && WEXITSTATUS(st) <= 127) snprintf(why, sizeof(why), "bash cannot start (%d)", WEXITSTATUS(st));
    else snprintf(why, sizeof(why), "bash ends as soon as it starts");
    logf_("%s: %s", c->tty, why);
    if (first && !g_con_broken) { g_con_broken = 1; put_file(RUN "/consoles.broken", why); }
}

/* what /run/init/consoles asks for */
static void con_wanted(void) {
    char b[128], *v[MAXARG];
    if (read_file(RUN "/consoles", b, sizeof(b)) <= 0) return;
    b[strcspn(b, "\n")] = 0;
    int n = split(b, v, MAXARG);
    if (n < 1) return;
    g_con_uid = (uid_t)strtoul(v[0], NULL, 10);
    for (int i = 0; i < g_ncon; i++) g_con[i].want = 0;
    int desk = 0;
    for (int i = 1; i < n; i++) {
        if (!strcmp(v[i], ":0")) { desk = 1; continue; }
        con_t* c = con(v[i]);
        if (c) c->want = 1;
    }
    if (desk != g_desk || (desk && g_desk_uid != g_con_uid)) log_in(":0", 1, g_con_uid, desk);
    g_desk = desk;
    g_desk_uid = g_con_uid;
}

/* starts those that are due; ms to the next look, 0: none */
static int con_run(void) {
    int soon = 0;
    for (int i = 0; i < g_ncon; i++) {
        con_t* c = &g_con[i];
        if (!c->want || c->pid || g_con_broken) continue;
        if (now_ms() >= c->next) con_start(c);
        if (!c->pid) soon = 100;
    }
    return soon;
}

/* the shells the last init started */
static void con_take_over(void) {
    char b[256], tty[8];
    int pid, at;
    if (read_file(RUN "/consoles.run", b, sizeof(b)) <= 0) return;
    for (char* p = b; sscanf(p, "%7s %d %n", tty, &pid, &at) == 2; p += at) {
        con_t* c = con(tty);
        if (c && kill(pid, 0) == 0) { c->pid = pid; c->t = now_ms(); }
    }
}

static void reap(void) {
    int st;
    pid_t p;
    while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
        for (int i = 0; i < g_n; i++) if (g_svc[i].pid == p) { ended(&g_svc[i], st); break; }
        for (int i = 0; i < g_ncon; i++) if (g_con[i].pid == p) { con_ended(&g_con[i], st); break; }
    }
}

static int asked(svc_t* s, const char* id, int up, int port) {
    snprintf(s->id, sizeof(s->id), "%s", id);
    if (up) {
        if (port <= 0) port = default_port(s->name);
        if (s->st == UP && port == s->port) { tell(s); return 0; }
        int busy = s->st == UP || s->st == STARTING || s->st == STOPPING;
        s->port = port;
        s->restarts = s->backoff = 0;
        if (busy) { s->want_up = 1; if (s->st != STOPPING) stop(s); else tell(s); }
        else start(s, 1);
    } else {
        s->want_up = 0;
        if (s->st == UP || s->st == STARTING) stop(s);
        else if (s->st != STOPPING) set(s, DOWN, "");
        else tell(s);
    }
    return 0;
}

static void requests(void) {
    DIR* d = opendir(RUN);
    if (!d) return;
    struct dirent* e;
    char names[MAXSVC][32];
    int n = 0;
    while ((e = readdir(d)) && n < MAXSVC) {
        size_t l = strlen(e->d_name);
        if (l > 5 && l < 37 && !strcmp(e->d_name + l - 5, ".want")) snprintf(names[n++], 32, "%.*s", (int)l - 5, e->d_name);
    }
    closedir(d);
    for (int i = 0; i < n; i++) {
        char path[80], b[128], id[32], what[16];
        int port = 0;
        snprintf(path, sizeof(path), RUN "/%s.want", names[i]);
        if (read_file(path, b, sizeof(b)) <= 0) continue;
        svc_t* s = svc(names[i]);
        if (!s || sscanf(b, "%31s %15s %d", id, what, &port) < 2 || !strcmp(id, s->id)) continue;
        asked(s, id, !strcmp(what, "up"), port);
    }
}

/* the services there are: the .svc files' names */
static int list(char names[][32], int cap) {
    static const char* const DIRS[] = { "/etc/init.d", "/apps/init" };
    int n = 0;
    for (int k = 0; k < 2; k++) {
        DIR* d = opendir(DIRS[k]);
        struct dirent* e;
        while (d && (e = readdir(d)) && n < cap) {
            size_t l = strlen(e->d_name);
            if (l < 5 || l > 35 || strcmp(e->d_name + l - 4, ".svc")) continue;
            char nm[32];
            snprintf(nm, sizeof(nm), "%.*s", (int)l - 4, e->d_name);
            int have = !name_ok(nm);
            for (int i = 0; i < n; i++) if (!strcmp(names[i], nm)) have = 1;
            if (!have) snprintf(names[n++], 32, "%s", nm);
        }
        if (d) closedir(d);
    }
    return n;
}

/* the state the last init left (it ended, and the kernel started it again) */
static int take_over(void) {
    char names[MAXSVC][32];
    int n = list(names, MAXSVC), any = 0;
    for (int i = 0; i < n; i++) {
        char path[80], b[300], id[32], st[16];
        int pid, port, re;
        snprintf(path, sizeof(path), RUN "/%s.state", names[i]);
        if (read_file(path, b, sizeof(b)) <= 0 || sscanf(b, "%31s %15s %d %d %d", id, st, &pid, &port, &re) < 5) continue;
        any = 1;
        svc_t* s = svc(names[i]);
        if (!s) continue;
        snprintf(s->id, sizeof(s->id), "%s", id);
        s->port = port;
        s->restarts = re;
        if (prepare(s, 0) != 0 || !strcmp(st, "down") || !strcmp(st, "failed")) { s->st = DOWN; continue; }
        if (pid > 0 && kill(pid, 0) == 0) { s->pid = pid; set(s, !strcmp(st, "stopping") ? STOPPING : UP, ""); logf_("%s: process %d taken over", s->name, pid); }
        else start(s, 0);
    }
    return any;
}

/* those to start at boot. again: only those the last init did not know (a
 * service that came with an update of this one) */
static void boot(int again) {
    char names[MAXSVC][32], path[80];
    int n = list(names, MAXSVC);
    for (int i = 0; i < n; i++) {
        snprintf(path, sizeof(path), RUN "/%s.state", names[i]);
        if (!at_boot(names[i]) || (again && access(path, F_OK) == 0)) continue;
        svc_t* s = svc(names[i]);
        if (s) asked(s, "boot", 1, 0);
    }
}

static void on_signal(int sig) {
    if (sig == SIGHUP) g_hup = 1;
    else if (sig == SIGTERM) g_term = 1;
    else if (sig == SIGUSR2) g_again = 1;
    else g_chld = 1;
}

/* a folder and all that is in it, links not followed */
static void remove_all(const char* path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) { unlink(path); return; }
    DIR* d = opendir(path);
    for (struct dirent* e; d && (e = readdir(d)) != NULL; ) {
        char b[PATH_MAX];
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(b, sizeof(b), "%s/%s", path, e->d_name) < (int)sizeof(b)) remove_all(b);
    }
    if (d) closedir(d);
    rmdir(path);
}

/* /tmp starts empty, as on other Unix systems: what is in it are the pipes,
 * sockets and half-written files of programs that no longer run - and in the
 * way of new ones with the same number ("make: jobserver mkfifo: File
 * exists", after the power was cut). Set aside at once, removed by a process
 * of its own: nothing waits for it, however much there is. */
#define OLD_TMP "/var/old-tmp"
static void empty_tmp(void) {
    char to[64];
    struct stat st;
    int any = 0;
    DIR* d = opendir("/tmp");
    for (struct dirent* e; d && !any && (e = readdir(d)) != NULL; ) any = strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
    if (d) closedir(d);
    if (any && lstat("/tmp", &st) == 0 && S_ISDIR(st.st_mode)) {
        mkdirs(OLD_TMP);
        chmod(OLD_TMP, 0700);
        snprintf(to, sizeof(to), OLD_TMP "/%lld", (long long)time(NULL));
        if (rename("/tmp", to) != 0) logf_("init: /tmp could not be emptied: %s", strerror(errno));
        else {
            mkdir("/tmp", 0777);
            if (chown("/tmp", st.st_uid, st.st_gid) != 0 || chmod("/tmp", st.st_mode & 07777) != 0) logf_("init: /tmp: %s", strerror(errno));
        }
    }
    if (access(OLD_TMP, F_OK) != 0) return;      /* (also what a boot before did not finish) */
    if (fork() == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        nice(10);
        remove_all(OLD_TMP);
        _exit(0);
    }
}

static void init_main(void) {
    struct sigaction sa;
    sigset_t block, none;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigemptyset(&block);
    sigaddset(&block, SIGHUP);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGCHLD);
    sigaddset(&block, SIGUSR2);
    sigemptyset(&none);
    sigprocmask(SIG_BLOCK, &block, NULL);
    umask(022);
    mkdirs(RUN);
    mkdirs("/var/log");
    logf_("init: started");
    if (access(RUN "/apps", F_OK) != 0) {            /* (not when it was only started again) */
        empty_tmp();
        log_boot();
        unlink("/run/update/state");                 /* (an update's: done, or cut short by the restart) */
    }
    image_apps();
    put_file(RUN "/apps", "");                       /* (the kernel's start waits for it, */
    for (int i = 0; i < 12000 && access(RUN "/go", F_OK) != 0; i++) usleep(5000);      /* and it for this: kernel/svc.c) */
    con_take_over();
    boot(take_over());
    for (;;) {
        g_chld = 0;
        reap();
        if (g_hup && !g_off) { g_hup = 0; con_wanted(); requests(); }
        if (g_again && !g_off) { logf_("init: ends, to be started again"); exit(0); }
        if (g_term && !g_off) {
            g_off = 1;
            logf_("init: the system goes down");
            log_system(RUN_LVL, "shutdown", time(NULL));
            for (int i = 0; i < g_n; i++) asked(&g_svc[i], "off", 0, 0);
        }
        int soon = g_off ? 0 : con_run(), busy = 0;     /* ms to the next look; 0: until a signal */
        for (int i = 0; i < g_n; i++) {
            svc_t* s = &g_svc[i];
            long long t = now_ms();
            if (s->st == STARTING) {
                soon = 10;
                if (!s->ready[0] || access(s->ready, F_OK) == 0) {
                    prepare(s, 0);                      /* (the files its first start made: their modes) */
                    if (s->port) logf_("%s: up, process %d, port %d", s->name, s->pid, s->port);
                    else logf_("%s: up, process %d", s->name, s->pid);
                    set(s, UP, "");
                } else if (t - s->t > s->ready_ms) {
                    char m[80];
                    snprintf(m, sizeof(m), "it did not start listening in %d s", s->ready_ms / 1000);
                    logf_("%s: %s", s->name, m);
                    kill(-s->pid, SIGKILL);
                    kill(s->pid, SIGKILL);
                    s->restarts = 0;
                    s->want_up = 0;
                    s->pid = 0;
                    set(s, FAILED, m);
                }
            } else if (s->st == STOPPING) {
                busy = 1;
                soon = 10;
                if (s->pid <= 0) { int up = s->want_up; s->want_up = 0; if (up) start(s, 1); else set(s, DOWN, ""); }
                else if (t - s->t > STOP_MS) {
                    logf_("%s: did not end on SIGTERM: killed", s->name);
                    kill(-s->pid, SIGKILL);
                    kill(s->pid, SIGKILL);
                    s->t = t;
                }
            } else if (s->st == WAITING) {
                if (t >= s->t) start(s, 0);
                if (!soon) soon = 100;
            }
        }
        if (g_off && !busy) { put_file(RUN "/down", "down\n"); soon = 0; g_off = 2; }
        if (soon) {
            sigset_t pend;
            sigpending(&pend);
            if (sigismember(&pend, SIGCHLD) || sigismember(&pend, SIGHUP) || sigismember(&pend, SIGTERM) || sigismember(&pend, SIGUSR2)) sigsuspend(&none);
            else usleep((unsigned)soon * 1000);
        } else sigsuspend(&none);
    }
}

/* ── service ────────────────────────────────────────────────────────── */

static int show(const char* name) {
    char path[80], b[300], st[16] = "down";
    int pid = 0, port = 0, re = 0, at = 0;
    snprintf(path, sizeof(path), RUN "/%s.state", name);
    if (read_file(path, b, sizeof(b)) > 0) sscanf(b, "%*s %15s %d %d %d %n", st, &pid, &port, &re, &at);
    if (at) b[strcspn(b, "\n")] = 0;
    printf("%-10s %-9s", name, st);
    if (pid > 0) printf(" process %d", pid);
    if (pid > 0 && port) printf(", port %d", port);
    if (re) printf(", started again %d time%s", re, re == 1 ? "" : "s");
    if (at && b[at]) printf(" - %s", b + at);
    printf("%s\n", at_boot(name) ? " (starts at boot)" : "");
    return strcmp(st, "up") != 0;
}

static int ask(const char* name, int up, int port) {
    char path[80], b[300], id[32], got[32], st[16];
    int at = 0;
    snprintf(id, sizeof(id), "%d.%lld", (int)getpid(), now_ms());
    snprintf(b, sizeof(b), "%s %s %d\n", id, up ? "up" : "down", port);
    snprintf(path, sizeof(path), RUN "/%s.want", name);
    if (put_file(path, b) != 0 || kill(1, SIGHUP) != 0) {
        fprintf(stderr, "service: %s\n", errno == EACCES || errno == EPERM ? "only root can (doas service ...)" : strerror(errno));
        return 1;
    }
    snprintf(path, sizeof(path), RUN "/%s.state", name);
    for (long long t0 = now_ms(); now_ms() - t0 < 90000; usleep(10000)) {
        if (read_file(path, b, sizeof(b)) <= 0 || sscanf(b, "%31s %15s %*d %*d %*d %n", got, st, &at) < 2 || strcmp(got, id)) continue;
        if (!strcmp(st, "failed")) { b[strcspn(b, "\n")] = 0; fprintf(stderr, "service: %s: %s\n", name, at ? b + at : st); return 1; }
        if (!strcmp(st, up ? "up" : "down")) return 0;
    }
    fprintf(stderr, "service: %s: no answer from init\n", name);
    return 1;
}

static int service_main(int argc, char** argv) {
    char names[MAXSVC][32], path[128];
    if (argc == 1 || (argc == 2 && !strcmp(argv[1], "--status-all"))) {
        int n = list(names, MAXSVC);
        for (int i = 0; i < n; i++) show(names[i]);
        return 0;
    }
    if (argc != 3) { fprintf(stderr, "usage: service [NAME status|start|stop|restart]\n"); return 2; }
    const char *name = argv[1], *what = argv[2];
    if (!strcmp(name, "init") && !strcmp(what, "restart")) {
        if (kill(1, SIGUSR2) == 0) return 0;
        fprintf(stderr, "service: %s\n", errno == EPERM ? "only root can (doas service ...)" : strerror(errno));
        return 1;
    }
    if (!name_ok(name) || !svc_file(name, path, sizeof(path))) { fprintf(stderr, "service: no service %s\n", name); return 1; }
    if (!strcmp(what, "status")) return show(name);
    if (!strcmp(what, "start")) return ask(name, 1, 0);
    if (!strcmp(what, "stop")) return ask(name, 0, 0);
    if (!strcmp(what, "restart")) { int r = ask(name, 0, 0); return r ? r : ask(name, 1, 0); }
    fprintf(stderr, "usage: service [NAME status|start|stop|restart]\n");
    return 2;
}

int main(int argc, char** argv) {
    if (getpid() == 1) { init_main(); return 0; }
    const char* me = argv[0] ? strrchr(argv[0], '/') : NULL;
    me = me ? me + 1 : argv[0] ? argv[0] : "";
    if (!strcmp(me, "init")) { fprintf(stderr, "init: only the system starts it (see `service`)\n"); return 1; }
    return service_main(argc, argv);
}
