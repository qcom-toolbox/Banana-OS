/* SPDX-License-Identifier: GPL-3.0-or-later */
/* curl and wget, in ring 3 (they were the kernel's shell commands,
 * shell/netcmds.c): the request is the kernel's network stack's, through
 * http_save (API 38) - the answer's body goes straight to the output (a
 * file, a pipe, the terminal) as it comes, as the user who runs them; a
 * thread of this program shows how far it is. */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

static banana_http_prog_t g_p;
static volatile int g_done;

static void fmt_size(unsigned long long b, char* o, int cap) {
    if (b >= (1ull << 30)) snprintf(o, (size_t)cap, "%u.%02uG", (unsigned)(b >> 30), (unsigned)(((b >> 20) & 1023) * 100 / 1024));
    else if (b >= (1ull << 20)) snprintf(o, (size_t)cap, "%u.%02uM", (unsigned)(b >> 20), (unsigned)(((b >> 10) & 1023) * 100 / 1024));
    else if (b >= 1024) snprintf(o, (size_t)cap, "%u.%02uK", (unsigned)(b >> 10), (unsigned)((b & 1023) * 100 / 1024));
    else snprintf(o, (size_t)cap, "%u", (unsigned)b);
}

static void fmt_rate(unsigned long long bytes, unsigned ms, char* o, int cap) {
    if (!ms) ms = 1;
    char s[24];
    fmt_size(bytes * 1000u / ms, s, sizeof(s));
    snprintf(o, (size_t)cap, "%sB/s", s);
}

static void err_out(const char* tool, const char* msg) { fprintf(stderr, "%s: %s\n", tool, msg); }

/* the address's last part, without its query; "index.html" for none */
static void url_basename(const char* url, char* out, int cap) {
    const char* p = strstr(url, "://");
    p = p ? p + 3 : url;
    p = strchr(p, '/');
    char path[1024];
    snprintf(path, sizeof(path), "%s", p ? p : "/");
    path[strcspn(path, "?#")] = 0;
    char* s = strrchr(path, '/');
    const char* name = s ? s + 1 : path;
    snprintf(out, (size_t)cap, "%s", *name ? name : "index.html");
}

static int need_api(const char* tool) {
    if (BANANA_HAS(__banana, http_save)) return 1;
    err_out(tool, "this system is too old (no http_save)");
    return 0;
}

/* ── curl ──────────────────────────────────────────────────────────── */

static unsigned g_t0;
static int g_silent, g_show;
static unsigned g_max_ms;                /* --max-time (0: none) */
static volatile int g_late;              /* it ran out */

static void curl_progress_line(int final) {
    unsigned long long got = g_p.got, total = g_p.total;
    char g[24], t[24], rate[24];
    fmt_size(got, g, sizeof(g));
    fmt_rate(got, __banana->ticks_ms() - g_t0, rate, sizeof(rate));
    if (total) {
        fmt_size(total, t, sizeof(t));
        fprintf(stderr, "\r  %3u%%  %8s / %-8s  %10s   ", (unsigned)(got * 100 / total), g, t, rate);
    } else fprintf(stderr, "\r  %8s received  %10s   ", g, rate);
    if (final) fputc('\n', stderr);
}

static int curl_progress(void* arg) {
    (void)arg;
    int shown = 0;
    unsigned drawn = g_t0;
    while (!g_done) {
        __banana->sleep_ms(g_max_ms ? 50 : 250);
        if (g_done) break;
        unsigned now = __banana->ticks_ms();
        if (g_max_ms && now - g_t0 >= g_max_ms) { g_late = 1; g_p.cancel = 1; }
        if (g_show && now - drawn >= 250 && (g_p.got || g_p.status)) { curl_progress_line(0); shown = 1; drawn = now; }
    }
    return shown;
}

/* one try, from the start: 0, or curl's exit code (g_p has the rest) */
static int curl_try(banana_http_req_t* rq, int fd) {
    g_p.cancel = 0;
    g_p.status = g_p.code = 0;
    g_p.got = g_p.total = 0;
    g_p.err[0] = g_p.location[0] = 0;
    g_done = g_late = 0;
    if (g_max_ms && (unsigned)rq->timeout_ms > g_max_ms) rq->timeout_ms = (int)g_max_ms;      /* (a silence is not cut short by cancel) */
    g_t0 = __banana->ticks_ms();
    int th = g_show || g_max_ms ? __banana->thread_create(curl_progress, NULL) : -1;
    int rc = __banana->http_save(rq, fd, &g_p, -1);
    g_done = 1;
    int shown = th >= 0 ? __banana->thread_join(th) : 0;
    if (shown) curl_progress_line(1);
    if (rc == 0) return 0;
    if (g_late) {
        g_p.code = 28;
        snprintf(g_p.err, sizeof(g_p.err), "Operation timed out after %u ms with %llu bytes received", __banana->ticks_ms() - g_t0, g_p.got);
    }
    return g_p.code ? g_p.code : 56;
}

/* a failure that may be gone in a moment, as curl's --retry has it */
static int curl_transient(int code) {
    int s = g_p.status;
    return code == 6 || code == 28 ||
           ((code == 0 || code == 22) && (s == 408 || s == 429 || s == 500 || s == 502 || s == 503 || s == 504 || s == 522 || s == 524));
}

/* "30", "0.5": seconds, in ms; -1: not a number */
static long curl_ms(const char* v) {
    char* end;
    double s = strtod(v, &end);
    return end == v || *end || s < 0 || s > 2000000 ? -1 : (long)(s * 1000);
}

static const char CURL_USAGE[] =
    "usage: curl [-4|-6] [-L] [-o file | -O] [-I] [-i] [-v] [-s] [-f] [-A agent] [-H header] [-d data] [-X method]\n"
    "            [-m seconds] [--connect-timeout seconds] [--retry n] [--retry-delay seconds] [--retry-all-errors] <url>";

static int curl_main(int argc, char** argv) {
    const char* url = NULL;
    const char* out_path = NULL;
    const char* data = NULL;
    const char* method = NULL;
    static char headers[2048];
    int remote_name = 0, follow = 0, head = 0, include = 0, verbose = 0, fail = 0;
    long tries = 0, delay = 0, wait_ms = 0, ms, retry_for = 0;
    int retry_all = 0, retry_refused = 0;
    memset(&g_p, 0, sizeof(g_p));
    g_p.user_agent = "curl/8.0 (BananaOS)";
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (a[0] == '-' && a[1] && a[1] != '-') {
            for (int j = 1; a[j]; j++) {               /* combined short flags: -sSL, -Lo file */
                char f = a[j];
                if (f == '6') g_p.family = 6;
                else if (f == '4') g_p.family = 4;
                else if (f == 'L') follow = 1;
                else if (f == 'I') head = 1;
                else if (f == 'i') include = 1;
                else if (f == 'v') verbose = 1;
                else if (f == 's') g_silent = 1;
                else if (f == 'f') fail = 1;
                else if (f == 'S' || f == 'k') {}       /* accepted, no-op */
                else if (f == 'O') remote_name = 1;
                else if (strchr("oAdXHm", f) && (a[j + 1] || i + 1 < argc)) {
                    const char* v = a[j + 1] ? a + j + 1 : argv[++i];      /* (-ofile, or -o file) */
                    if (f == 'o') out_path = v;
                    else if (f == 'm') {
                        if ((ms = curl_ms(v)) < 0) { fprintf(stderr, "curl: -m: not a number of seconds: %s\n", v); return 2; }
                        g_max_ms = (unsigned)ms;
                    }
                    else if (f == 'A') g_p.user_agent = v;
                    else if (f == 'd') data = v;
                    else if (f == 'X') method = v;
                    else if (strlen(headers) + strlen(v) + 3 < sizeof(headers)) { strcat(headers, v); strcat(headers, "\r\n"); }
                    break;
                } else { fprintf(stderr, "%s\n", CURL_USAGE); return 2; }
            }
        } else if (!strcmp(a, "--ipv6")) g_p.family = 6;
        else if (!strcmp(a, "--ipv4")) g_p.family = 4;
        else if (!strcmp(a, "--location")) follow = 1;
        else if (!strcmp(a, "--head")) head = 1;
        else if (!strcmp(a, "--include")) include = 1;
        else if (!strcmp(a, "--silent")) g_silent = 1;
        else if (!strcmp(a, "--fail")) fail = 1;
        else if (!strcmp(a, "--insecure") || !strcmp(a, "--show-error")) {}
        else if (!strcmp(a, "--retry-all-errors")) retry_all = 1;
        else if (!strcmp(a, "--retry-connrefused")) retry_refused = 1;
        else if ((!strcmp(a, "--retry") || !strcmp(a, "--retry-delay") || !strcmp(a, "--retry-max-time") || !strcmp(a, "--connect-timeout") ||
                  !strcmp(a, "--max-time")) && i + 1 < argc) {
            const char* v = argv[++i];
            if ((ms = curl_ms(v)) < 0) { fprintf(stderr, "curl: %s: not a number: %s\n", a, v); return 2; }
            if (!strcmp(a, "--retry")) tries = ms / 1000;
            else if (!strcmp(a, "--retry-delay")) delay = ms;
            else if (!strcmp(a, "--retry-max-time")) retry_for = ms;
            else if (!strcmp(a, "--max-time")) g_max_ms = (unsigned)ms;
            else wait_ms = ms;
        }
        else if (!strcmp(a, "--remote-name")) remote_name = 1;
        else if (!strcmp(a, "--verbose")) verbose = 1;
        else if (!strcmp(a, "--output") && i + 1 < argc) out_path = argv[++i];
        else if ((!strcmp(a, "--data") || !strcmp(a, "--data-raw")) && i + 1 < argc) data = argv[++i];
        else if (!strcmp(a, "--request") && i + 1 < argc) method = argv[++i];
        else if (!strcmp(a, "--user-agent") && i + 1 < argc) g_p.user_agent = argv[++i];
        else if (!strcmp(a, "--header") && i + 1 < argc) {
            const char* v = argv[++i];
            if (strlen(headers) + strlen(v) + 3 < sizeof(headers)) { strcat(headers, v); strcat(headers, "\r\n"); }
        } else if (!strcmp(a, "--tls13-ciphers") && i + 1 < argc) {
            const char* list = argv[++i];
            int aes = strstr(list, "AES_128_GCM") != NULL, cc = strstr(list, "CHACHA20") != NULL;
            g_p.ciphers = aes && !cc ? 1 : cc && !aes ? 2 : 0;
        } else if (a[0] == '-') { fprintf(stderr, "%s\n", CURL_USAGE); return 2; }
        else url = a;
    }
    if (!url) {
        fprintf(stderr, "%s\n       e.g. curl http://example.com    curl -L -o page.html https://example.com\n", CURL_USAGE);
        return 2;
    }
    if (!need_api("curl")) return 1;
    char name[256];
    if (remote_name && !out_path) { url_basename(url, name, sizeof(name)); out_path = name; }
    int fd = 1;
    if (out_path && !strcmp(out_path, "-")) out_path = NULL;
    if (out_path && !head) {
        fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) { fprintf(stderr, "curl: (23) cannot create output file '%s'\n", out_path); return 23; }
    }
    fflush(stdout);
    banana_http_req_t rq;
    memset(&rq, 0, sizeof(rq));
    rq.url = url;
    rq.method = method ? method : head ? "HEAD" : data ? "POST" : "GET";
    rq.headers = headers[0] ? headers : NULL;
    if (data) { rq.body = data; rq.body_len = strlen(data); rq.content_type = "application/x-www-form-urlencoded"; }
    rq.timeout_ms = wait_ms > 20000 ? (int)wait_ms : 20000;     /* (one limit for the connection and for each silence after it) */
    g_p.flags = (fail ? 0 : BANANA_XFER_ANY) | (follow ? 0 : BANANA_XFER_NOFOLLOW) |
                (include || head ? BANANA_XFER_INCLUDE : 0) | (fd == 1 && isatty(1) ? BANANA_XFER_TEXT : 0);
    g_p.trace_fd = verbose ? 2 : 0;
    g_show = fd != 1 && !g_silent;
    int code;
    unsigned began = __banana->ticks_ms();
    for (long nap = delay ? delay : 1000;; nap = delay ? delay : nap >= 300000 ? 600000 : nap * 2) {
        code = curl_try(&rq, fd);
        int again = curl_transient(code) || (code && retry_all) || (code == 7 && retry_refused);
        if (!again || code == 23 || tries <= 0 || (retry_for && __banana->ticks_ms() - began + (unsigned long)nap > (unsigned long)retry_for)) break;
        if (!g_silent) {
            if (code == 0 || code == 22) fprintf(stderr, "curl: the server answered %d", g_p.status);
            else fprintf(stderr, "curl: (%d) %s", code, g_p.err);
            fprintf(stderr, " - again in %ld s (%ld %s left)\n", (nap + 999) / 1000, tries, tries == 1 ? "try" : "tries");
        }
        tries--;
        __banana->sleep_ms((int)nap);
        if (fd != 1 && (lseek(fd, 0, SEEK_SET) < 0 || ftruncate(fd, 0) < 0)) {      /* (from the start again) */
            code = 23;
            snprintf(g_p.err, sizeof(g_p.err), "cannot empty '%s'", out_path);
            break;
        }
    }
    if (fd != 1) close(fd);
    if (code) {
        if (code == 23 && !strcmp(g_p.err, "binary"))
            fputs("\nWarning: Binary output can mess up your terminal. Use \"--output <FILE>\" (-o)\n"
                  "Warning: to save it to a file instead.\n", stderr);
        else if (code == 22) fprintf(stderr, "curl: (22) The requested URL returned error: %d\n", g_p.status);
        else fprintf(stderr, "curl: (%d) %s\n", code, g_p.err);
        return code;
    }
    if (!follow && g_p.status >= 300 && g_p.status < 400 && g_p.location[0] && !g_silent && !head)
        fprintf(stderr, "\n(curl: %d redirect to %s - use -L to follow)\n", g_p.status, g_p.location);
    if (fd != 1 && !g_silent) {
        unsigned ms = __banana->ticks_ms() - g_t0;
        char sz[24], rate[24];
        fmt_size(g_p.got, sz, sizeof(sz));
        fmt_rate(g_p.got, ms, rate, sizeof(rate));
        fprintf(stderr, "  saved %s bytes to '%s' in %u.%02us (%s)\n", sz, out_path, ms / 1000u, ms % 1000u / 10u, rate);
    }
    return 0;
}

/* ── wget ──────────────────────────────────────────────────────────── */

static int g_quiet, g_head_shown, g_bar_shown;
static char g_name[64], g_out[1024];
static unsigned g_wt0;

static void wget_head(void) {
    if (g_head_shown || !g_p.status) return;
    g_head_shown = 1;
    if (g_quiet) return;
    printf("HTTP request sent, awaiting response... %d %s\n", g_p.status, g_p.reason);
    if (g_p.status < 200 || g_p.status >= 300) return;
    char s[24];
    if (g_p.total) {
        fmt_size(g_p.total, s, sizeof(s));
        printf("Length: %llu (%s) [%s]\n", g_p.total, s, g_p.content_type[0] ? g_p.content_type : "unknown");
    } else printf("Length: unspecified [%s]\n", g_p.content_type[0] ? g_p.content_type : "unknown");
    printf("Saving to: '%s'\n\n", g_out);
    fflush(stdout);
}

static void wget_bar(void) {
    if (g_quiet || g_p.status < 200 || g_p.status >= 300) return;
    unsigned long long got = g_p.got, total = g_p.total;
    char g[24], rate[24], bar[24];
    fmt_size(got, g, sizeof(g));
    fmt_rate(got, __banana->ticks_ms() - g_wt0, rate, sizeof(rate));
    if (total) {
        unsigned pct = (unsigned)(got * 100 / total);
        if (pct > 100) pct = 100;
        unsigned fill = pct * 20 / 100;
        for (unsigned i = 0; i < 20; i++) bar[i] = i < fill ? '=' : i == fill ? '>' : ' ';
        bar[20] = 0;
        printf("\r%-18s %3u%%[%s] %8s  %10s ", g_name, pct, bar, g, rate);
    } else printf("\r%-18s      [ <=> ]  %8s  %10s ", g_name, g, rate);
    fflush(stdout);
    g_bar_shown = 1;
}

static int wget_progress(void* arg) {
    (void)arg;
    while (!g_done) {
        __banana->sleep_ms(250);
        if (g_done) break;
        wget_head();
        if (g_head_shown) wget_bar();
    }
    return 0;
}

static int exists(const char* path) { return access(path, F_OK) == 0; }

static int wget_main(int argc, char** argv) {
    const char* url = NULL;
    const char* out = NULL;
    memset(&g_p, 0, sizeof(g_p));
    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "-O") || !strcmp(argv[i], "--output-document")) && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quiet")) g_quiet = 1;
        else if (!strcmp(argv[i], "-6") || !strcmp(argv[i], "--inet6-only")) g_p.family = 6;
        else if (!strcmp(argv[i], "-4") || !strcmp(argv[i], "--inet4-only")) g_p.family = 4;
        else if (argv[i][0] == '-') { fputs("usage: wget [-4|-6] [-q] [-O file] <url>\n", stderr); return 2; }
        else url = argv[i];
    }
    if (!url) {
        fputs("usage: wget [-4|-6] [-q] [-O file] <url>\n       e.g. wget -O ~/Pictures/wall.jpg https://example.com/wall.jpg\n", stderr);
        return 2;
    }
    if (!need_api("wget")) return 1;
    if (out) snprintf(g_out, sizeof(g_out), "%s", out);
    else {                                               /* the address's name; never over another (name.1...) */
        char base[256];
        url_basename(url, base, sizeof(base));
        snprintf(g_out, sizeof(g_out), "%s", base);
        for (int n = 1; exists(g_out) && n < 100; n++) snprintf(g_out, sizeof(g_out), "%s.%d", base, n);
    }
    const char* sl = strrchr(g_out, '/');
    snprintf(g_name, sizeof(g_name), "%s", sl ? sl + 1 : g_out);
    if (!g_quiet) {
        time_t now = time(NULL);
        struct tm* tm = localtime(&now);
        if (tm) printf("--%04d-%02d-%02d %02d:%02d:%02d--  %s\n", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                       tm->tm_hour, tm->tm_min, tm->tm_sec, url);
        else printf("--  %s\n", url);
        fflush(stdout);
    }
    int fd = open(g_out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { fprintf(stderr, "wget: cannot write to '%s'\n", g_out); return 3; }
    banana_http_req_t rq;
    memset(&rq, 0, sizeof(rq));
    rq.url = url;
    rq.timeout_ms = 20000;
    g_p.user_agent = "Wget/1.21 (BananaOS)";
    g_p.max_redirects = 20;
    g_wt0 = __banana->ticks_ms();
    int th = __banana->thread_create(wget_progress, NULL);
    int rc = __banana->http_save(&rq, fd, &g_p, -1);
    g_done = 1;
    if (th >= 0) __banana->thread_join(th);
    close(fd);
    wget_head();
    if (rc == 0 && g_bar_shown) wget_bar();
    if (g_bar_shown) putchar('\n');
    if (rc != 0) {
        remove(g_out);                                   /* (no file for an error) */
        if (g_p.code == 22) fprintf(stderr, "wget: ERROR %d: %s.\n", g_p.status, g_p.reason);
        else err_out("wget", g_p.err);
        return g_p.code == 22 ? 8 : 4;
    }
    if (!g_quiet) {
        char rate[24];
        fmt_rate(g_p.got, __banana->ticks_ms() - g_wt0, rate, sizeof(rate));
        if (g_p.total) printf("\n'%s' saved [%llu/%llu] (%s)\n", g_out, g_p.got, g_p.total, rate);
        else printf("\n'%s' saved [%llu] (%s)\n", g_out, g_p.got, rate);
    }
    return 0;
}

int main(int argc, char** argv) {
    const char* me = argc > 0 ? argv[0] : "curl";
    const char* s = strrchr(me, '/');
    if (s) me = s + 1;
    if (!strcmp(me, "wget")) return wget_main(argc, argv);
    if (!strcmp(me, "curl")) return curl_main(argc, argv);
    if (argc > 1 && (!strcmp(argv[1], "wget") || !strcmp(argv[1], "curl")))   /* netget curl ... */
        return !strcmp(argv[1], "wget") ? wget_main(argc - 1, argv + 1) : curl_main(argc - 1, argv + 1);
    fputs("netget: run as curl or wget\n", stderr);
    return 2;
}
