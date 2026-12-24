/* SPDX-License-Identifier: GPL-3.0-or-later */
/* webhost: the web engine's broker, a service of init's (webhost.svc): the
 * browser's tabs and the apps' web views, their addresses, cookies and
 * downloads, and what a page may ask for (web/browser.c, web/webview.c,
 * web/media.c, web/remote_page.c, web/web_policy.c: in the 32-bit kernel
 * they are compiled into it). The kernel passes the apps' web_* calls on in
 * /dev/webhost (kernel/webdev.h), and runs the restricted processes that
 * have the pages.
 *
 * The service only starts processes: one for each user with a view open,
 * which runs as that user and has their cookies; it ends a while after the
 * last view. What came from the network is never read there: a page is bytes
 * for its restricted process. */
#include <banana.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "host.h"
#include "browser_test.h"
#include "serial.h"
#include "../../web/browser.h"
#include "../../web/webhost.h"
#include "../../web/webview.h"

#define NOBODY  65534
#define SELF    "/apps/webhost/app-x86_64"
#define IDLE_MS 30000

/* ── a user's process ── */

static void answer(const wh_req_t* q, int rc, const void* p, uint32_t n) {
    if (n > q->cap) n = q->cap;
    uint8_t* b = malloc(sizeof(wh_answer_t) + n);
    if (!b) return;                                      /* (the caller gives up by itself) */
    wh_answer_t a = { q->id, rc, n };
    memcpy(b, &a, sizeof(a));
    if (n) memcpy(b + sizeof(a), p, n);
    while (write(0, b, sizeof(a) + n) < 0 && errno == EINTR) { }
    free(b);
}

typedef struct { wh_req_t q; int local; uint8_t d[]; } job_t;       /* a request, its bytes and a 0 */

static void add(const wh_req_t* q, const char* note) {
    int wh[2] = { q->a[0], q->a[1] }, i = 0;
    while (i < VIEWS && g_views[i].used) i++;
    int id = i == VIEWS ? -1 : WH_IS_TAB(q->view) ? bview_ctl(0, 0, BANANA_WEBCTL_OPEN, wh, sizeof(wh), NULL, 0) : webview_open(0, wh[0], wh[1]);
    if (id < 0) { klog("webhost: no room for another view\n"); return; }
    g_views[i] = (view_t){ 1, id, q->view, NULL, (unsigned)q->a[3] };
    if (q->op != WH_BACK) return;
    if (WH_IS_TAB(q->view)) bview_back(id, note[0] ? note + 1 : "", note[0] == '1', q->a[2]);
    else if (q->a[2]) webview_back(id, note[0] ? note + 1 : "");
}

/* the ones that ask something */
static void asked(job_t* j) {
    const wh_req_t* q = &j->q;
    int id = j->local, tab = WH_IS_TAB(q->view), rc = -1;
    uint32_t cap = q->cap < WH_TEXT ? q->cap : WH_TEXT, n = 0;
    char* out = cap ? calloc(1, cap + 1) : NULL;
    if (cap && !out) { answer(q, -1, NULL, 0); return; }
    switch (q->op) {
    case WH_POLL: views_say(); rc = (tab ? bview_poll(0, id) : webview_poll(0, id)) & WD_LEVEL; break;      /* (the rest is told) */
    case WH_INFO: {
        static char title[256], url[8192];
        title[0] = url[0] = 0;
        rc = tab ? bview_info(0, id, title, sizeof(title), url, sizeof(url)) : webview_info(0, id, title, sizeof(title), url, sizeof(url));
        size_t t = strlen(title) + 1, u = strlen(url) + 1;
        if (rc >= 0 && t + u <= cap) { memcpy(out, title, t); memcpy(out + t, url, u); n = (uint32_t)(t + u); }
        break;
    }
    case WH_CTL:
        rc = tab ? bview_ctl(0, id, q->a[0], q->len ? j->d : NULL, q->len, out, cap) : -1;
        if (q->a[0] != BANANA_WEBCTL_STATE) host_news();
        n = !out || rc < 0 ? 0 : q->a[0] == BANANA_WEBCTL_STATE ? (uint32_t)sizeof(banana_webstate_t) : (uint32_t)strlen(out);
        break;
    case WH_EVAL: rc = tab ? -1 : webview_eval(0, id, (char*)j->d, out, (int)cap); n = out ? (uint32_t)strlen(out) : 0; break;
    case WH_MESSAGE: rc = tab ? -1 : webview_message(0, id, out, (int)cap); n = out ? (uint32_t)strlen(out) : 0; break;
    case WH_COOKIES: bview_cookie_header((char*)j->d, out, (int)cap); rc = 0; n = out ? (uint32_t)strlen(out) : 0; break;
    case WH_SAVE: rc = tab && bview_dl_allowed(0, id, (char*)j->d); break;
    }
    views_say();
    answer(q, rc, out, n);
    free(out);
}
static void* asked_apart(void* p) {
    host_lock();
    asked(p);
    host_unlock();
    free(p);
    return NULL;
}

/* 1: j is another thread's now */
static int take(job_t* j) {
    const wh_req_t* q = &j->q;
    const char* s = (const char*)j->d;
    int tab = WH_IS_TAB(q->view), at = -1;
    if (q->op == WH_OPEN || q->op == WH_BACK) { add(q, s); return 0; }
    for (int i = 0; i < VIEWS; i++) if (g_views[i].used && g_views[i].number == q->view) at = i;
    if (at < 0 && q->op != WH_COOKIES) { if (q->op >= WH_ASKS) answer(q, -1, NULL, 0); return 0; }
    int id = j->local = at < 0 ? -1 : g_views[at].local;
    if (q->op >= WH_ASKS) {
        /* (a script, the selection, a link: a page's process answers, and others go on meanwhile) */
        if (q->op == WH_EVAL || (q->op == WH_CTL && (q->a[0] == BANANA_WEBCTL_COPY || q->a[0] == BANANA_WEBCTL_LINK))) {
            pthread_attr_t a;
            pthread_t t;
            pthread_attr_init(&a);
            pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
            pthread_attr_setstacksize(&a, 128u << 10);
            if (!pthread_create(&t, &a, asked_apart, j)) return 1;
            answer(q, -1, NULL, 0);
            return 0;
        }
        asked(j);
        return 0;
    }
    g_views[at].seen = (unsigned)q->a[3];
    switch (q->op) {
    case WH_CLOSE:
        if (tab) bview_close(0, id); else webview_close(0, id);
        free(g_views[at].note);
        memset(&g_views[at], 0, sizeof(g_views[at]));
        break;
    case WH_LOAD: if (tab) bview_load(0, id, s); else webview_load(0, id, s); break;
    case WH_HTML: if (!tab) webview_load_html(0, id, s, strlen(s) + 1 < q->len ? s + strlen(s) + 1 : ""); break;
    case WH_SIZE: if (tab) bview_resize(0, id, q->a[0], q->a[1]); else webview_resize(0, id, q->a[0], q->a[1]); break;
    case WH_EVENT: {
        banana_event_t ev;
        if (q->len != sizeof(ev)) break;
        memcpy(&ev, s, sizeof(ev));
        if (tab) bview_event(0, id, &ev); else webview_event(0, id, &ev);
        break;
    }
    case WH_SCROLL: if (tab) bview_scroll(0, id, q->a[0]); else webview_scroll(0, id, q->a[0]); break;
    case WH_GO: if (tab) bview_go(0, id, q->a[0]); else webview_go(0, id, q->a[0]); break;
    case WH_POST: if (!tab) webview_post(0, id, s); break;
    case WH_CTL: if (tab) bview_ctl(0, id, q->a[0], q->len ? s : NULL, q->len, NULL, 0); break;
    }
    host_news();
    return 0;
}

static int user(void) {
    static uint8_t b[sizeof(wh_req_t) + 65536];
    if (geteuid() == 0) { fprintf(stderr, "webhost: a user's process is not root's\n"); return 1; }
    host_init();
    for (;;) {
        int views = 0;
        for (int i = 0; i < VIEWS; i++) views += g_views[i].used;
        if (!views) {
            struct pollfd p = { 0, POLLIN, 0 };
            int r = poll(&p, 1, IDLE_MS);
            if (r < 0 && errno != EINTR) return 1;
            if (r == 0) return 0;                        /* (a view that opens now: another process') */
            if (r < 0) continue;
        }
        ssize_t n = read(0, b, sizeof(b));               /* (one request's bytes, or a part of them) */
        if (n < 0 && errno == EINTR) continue;
        wh_req_t q;
        if (n < (ssize_t)sizeof(q)) return 1;
        memcpy(&q, b, sizeof(q));
        size_t got = (size_t)n - sizeof(q);
        if (q.len > WH_BYTES || got > q.len) return 1;
        job_t* j = malloc(sizeof(job_t) + q.len + 1);
        if (!j) return 1;
        j->q = q;
        j->local = -1;
        memcpy(j->d, b + sizeof(q), got);
        while (got < q.len) {
            n = read(0, j->d + got, q.len - got);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return 1;
            got += (size_t)n;
        }
        j->d[q.len] = 0;
        host_lock();
        int kept = take(j);
        host_unlock();
        if (!kept) free(j);
    }
}

/* ── the service ── */

static void start(const char* uid) {
    char path[40];
    snprintf(path, sizeof(path), "/dev/webhost/%s", uid);
    pid_t pid = fork();
    if (pid == 0) {
        char home[256] = "HOME=/", name[80] = "USER=nobody";
        uid_t u = (uid_t)strtoul(uid, NULL, 10);
        gid_t g = NOBODY;
        int fd = open(path, O_RDWR), nul = open("/dev/null", O_RDWR);
        if (fd < 0 || nul < 0 || !u) _exit(1);
        struct passwd* pw = u == NOBODY ? NULL : getpwuid(u);
        if (pw) {
            g = pw->pw_gid;
            snprintf(home, sizeof(home), "HOME=%s", pw->pw_dir);
            snprintf(name, sizeof(name), "USER=%s", pw->pw_name);
        }
        if ((pw ? initgroups(pw->pw_name, g) : setgroups(0, NULL)) || setgid(g) || setuid(u) || geteuid() == 0) _exit(1);
        if (fd != 0) dup2(fd, 0);
        dup2(nul, 1);
        dup2(nul, 2);
        for (int i = 3; i < 64; i++) close(i);
        setsid();                                        /* (init ends the service's group with it: open pages stay) */
        if (chdir("/") != 0) _exit(1);
        umask(022);
        char* const env[] = { "PATH=/bin", home, name, NULL };
        execle(SELF, "webhost", "--user", (char*)NULL, env);
        _exit(127);
    }
    if (pid > 0) return;
    /* no room for it now: opened and closed, the kernel asks again */
    perror("webhost: fork");
    int fd = open(path, O_RDWR | O_CLOEXEC);
    usleep(300000);
    if (fd >= 0) close(fd);
}

static void child_ended(int sig) { (void)sig; }           /* (poll comes back: waited for at once) */

static int g_passed, g_failed;
static void report(const char* name, int ok, const char* note) {
    const char *on = isatty(1) ? ok ? "\033[92m" : "\033[91m" : "", *off = *on ? "\033[0m" : "";
    printf("  %s%s%s  %s%s%s\n", on, ok ? "ok  " : "FAIL", off, name, note && note[0] ? " - " : "", note ? note : "");
    fflush(stdout);
    if (ok) g_passed++; else g_failed++;
}

/* `selftest browser ...`: the restricted processes and what is between them and here */
static int selftest(const char* what) {
    int fd = open("/dev/webhost/self", O_RDWR);
    if (fd < 0) { perror("webhost: /dev/webhost/self"); return 1; }
    if (fd != 0) { dup2(fd, 0); close(fd); }
    host_init();
    host_lock();
    if (!strcmp(what, "isolation")) browser_isolation_test_run(report);
    else if (!strcmp(what, "libjs")) browser_libjs_test_run(report);
    else if (!strcmp(what, "libjsdom")) browser_libjs_dom_test_run(report);
    else if (!strcmp(what, "google") || !strcmp(what, "github")) browser_compatibility_test_run(!strcmp(what, "google"), report);
    else if (!strcmp(what, "libjsgoogle") || !strcmp(what, "libjsgithub")) browser_libjs_live_test_run(!strcmp(what, "libjsgoogle"), report);
    else if (!strcmp(what, "site")) browser_site_test_run(report);
    else report("webhost --selftest", 0, "isolation, libjs, libjsdom, site, google, github, libjsgoogle, libjsgithub");
    host_unlock();
    printf("webhost: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed != 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && !strcmp(argv[1], "--selftest")) return selftest(argv[2]);
    if (argc == 2 && !strcmp(argv[1], "--user")) return user();
    if (argc != 1) { fprintf(stderr, "webhost: a service of init's; webhost --selftest WHAT\n"); return 2; }
    int fd = open("/dev/webhost", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("webhost: /dev/webhost"); return 1; }
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = child_ended;
    sigaction(SIGCHLD, &sa, NULL);
    FILE* f = fopen("/run/webhost.pid", "w");
    if (f) { fprintf(f, "%d\n", (int)getpid()); fclose(f); }
    for (;;) {
        char b[64];
        struct pollfd p = { fd, POLLIN, 0 };
        while (waitpid(-1, NULL, WNOHANG) > 0) { }
        if (poll(&p, 1, -1) < 0) { if (errno == EINTR) continue; perror("webhost: poll"); return 1; }
        ssize_t n = read(fd, b, sizeof(b) - 1);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) { perror("webhost: /dev/webhost"); return 1; }
        b[n] = 0;
        b[strcspn(b, "\n")] = 0;
        if (b[0]) start(b);
    }
}
