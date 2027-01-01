/* SPDX-License-Identifier: GPL-3.0-or-later */
/* repod's downloads. The server's bytes - HTTP headers, TLS records - are
 * read by a process of their own, which has no rights and no file open but
 * its pipe: `repod --get URL`, started for each URL. What it writes:
 *   't' N               the size that is coming (4294967295: not known)
 *   'd' N  N bytes      a piece
 *   'e' N  N bytes      it failed: why
 *   'k' 0               that was all of it
 * (N: 4 bytes, the lowest first). */
#include <confine.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "http.h"
#include "repod.h"

#define NOBODY 65534
#define SELF   "/apps/repod/app-x86_64"
#define PIECE  32768u

/* ── the process that downloads ── */

static int put(const void* p, size_t n) {
    const char* c = p;
    while (n) {
        ssize_t w = write(1, c, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        c += w;
        n -= (size_t)w;
    }
    return 0;
}

static int frame(char kind, uint32_t n, const void* p) {
    unsigned char h[5] = { (unsigned char)kind, (unsigned char)n, (unsigned char)(n >> 8), (unsigned char)(n >> 16), (unsigned char)(n >> 24) };
    return put(h, 5) || (p && n && put(p, n)) ? -1 : 0;
}

static int body(void* ctx, const uint8_t* d, uint32_t n) {
    (void)ctx;
    for (uint32_t k; n; n -= k, d += k) {
        k = n < PIECE ? n : PIECE;
        if (frame('d', k, d)) return -1;
    }
    return 0;
}

static void progress(void* ctx, uint32_t got, int32_t total) {
    static int32_t said = -2;
    (void)ctx; (void)got;
    if (total != said) { said = total; frame('t', total < 0 ? 0xFFFFFFFFu : (uint32_t)total, NULL); }
}

static int why(const char* s) { frame('e', (uint32_t)strlen(s), s); return 1; }

int get_main(const char* url) {
    char e[200], b[260];
    signal(SIGPIPE, SIG_DFL);
    if (geteuid() == 0 && (setgroups(0, NULL) || setgid(NOBODY) || setuid(NOBODY) || geteuid() == 0)) return why("cannot give up root's rights");
    static const char* const READS[] = { "r/etc", NULL };
    if (confine(CONFINE_NET, READS) != 0 && errno != ENOSYS) return why("cannot give up its rights");
    http_request_t rq;
    http_response_t* r = calloc(1, sizeof(*r));
    if (!r) return why("out of memory");
    memset(&rq, 0, sizeof(rq));
    rq.method = "GET";
    rq.follow_redirects = 1;
    rq.max_redirects = 10;
    rq.timeout_ms = 20000;
    rq.user_agent = "BananaOS-apt/1.0";
    rq.on_body = body;
    rq.on_progress = progress;
    rq.insecure = 1;                                    /* (what it brings is signed: kernel/repo.c) */
    if (http_fetch(url, &rq, r, e, sizeof(e)) != NET_OK) return why(e);
    if (r->status >= 300) { snprintf(b, sizeof(b), "HTTP %d %s", r->status, r->reason); return why(b); }
    return frame('k', 0, NULL) ? 1 : 0;
}

/* ── repod's side ── */

/* A short answer of an HTTPS server that has to be the one it says it is: curl
 * checks its certificate (the downloads' own code does not - what they bring
 * is signed). 0 with it in out, or -1 */
int repod_ask(const char* url, char* out, int cap) {
    int fd[2], n = 0, st = -1;
    if (pipe2(fd, O_CLOEXEC) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        dup2(nul, 0);
        dup2(fd[1], 1);
        dup2(nul, 2);
        for (int i = 3; i < 64; i++) close(i);
        char* const argv[] = { "curl", "-qsfL", "--proto", "=https", "--proto-redir", "=https", "--max-redirs", "3", "--connect-timeout", "10", "--max-time", "20",
                               "-A", "BananaOS-apt", "--url", (char*)url, NULL };
        char* const env[] = { "PATH=/bin", NULL };
        if (geteuid() == 0 && (setgroups(0, NULL) || setgid(NOBODY) || setuid(NOBODY) || geteuid() == 0)) _exit(126);
        static const char* const CURL[] = { "x/bin", "x/usr", "x/lib", "x/system", "x/apps", "r/etc", NULL };
        if (confine(CONFINE_NET | CONFINE_EXEC, CURL) != 0 && errno != ENOSYS) _exit(126);
        execve("/bin/curl", argv, env);
        _exit(127);
    }
    close(fd[1]);
    repod_unlock();                                     /* (others are served meanwhile) */
    for (ssize_t k; pid > 0 && n < cap - 1; n += (int)k) {
        k = read(fd[0], out + n, (size_t)(cap - 1 - n));
        if (k < 0 && errno == EINTR) k = 0;
        else if (k <= 0) break;
    }
    out[n] = 0;
    close(fd[0]);                                       /* (more than that: curl ends) */
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    repod_lock();
    return pid > 0 && WIFEXITED(st) && !WEXITSTATUS(st) ? 0 : -1;
}

/* n bytes of the pipe: 0; -1: it ended; -2: stopped. The status is said
 * again meanwhile, which also tells whether who asked is still there */
static int take(int fd, void* p, uint32_t n, const char* what, uint32_t got, int32_t total) {
    char* c = p;
    while (n) {
        struct pollfd f = { fd, POLLIN, 0 };
        int r = poll(&f, 1, 500);
        if (r < 0 && errno != EINTR) return -1;
        if (r <= 0) { repo_progress(what, got, total); if (repod_stopped()) return -2; continue; }
        ssize_t k = read(fd, c, n);
        if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (k <= 0) return -1;
        c += k;
        n -= (uint32_t)k;
    }
    return 0;
}

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int get_url(const char* url, const char* what, int (*sink)(void*, const uint8_t*, uint32_t), void* ctx, char* err, int ecap) {
    int fd[2], rc = -1;
    if (pipe2(fd, O_CLOEXEC) != 0) { snprintf(err, (size_t)ecap, "%s", strerror(errno)); return -1; }
    uint8_t* b = malloc(PIECE);
    pid_t pid = b ? fork() : -1;
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        dup2(nul, 0);
        dup2(fd[1], 1);
        dup2(nul, 2);
        for (int i = 3; i < 64; i++) close(i);
        if (chdir("/") != 0) _exit(1);
        char* const env[] = { "PATH=/bin", NULL };
        execle(SELF, "repod", "--get", url, (char*)NULL, env);
        _exit(127);
    }
    close(fd[1]);
    snprintf(err, (size_t)ecap, "%s", pid < 0 ? "cannot start the download" : "the download ended by itself");
    uint32_t got = 0;
    int32_t total = -1;
    long long said = 0;
    while (pid > 0) {
        uint8_t h[5];
        int r = take(fd[0], h, 5, what, got, total);
        uint32_t n = r ? 0 : h[1] | (uint32_t)h[2] << 8 | (uint32_t)h[3] << 16 | (uint32_t)h[4] << 24;
        if (!r && h[0] == 'k') { rc = 0; break; }
        if (!r && h[0] == 't') { total = n > 0x7FFFFFFFu ? -1 : (int32_t)n; continue; }
        if (!r && (n > PIECE || (h[0] != 'd' && h[0] != 'e'))) break;
        if (!r) r = take(fd[0], b, n, what, got, total);
        if (r == -2) snprintf(err, (size_t)ecap, "stopped");
        if (r) break;
        if (h[0] == 'e') { snprintf(err, (size_t)ecap, "%.*s", (int)n, (const char*)b); break; }
        if (sink(ctx, b, n) != 0) { snprintf(err, (size_t)ecap, "too big, or no room for it"); break; }
        got += n;
        if (now_ms() - said > 100) {
            said = now_ms();
            repo_progress(what, got, total);
            if (repod_stopped()) { snprintf(err, (size_t)ecap, "stopped"); break; }
        }
    }
    close(fd[0]);
    if (pid > 0) {
        int st;
        if (rc) kill(pid, SIGKILL);
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    }
    free(b);
    return rc;
}
