/* SPDX-License-Identifier: GPL-3.0-or-later */
/* mailx (mail): the messages between the users of this computer, and those
 * of the tasks that ran (crond). Sending asks crond; a mailbox is its
 * user's own file, /var/mail/USER, messages one after another. */
#include "cron.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { char* p; size_t n; char from[40], date[40], subject[100]; int read, gone, was_read; } msg_t;
static msg_t* g_m;
static int    g_n, g_now;
static char*  g_box;
static size_t g_len;
static char   g_path[300];

static int usage(void) {
    fputs("usage: mail [-s subject] user...     writes to them (the text from the terminal, Ctrl+D ends it)\n"
          "       mail [-H | -e] [-f file]      reads yours; -H: only the list; -e: says by its exit code if there is any\n", stderr);
    return 2;
}

/* ── sending ── */

static int send_to(const char* user, const char* subject, const char* text, size_t n) {
    char line[ASK_MAX];
    size_t sl = strlen(subject);
    char* b = malloc(sl + n + 1);
    if (strlen(user) > 32 || strpbrk(user, " \t\n")) { fprintf(stderr, "mail: there is no user %s\n", user); free(b); return 1; }
    if (!b) return 1;
    memcpy(b, subject, sl);
    for (size_t i = 0; i < sl; i++) if (b[i] == '\n') b[i] = ' ';
    b[sl] = '\n';
    memcpy(b + sl + 1, text, n);
    snprintf(line, sizeof(line), "mail %s %zu", user, sl + 1 + n);
    int r = cron_ask(line, b, sl + 1 + n, NULL, NULL);
    free(b);
    return r;
}

static int compose(char** to, int n, const char* subject) {
    static char s[200];
    int tty = isatty(0), r = 0;
    if (!subject) {
        subject = "";
        if (tty) {
            fputs("Subject: ", stdout);
            fflush(stdout);
            if (!fgets(s, sizeof(s), stdin)) s[0] = 0;
            s[strcspn(s, "\n")] = 0;
            subject = s;
        }
    }
    char* t = NULL;
    size_t len = 0;
    FILE* f = open_memstream(&t, &len);
    if (!f) return 1;
    char l[4096];
    while (fgets(l, sizeof(l), stdin)) {
        if (tty && !strcmp(l, ".\n")) break;
        fputs(l, f);
    }
    fclose(f);
    clearerr(stdin);
    for (int i = 0; i < n; i++) r |= send_to(to[i], subject, t, len);
    free(t);
    return r;
}

/* ── reading ── */

static void header(const msg_t* m, const char* name, char* out, size_t cap) {
    size_t nl = strlen(name);
    *out = 0;
    for (const char *l = m->p, *end = m->p + m->n; l < end;) {
        const char* e = memchr(l, '\n', (size_t)(end - l));
        size_t n = e ? (size_t)(e - l) : (size_t)(end - l);
        if (!n) return;
        if (n > nl && !strncasecmp(l, name, nl) && l[nl] == ':') {
            l += nl + 1;
            n -= nl + 1;
            while (n && *l == ' ') { l++; n--; }
            snprintf(out, cap, "%.*s", (int)n, l);
            return;
        }
        l += n + 1;
    }
}

static int load(const char* path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    flock(fd, LOCK_SH);
    g_box = read_all(fd, 64u * 1024 * 1024, &g_len);
    close(fd);
    if (!g_box) return -1;
    for (char* p = g_box; p < g_box + g_len;) {
        char* e = strncmp(p, "From ", 5) ? NULL : strstr(p, "\n\nFrom ");
        size_t n = e ? (size_t)(e + 2 - p) : (size_t)(g_box + g_len - p);
        msg_t* g = realloc(g_m, (size_t)(g_n + 1) * sizeof(*g));
        if (!g) return -1;
        g_m = g;
        msg_t* m = &g_m[g_n++];
        memset(m, 0, sizeof(*m));
        m->p = p;
        m->n = n;
        char st[16];
        header(m, "From", m->from, sizeof(m->from));
        m->from[strcspn(m->from, "@")] = 0;
        header(m, "Subject", m->subject, sizeof(m->subject));
        header(m, "Status", st, sizeof(st));
        m->read = m->was_read = strchr(st, 'R') != NULL;
        const char* sp = memchr(p + 5, ' ', n > 5 ? n - 5 : 0);
        if (!strncmp(p, "From ", 5) && sp) snprintf(m->date, sizeof(m->date), "%.*s", (int)strcspn(sp + 1, "\n"), sp + 1);
        p += n;
    }
    return 0;
}

static int width(void) {
    struct winsize w;
    return ioctl(1, TIOCGWINSZ, &w) == 0 && w.ws_col > 40 ? w.ws_col : 80;
}

static void list(void) {
    int w = width() - 48;
    for (int i = 0; i < g_n; i++) {
        const msg_t* m = &g_m[i];
        if (m->gone) continue;
        int n = 0, k = 0;
        for (const char* s = m->subject; *s && n < w; s++, k++) n += (s[1] & 0xC0) != 0x80;      /* (whole letters) */
        printf("%c%c%3d %-14.14s %-24.24s  %.*s\n", i == g_now ? '>' : ' ', m->read ? ' ' : 'N', i + 1, m->from, m->date, k, m->subject);
    }
}

/* without what could move the cursor or worse: a message is another user's text */
static void show(const msg_t* m) {
    const char *p = memchr(m->p, '\n', m->n), *end = m->p + m->n;
    printf("Message %d\n", (int)(m - g_m) + 1);
    for (p = p ? p + 1 : end; p < end; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == 0xC2 && p + 1 < end && (unsigned char)p[1] >= 0x80 && (unsigned char)p[1] < 0xA0) { putchar('?'); p++; }
        else if ((c < ' ' && c != '\n' && c != '\t') || c == 0x7F) putchar('?');
        else putchar(c);
    }
}

/* the file again, without what is gone and with what was read marked: what came meanwhile stays */
static int save(void) {
    int change = 0;
    for (int i = 0; i < g_n; i++) change |= g_m[i].gone || g_m[i].read != g_m[i].was_read;
    if (!change) return 0;
    int fd = open(g_path, O_RDWR | O_CLOEXEC);
    size_t n = 0, left = 0;
    char *now = NULL, *out = NULL;
    if (fd >= 0 && flock(fd, LOCK_EX) == 0) now = read_all(fd, 64u * 1024 * 1024, &n);
    FILE* f = now && n >= g_len && !memcmp(now, g_box, g_len) ? open_memstream(&out, &left) : NULL;
    if (!f) { fprintf(stderr, "mail: %s changed meanwhile, it is left as it is\n", g_path); if (fd >= 0) close(fd); free(now); return 1; }
    for (int i = 0; i < g_n; i++) {
        const msg_t* m = &g_m[i];
        if (m->gone) continue;
        const char* e = memchr(m->p, '\n', m->n);
        if (m->read != m->was_read && e) {
            fwrite(m->p, 1, (size_t)(e + 1 - m->p), f);
            fputs("Status: RO\n", f);
            fwrite(e + 1, 1, m->n - (size_t)(e + 1 - m->p), f);
        } else fwrite(m->p, 1, m->n, f);
    }
    fwrite(now + g_len, 1, n - g_len, f);
    fclose(f);
    int bad = lseek(fd, 0, SEEK_SET) != 0 || write_all(fd, out, left) != 0 || ftruncate(fd, (off_t)left) != 0;
    if (bad) fprintf(stderr, "mail: %s: %s\n", g_path, strerror(errno));
    close(fd);
    free(now);
    free(out);
    return bad;
}

static int step(int from, int by) {
    for (int i = from; i >= 0 && i < g_n; i += by) if (!g_m[i].gone) return i;
    return -1;
}

static void help(void) {
    puts("number, p [n]   reads a message        n, Enter   the next one\n"
         "h               the list               d [n...]   deletes (u [n...]: no)\n"
         "r [n]           answers                m user     writes to someone\n"
         "s [n] file      adds it to a file      q          leaves (x: and changes nothing)");
}

static int reading(void) {
    char l[400];
    int first = -1;
    for (int i = 0; i < g_n && first < 0; i++) if (!g_m[i].read) first = i;
    g_now = first < 0 ? 0 : first;
    printf("%s: %d message%s. ? says what can be typed.\n", g_path, g_n, g_n == 1 ? "" : "s");
    list();
    for (int fresh = 1;;) {
        if (isatty(0)) { fputs("& ", stdout); fflush(stdout); }
        if (!fgets(l, sizeof(l), stdin)) { if (isatty(0)) putchar('\n'); return save(); }
        char *save_p, *w = strtok_r(l, " \t\n", &save_p), c = w ? w[0] : 'n';
        if (w && isdigit((unsigned char)c)) { save_p = w + strlen(w) + 1; c = 'p'; }
        char* arg = w && isdigit((unsigned char)w[0]) ? w : strtok_r(NULL, " \t\n", &save_p);
        int at = arg && isdigit((unsigned char)*arg) ? atoi(arg) - 1 : g_now;
        if (arg && isdigit((unsigned char)*arg) && (at < 0 || at >= g_n)) { puts("There is no such message."); continue; }
        switch (c) {
        case '?': help(); break;
        case 'h': case 'f': list(); break;
        case 'q': return save();
        case 'x': case 'e': return 0;
        case 'n': case '+':
            at = step(fresh ? g_now : g_now + 1, 1);
            if (at < 0) { puts("That was the last one."); break; }
            /* fall through */
        case 'p': case 't':
            if (at >= g_n || g_m[at].gone) { puts("It is deleted."); break; }
            g_now = at;
            fresh = 0;
            g_m[at].read = 1;
            show(&g_m[at]);
            break;
        case '-':
            at = step(g_now - 1, -1);
            if (at < 0) { puts("That was the first one."); break; }
            g_now = at;
            g_m[at].read = 1;
            show(&g_m[at]);
            break;
        case 'd': case 'u':
            do {
                if (at >= 0 && at < g_n) g_m[at].gone = c == 'd';
                arg = arg ? strtok_r(NULL, " \t\n", &save_p) : NULL;
                at = arg ? atoi(arg) - 1 : -1;
            } while (arg);
            if (c == 'd' && g_m[g_now].gone) { int k = step(g_now, 1); if (k < 0) k = step(g_now, -1); if (k >= 0) g_now = k; fresh = 1; }
            break;
        case 'r': case 'm': {
            char to[40], subject[120] = "";
            if (c == 'm') { if (!arg) { puts("m and a user's name."); break; } snprintf(to, sizeof(to), "%s", arg); }
            else {
                snprintf(to, sizeof(to), "%s", g_m[at].from);
                snprintf(subject, sizeof(subject), "%s%s", strncasecmp(g_m[at].subject, "re:", 3) ? "Re: " : "", g_m[at].subject);
                if (!strcmp(to, "cron")) { puts("It is from a task, not from someone."); break; }
                printf("To: %s\nSubject: %s\n", to, subject);
            }
            char* v[1] = { to };
            compose(v, 1, c == 'r' ? subject : NULL);
            break;
        }
        case 's': case 'w': {
            char* file = arg && isdigit((unsigned char)*arg) ? strtok_r(NULL, " \t\n", &save_p) : arg;
            if (!file) { puts("s and a file's name."); break; }
            FILE* f = fopen(file, "a");
            if (!f || fwrite(g_m[at].p, 1, g_m[at].n, f) != g_m[at].n) printf("%s: %s\n", file, strerror(errno));
            else printf("Message %d is in %s.\n", at + 1, file);
            if (f) fclose(f);
            break;
        }
        default: puts("? says what can be typed."); break;
        }
    }
}

int mail_main(int argc, char** argv) {
    const char *subject = NULL, *file = NULL, *user = NULL;
    int c, only = 0;
    cron_me = "mail";
    while ((c = getopt(argc, argv, "s:eHf:u:inNF")) != -1) {
        if (c == 's') subject = optarg;
        else if (c == 'e' || c == 'H') only = c;
        else if (c == 'f') file = optarg;
        else if (c == 'u') user = optarg;
        else if (c == '?') return usage();
    }
    if (optind < argc) return compose(argv + optind, argc - optind, subject);
    if (subject) return usage();
    if (file) snprintf(g_path, sizeof(g_path), "%s", file);
    else {
        struct passwd* pw = user ? getpwnam(user) : getpwuid(geteuid());
        if (!pw) { fputs("mail: there is no such user\n", stderr); return 1; }
        snprintf(g_path, sizeof(g_path), CRON_MAIL "/%s", pw->pw_name);
    }
    if (load(g_path) != 0) { if (only != 'e') fprintf(stderr, "mail: %s: %s\n", g_path, strerror(errno)); return 1; }
    if (only == 'e') return g_n == 0;
    if (!g_n) { puts("No mail."); return only == 'H' ? 1 : 0; }
    if (only) { g_now = -1; list(); return 0; }
    return reading();
}
