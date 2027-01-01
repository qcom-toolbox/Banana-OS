/* SPDX-License-Identifier: GPL-3.0-or-later */
/* talk USER [TERMINAL]: two users of this computer type to each other, each
 * in a half of the screen. Who begins listens on a socket, /tmp/talk-ME-YOU
 * (user ids), and rings on the other's terminal; the other's `talk` finds it.
 * The system says who is at the other end (SO_PEERCRED): nobody else gets in. */
#include "tools.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#define ROWS 100
#define WIDE 256

/* a half of the screen: its lines, the last one being typed */
typedef struct {
    wchar_t text[ROWS][WIDE];
    int     len[ROWS];
    int     top, rows, at;               /* its first row on the screen, how many, the line typed on */
    unsigned char part[4];               /* a character of which not every byte came */
    int     npart;
} half_t;

static half_t g_me, g_you;
static int g_cols = 80, g_rows = 24;
static char g_title[160];
static char g_sock[64];
static struct termios g_was;
static int g_raw;
static volatile sig_atomic_t g_end, g_resized;

static void on_end(int s) { (void)s; g_end = 1; }
static void on_size(int s) { (void)s; g_resized = 1; }

static int line_cols(const half_t* h, int r) {
    int w = 0;
    for (int i = 0; i < h->len[r]; i++) w += wcwidth(h->text[r][i]) > 0 ? wcwidth(h->text[r][i]) : 0;
    return w;
}

static void draw_line(const half_t* h, int r) {
    printf("\033[%d;1H", h->top + r + 1);
    for (int i = 0; i < h->len[r]; i++) {
        char b[8];
        mbstate_t ps;
        memset(&ps, 0, sizeof(ps));
        size_t n = wcrtomb(b, h->text[r][i], &ps);
        if (n != (size_t)-1) fwrite(b, 1, n, stdout);
    }
    fputs("\033[K", stdout);
}

static void draw_half(const half_t* h) { for (int r = 0; r < h->rows; r++) draw_line(h, r); }
static void put_cursor(void) { printf("\033[%d;%dH", g_me.top + g_me.at + 1, line_cols(&g_me, g_me.at) + 1); fflush(stdout); }

static void draw_all(void) {
    fputs("\033[H\033[2J", stdout);
    draw_half(&g_me);
    printf("\033[%d;1H\033[7m %-*.*s\033[0m", g_me.rows + 1, g_cols - 1, g_cols - 1, g_title);
    draw_half(&g_you);
    put_cursor();
}

/* the next line; the half is full: its first one goes */
static void next_line(half_t* h) {
    if (h->at + 1 < h->rows) { h->len[++h->at] = 0; return; }
    memmove(h->text[0], h->text[1], sizeof(h->text[0]) * (size_t)(h->rows - 1));
    memmove(h->len, h->len + 1, sizeof(h->len[0]) * (size_t)(h->rows - 1));
    h->len[h->at] = 0;
    draw_half(h);
}

static void layout(void) {
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_row >= 5 && ws.ws_col >= 10) { g_rows = ws.ws_row; g_cols = ws.ws_col; }
    if (g_cols > WIDE) g_cols = WIDE;
    int mine = (g_rows - 1) / 2;
    if (mine > ROWS) mine = ROWS;
    half_t* h[2] = { &g_me, &g_you };
    for (int i = 0; i < 2; i++) {
        int rows = i ? g_rows - 1 - mine : mine;
        if (rows > ROWS) rows = ROWS;
        h[i]->top = i ? mine + 1 : 0;
        h[i]->rows = h[i]->rows ? h[i]->rows : rows;
        while (h[i]->at >= rows) {                       /* (fewer rows now: the last ones stay) */
            memmove(h[i]->text[0], h[i]->text[1], sizeof(h[i]->text[0]) * (ROWS - 1));
            memmove(h[i]->len, h[i]->len + 1, sizeof(h[i]->len[0]) * (ROWS - 1));
            h[i]->at--;
        }
        for (int r = h[i]->at + 1; r < ROWS; r++) h[i]->len[r] = 0;
        h[i]->rows = rows;
    }
    draw_all();
}

static void letter(half_t* h, wchar_t c) {
    if (c == '\n' || c == '\r') { next_line(h); return; }
    int* n = &h->len[h->at];
    if (c == 8 || c == 127) { if (*n) --*n; }
    else if (c == 21) *n = 0;                                       /* ^U */
    else if (c == 23) {                                             /* ^W */
        while (*n && h->text[h->at][*n - 1] == ' ') --*n;
        while (*n && h->text[h->at][*n - 1] != ' ') --*n;
    } else if (c == '\t') { letter(h, ' '); while (line_cols(h, h->at) % 8) letter(h, ' '); return; }
    else if (c == 7) { putchar('\a'); return; }
    else if (c < 32 || (c >= 0x7F && c < 0xA0) || wcwidth(c) < 0) return;
    else {
        if (line_cols(h, h->at) + wcwidth(c) >= g_cols || *n >= WIDE - 1) { next_line(h); n = &h->len[h->at]; }
        h->text[h->at][(*n)++] = c;
    }
    draw_line(h, h->at);
}

static void feed(half_t* h, const unsigned char* b, ssize_t n) {
    for (ssize_t i = 0; i < n; i++) {
        h->part[h->npart++] = b[i];
        mbstate_t ps;
        memset(&ps, 0, sizeof(ps));
        wchar_t c;
        size_t k = mbrtowc(&c, (char*)h->part, (size_t)h->npart, &ps);
        if (k == (size_t)-2 && h->npart < 4) continue;
        h->npart = 0;
        if (k != (size_t)-1 && k != (size_t)-2 && k) letter(h, c);
    }
}

static void screen_back(void) {
    if (g_raw) { tcsetattr(0, TCSADRAIN, &g_was); printf("\033[%d;1H\n", g_rows); fflush(stdout); g_raw = 0; }
    if (g_sock[0]) { unlink(g_sock); g_sock[0] = 0; }
}

static int fail(const char* what, const char* why) {
    screen_back();
    fprintf(stderr, "talk: %s%s%s\n", what, why ? ": " : "", why ? why : "");
    return 1;
}

/* the one at s's other end is uid */
static int is_user(int s, uid_t uid) {
    struct ucred c;
    socklen_t n = sizeof(c);
    return getsockopt(s, SOL_SOCKET, SO_PEERCRED, &c, &n) == 0 && c.uid == uid;
}

static void sock_name(struct sockaddr_un* a, uid_t from, uid_t to) {
    memset(a, 0, sizeof(*a));
    a->sun_family = AF_UNIX;
    snprintf(a->sun_path, sizeof(a->sun_path), "/tmp/talk-%u-%u", (unsigned)from, (unsigned)to);
}

static int ring(const char* path, const char* mine, const char* my_name) {
    int fd = open(path, O_WRONLY | O_NOCTTY | O_NONBLOCK);
    FILE* to = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (!to) return -1;
    tty_hello(to, mine);
    fprintf(to, "\ntalk: would like to talk to you; answer with:  talk %s\n\a", my_name);
    return fclose(to);
}

/* two socket ends and the keys, until one of them leaves */
static int converse(int s) {
    unsigned char b[512];
    while (!g_end) {
        if (g_resized) { g_resized = 0; layout(); }
        struct pollfd p[2] = { { 0, POLLIN, 0 }, { s, POLLIN, 0 } };
        if (poll(p, 2, -1) < 0) { if (errno == EINTR) continue; return 1; }
        if (p[0].revents) {
            ssize_t n = read(0, b, sizeof(b)), k = 0;
            if (n <= 0) break;
            while (k < n && b[k] != 3 && b[k] != 4) k++;            /* ^C, ^D */
            for (ssize_t i = 0; i < k; i++) if (b[i] == 12) { b[i] = 0; draw_all(); }
            feed(&g_me, b, k);
            if (k && send(s, b, (size_t)k, MSG_NOSIGNAL) < 0) break;
            if (k < n) break;
        }
        if (p[1].revents) {
            ssize_t n = recv(s, b, sizeof(b), 0);
            if (n <= 0) { printf("\033[%d;1H\033[7m The other one has left \033[0m", g_me.rows + 1); break; }
            feed(&g_you, b, n);
        }
        put_cursor();
    }
    return 0;
}

int talk_main(int argc, char** argv) {
    if (argc < 2 || argc > 3 || argv[1][0] == '-') { fputs("usage: talk USER [TERMINAL]\n", stderr); return 1; }
    char name[64], own[64], path[256];
    snprintf(name, sizeof(name), "%.*s", (int)strcspn(argv[1], "@"), argv[1]);
    if (strchr(argv[1], '@') && strcmp(strchr(argv[1], '@'), "@localhost")) return fail("users of this computer only", NULL);
    struct passwd* pw = getpwnam(name);
    if (!pw) { fprintf(stderr, "talk: there is no user %s\n", name); return 1; }
    uid_t you = pw->pw_uid, me = getuid();
    char my_name[64];
    pw = getpwuid(me);
    snprintf(my_name, sizeof(my_name), "%s", pw ? pw->pw_name : "?");
    if (!isatty(0) || !isatty(1) || ttyname_r(0, own, sizeof(own)) != 0) return fail("it wants a terminal", NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_end;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_handler = on_size;
    sigaction(SIGWINCH, &sa, NULL);

    /* the other one is waiting for us? */
    struct sockaddr_un a;
    struct stat st;
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) return fail("a socket", strerror(errno));
    sock_name(&a, you, me);
    int there = lstat(a.sun_path, &st) == 0 && S_ISSOCK(st.st_mode) && st.st_uid == you && you != me
                && connect(s, (struct sockaddr*)&a, sizeof(a)) == 0 && is_user(s, you);
    if (!there) {
        close(s);
        if (argc == 3) {
            snprintf(path, sizeof(path), "%s%s", argv[2][0] == '/' ? "" : "/dev/", argv[2]);
            if (stat(path, &st) != 0 || !S_ISCHR(st.st_mode) || st.st_uid != you) { fprintf(stderr, "talk: %s is not on %s\n", name, argv[2]); return 1; }
            if (!tty_takes(&st)) { fprintf(stderr, "talk: %s takes no messages on %s (mesg n)\n", name, argv[2]); return 1; }
        } else {
            int n = tty_of_user(you, own, path, sizeof(path));
            if (n < 0) { fprintf(stderr, "talk: %s is not logged in\n", name); return 1; }
            if (!n) { fprintf(stderr, "talk: %s takes no messages (mesg n)\n", name); return 1; }
        }
        int l = socket(AF_UNIX, SOCK_STREAM, 0);
        sock_name(&a, me, you);
        if (lstat(a.sun_path, &st) == 0 && st.st_uid == me) unlink(a.sun_path);      /* (one that ended badly) */
        if (l < 0 || bind(l, (struct sockaddr*)&a, sizeof(a)) != 0) return fail(a.sun_path, strerror(errno));
        snprintf(g_sock, sizeof(g_sock), "%s", a.sun_path);
        if (chmod(g_sock, 0666) != 0 || listen(l, 4) != 0) return fail(g_sock, strerror(errno));
        for (s = -1; s < 0;) {
            if (ring(path, own, my_name) != 0) return fail(path, strerror(errno));
            printf("Ringing %s on %s... (Ctrl+C to give up)\n", name, path + 5);
            fflush(stdout);
            time_t until = time(NULL) + 10;
            while (s < 0 && time(NULL) < until) {
                struct pollfd p = { l, POLLIN, 0 };
                int k = poll(&p, 1, 1000);
                if (g_end) { screen_back(); return 1; }
                if (k <= 0) continue;
                s = accept(l, NULL, NULL);
                if (s >= 0 && !is_user(s, you)) { close(s); s = -1; }
            }
        }
        close(l);
        unlink(g_sock);
        g_sock[0] = 0;
    }
    snprintf(g_title, sizeof(g_title), "%s above, %s below - Ctrl+D to leave", my_name, name);
    tcgetattr(0, &g_was);
    struct termios t = g_was;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
    t.c_iflag &= ~(tcflag_t)IXON;
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSADRAIN, &t);
    g_raw = 1;
    layout();
    int r = converse(s);
    screen_back();
    return r;
}
