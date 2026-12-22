/* SPDX-License-Identifier: GPL-3.0-or-later */
/* passwd, adduser (useradd), deluser (userdel), usermod and lsusers. The
 * accounts are lines of /etc/passwd and /etc/group, which only root may
 * write: run by another user, a change goes through doas. A password is
 * set by the system (auth), which checks who asks and hashes it. */
#include <banana.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define PASSWD   "/etc/passwd"
#define GROUP    "/etc/group"
#define SHADOW   "/etc/shadow"
#define USERS    32                    /* (the kernel's: kernel/users.h) */
#define NAME_CAP 32
#define UID_FIRST 1000
#define UID_LAST  59999
#define PASSWORD_MIN 4

static const char* me;
static int g_argc;
static char** g_argv;

static int fail(const char* fmt, ...) {
    va_list ap;
    fprintf(stderr, "%s: ", me);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return 1;
}
static int usage(const char* s) { fprintf(stderr, "usage: %s\n", s); return 2; }

/* root, or the whole command again by doas (it does not come back) */
static int need_root(void) {
    if (geteuid() == 0) return 0;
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

/* ── the files ── */

static char* slurp(const char* path) {
    size_t n = 0, cap = 4096;
    char* t = malloc(cap);
    FILE* f = fopen(path, "r");
    if (!t || !f) { free(t); if (f) fclose(f); return NULL; }
    for (size_t r; (r = fread(t + n, 1, cap - n - 1, f)) > 0;) {
        n += r;
        if (cap - n < 2) {
            char* b = realloc(t, cap *= 2);
            if (!b) { free(t); fclose(f); return NULL; }
            t = b;
        }
    }
    t[n] = 0;
    int bad = ferror(f);
    fclose(f);
    if (bad) { free(t); return NULL; }
    return t;
}

/* field k of a ':' line, cut at the line's end */
static const char* field(const char* line, int k, char* out, size_t cap) {
    out[0] = 0;
    for (; k > 0; k--) {
        line += strcspn(line, ":\n");
        if (*line != ':') return out;
        line++;
    }
    snprintf(out, cap, "%.*s", (int)strcspn(line, ":\n"), line);
    return out;
}

static const char* next(const char* line) { line += strcspn(line, "\n"); return *line ? line + 1 : line; }

/* the line of text whose first field is key */
static const char* find(const char* text, const char* key) {
    size_t n = strlen(key);
    for (const char* l = text; l && *l; l = next(l)) if (!strncmp(l, key, n) && l[n] == ':') return l;
    return NULL;
}

/* path with key's line replaced by line (NULL: removed; a new key: added at
 * the end). A new file, then renamed: whole, or as it was. */
static int put_line(const char* path, const char* key, const char* line, mode_t mode) {
    char tmp[64];
    char* t = slurp(path);
    if (!t) return fail("%s: %s", path, strerror(errno));
    const char* old = find(t, key);
    const char* rest = old ? next(old) : t + strlen(t);
    size_t before = (size_t)((old ? old : rest) - t);
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    FILE* f = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (!f) { int e = errno; if (fd >= 0) close(fd); free(t); return fail("%s: %s", tmp, strerror(e)); }
    fwrite(t, 1, before, f);
    if (line) fprintf(f, "%s%s\n", before && t[before - 1] != '\n' ? "\n" : "", line);
    fputs(rest, f);
    int bad = fflush(f) != 0 || ferror(f) || fchmod(fileno(f), mode) != 0;
    bad |= fclose(f) != 0;
    free(t);
    if (bad || rename(tmp, path) != 0) { int e = errno; unlink(tmp); return fail("%s could not be written: %s", path, strerror(e)); }
    return 0;
}

/* ── users ── */

typedef struct { char name[NAME_CAP], full[64], home[64], shell[48]; long uid, gid; } user_t;

static void parse(const char* l, user_t* u) {
    char id[16];
    field(l, 0, u->name, sizeof(u->name));
    u->uid = strtol(field(l, 2, id, sizeof(id)), NULL, 10);
    u->gid = strtol(field(l, 3, id, sizeof(id)), NULL, 10);
    field(l, 4, u->full, sizeof(u->full));
    field(l, 5, u->home, sizeof(u->home));
    field(l, 6, u->shell, sizeof(u->shell));
}

static int person(const user_t* u) {
    return u->uid >= UID_FIRST && u->uid <= UID_LAST && !strstr(u->shell, "nologin") && !strstr(u->shell, "false");
}

static int get_user(const char* name, user_t* u) {
    char* t = slurp(PASSWD);
    const char* l = t && *name && name[0] != '#' ? find(t, name) : NULL;
    if (l) parse(l, u);
    free(t);
    return l != NULL;
}

/* name in a comma-separated list */
static int lists(const char* members, const char* name) {
    size_t n = strlen(name);
    for (const char* p = members; *p;) {
        size_t l = strcspn(p, ",");
        if (l == n && !strncmp(p, name, n)) return 1;
        p += l + (p[l] != 0);
    }
    return 0;
}

static int in_group(const char* group, const char* name) {
    char m[256];
    char* t = slurp(GROUP);
    const char* l = t ? find(t, group) : NULL;
    int r = l && lists(field(l, 3, m, sizeof(m)), name);
    free(t);
    return r;
}

static int admins(void) {
    int n = 0;
    user_t u;
    char* t = slurp(PASSWD);
    for (const char* l = t; l && *l; l = next(l)) {
        if (*l == '#' || *l == '\n') continue;
        parse(l, &u);
        if (person(&u) && in_group("wheel", u.name)) n++;
    }
    free(t);
    return n;
}

/* name put in group's list, or taken out of it */
static int member(const char* group, const char* name, int in) {
    char m[256], id[16], line[400];
    char* t = slurp(GROUP);
    const char* l = t ? find(t, group) : NULL;
    if (!l) { free(t); return fail("no group %s in " GROUP, group); }
    field(l, 3, m, sizeof(m));
    field(l, 2, id, sizeof(id));
    free(t);
    if (lists(m, name) == in) return 0;
    int n = snprintf(line, sizeof(line), "%s:x:%s:", group, id), first = 1;
    for (char* p = strtok(m, ","); p; p = strtok(NULL, ",")) {
        if (!strcmp(p, name)) continue;
        n += snprintf(line + n, sizeof(line) - (size_t)n, "%s%s", first ? "" : ",", p);
        first = 0;
    }
    if (in) n += snprintf(line + n, sizeof(line) - (size_t)n, "%s%s", first ? "" : ",", name);
    if (n >= (int)sizeof(line) || n - (int)strlen(group) > 250) return fail("the group %s is full", group);
    return put_line(GROUP, group, line, 0644);
}

/* ── passwords ── */

static int ask(const char* prompt, char* buf, int cap) {
    int fd = open("/dev/tty", O_RDWR), n = 0;
    if (fd < 0) return fail("no terminal to ask the password on") - 2;
    struct termios old, quiet;
    int tty = tcgetattr(fd, &old) == 0;
    if (tty) {
        quiet = old;
        quiet.c_lflag &= ~(tcflag_t)ECHO;
        quiet.c_lflag |= ICANON | ISIG;
        tcsetattr(fd, TCSAFLUSH, &quiet);
    }
    if (write(fd, prompt, strlen(prompt)) < 0) {}
    char c = 0;
    ssize_t r;
    while ((r = read(fd, &c, 1)) == 1 && c != '\n' && c != '\r') if (n < cap - 1) buf[n++] = c;
    buf[n] = 0;
    if (tty) tcsetattr(fd, TCSANOW, &old);
    if (write(fd, "\n", 1) < 0) {}
    close(fd);
    return r == 1 || n ? n : -1;
}

/* a new password, twice; "" (none) if empty_ok. 0, or 1 */
static int new_password(char* a, int cap, int empty_ok) {
    char b[128];
    int n = ask(empty_ok ? "New password (empty: none): " : "New password: ", a, cap), r = 0;
    if (n < 0) return 1;
    if (!n && empty_ok) return 0;
    if (n < PASSWORD_MIN) r = fail("too short - at least %d characters", PASSWORD_MIN);
    else if (ask("Retype new password: ", b, sizeof(b)) < 0) r = 1;
    else if (strcmp(a, b)) r = fail("the passwords do not match");
    memset(b, 0, sizeof(b));
    if (r) memset(a, 0, (size_t)cap);
    return r;
}

/* has name a password? (the system says it of the people: /proc/sysconf) */
static int has_password(const char* name) {
    char l[256], n[NAME_CAP];
    int pw = 0, r = 0;
    FILE* f = fopen("/proc/sysconf", "r");
    while (f && fgets(l, sizeof(l), f)) if (sscanf(l, "user %*u %*d %d\t%31s", &pw, n) == 2 && !strcmp(n, name)) r = pw;
    if (f) fclose(f);
    return r;
}

static void session_user(char* out, int cap) {
    FILE* f = fopen("/proc/session", "r");
    out[0] = 0;
    if (f && fgets(out, cap, f)) out[strcspn(out, "\n")] = 0;
    if (f) fclose(f);
}

static int passwd(int argc, char** argv) {
    int del = 0, r;
    const char* who = NULL;
    char mine[NAME_CAP] = "", cur[128] = "", new[128] = "";
    user_t u;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-d")) del = 1;
        else if (argv[i][0] == '-' || who) return usage("passwd [-d] [user]    (-d: no password; another user's: an administrator's)");
        else who = argv[i];
    }
    char* t = slurp(PASSWD);
    for (const char* l = t; l && *l; l = next(l)) { parse(l, &u); if (*l != '#' && *l != '\n' && u.uid == (long)getuid()) { strcpy(mine, u.name); break; } }
    free(t);
    if (!who && getuid() == 0) session_user(mine, sizeof(mine));      /* (root's own is locked: whoever is logged in) */
    if (!who) who = mine;
    if (!get_user(who, &u)) return fail("no such user");
    int own = u.uid == (long)getuid();
    if (!own && need_root()) return 1;
    printf("Changing the password of %s.\n", u.name);
    fflush(stdout);
    if (own && geteuid() != 0 && has_password(u.name)) {
        if (ask("Current password: ", cur, sizeof(cur)) < 0) return 1;
        if (__banana->auth(BANANA_AUTH_CHECK, u.name, cur, NULL) != 1) { memset(cur, 0, sizeof(cur)); return fail("that is not the current password"); }
    }
    if (!del && new_password(new, sizeof(new), 0)) { memset(cur, 0, sizeof(cur)); return 1; }
    r = __banana->auth(BANANA_AUTH_PASSWD, u.name, new, cur);
    memset(cur, 0, sizeof(cur));
    memset(new, 0, sizeof(new));
    if (r == -13) return fail("that is not the current password");
    if (r) return fail("could not write " SHADOW);
    if (del) puts(u.uid ? "passwd: no password now - the login and doas do not ask, SSH refuses" : "passwd: root is locked (no login; doas is the way)");
    else puts("passwd: password updated");
    return 0;
}

/* ── adduser, deluser, usermod, lsusers ── */

static int name_ok(const char* s) {
    if (!islower((unsigned char)s[0]) && s[0] != '_') return 0;
    for (const char* p = s; *p; p++) if (!islower((unsigned char)*p) && !isdigit((unsigned char)*p) && *p != '_' && *p != '-') return 0;
    return strlen(s) < NAME_CAP - 1;
}

static int make_folder(const char* path, long id, mode_t mode) {
    if (mkdir(path, mode) != 0 && errno != EEXIST) return fail("%s: %s", path, strerror(errno));
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return fail("%s is not a folder", path);
    if (chown(path, (uid_t)id, (gid_t)id) != 0 || chmod(path, mode) != 0) return fail("%s: %s", path, strerror(errno));
    return 0;
}

static int adduser(int argc, char** argv) {
    int admin = 0, nopw = 0, n = 0;
    const char *name = NULL, *full = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--admin") || !strcmp(argv[i], "-a")) admin = 1;
        else if (!strcmp(argv[i], "--no-password")) nopw = 1;
        else if ((!strcmp(argv[i], "--name") || !strcmp(argv[i], "-c")) && i + 1 < argc) full = argv[++i];
        else if (argv[i][0] == '-' || name) { name = NULL; break; }
        else name = argv[i];
    }
    if (!name) return usage("adduser [--admin] [--name \"Full Name\"] [--no-password] <user>");
    if (!name_ok(name)) return fail("a user name is a-z, 0-9, _ and - (starting with a letter), 30 at most");
    if (need_root()) return 1;
    static char used[UID_LAST - UID_FIRST + 1];
    char line[256], g[64], path[128];
    const char* const files[] = { PASSWD, GROUP };
    for (int k = 0; k < 2; k++) {                          /* the ids taken, users' and groups' */
        char* t = slurp(files[k]);
        if (!t) return fail("%s: %s", files[k], strerror(errno));
        if (find(t, name)) { free(t); return fail("that name is taken"); }
        for (const char* l = t; *l; l = next(l)) {
            char id[16];
            if (*l == '#' || *l == '\n') continue;
            long v = strtol(field(l, 2, id, sizeof(id)), NULL, 10);
            if (v >= UID_FIRST && v <= UID_LAST) used[v - UID_FIRST] = 1;
            if (!k) n++;
        }
        free(t);
    }
    if (n >= USERS - 1) return fail("too many users");
    long uid = UID_FIRST;
    while (uid <= UID_LAST && used[uid - UID_FIRST]) uid++;
    if (uid > UID_LAST) return fail("no user id left");
    char fn[64];
    snprintf(fn, sizeof(fn), "%s", full && *full ? full : name);
    for (char* c = fn; *c; c++) if (*c == ':' || (unsigned char)*c < ' ') *c = ' ';
    snprintf(g, sizeof(g), "%s:x:%ld:", name, uid);
    snprintf(line, sizeof(line), "%s:x:%ld:%ld:%s:/home/%s:/bin/bash", name, uid, uid, fn, name);
    if (put_line(GROUP, name, g, 0644) || put_line(PASSWD, name, line, 0644)) return 1;
    if (__banana->auth(BANANA_AUTH_PASSWD, name, "", NULL) != 0) return fail("could not write " SHADOW);
    if (member("users", name, 1) || (admin && member("wheel", name, 1))) return 1;
    snprintf(path, sizeof(path), "/home/%s", name);
    if (make_folder(path, uid, 0700)) return 1;
    snprintf(path, sizeof(path), "/home/%s/Pictures", name);
    if (make_folder(path, uid, 0755)) return 1;
    snprintf(path, sizeof(path), "/home/%s/Downloads", name);
    if (make_folder(path, uid, 0755)) return 1;
    sync();
    printf("adduser: %s (uid %ld), home /home/%s%s\n", name, uid, name, admin ? " - an administrator" : "");
    fflush(stdout);
    if (nopw) return 0;
    char a[128] = "";
    int r = new_password(a, sizeof(a), 1);
    if (!r && a[0]) {
        r = __banana->auth(BANANA_AUTH_PASSWD, name, a, NULL) != 0 ? fail("could not write " SHADOW) : 0;
        if (!r) puts("adduser: password set");
    } else puts("adduser: no password - logs in without one (`passwd` sets it)");
    memset(a, 0, sizeof(a));
    return r;
}

static int deluser(int argc, char** argv) {
    int home = 0;
    const char* name = NULL;
    user_t u;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--remove-home") || !strcmp(argv[i], "-r")) home = 1;
        else if (argv[i][0] == '-' || name) { name = NULL; break; }
        else name = argv[i];
    }
    if (!name) return usage("deluser [--remove-home] <user>");
    if (!get_user(name, &u)) return fail("no such user");
    if (!person(&u)) return fail("not a person's account");
    const char* by = getenv("DOAS_USER");
    if (u.uid == (long)getuid() || (geteuid() == 0 && by && !strcmp(by, u.name))) return fail("not yourself");
    if (in_group("wheel", u.name) && admins() <= 1) return fail("the last administrator cannot go");
    if (need_root()) return 1;
    char* t = slurp(GROUP);
    if (!t) return fail(GROUP ": %s", strerror(errno));
    for (const char* l = t; *l; l = next(l)) {             /* out of every group, then the account */
        char g[NAME_CAP], m[256];
        if (*l == '#' || *l == '\n') continue;
        field(l, 0, g, sizeof(g));
        if (lists(field(l, 3, m, sizeof(m)), u.name) && member(g, u.name, 0)) { free(t); return 1; }
    }
    free(t);
    if (put_line(PASSWD, u.name, NULL, 0644) || put_line(GROUP, u.name, NULL, 0644) || put_line(SHADOW, u.name, NULL, 0600)) return 1;
    if (home && !strncmp(u.home, "/home/", 6) && u.home[6] && !strchr(u.home + 6, '/') && u.home[6] != '.') {
        pid_t p = fork();
        int st = 1;
        if (p == 0) { execl("/bin/rm", "rm", "-rf", "--", u.home, (char*)NULL); _exit(127); }
        if (p < 0 || waitpid(p, &st, 0) != p || st) { sync(); return fail("removed, but not all of %s", u.home); }
    }
    sync();
    puts(home ? "deluser: removed, and the home folder" : "deluser: removed (the home folder is kept)");
    return 0;
}

static int usermod(int argc, char** argv) {
    int admin = -1;
    const char* name = argc > 1 ? argv[argc - 1] : "";
    user_t u;
    for (int i = 1; i < argc - 1; i++) {
        int group = i + 1 < argc - 1 && !strcmp(argv[i + 1], "wheel");
        if (!strcmp(argv[i], "--admin")) admin = 1;
        else if (!strcmp(argv[i], "--no-admin")) admin = 0;
        else if (group && (!strcmp(argv[i], "-aG") || !strcmp(argv[i], "-G"))) { admin = 1; i++; }
        else if (group && !strcmp(argv[i], "-rG")) { admin = 0; i++; }
        else { admin = -1; break; }
    }
    if (admin < 0) return usage("usermod --admin | --no-admin | -aG wheel | -rG wheel <user>");
    if (!get_user(name, &u) || !person(&u)) return fail("no such user");
    if (!admin && in_group("wheel", u.name) && admins() <= 1) return fail("the last administrator stays one");
    if (need_root() || member("wheel", u.name, admin)) return 1;
    sync();
    puts(admin ? "usermod: an administrator now (wheel)" : "usermod: a standard user now");
    return 0;
}

static int lsusers(int argc) {
    if (argc > 1) return usage("lsusers");
    char in[NAME_CAP];
    user_t u;
    char* t = slurp(PASSWD);
    if (!t) return fail(PASSWD ": %s", strerror(errno));
    session_user(in, sizeof(in));
    for (const char* l = t; *l; l = next(l)) {
        if (*l == '#' || *l == '\n') continue;
        parse(l, &u);
        if (!person(&u)) continue;
        printf("%-16s uid %-5ld %-14s %-12s %s%s\n", u.name, u.uid, in_group("wheel", u.name) ? "administrator" : "standard",
               has_password(u.name) ? "password" : "no password", u.home, !strcmp(in, u.name) ? "  (logged in)" : "");
    }
    free(t);
    return 0;
}

int main(int argc, char** argv) {
    me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    g_argc = argc;
    g_argv = argv;
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
    umask(022);
    if (!strcmp(me, "passwd")) return passwd(argc, argv);
    if (!strcmp(me, "adduser") || !strcmp(me, "useradd")) return adduser(argc, argv);
    if (!strcmp(me, "deluser") || !strcmp(me, "userdel")) return deluser(argc, argv);
    if (!strcmp(me, "usermod")) return usermod(argc, argv);
    if (!strcmp(me, "lsusers")) return lsusers(argc);
    fprintf(stderr, "usertools: passwd, adduser, deluser, usermod, lsusers\n");
    return 2;
}
