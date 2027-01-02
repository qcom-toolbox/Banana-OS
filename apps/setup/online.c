/* SPDX-License-Identifier: GPL-3.0-or-later */
/* online.h. What comes from the Internet is read by curl (HTTPS, with the
 * servers' certificates checked), a process with no rights: this one, which
 * is root, only takes bytes from its pipe - a list, which it reads with
 * care, and an image, which counts only with the SHA-256 the list says. */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "online.h"
#include "sha256.h"

#define CURL     "/bin/curl"
#define NOBODY   65534
/* the releases of github.com/qcom-toolbox/Banana-OS, by GitHub's number for it:
 * that stays when its owner's name or its own changes, and nobody else gets it */
#define LIST_URL "https://api.github.com/repositories/1221196378/releases"
#define LIST_MAX (8u << 20)
#define DEEP     40

volatile sig_atomic_t online_stop;

/* ── the list: JSON, read in place ── */

typedef int (*field_fn)(void* ctx, const char* key, const char** p);    /* 1: read it; 0: not one it knows; -1: bad */

static void space(const char** p) { while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') ++*p; }

/* a string, its ASCII escapes undone (others: '?'); what does not fit is left out */
static int js_str(const char** p, char* out, size_t cap) {
    size_t n = 0;
    space(p);
    if (*(*p)++ != '"') return -1;
    for (; **p != '"'; ++*p) {
        char c = **p;
        if (!c) return -1;
        if (c == '\\') {
            c = *++*p;
            if (!c) return -1;
            if (c == 'u') {
                unsigned v = 0;
                for (int i = 0; i < 4; i++) {
                    char h = *++*p;
                    if (h >= '0' && h <= '9') v = v * 16 + (unsigned)(h - '0');
                    else if ((h | 32) >= 'a' && (h | 32) <= 'f') v = v * 16 + (unsigned)((h | 32) - 'a' + 10);
                    else return -1;
                }
                c = v >= ' ' && v < 127 ? (char)v : '?';
            } else if (c != '"' && c != '\\' && c != '/') c = ' ';
        }
        if (out && n + 1 < cap) out[n++] = c;
    }
    ++*p;
    if (out && cap) out[n] = 0;
    return 0;
}

static int js_skip(const char** p, int deep);

static int js_obj(const char** p, field_fn f, void* ctx, int deep) {
    char key[40];
    space(p);
    if (**p != '{' || deep > DEEP) return -1;
    ++*p;
    space(p);
    if (**p == '}') { ++*p; return 0; }
    for (;;) {
        if (js_str(p, key, sizeof(key))) return -1;
        space(p);
        if (*(*p)++ != ':') return -1;
        int r = f ? f(ctx, key, p) : 0;
        if (r < 0 || (!r && js_skip(p, deep + 1))) return -1;
        space(p);
        char c = *(*p)++;
        if (c == '}') return 0;
        if (c != ',') return -1;
    }
}

/* item NULL: skipped */
static int js_arr(const char** p, int (*item)(void* ctx, const char** p), void* ctx, int deep) {
    space(p);
    if (**p != '[' || deep > DEEP) return -1;
    ++*p;
    space(p);
    if (**p == ']') { ++*p; return 0; }
    for (;;) {
        if (item ? item(ctx, p) : js_skip(p, deep + 1)) return -1;
        space(p);
        char c = *(*p)++;
        if (c == ']') return 0;
        if (c != ',') return -1;
    }
}

static int js_skip(const char** p, int deep) {
    space(p);
    if (**p == '"') return js_str(p, NULL, 0);
    if (**p == '{') return js_obj(p, NULL, NULL, deep);
    if (**p == '[') return js_arr(p, NULL, NULL, deep);
    size_t n = strspn(*p, "+-.0123456789aeflnrstuE");           /* (a number, true, false, null) */
    *p += n;
    return n ? 0 : -1;
}

static int js_int(const char** p, long long* v) {
    char* e;
    space(p);
    errno = 0;
    *v = strtoll(*p, &e, 10);
    if (e == *p || errno) return -1;
    *p = e;
    return 0;
}

typedef struct {
    const char* image;
    release_t   now, best;              /* the one being read; the newest so far */
    release_t   a;                      /* the file being read */
    char        tag[40], date[12], state[16], digest[80];
    int         draft;
} list_t;

static int asset_field(void* ctx, const char* k, const char** p) {
    list_t* l = ctx;
    if (!strcmp(k, "name")) return js_str(p, l->a.file, sizeof(l->a.file)) ? -1 : 1;
    if (!strcmp(k, "size")) return js_int(p, &l->a.size) ? -1 : 1;
    if (!strcmp(k, "state")) return js_str(p, l->state, sizeof(l->state)) ? -1 : 1;
    if (!strcmp(k, "browser_download_url")) return js_str(p, l->a.url, sizeof(l->a.url)) ? -1 : 1;
    if (!strcmp(k, "digest")) {
        space(p);
        if (**p != '"') return 0;                                /* (null: a file from before GitHub made them) */
        return js_str(p, l->digest, sizeof(l->digest)) ? -1 : 1;
    }
    return 0;
}

static int asset(void* ctx, const char** p) {
    list_t* l = ctx;
    memset(&l->a, 0, sizeof(l->a));
    l->state[0] = l->digest[0] = 0;
    if (js_obj(p, asset_field, l, 3)) return -1;
    if (strcmp(l->a.file, l->image) || strcmp(l->state, "uploaded") || l->a.size <= 0 || !l->a.url[0]) return 0;
    if (strncmp(l->digest, "sha256:", 7) || strlen(l->digest) != 7 + 64 || strspn(l->digest + 7, "0123456789abcdef") != 64) return 0;
    strcpy(l->a.sha, l->digest + 7);
    l->now = l->a;
    return 0;
}

static int release_field(void* ctx, const char* k, const char** p) {
    list_t* l = ctx;
    char date[40];
    if (!strcmp(k, "tag_name")) return js_str(p, l->tag, sizeof(l->tag)) ? -1 : 1;
    if (!strcmp(k, "assets")) return js_arr(p, asset, l, 2) ? -1 : 1;
    if (!strcmp(k, "draft")) { space(p); l->draft = **p != 'f'; return 0; }
    if (!strcmp(k, "published_at")) {
        space(p);
        if (**p != '"') return 0;
        if (js_str(p, date, sizeof(date))) return -1;
        snprintf(l->date, sizeof(l->date), "%.10s", date);
        return 1;
    }
    return 0;
}

static int release(void* ctx, const char** p) {
    list_t* l = ctx;
    memset(&l->now, 0, sizeof(l->now));
    l->tag[0] = l->date[0] = 0;
    l->draft = 0;
    if (js_obj(p, release_field, l, 1)) return -1;
    const char* t = l->tag;
    if (l->draft || !l->now.sha[0] || strncmp(t, "build-", 6)) return 0;
    size_t d = strspn(t + 6, "0123456789");
    if (!d || d > 8 || t[6 + d]) return 0;
    l->now.n = atoi(t + 6);
    strcpy(l->now.date, l->date);
    if (l->now.n > l->best.n) l->best = l->now;
    return 0;
}

int online_parse(const char* json, const char* image, release_t* r) {
    list_t* l = calloc(1, sizeof(*l));
    const char* p = json;
    if (!l) return -1;
    l->image = image;
    space(&p);
    int bad = *p == '[' ? js_arr(&p, release, l, 0) : release(l, &p);
    int got = bad ? -1 : l->best.n > 0;
    if (got > 0) *r = l->best;
    free(l);
    return got;
}

/* ── curl ── */

static void conf(char* url, size_t cap, int* stable) {
    char b[700];
    snprintf(url, cap, "%s", LIST_URL);
    *stable = 0;
    FILE* f = fopen(UPDATE_CONF, "re");
    while (f && fgets(b, sizeof(b), f)) {
        b[strcspn(b, "\r\n")] = 0;
        size_t n = strlen(b);
        while (n && (b[n - 1] == ' ' || b[n - 1] == '\t')) b[--n] = 0;
        if (!strncmp(b, "url=", 4) && b[4]) snprintf(url, cap, "%s", b + 4);
        if (!strncmp(b, "channel=", 8)) *stable = !strcmp(b + 8, "stable");
    }
    if (f) fclose(f);
}

typedef struct { pid_t pid; int out, err; } curl_t;

static int start(curl_t* c, const char* url, long long from) {
    char range[32], list[500];
    int o[2], e[2], stable;
    conf(list, sizeof(list), &stable);
    /* (not encrypted only where /etc/update.conf, root's, says so) */
    const char* proto = strncmp(list, "http://", 7) ? "=https" : "=https,http";
    char* env[] = { "PATH=/bin", NULL };
    char* argv[40];
    int n = 0;
    argv[n++] = "curl";
    argv[n++] = "-qsSfgL";
    argv[n++] = "--proto"; argv[n++] = (char*)proto;
    argv[n++] = "--proto-redir"; argv[n++] = (char*)proto;
    argv[n++] = "--max-redirs"; argv[n++] = "8";
    argv[n++] = "--connect-timeout"; argv[n++] = "20";
    argv[n++] = "--speed-limit"; argv[n++] = "500";             /* (under 500 bytes/s for 30 s: again) */
    argv[n++] = "--speed-time"; argv[n++] = "30";
    argv[n++] = "-A"; argv[n++] = "BananaOS-update";
    if (from > 0) { snprintf(range, sizeof(range), "%lld", from); argv[n++] = "-C"; argv[n++] = range; }
    argv[n++] = "--url"; argv[n++] = (char*)url;
    argv[n] = NULL;
    if (pipe2(o, O_CLOEXEC)) return -1;
    if (pipe2(e, O_CLOEXEC)) { close(o[0]); close(o[1]); return -1; }
    c->pid = fork();
    if (!c->pid) {
        int nul = open("/dev/null", O_RDWR);
        dup2(nul, 0);
        dup2(o[1], 1);
        dup2(e[1], 2);
        for (int i = 3; i < 64; i++) close(i);
        setpgid(0, 0);                                           /* (^C is this program's: it stops curl) */
        if (geteuid() == 0 && (setgroups(0, NULL) || setgid(NOBODY) || setuid(NOBODY) || geteuid() == 0)) _exit(126);
        execve(CURL, argv, env);
        _exit(127);
    }
    close(o[1]);
    close(e[1]);
    c->out = o[0];
    c->err = e[0];
    if (c->pid > 0) return 0;
    close(o[0]);
    close(e[0]);
    return -1;
}

/* its output, to sink, until it ends: its exit status (-1: sink said no; -2:
 * stopped), and in err what it said was wrong */
static int follow(curl_t* c, int (*sink)(void* ctx, const char* d, size_t n), void* ctx, char* err, int cap) {
    static char b[65536];
    char said[300];
    size_t ns = 0;
    int open_ = 3, rc = 0, st = 0;
    while (open_ && !rc) {
        struct pollfd f[2] = { { open_ & 1 ? c->out : -1, POLLIN, 0 }, { open_ & 2 ? c->err : -1, POLLIN, 0 } };
        if (poll(f, 2, 300) < 0 && errno != EINTR) break;
        if (online_stop) { rc = -2; break; }
        if (f[0].revents) {
            ssize_t r = read(c->out, b, sizeof(b));
            if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) open_ &= ~1;
            if (r > 0 && sink(ctx, b, (size_t)r)) rc = -1;
        }
        if (f[1].revents) {
            ssize_t r = ns < sizeof(said) - 1 ? read(c->err, said + ns, sizeof(said) - 1 - ns) : read(c->err, b, 256);
            if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) open_ &= ~2;
            if (r > 0 && ns < sizeof(said) - 1) ns += (size_t)r;
        }
    }
    if (rc) kill(c->pid, SIGKILL);
    close(c->out);
    close(c->err);
    while (waitpid(c->pid, &st, 0) < 0 && errno == EINTR) {}
    if (rc) return rc;
    st = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    said[ns] = 0;
    char* s = said;
    if (!strncmp(s, "curl: (", 7) && strchr(s, ')')) s = strchr(s, ')') + 1;
    while (*s == ' ') s++;
    s[strcspn(s, "\r\n")] = 0;
    for (char* q = s; *q; q++) if ((unsigned char)*q < ' ' || *q == 127) *q = '?';
    if (st == 127) snprintf(err, (size_t)cap, "curl is not installed (doas apt install curl)");
    else if (st == 6) snprintf(err, (size_t)cap, "no answer from the Internet: is the network connected? (%s)", s);
    else if (st == 60) snprintf(err, (size_t)cap, "%s - is this computer's date right? (date)", s);
    else if (st == 22 && (strstr(s, " 403") || strstr(s, " 429"))) snprintf(err, (size_t)cap, "the server says to ask less often: try again in an hour (%s)", s);
    else if (st) snprintf(err, (size_t)cap, "%s", *s ? s : "the download stopped");
    return st;
}

typedef struct { char* p; size_t n; } text_t;
static int to_text(void* ctx, const char* d, size_t n) {
    text_t* t = ctx;
    if (t->n + n >= LIST_MAX) return -1;
    char* p = realloc(t->p, t->n + n + 1);
    if (!p) return -1;
    memcpy(p + t->n, d, n);
    t->p = p;
    t->n += n;
    p[t->n] = 0;
    return 0;
}

int online_find(const char* image, release_t* r, char* err, int cap) {
    char list[500], url[560];
    int stable, rc = -1;
    conf(list, sizeof(list), &stable);
    snprintf(url, sizeof(url), stable ? "%s/latest" : "%s?per_page=20", list);
    for (int tries = 0; tries < 3; tries++) {
        curl_t c;
        text_t t = { NULL, 0 };
        if (start(&c, url, 0)) { snprintf(err, (size_t)cap, "%s", strerror(errno)); return -1; }
        rc = follow(&c, to_text, &t, err, cap);
        if (rc == 0) {
            rc = t.p ? online_parse(t.p, image, r) : -1;
            free(t.p);
            if (rc < 0) snprintf(err, (size_t)cap, "the list of versions could not be read");
            return rc;
        }
        free(t.p);
        if (rc == -1) snprintf(err, (size_t)cap, "the list of versions is too big");
        if (rc == -2) snprintf(err, (size_t)cap, "stopped");
        if (rc < 0 || (rc != 7 && rc != 18 && rc != 28 && rc != 35 && rc != 52 && rc != 56)) break;
        sleep(1);                                                /* (the connection was cut: again) */
    }
    return -1;
}

/* ── the image ── */

typedef struct { int fd, e; long long at, size; void (*progress)(long long, long long); } file_t;
static int to_file(void* ctx, const char* d, size_t n) {
    file_t* f = ctx;
    if (f->at + (long long)n > f->size) { f->e = EFBIG; return -1; }
    while (n) {
        ssize_t w = write(f->fd, d, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { f->e = w < 0 ? errno : EIO; return -1; }
        d += w;
        n -= (size_t)w;
        f->at += w;
    }
    if (f->progress) f->progress(f->at, f->size);
    return 0;
}

int online_get(const release_t* r, const char* path, void (*progress)(long long, long long), char* err, int cap) {
    file_t f = { open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600), 0, 0, r->size, progress };
    int idle = 0, rc = -1;
    if (f.fd < 0) { snprintf(err, (size_t)cap, "%s: %s", path, strerror(errno)); return -1; }
    f.at = lseek(f.fd, 0, SEEK_END);
    if (f.at < 0 || f.at > f.size) f.at = ftruncate(f.fd, 0) ? 0 : lseek(f.fd, 0, SEEK_SET);
    while (f.at < f.size) {
        curl_t c;
        long long was = f.at;
        if (start(&c, r->url, f.at)) { snprintf(err, (size_t)cap, "%s", strerror(errno)); goto out; }
        int st = follow(&c, to_file, &f, err, cap);
        if (st == -2) { snprintf(err, (size_t)cap, "stopped"); rc = -2; goto out; }
        if (st == -1) {
            snprintf(err, (size_t)cap, f.e == EFBIG ? "the server sent more than the image" : f.e == ENOSPC ? "the disk is full" : "%s", strerror(f.e));
            if (f.e == EFBIG && ftruncate(f.fd, 0)) {}
            goto out;
        }
        if (f.at >= f.size) break;
        if (st == 0) snprintf(err, (size_t)cap, "the server sent only a part");
        /* no such file, no certificate, no curl...: waiting changes nothing */
        if (st == 127 || st == 126 || st == 60 || st == 1 || st == 3 || (st == 22 && strstr(err, " 4"))) goto out;
        if (st == 33) {                                          /* (it cannot go on from the middle) */
            f.at = 0;
            if (ftruncate(f.fd, 0) || lseek(f.fd, 0, SEEK_SET)) { snprintf(err, (size_t)cap, "%s", strerror(errno)); goto out; }
        }
        idle = f.at > was ? 0 : idle + 1;
        if (idle > 6) goto out;                                  /* (nothing came for 7 tries, some two minutes) */
        for (int i = 0; i < (idle ? idle * 20 : 5) && !online_stop; i++) nanosleep(&(struct timespec){ 0, 200000000 }, NULL);
    }
    if (fsync(f.fd)) snprintf(err, (size_t)cap, "%s", strerror(errno));
    else rc = 0;
out:
    close(f.fd);
    return rc;
}

int online_daily(void) {
    char l[700];
    int yes = 1;
    FILE* f = fopen(UPDATE_CONF, "re");
    if (!f) return 1;
    while (fgets(l, sizeof(l), f)) if (!strncmp(l, "check=", 6)) yes = strncmp(l + 6, "no", 2) != 0;
    fclose(f);
    return yes;
}

int online_check(const release_t* r, const char* path, void (*progress)(long long, long long)) {
    static unsigned char b[1 << 20];
    unsigned char sum[SHA256_LEN];
    char hex[2 * SHA256_LEN + 1];
    sha256_ctx_t c;
    long long at = 0;
    ssize_t n;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    sha256_init(&c);
    while ((n = read(fd, b, sizeof(b))) > 0 || (n < 0 && errno == EINTR)) {
        if (online_stop) { close(fd); return -2; }
        if (n < 0) continue;
        sha256_update(&c, b, (uint32_t)n);
        at += n;
        if (progress) progress(at, r->size);
    }
    close(fd);
    if (n < 0) return -1;
    sha256_final(&c, sum);
    for (int i = 0; i < SHA256_LEN; i++) snprintf(hex + 2 * i, 3, "%02x", sum[i]);
    return at == r->size && !strcmp(hex, r->sha);
}
