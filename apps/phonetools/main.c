/* SPDX-License-Identifier: GPL-3.0-or-later */
/* adb and fastboot, the Android platform tools, over USB. There is no adb
 * server: each command opens the phone (/dev/usb/androidN, one at a time:
 * usb/adbdev.c), does its work and lets go. /proc/hw/phones lists them.
 *
 * adb: CNXN, then the phone's AUTH token signed with this computer's RSA key
 * (made once, kept in ~/.android); a phone that does not know the key gets
 * the public one and asks its user. Then streams: OPEN a service ("shell:",
 * "sync:", "reboot:"), WRTE both ways (each acknowledged with OKAY), CLSE.
 * push and pull speak the sync protocol inside a "sync:" stream.
 *
 * fastboot: text commands, answered INFO / TEXT (shown) and finally OKAY,
 * FAIL or DATA (send that many bytes, as for download:). */
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "../../crypto/rsa.h"

static const char* me;
static int g_fd = -1;
static volatile sig_atomic_t g_stop;

static int fail(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static int fail(const char* fmt, ...) {
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "%s: ", me);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return -1;
}

static uint32_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static void stop(int sig) { (void)sig; g_stop = 1; }

static void out(const void* p, size_t n) {
    if (n) fwrite(p, 1, n, stdout);
    fflush(stdout);
}

/* ── the phones plugged in ── */

typedef struct { char dev[16], kind[12], ids[12], serial[64], product[48], maker[40]; } phone_t;
#define PHONES 8

static int phones(phone_t* list, const char* kind) {
    FILE* f = fopen("/proc/hw/phones", "r");
    char line[400];
    int n = 0;
    if (!f) return 0;
    while (n < PHONES && fgets(line, sizeof(line), f)) {
        phone_t p;
        char *at = line, *part[6] = { 0 };
        line[strcspn(line, "\n")] = 0;
        for (int i = 0; i < 6; i++) part[i] = strsep(&at, "\t");
        if (!part[5]) continue;
        snprintf(p.dev, sizeof(p.dev), "%s", part[0]);
        snprintf(p.kind, sizeof(p.kind), "%s", part[1]);
        snprintf(p.ids, sizeof(p.ids), "%s", part[2]);
        snprintf(p.serial, sizeof(p.serial), "%s", part[3]);
        snprintf(p.product, sizeof(p.product), "%s", part[4]);
        snprintf(p.maker, sizeof(p.maker), "%s", part[5]);
        if (!strcmp(p.kind, kind)) list[n++] = p;
    }
    fclose(f);
    return n;
}

/* the one of that kind meant (its serial, or the only one): 0, -1 none, -2 several */
static int find(const char* kind, const char* serial, phone_t* p) {
    phone_t l[PHONES];
    int n = phones(l, kind);
    for (int i = 0; i < n; i++) if (!serial || !strcmp(serial, l[i].serial)) { *p = l[i]; return !serial && n > 1 ? -2 : 0; }
    return -1;
}

/* what was read ahead of us is dropped (the last command's) */
static void drop_input(void) {
    static char b[16384];
    struct pollfd p = { .fd = g_fd, .events = POLLIN };
    while (poll(&p, 1, 0) > 0 && (p.revents & POLLIN) && read(g_fd, b, sizeof(b)) > 0) {}
}

static int open_phone(const phone_t* p) {
    char path[40];
    if (g_fd >= 0) close(g_fd);
    snprintf(path, sizeof(path), "/dev/usb/%s", p->dev);
    g_fd = open(path, O_RDWR | O_CLOEXEC);
    if (g_fd < 0)
        return fail("%s: %s", p->serial, errno == EBUSY ? "in use by another adb or fastboot" :
                    errno == EACCES ? "only for who is logged in on the desktop, and root" : strerror(errno));
    drop_input();
    return 0;
}

static int put(const void* data, size_t len) {
    const char* p = data;
    while (len) {
        ssize_t n = write(g_fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

#define GONE    (-1)
#define TIMEOUT (-2)
#define STOPPED (-3)

/* what one transfer brings, up to len: how much, or one of the above */
static int get(void* buf, size_t len, uint32_t ms) {
    struct pollfd p = { .fd = g_fd, .events = POLLIN };
    uint32_t t0 = now_ms(), gone;
    for (;;) {
        if (g_stop) return STOPPED;
        gone = now_ms() - t0;
        int n = poll(&p, 1, gone >= ms ? 0 : (int)(ms - gone));
        if (n > 0 && (p.revents & POLLIN)) {
            ssize_t r = read(g_fd, buf, len);
            if (r > 0) return (int)r;
            if (r < 0 && errno != EINTR) return GONE;
        } else if (n > 0) return GONE;
        else if (n == 0 && now_ms() - t0 >= ms) return TIMEOUT;
    }
}

/* ══ adb: messages ═════════════════════════════════════════════════ */

#define A_CNXN 0x4e584e43u
#define A_AUTH 0x48545541u
#define A_OPEN 0x4e45504fu
#define A_OKAY 0x59414b4fu
#define A_CLSE 0x45534c43u
#define A_WRTE 0x45545257u

#define A_VERSION  0x01000001u
#define A_MAXDATA  (256u * 1024u)
#define AUTH_TOKEN 1
#define AUTH_SIG   2
#define AUTH_PUB   3

typedef struct { uint32_t cmd, arg0, arg1, len, check, magic; } amsg_t;

static uint32_t g_maxdata = 4096;
static uint8_t  g_pay[A_MAXDATA + 16];       /* the last message's payload */
static char     g_banner[512];
static uint32_t g_next_local = 1;

static int send_msg(uint32_t cmd, uint32_t a0, uint32_t a1, const void* data, uint32_t len) {
    amsg_t m = { cmd, a0, a1, len, 0, cmd ^ 0xFFFFFFFFu };
    for (uint32_t i = 0; i < len; i++) m.check += ((const uint8_t*)data)[i];
    if (put(&m, sizeof(m)) < 0) return -1;
    return len ? put(data, len) : 0;
}

static int get_full(void* buf, uint32_t len, uint32_t ms) {
    uint8_t* p = buf;
    uint32_t got = 0;
    while (got < len) {
        int n = get(p + got, len - got, ms);
        if (n < 0) return n;
        got += (uint32_t)n;
    }
    return 0;
}

/* the next message (its payload in g_pay): 0, or as get */
static int recv_msg(amsg_t* m, uint32_t ms) {
    for (;;) {
        int r = get_full(m, sizeof(*m), ms);
        if (r) return r;
        if (m->magic != (m->cmd ^ 0xFFFFFFFFu) || m->len > A_MAXDATA) {
            drop_input();                      /* out of step: start again from the next message */
            continue;
        }
        return m->len ? get_full(g_pay, m->len, 5000) : 0;
    }
}

/* ══ adb: this computer's key ══════════════════════════════════════ */

static rsa_key_t g_key;

static void rnd(void* buf, uint32_t len) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    char* p = buf;
    while (len) {
        ssize_t n = fd < 0 ? -1 : read(fd, p, len);
        if (n <= 0) { fail("no random numbers"); exit(1); }
        p += n;
        len -= (uint32_t)n;
    }
    close(fd);
}

static void b64(const uint8_t* in, int n, char* o) {
    static const char D[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        *o++ = D[v >> 18 & 63];
        *o++ = D[v >> 12 & 63];
        *o++ = i + 1 < n ? D[v >> 6 & 63] : '=';
        *o++ = i + 2 < n ? D[v & 63] : '=';
    }
    *o = 0;
}

/* the public key as phones take and show it: base64, and who it is */
static void public_text(char* text, size_t cap) {
    uint8_t pub[RSA_ANDROID_PUB_LEN];
    char host[64] = "banana-os";
    const struct passwd* pw = getpwuid(getuid());
    rsa_android_pubkey(&g_key, pub);
    b64(pub, sizeof(pub), text);
    gethostname(host, sizeof(host) - 1);
    size_t n = strlen(text);
    snprintf(text + n, cap - n, " %s@%s", pw ? pw->pw_name : "banana", host);
}

static int write_file(const char* path, mode_t mode, const void* data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    int ok = fd >= 0 && write(fd, data, len) == (ssize_t)len;
    if (fd >= 0 && close(fd) < 0) ok = 0;
    return ok ? 0 : -1;
}

static int load_key(void) {
    char dir[300], path[320], text[900];
    uint8_t raw[sizeof(g_key.n) + sizeof(g_key.d)];
    const char* home = getenv("HOME");
    const struct passwd* pw = getpwuid(getuid());
    if (!home || !*home) home = pw ? pw->pw_dir : "/";
    snprintf(dir, sizeof(dir), "%s/.android", home);
    snprintf(path, sizeof(path), "%s/adbkey", dir);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, raw, sizeof(raw));
    if (fd >= 0) close(fd);
    g_key.e = 65537;
    if (n == (ssize_t)sizeof(raw)) {
        memcpy(g_key.n, raw, sizeof(g_key.n));
        memcpy(g_key.d, raw + sizeof(g_key.n), sizeof(g_key.d));
        return 0;
    }
    fprintf(stderr, "adb: making this computer's key (once) - a few seconds...\n");
    if (rsa_generate(&g_key, rnd) != 0) return fail("the key could not be made");
    memcpy(raw, g_key.n, sizeof(g_key.n));
    memcpy(raw + sizeof(g_key.n), g_key.d, sizeof(g_key.d));
    mkdir(dir, 0700);
    if (write_file(path, 0600, raw, sizeof(raw)) < 0) fail("%s: %s - the phone will ask again next time", path, strerror(errno));
    memset(raw, 0, sizeof(raw));
    public_text(text, sizeof(text) - 1);
    strcat(text, "\n");
    snprintf(path, sizeof(path), "%s/adbkey.pub", dir);
    write_file(path, 0644, text, strlen(text));
    return 0;
}

/* ══ adb: connecting ═══════════════════════════════════════════════ */

static int pick(const char* serial, phone_t* p) {
    phone_t boot;
    int r = find("adb", serial, p);
    if (!r) return 0;
    if (r == -2) return fail("more than one device: say which with -s SERIAL (adb devices)");
    if (find("fastboot", serial, &boot) != -1) return fail("the phone is in its bootloader - use fastboot (or: fastboot reboot)");
    if (serial) return fail("device '%s' not found", serial);
    return fail("no devices/emulators found (USB debugging on, the USB cable plugged in?)");
}

static int adb_connect(const phone_t* p) {
    static const char hello[] = "host::features=shell_v1";
    int sent_sig = 0, sent_pub = 0;
    if (open_phone(p) < 0 || load_key() < 0) return -1;
    if (send_msg(A_CNXN, A_VERSION, A_MAXDATA, hello, sizeof(hello)) < 0) return fail("the phone does not answer");
    uint32_t t0 = now_ms();
    for (;;) {
        amsg_t m;
        int r = recv_msg(&m, sent_pub ? 1000 : 6000);
        if (r == STOPPED) return fail("interrupted");
        if (r == GONE) return fail("the device went away");
        if (r == TIMEOUT) {
            if (sent_pub && now_ms() - t0 < 120000) continue;
            return fail(sent_pub ? "device unauthorized - allow USB debugging on the phone, then try again" : "the phone does not answer");
        }
        if (m.cmd == A_CNXN) {
            g_maxdata = m.arg1 > A_MAXDATA ? A_MAXDATA : m.arg1 < 256 ? 256 : m.arg1;
            uint32_t n = m.len < sizeof(g_banner) - 1 ? m.len : sizeof(g_banner) - 1;
            memcpy(g_banner, g_pay, n);
            g_banner[n] = 0;
            return 0;
        }
        if (m.cmd != A_AUTH || m.arg0 != AUTH_TOKEN) continue;
        if (!sent_sig && m.len == 20) {
            uint8_t sig[RSA_BYTES];
            rsa_sign_sha1(&g_key, g_pay, sig);
            send_msg(A_AUTH, AUTH_SIG, 0, sig, sizeof(sig));
            sent_sig = 1;
        } else if (!sent_pub) {
            char text[900];
            public_text(text, sizeof(text));
            send_msg(A_AUTH, AUTH_PUB, 0, text, (uint32_t)strlen(text) + 1);
            sent_pub = 1;
            t0 = now_ms();
            fprintf(stderr, "adb: allow USB debugging on the phone (this computer's key is shown there)...\n");
        }
    }
}

/* the phone's description: "device::ro.product.name=x;ro.product.model=y;..." */
static const char* prop(const char* key, char* o, size_t cap) {
    const char* p = strstr(g_banner, key);
    *o = 0;
    if (p) {
        p += strlen(key);
        snprintf(o, cap, "%.*s", (int)strcspn(p, ";"), p);
    }
    return o;
}

/* ══ adb: streams ══════════════════════════════════════════════════ */

typedef struct {
    uint32_t local, remote;
    int      ready, closed;                  /* ready: the phone took our last WRTE */
    uint8_t* in;                             /* what the phone wrote, not taken yet */
    uint32_t inlen, incap;
} stream_t;

/* one message from the phone, for stream s: 0, or as get */
static int pump(stream_t* s, uint32_t ms) {
    amsg_t m;
    int r = recv_msg(&m, ms);
    if (r || m.arg1 != s->local) return r;   /* (another stream's) */
    if (m.cmd == A_WRTE) {
        if (s->inlen + m.len > s->incap) {
            uint32_t cap = (s->inlen + m.len) * 2;
            uint8_t* n = realloc(s->in, cap);
            if (!n) { fail("out of memory"); return GONE; }
            s->in = n;
            s->incap = cap;
        }
        memcpy(s->in + s->inlen, g_pay, m.len);
        s->inlen += m.len;
        send_msg(A_OKAY, s->local, s->remote, NULL, 0);
    } else if (m.cmd == A_OKAY) s->ready = 1;
    else if (m.cmd == A_CLSE) s->closed = 1;
    return 0;
}

static int stream_open(stream_t* s, const char* service) {
    memset(s, 0, sizeof(*s));
    s->local = ++g_next_local;
    if (send_msg(A_OPEN, s->local, 0, service, (uint32_t)strlen(service) + 1) < 0) return -1;
    for (uint32_t t0 = now_ms(); now_ms() - t0 < 10000;) {
        amsg_t m;
        if (recv_msg(&m, 10000)) return -1;
        if (m.arg1 != s->local) continue;
        if (m.cmd == A_OKAY) { s->remote = m.arg0; s->ready = 1; return 0; }
        if (m.cmd == A_CLSE) return -1;
    }
    return -1;
}

static void stream_close(stream_t* s) {
    if (!s->closed && s->remote) send_msg(A_CLSE, s->local, s->remote, NULL, 0);
    s->closed = 1;
    free(s->in);
    s->in = NULL;
}

/* in WRTEs the phone acknowledges one by one: 0, -1 */
static int stream_write(stream_t* s, const void* data, uint32_t len) {
    const uint8_t* p = data;
    while (len) {
        while (!s->ready) if (s->closed || pump(s, 30000)) return -1;
        uint32_t c = len > g_maxdata ? g_maxdata : len;
        s->ready = 0;
        if (send_msg(A_WRTE, s->local, s->remote, p, c) < 0) return -1;
        p += c;
        len -= c;
    }
    return 0;
}

static int stream_read(stream_t* s, void* buf, uint32_t n) {
    while (s->inlen < n) if (s->closed || pump(s, 30000)) return -1;
    memcpy(buf, s->in, n);
    memmove(s->in, s->in + n, s->inlen - n);
    s->inlen -= n;
    return 0;
}

/* ══ adb: commands ═════════════════════════════════════════════════ */

/* a service whose output is shown until the phone closes it (or Ctrl+C) */
static int run_service(const char* service) {
    stream_t s;
    int r = 0;
    if (stream_open(&s, service) < 0) { stream_close(&s); return fail("the phone refused '%s'", service); }
    while (!s.closed && r != GONE && r != STOPPED) {
        out(s.in, s.inlen);
        s.inlen = 0;
        r = pump(&s, 1000);
    }
    out(s.in, s.inlen);
    stream_close(&s);
    return r == GONE ? fail("the device went away") : r == STOPPED ? -1 : 0;
}

static struct termios g_tty;
static void tty_back(void) { tcsetattr(0, TCSAFLUSH, &g_tty); }

/* the phone's shell, typed into (Ctrl+C too) or fed a script: until it ends */
static int interactive_shell(void) {
    stream_t s;
    int typing = 1, r = 0, tty = isatty(0) && tcgetattr(0, &g_tty) == 0;
    if (stream_open(&s, "shell:") < 0) { stream_close(&s); return fail("the phone refused a shell"); }
    if (tty) {
        struct termios t = g_tty;
        cfmakeraw(&t);
        atexit(tty_back);
        tcsetattr(0, TCSAFLUSH, &t);
    }
    while (!s.closed && r != GONE && r != STOPPED) {
        struct pollfd p[2] = { { .fd = g_fd, .events = POLLIN }, { .fd = typing ? 0 : -1, .events = POLLIN } };
        out(s.in, s.inlen);
        s.inlen = 0;
        if (poll(p, 2, 1000) < 0 && errno != EINTR) break;
        if (g_stop) { r = STOPPED; break; }
        if (p[1].revents) {
            char k[1024];
            ssize_t n = read(0, k, sizeof(k));
            if (n <= 0) { k[0] = 4; n = 1; typing = 0; }     /* (the end of the input: Ctrl+D, the phone's shell has a terminal) */
            if (stream_write(&s, k, (uint32_t)n) < 0) { if (!s.closed) r = GONE; break; }
        }
        if (p[0].revents) r = pump(&s, 1000);
    }
    out(s.in, s.inlen);
    stream_close(&s);
    if (tty) tty_back();
    return r == GONE ? fail("the device went away") : r == STOPPED ? -1 : 0;
}

static void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static const char* last_part(const char* p) { const char* b = strrchr(p, '/'); return b ? b + 1 : p; }

#define SYNC_DATA 65536u

static void sync_failure(stream_t* s, uint32_t n, char* msg, size_t cap) {
    if (n > cap - 1) n = (uint32_t)cap - 1;
    msg[stream_read(s, msg, n) < 0 ? 0 : n] = 0;
}

static void copied(const char* name, const char* how, unsigned long long bytes, uint32_t t0) {
    uint32_t ms = now_ms() - t0;
    printf("%s: 1 file %s. %llu bytes in %u.%03us\n", name, how, bytes, ms / 1000, ms % 1000);
}

static int do_push(const char* local, const char* to) {
    static uint8_t buf[SYNC_DATA + 8];
    char spec[1100], msg[256];
    struct stat st;
    stream_t s;
    int rc = -1, fd = open(local, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st) < 0) { fail("cannot stat '%s': %s", local, strerror(errno)); if (fd >= 0) close(fd); return -1; }
    if (S_ISDIR(st.st_mode)) { close(fd); return fail("'%s' is a folder: only files are copied", local); }
    int n = snprintf(spec, sizeof(spec), "%s%s,%u", to, *to && to[strlen(to) - 1] == '/' ? last_part(local) : "", 0100000u | (st.st_mode & 0777));
    if (n > 1024) { close(fd); return fail("'%s': the name is too long", to); }
    if (stream_open(&s, "sync:") < 0) { fail("the phone refused sync"); goto done; }
    uint32_t t0 = now_ms();
    unsigned long long sent = 0;
    ssize_t c;
    memcpy(buf, "SEND", 4);
    put32(buf + 4, (uint32_t)n);
    memcpy(buf + 8, spec, (size_t)n);
    if (stream_write(&s, buf, 8 + (uint32_t)n) < 0) goto stopped;
    while ((c = read(fd, buf + 8, SYNC_DATA)) > 0) {
        memcpy(buf, "DATA", 4);
        put32(buf + 4, (uint32_t)c);
        if (stream_write(&s, buf, 8 + (uint32_t)c) < 0) goto stopped;
        sent += (unsigned long long)c;
        if (s.inlen >= 8) break;             /* (the phone has something to say already: it refuses) */
    }
    if (c < 0) { fail("cannot read '%s': %s", local, strerror(errno)); goto done; }
    memcpy(buf, "DONE", 4);
    put32(buf + 4, (uint32_t)st.st_mtime);
    if (stream_write(&s, buf, 8) < 0 || stream_read(&s, buf, 8) < 0) goto stopped;
    if (!memcmp(buf, "FAIL", 4)) {
        sync_failure(&s, get32(buf + 4), msg, sizeof(msg));
        fail("failed to copy '%s' to '%s': remote %s", local, to, msg);
        goto done;
    }
    if (memcmp(buf, "OKAY", 4)) { fail("push: unexpected answer"); goto done; }
    copied(local, "pushed", sent, t0);
    memcpy(buf, "QUIT\0\0\0\0", 8);
    stream_write(&s, buf, 8);
    rc = 0;
    goto done;
stopped:
    fail(g_stop ? "interrupted" : "the transfer stopped");
done:
    close(fd);
    stream_close(&s);
    return rc;
}

static int do_pull(const char* remote, const char* to) {
    static uint8_t buf[SYNC_DATA + 8];
    char local[1100], msg[256];
    struct stat st;
    stream_t s;
    uint8_t h[8];
    size_t rl = strlen(remote);
    int rc = -1, fd = -1;
    if (rl > 1024) return fail("'%s': the name is too long", remote);
    if (!to) snprintf(local, sizeof(local), "%s", last_part(remote));
    else if (stat(to, &st) == 0 && S_ISDIR(st.st_mode)) snprintf(local, sizeof(local), "%s/%s", to, last_part(remote));
    else snprintf(local, sizeof(local), "%s", to);
    if (stream_open(&s, "sync:") < 0) { fail("the phone refused sync"); goto done; }
    uint32_t t0 = now_ms();
    unsigned long long have = 0;
    memcpy(buf, "RECV", 4);
    put32(buf + 4, (uint32_t)rl);
    memcpy(buf + 8, remote, rl);
    if (stream_write(&s, buf, 8 + (uint32_t)rl) < 0) goto stopped;
    for (;;) {
        if (stream_read(&s, h, 8) < 0) goto stopped;
        uint32_t n = get32(h + 4);
        if (!memcmp(h, "FAIL", 4)) {
            sync_failure(&s, n, msg, sizeof(msg));
            fail("failed to copy '%s' to '%s': remote %s", remote, local, msg);
            goto done;
        }
        int end = !memcmp(h, "DONE", 4);
        if (!end && (memcmp(h, "DATA", 4) || n > SYNC_DATA)) { fail("pull: unexpected answer"); goto done; }
        if (fd < 0 && (fd = open(local, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) < 0) {
            fail("cannot create '%s': %s", local, strerror(errno));
            goto done;
        }
        if (end) break;
        if (stream_read(&s, buf, n) < 0) goto stopped;
        for (uint32_t at = 0; at < n;) {
            ssize_t w = write(fd, buf + at, n - at);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { fail("cannot write '%s': %s", local, strerror(errno)); goto done; }
            at += (uint32_t)w;
        }
        have += n;
    }
    rc = close(fd) < 0 ? fail("cannot write '%s': %s", local, strerror(errno)) : 0;
    fd = -1;
    if (rc) unlink(local);
    else copied(remote, "pulled", have, t0);
    memcpy(buf, "QUIT\0\0\0\0", 8);
    stream_write(&s, buf, 8);
    goto done;
stopped:
    fail(g_stop ? "interrupted" : "the transfer stopped");
done:
    if (fd >= 0) { close(fd); unlink(local); }       /* (half a file) */
    stream_close(&s);
    return rc;
}

/* argv[from..] joined with spaces, as adb does (the phone's shell splits them) */
static char* join(const char* before, int argc, char** argv, int from) {
    size_t n = strlen(before) + 1;
    for (int i = from; i < argc; i++) n += strlen(argv[i]) + 1;
    char* o = malloc(n);
    if (!o) { fail("out of memory"); exit(1); }
    strcpy(o, before);
    for (int i = from; i < argc; i++) { if (i > from) strcat(o, " "); strcat(o, argv[i]); }
    return o;
}

/* 'text', for the phone's shell */
static void quoted(char* o, size_t cap, const char* text) {
    size_t n = 0;
    o[n++] = '\'';
    for (; *text && n + 6 < cap; text++) {
        if (*text == '\'') { memcpy(o + n, "'\\''", 4); n += 4; }
        else o[n++] = *text;
    }
    o[n++] = '\'';
    o[n] = 0;
}

static int install(int argc, char** argv, int from) {
    const char* apk = NULL;
    char flags[200] = "", tmp[300], q[700], svc[1000];
    for (int i = from; i < argc; i++) {
        if (argv[i][0] != '-') { apk = argv[i]; continue; }
        size_t n = strlen(flags);
        snprintf(flags + n, sizeof(flags) - n, "%s ", argv[i]);
    }
    if (!apk) return fail("usage: adb install [-r] FILE.apk");
    snprintf(tmp, sizeof(tmp), "/data/local/tmp/%s", last_part(apk));
    if (do_push(apk, tmp) < 0) return -1;
    puts("Performing Push Install");
    quoted(q, sizeof(q), tmp);
    snprintf(svc, sizeof(svc), "shell:pm install %s%s", flags, q);
    /* (pm says "Success", or "Failure [WHY]": the shell's v1 protocol has no exit status) */
    stream_t s;
    int ok = 0;
    if (stream_open(&s, svc) == 0) {
        while (!s.closed && !pump(&s, 300000)) {}
        out(s.in, s.inlen);
        ok = s.inlen >= 7 && memmem(s.in, s.inlen, "Success", 7);
    }
    stream_close(&s);
    snprintf(svc, sizeof(svc), "shell:rm -f %s", q);
    if (stream_open(&s, svc) == 0) while (!s.closed && !pump(&s, 5000)) {}
    stream_close(&s);
    return ok ? 0 : fail("failed to install %s", apk);
}

static int adb_usage(FILE* f) {
    fputs("adb - Android Debug Bridge (phones over USB, USB debugging on)\n"
          "  adb devices [-l]              the phones plugged in\n"
          "  adb [-s SERIAL] shell [CMD]   a shell on the phone (or run CMD)\n"
          "  adb exec-out CMD              run CMD, its output as it is (screencap -p > x.png)\n"
          "  adb push LOCAL... REMOTE      copy files to the phone\n"
          "  adb pull REMOTE [LOCAL]       copy a file from the phone\n"
          "  adb install [-r] FILE.apk     install an app\n"
          "  adb uninstall PACKAGE         remove one\n"
          "  adb logcat                    the phone's log (Ctrl+C stops)\n"
          "  adb reboot [bootloader|recovery|sideload]\n"
          "  adb wait-for-device           until a phone answers\n"
          "  adb get-state | get-serialno | version\n", f);
    return f == stdout ? 0 : 2;
}

static int is(const char* a, const char* b) { return !strcmp(a, b); }

static int adb(int argc, char** argv) {
    const char* serial = NULL;
    phone_t p, l[PHONES];
    stream_t s;
    int a = 1;
    while (a < argc && argv[a][0] == '-') {
        if (is(argv[a], "-s") && a + 1 < argc) { serial = argv[a + 1]; a += 2; }
        else if (is(argv[a], "-d")) a++;
        else break;
    }
    if (a >= argc) return adb_usage(stderr);
    const char* c = argv[a++];
    int left = argc - a;
    if (is(c, "help") || is(c, "--help") || is(c, "-h")) return adb_usage(stdout);
    if (is(c, "version") || is(c, "--version")) { puts("Android Debug Bridge version 1.0.41 (Banana OS)"); return 0; }
    if (is(c, "start-server") || is(c, "kill-server")) return 0;         /* (no server here) */
    if (is(c, "devices")) {
        int n = phones(l, "adb");
        puts("List of devices attached");
        for (int i = 0; i < n; i++) {
            char name[64], model[64], dev[64];
            if (!left || !is(argv[a], "-l")) printf("%s\tdevice\n", l[i].serial);
            else if (adb_connect(&l[i]) < 0) printf("%s\tunauthorized\n", l[i].serial);
            else printf("%s\tdevice usb:%s product:%s model:%s device:%s\n", l[i].serial, l[i].ids,
                        prop("ro.product.name=", name, sizeof(name)), prop("ro.product.model=", model, sizeof(model)),
                        prop("ro.product.device=", dev, sizeof(dev)));
        }
        puts("");
        return 0;
    }
    if (is(c, "wait-for-device")) {
        while (find("adb", serial, &p) == -1) { if (g_stop) return 1; usleep(200000); }
        return 0;
    }
    if (is(c, "sideload")) { fail("sideload is not supported yet"); return 1; }
    static const char* const KNOWN[] = { "get-serialno", "get-state", "shell", "exec-out", "logcat", "push", "pull", "install", "uninstall",
                                         "reboot", "root", "unroot", "remount", "disable-verity", "enable-verity", NULL };
    int known = 0;
    for (int i = 0; KNOWN[i]; i++) known |= is(c, KNOWN[i]);
    if (!known) { fail("unknown command %s", c); return adb_usage(stderr); }
    if ((is(c, "push") && left < 2) || ((is(c, "pull") || is(c, "install") || is(c, "uninstall") || is(c, "exec-out")) && !left)) return adb_usage(stderr);
    if (pick(serial, &p) < 0) return 1;
    if (is(c, "get-serialno")) { puts(p.serial); return 0; }
    if (is(c, "get-state")) { puts("device"); return 0; }
    if (adb_connect(&p) < 0) return 1;

    int rc = 0;
    if (is(c, "shell")) rc = left ? run_service(join("shell:", argc, argv, a)) : interactive_shell();
    else if (is(c, "exec-out")) rc = run_service(join("exec:", argc, argv, a));
    else if (is(c, "logcat")) rc = run_service(join("shell:", argc, argv, a - 1));
    else if (is(c, "push")) { for (int i = a; i < argc - 1; i++) if (do_push(argv[i], argv[argc - 1]) < 0) rc = -1; }
    else if (is(c, "pull")) rc = do_pull(argv[a], left > 1 ? argv[a + 1] : NULL);
    else if (is(c, "install")) rc = install(argc, argv, a);
    else if (is(c, "uninstall")) rc = run_service(join("shell:pm uninstall ", argc, argv, a));
    else if (is(c, "reboot")) {
        if (stream_open(&s, join("reboot:", argc, argv, a)) == 0) pump(&s, 2000);     /* (it restarts: the connection just ends) */
        s.closed = 1;
        stream_close(&s);
    } else {
        char svc[32];
        snprintf(svc, sizeof(svc), "%s:", c);
        rc = run_service(svc);
    }
    return rc < 0 ? g_stop ? 130 : 1 : 0;
}

/* ══ fastboot ══════════════════════════════════════════════════════ */

/* the answer to a command (sent first, unless it is NULL), its text in resp:
 * 0 OKAY, 1 DATA (*len), -1 FAIL or error */
static int fb(const char* cmd, char* resp, size_t cap, uint32_t* len, uint32_t ms) {
    snprintf(resp, cap, "no answer");
    if (cmd && put(cmd, strlen(cmd)) < 0) { snprintf(resp, cap, "the device does not take it"); return -1; }
    for (;;) {
        char r[260];
        int n = get(r, 256, ms);
        if (n < 0) { snprintf(resp, cap, "%s", n == GONE ? "the device went away" : n == STOPPED ? "interrupted" : "no answer"); return -1; }
        r[n] = 0;
        if (n < 4) continue;
        if (!memcmp(r, "INFO", 4)) { fprintf(stderr, "(bootloader) %s\n", r + 4); continue; }
        if (!memcmp(r, "TEXT", 4)) { fputs(r + 4, stderr); continue; }
        snprintf(resp, cap, "%s", r + 4);
        if (!memcmp(r, "OKAY", 4)) return 0;
        if (!memcmp(r, "FAIL", 4)) return -1;
        if (!memcmp(r, "DATA", 4)) { if (len) *len = (uint32_t)strtoul(resp, NULL, 16); return 1; }
    }
}

static int timed(const char* what, int rc, uint32_t t0, const char* resp) {
    uint32_t ms = now_ms() - t0;
    if (rc >= 0) fprintf(stderr, "%-40s OKAY [%3u.%03us]\n", what, ms / 1000, ms % 1000);
    else fprintf(stderr, "%-40s FAILED (remote: '%s')\n", what, resp);
    return rc < 0 ? -1 : 0;
}

/* a command whose answer is just OKAY or FAIL, shown like fastboot does */
static int fb_simple(const char* cmd, const char* what, uint32_t ms) {
    char resp[260];
    uint32_t t0 = now_ms();
    return timed(what, fb(cmd, resp, sizeof(resp), NULL, ms), t0, resp);
}

/* the file's bytes to the device's memory */
static int fb_download(const char* path, const char* label) {
    static uint8_t buf[1u << 18];
    char resp[260], cmd[40], what[160];
    struct stat st;
    unsigned long max = 0;
    uint32_t want = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        fail("cannot load '%s': %s", path, fd < 0 ? strerror(errno) : "not a file");
        if (fd >= 0) close(fd);
        return -1;
    }
    if (fb("getvar:max-download-size", resp, sizeof(resp), NULL, 5000) == 0) max = strtoul(resp, NULL, 0);
    if ((max && (unsigned long long)st.st_size > max) || (unsigned long long)st.st_size > 0xFFFFFFFFull) {
        close(fd);
        return fail("'%s' is %llu bytes, more than the device takes at once (%lu) - sparse images are not supported yet", path,
                    (unsigned long long)st.st_size, max);
    }
    uint32_t left = (uint32_t)st.st_size, t0 = now_ms();
    snprintf(cmd, sizeof(cmd), "download:%08x", left);
    snprintf(what, sizeof(what), "Sending '%s' (%u KB)", label, (left + 1023) / 1024);
    int r = fb(cmd, resp, sizeof(resp), &want, 5000);
    if (r != 1 || want != left) { close(fd); return timed(what, -1, t0, r == -1 ? resp : "it wants another size"); }
    while (left) {
        ssize_t n = read(fd, buf, left < sizeof(buf) ? left : sizeof(buf));
        if (n <= 0) { close(fd); return timed(what, -1, t0, "the file could not be read"); }
        if (put(buf, (size_t)n) < 0) { close(fd); return timed(what, -1, t0, "the transfer failed"); }
        left -= (uint32_t)n;
    }
    close(fd);
    return timed(what, fb(NULL, resp, sizeof(resp), NULL, 30000), t0, resp);
}

static int fastboot_usage(FILE* f) {
    fputs("fastboot - the bootloader of Android phones over USB\n"
          "  fastboot devices                    the phones in their bootloader\n"
          "  fastboot getvar NAME | all          a bootloader variable\n"
          "  fastboot flash PARTITION FILE       write an image\n"
          "  fastboot erase PARTITION\n"
          "  fastboot boot FILE                  start an image without flashing it\n"
          "  fastboot set_active a|b\n"
          "  fastboot flashing unlock|lock|get_unlock_ability\n"
          "  fastboot oem COMMAND...\n"
          "  fastboot reboot [bootloader|recovery|fastboot]\n"
          "  fastboot continue\n", f);
    return f == stdout ? 0 : 2;
}

static int fastboot(int argc, char** argv) {
    const char* serial = NULL;
    phone_t p, l[PHONES];
    int a = 1, r;
    while (a + 1 < argc && is(argv[a], "-s")) { serial = argv[a + 1]; a += 2; }
    if (a >= argc) return fastboot_usage(stderr);
    const char* c = argv[a++];
    int left = argc - a;
    if (is(c, "help") || is(c, "--help") || is(c, "-h")) return fastboot_usage(stdout);
    if (is(c, "devices")) {
        int n = phones(l, "fastboot");
        for (int i = 0; i < n; i++) printf("%s\tfastboot\n", l[i].serial);
        return 0;
    }
    static const struct { const char* name; int args; } KNOWN[] = {
        { "getvar", 1 }, { "flash", 2 }, { "erase", 1 }, { "boot", 1 }, { "set_active", 1 }, { "flashing", 1 }, { "oem", 1 },
        { "reboot", 0 }, { "reboot-bootloader", 0 }, { "continue", 0 }, { NULL, 0 } };
    int need = -1;
    for (int i = 0; KNOWN[i].name; i++) if (is(c, KNOWN[i].name)) need = KNOWN[i].args;
    if (need < 0) fail("unknown command %s", c);
    if (need < 0 || left < need) return fastboot_usage(stderr);
    if ((r = find("fastboot", serial, &p)) == -1) {
        fprintf(stderr, "< waiting for %s >\n", serial ? serial : "any device");
        for (uint32_t t0 = now_ms(); (r = find("fastboot", serial, &p)) == -1; usleep(200000))
            if (g_stop || now_ms() - t0 > 60000) { fail("no device in its bootloader (adb reboot bootloader?)"); return 1; }
    }
    if (r == -2) { fail("more than one device: say which with -s SERIAL (fastboot devices)"); return 1; }
    if (open_phone(&p) < 0) return 1;
    char resp[260], what[160];
    uint32_t t0 = now_ms();
    if (is(c, "getvar")) {
        r = fb(join("getvar:", argc, argv, a), resp, sizeof(resp), NULL, 10000);
        if (r < 0) fprintf(stderr, "getvar:%s FAILED (remote: '%s')\n", argv[a], resp);
        else if (!is(argv[a], "all")) fprintf(stderr, "%s: %s\n", argv[a], resp);
    } else if (is(c, "flash")) {
        snprintf(what, sizeof(what), "Writing '%s'", argv[a]);
        r = fb_download(argv[a + 1], argv[a]);
        if (r >= 0) r = fb_simple(join("flash:", a + 1, argv, a), what, 600000);
    } else if (is(c, "erase")) {
        snprintf(what, sizeof(what), "Erasing '%s'", argv[a]);
        r = fb_simple(join("erase:", a + 1, argv, a), what, 600000);
    } else if (is(c, "boot")) {
        r = fb_download(argv[a], "boot.img");
        if (r >= 0) r = fb_simple("boot", "Booting", 30000);
    } else if (is(c, "set_active")) {
        snprintf(what, sizeof(what), "Setting current slot to '%s'", argv[a]);
        r = fb_simple(join("set_active:", a + 1, argv, a), what, 30000);
    } else if (is(c, "flashing") || is(c, "oem")) {
        r = fb_simple(join("", argc, argv, a - 1), " ", 120000);
    } else if (is(c, "reboot") && left) {
        snprintf(what, sizeof(what), "Rebooting into %s", argv[a]);
        r = fb_simple(join("reboot-", a + 1, argv, a), what, 10000);
    } else r = fb_simple(c, is(c, "reboot") ? "Rebooting" : is(c, "continue") ? "Resuming boot" : "Rebooting into bootloader", 10000);
    if (r < 0) return g_stop ? 130 : 1;
    fprintf(stderr, "Finished. Total time: %u.%03us\n", (now_ms() - t0) / 1000, (now_ms() - t0) % 1000);
    return 0;
}

int main(int argc, char** argv) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = stop;                    /* (between two messages, not in one: the phone stays in step) */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    me = last_part(argc ? argv[0] : "adb");
    return is(me, "fastboot") ? fastboot(argc, argv) : adb(argc, argv);
}
