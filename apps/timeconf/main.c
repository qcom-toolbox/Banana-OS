/* SPDX-License-Identifier: GPL-3.0-or-later */
/* timezone and ntp: the clock's settings, read from /proc/clock and
 * /proc/timezones and changed by writing an order to /proc/clock
 * (kernel/clockctl.h), which only root may: run by another user, a change
 * goes through doas (the password, if one is needed). */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static const char* me;
static int g_argc;
static char** g_argv;

static int fail(const char* msg) { fprintf(stderr, "%s: %s\n", me, msg); return 1; }
static int usage(const char* s) { fprintf(stderr, "usage: %s\n", s); return 2; }

/* not root: the whole command again, by doas - it comes back only when
 * that failed */
static int as_root(void) {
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

/* the order written to /proc/clock; 0, or 1 (said why) */
static int order(const char* text) {
    if (as_root()) return 1;
    int fd = open("/proc/clock", O_WRONLY);
    if (fd < 0) { fprintf(stderr, "%s: /proc/clock: %s\n", me, strerror(errno)); return 1; }
    ssize_t n = (ssize_t)strlen(text), r = write(fd, text, (size_t)n);
    const char* dot = strchr(text, '.');
    if (r < 0 && errno == EINVAL && dot) { n = dot - text; r = write(fd, text, (size_t)n); }   /* (an older system: whole seconds) */
    int e = errno;
    close(fd);
    if (r == n) return 0;
    return fail(r < 0 && e == ERANGE ? "the clock could not be set (it holds 2000-2099)" : r < 0 ? strerror(e) : "the system refused it");
}

static char g_clock[1024];

static int load(void) {
    FILE* f = fopen("/proc/clock", "r");
    if (!f) { fprintf(stderr, "%s: /proc/clock: %s\n", me, strerror(errno)); return 1; }
    g_clock[fread(g_clock, 1, sizeof(g_clock) - 1, f)] = 0;
    fclose(f);
    return 0;
}

/* the value of "key: ..." in /proc/clock (loaded) */
static const char* get(const char* key) {
    static char v[4][128];
    static int k;
    char* out = v[k++ & 3];
    size_t len = strlen(key);
    out[0] = 0;
    for (const char* l = g_clock; *l;) {
        size_t n = strcspn(l, "\n");
        if (!strncmp(l, key, len) && l[len] == ':') { snprintf(out, 128, "%.*s", (int)(n - len - 2), l + len + 2); break; }
        l += n + (l[n] != 0);
    }
    return out;
}

/* ── timezone ── */

/* "UTC+01:00" */
static const char* offset(int secs, char* out, size_t cap) {
    int m = abs(secs) / 60;
    snprintf(out, cap, "UTC%c%02d:%02d", secs < 0 ? '-' : '+', m / 60, m % 60);
    return out;
}

static void zone_line(void) {
    char o[16];
    printf("%s (%s, %s%s)\n", get("places"), get("zone"), offset(atoi(get("offset")), o, sizeof(o)), atoi(get("summer")) ? ", summer time" : "");
}

typedef struct { char *id, *places; int off; } zone_t;
static zone_t g_zone[256];
static int g_zones;

static int zones(void) {
    static char text[32768];
    FILE* f = fopen("/proc/timezones", "r");
    if (!f) { fprintf(stderr, "%s: /proc/timezones: %s\n", me, strerror(errno)); return 1; }
    text[fread(text, 1, sizeof(text) - 1, f)] = 0;
    fclose(f);
    for (char* l = text; *l && g_zones < 256;) {
        char* next = l + strcspn(l, "\n");
        if (*next) *next++ = 0;
        char *id = strsep(&l, "\t"), *off = strsep(&l, "\t");
        if (off && l) g_zone[g_zones++] = (zone_t){ id, l, atoi(off) };
        l = next;
    }
    return 0;
}

/* every word of q is in the zone's name or places */
static int matches(const zone_t* z, const char* q) {
    char b[128], *s = b, *w;
    snprintf(b, sizeof(b), "%s", q);
    while ((w = strsep(&s, " ")))
        if (*w && !strcasestr(z->id, w) && !strcasestr(z->places, w)) return 0;
    return 1;
}

static void list(const char* q) {
    char o[16];
    const char* cur = get("zone");
    for (int i = 0; i < g_zones; i++)
        if (matches(&g_zone[i], q))
            printf("%c %-31s %-10s %s\n", strcmp(g_zone[i].id, cur) ? ' ' : '*', g_zone[i].id, offset(g_zone[i].off, o, sizeof(o)), g_zone[i].places);
}

static void now(void) {
    static const char* const DAY[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    char a[64];
    time_t t = (time_t)strtoul(get("utc"), NULL, 10) + atoi(get("offset"));
    struct tm* m = gmtime(&t);
    strftime(a, sizeof(a), "%Y-%m-%d %H:%M:%S", m);
    printf("%s %s  ", a, DAY[m->tm_wday]);
    zone_line();
}

static int timezone_(int argc, char** argv) {
    char q[128] = "", b[160];
    int all = argc > 1 && !strcmp(argv[1], "list");
    if (load()) return 1;
    if (argc == 1) { zone_line(); return 0; }
    if (argv[1][0] == '-') return usage("timezone [list [words] | <zone or place> | chip [utc|local]]");
    if (!strcmp(argv[1], "chip")) {
        if (argc > 3 || (argc == 3 && strcmp(argv[2], "utc") && strcmp(argv[2], "local"))) return usage("timezone chip [utc|local]");
        if (argc == 3) {
            snprintf(b, sizeof(b), "chip %s", argv[2]);
            if (order(b) || load()) return 1;
        }
        printf("The computer's clock keeps %s.\n", !strcmp(get("chip"), "utc") ? "UTC (as Linux does)" : "the local time (as Windows does)");
        return 0;
    }
    for (int i = all ? 2 : 1; i < argc; i++) {
        if (strlen(q) + strlen(argv[i]) + 2 > sizeof(q)) return fail("too long");
        if (q[0]) strcat(q, " ");
        strcat(q, argv[i]);
    }
    if (zones()) return 1;
    if (all) { list(q); return 0; }
    int pick = -1, n = 0;
    for (int i = 0; i < g_zones; i++) if (!strcasecmp(g_zone[i].id, q)) { pick = i; n = 1; }
    if (pick < 0) for (int i = 0; i < g_zones; i++) if (matches(&g_zone[i], q)) { pick = i; n++; }
    if (n != 1) {
        if (n) { fprintf(stderr, "timezone: %d zones match '%s' - say which:\n", n, q); list(q); }
        else fprintf(stderr, "timezone: no zone matches '%s' (`timezone list` shows them)\n", q);
        return 1;
    }
    snprintf(b, sizeof(b), "zone %s", g_zone[pick].id);
    if (order(b) || load()) return 1;
    printf("Time zone: ");
    zone_line();
    now();
    return 0;
}

/* ── ntp ── (SNTP, RFC 4330: one question, one answer) */

#define EPOCH 2208988800ull

static int64_t ms_now(clockid_t c) {
    struct timespec t;
    clock_gettime(c, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* an NTP time in milliseconds since 1970 - its seconds wrap in 2036, and
 * the clock holds 2000-2099: no two eras in that. -1: outside */
static int64_t stamp(const uint8_t* p) {
    uint64_t raw = be32(p), sec = raw + (raw < EPOCH ? 1ull << 32 : 0) - EPOCH;
    if (sec < 946684800ull || sec > 4102444799ull) return -1;
    return (int64_t)(sec * 1000 + (((uint64_t)be32(p + 4) * 1000) >> 32));
}

typedef struct { int64_t utc_ms, offset_ms; int stratum, delay_ms; } answer_t;

/* 1 if b answers the question q asked at local time t1, delay ms ago */
static int answers(const uint8_t* b, ssize_t n, const uint8_t* q, int64_t t1, int64_t gone, answer_t* a) {
    if (n < 48) return 0;
    int version = (b[0] >> 3) & 7;
    if ((b[0] & 7) != 4 || (version != 3 && version != 4) || (b[0] >> 6) == 3 || !b[1] || b[1] > 15 || memcmp(b + 24, q + 40, 8)) return 0;
    int64_t t2 = stamp(b + 32), t3 = stamp(b + 40);
    if (t2 < 0 || t3 < t2 || t3 - t2 > gone) return 0;
    a->stratum = b[1];
    a->delay_ms = (int)(gone - (t3 - t2));
    a->utc_ms = t3 + a->delay_ms / 2;
    a->offset_ms = (t2 + t3) / 2 - (t1 + gone / 2);
    return 1;
}

static int ntp(int argc, char** argv) {
    int set = argc > 1 && !strcmp(argv[1], "--set"), arg = set ? 2 : 1;
    if (argc > arg + 1 || (argc > arg && argv[arg][0] == '-')) return usage("ntp [--set] [server[:port]]");
    if (set && as_root()) return 1;                       /* (asked before the wait, not after) */
    char* host = argc > arg ? argv[arg] : "pool.ntp.org";
    char *colon = argc > arg ? strchr(host, ':') : NULL, *port = "123";
    if (colon) { *colon = 0; port = colon + 1; }
    struct addrinfo hint = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *ai = NULL;
    int e = getaddrinfo(host, port, &hint, &ai);
    if (e || !ai) { fprintf(stderr, "ntp: %s: %s\n", host, gai_strerror(e)); return 1; }
    int fd = socket(AF_INET, SOCK_DGRAM, 0), got = 0;
    /* (connected: only that server's packets come) */
    if (fd < 0 || connect(fd, ai->ai_addr, ai->ai_addrlen)) { fprintf(stderr, "ntp: %s: %s\n", host, strerror(errno)); return 1; }
    freeaddrinfo(ai);
    answer_t a;
    for (int try = 0; try < 3 && !got; try++) {
        uint8_t q[48] = { 4 << 3 | 3 }, b[512];
        /* the time sent is a random number, given back by the answer: one
         * that does not come from there cannot know it */
        if (getrandom(q + 40, 8, 0) != 8) return fail("no random numbers");
        int64_t t1 = ms_now(CLOCK_REALTIME), m1 = ms_now(CLOCK_MONOTONIC), gone;
        if (send(fd, q, sizeof(q), 0) != sizeof(q)) { fprintf(stderr, "ntp: %s: %s\n", host, strerror(errno)); return 1; }
        while (!got && (gone = ms_now(CLOCK_MONOTONIC) - m1) < 2000) {
            struct pollfd p = { fd, POLLIN, 0 };
            if (poll(&p, 1, (int)(2000 - gone)) <= 0) continue;
            ssize_t n = recv(fd, b, sizeof(b), 0);
            if (n < 0 && errno == ECONNREFUSED) { fprintf(stderr, "ntp: %s: %s\n", host, strerror(errno)); return 1; }
            got = answers(b, n, q, t1, ms_now(CLOCK_MONOTONIC) - m1, &a);
        }
    }
    if (!got) { fprintf(stderr, "ntp: %s: no answer\n", host); return 1; }
    printf("ntp: UTC %lld; stratum %d; delay %d ms; approximate offset %lld ms\n", (long long)(a.utc_ms / 1000), a.stratum, a.delay_ms, (long long)a.offset_ms);
    if (set) {
        char t[40];
        snprintf(t, sizeof(t), "utc %lld.%03d", (long long)(a.utc_ms / 1000), (int)(a.utc_ms % 1000));
        if (order(t)) return 1;
        puts("ntp: UTC clock set");
    }
    return 0;
}

int main(int argc, char** argv) {
    me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    g_argc = argc;
    g_argv = argv;
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
    if (!strcmp(me, "timezone")) return timezone_(argc, argv);
    if (!strcmp(me, "ntp")) return ntp(argc, argv);
    fprintf(stderr, "timeconf: timezone, ntp\n");
    return 2;
}
