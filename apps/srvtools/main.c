/* SPDX-License-Identifier: GPL-3.0-or-later */
/* sshd, httpd and rdpd: the servers' state, start and stop, and whether
 * they start at boot; autologin: whether the login screen asks. The servers
 * are init's (apps/init: OpenSSH, Apache, FreeRDP): these ask it, by files
 * in /run/init and a signal, and keep the settings in /etc/rc.conf. Both
 * are root's: run by another user, a change goes through doas. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "upnp.h"

#define RUN     "/run/init"
#define RC_CONF "/etc/rc.conf"
#define EXPOSED "/run/httpd.exposed"        /* the Internet port the router forwards to httpd */

static const char* me;
static int g_argc;
static char** g_argv;

static int fail(const char* msg) { fflush(stdout); fprintf(stderr, "%s: %s\n", me, msg); return 1; }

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

static int read_file(const char* path, char* out, size_t cap) {
    FILE* f = fopen(path, "r");
    out[0] = 0;
    if (!f) return -1;
    size_t n = fread(out, 1, cap - 1, f);
    out[n] = 0;
    fclose(f);
    return (int)n;
}

/* whole or not at all: beside it, then its name */
static int put_file(const char* path, const char* text) {
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    size_t n = strlen(text);
    int ok = write(fd, text, n) == (ssize_t)n && fsync(fd) == 0;
    int e = errno;
    ok = close(fd) == 0 && ok;
    if (ok && rename(tmp, path) == 0) return 0;
    if (!ok) errno = e;
    e = errno;
    unlink(tmp);
    errno = e;
    return -1;
}

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ── /etc/rc.conf: key=value lines ── */

static char g_rc[16384];

/* the line of key in s, or NULL */
static char* rc_line(char* s, const char* key) {
    size_t k = strlen(key);
    for (char* l = s; *l;) {
        if (!strncmp(l, key, k) && l[k] == '=') return l;
        l += strcspn(l, "\n");
        if (*l) l++;
    }
    return NULL;
}

static const char* rc_get(const char* key) {
    static char v[64];
    v[0] = 0;
    if (read_file(RC_CONF, g_rc, sizeof(g_rc)) < 0) return v;
    char* l = rc_line(g_rc, key);
    if (l) { l += strlen(key) + 1; snprintf(v, sizeof(v), "%.*s", (int)strcspn(l, "\r\n"), l); }
    return v;
}

/* key set to value, in its place (NULL: gone); the other lines stay */
static int rc_set(const char* key, const char* value) {
    static char out[sizeof(g_rc) + 256];
    char line[128] = "";
    struct stat st;
    if (!stat(RC_CONF, &st) && st.st_size >= (off_t)sizeof(g_rc)) { errno = EFBIG; return -1; }
    if (read_file(RC_CONF, g_rc, sizeof(g_rc)) < 0 && errno != ENOENT) return -1;
    if (!g_rc[0]) strcpy(g_rc, "# Banana OS services started at boot - `httpd enable`, `sshd enable`, ...\n");
    if (value) snprintf(line, sizeof(line), "%s=%s\n", key, value);
    char *l = rc_line(g_rc, key), *rest = "";
    if (l) {
        rest = l + strcspn(l, "\n");
        if (*rest) rest++;
        snprintf(out, sizeof(out), "%.*s%s%s", (int)(l - g_rc), g_rc, line, rest);
    } else {
        size_t n = strlen(g_rc);
        snprintf(out, sizeof(out), "%s%s%s", g_rc, n && g_rc[n - 1] != '\n' ? "\n" : "", line);
    }
    return put_file(RC_CONF, out);
}

static int installed(void) {
    char b[4096];
    read_file("/proc/net/interfaces", b, sizeof(b));
    const char* p = strstr(b, "installed: ");
    return p && p[11] == '1';
}

static int at_boot(int on, int port) {
    char key[32], v[16];
    snprintf(key, sizeof(key), "%s_port", me);
    snprintf(v, sizeof(v), "%d", port);
    if (rc_set(me, on ? "yes" : NULL) || rc_set(key, on ? v : NULL)) { fprintf(stderr, "%s: %s: %s\n", me, RC_CONF, strerror(errno)); return 1; }
    sync();
    puts(installed() ? "(saved in " RC_CONF " and written to disk)" : "(saved in " RC_CONF " - takes effect at boot once Banana OS is installed: `install`)");
    return 0;
}

/* ── init ── */

static int up(int* pid, int* port) {
    char path[80], b[300], st[16];
    snprintf(path, sizeof(path), RUN "/%s.state", me);
    if (read_file(path, b, sizeof(b)) <= 0 || sscanf(b, "%*s %15s %d %d", st, pid, port) != 3) return 0;
    return !strcmp(st, "up");
}

static int ask(int on, int port) {
    char path[80], b[300], id[40], got[40], st[16];
    int at = 0;
    snprintf(id, sizeof(id), "%d.%lld", (int)getpid(), now_ms());
    snprintf(b, sizeof(b), "%s %s %d\n", id, on ? "up" : "down", port);
    snprintf(path, sizeof(path), RUN "/%s.want", me);
    if (put_file(path, b) || kill(1, SIGHUP)) return fail(strerror(errno));
    snprintf(path, sizeof(path), RUN "/%s.state", me);
    for (long long t0 = now_ms(); now_ms() - t0 < 120000; usleep(10000)) {
        if (read_file(path, b, sizeof(b)) <= 0 || sscanf(b, "%39s %15s %*d %*d %*d %n", got, st, &at) < 2 || strcmp(got, id)) continue;
        if (!strcmp(st, "failed")) { b[strcspn(b, "\n")] = 0; return fail(at && b[at] ? b + at : "it did not start"); }
        if (!strcmp(st, on ? "up" : "down")) return 0;
    }
    return fail("no answer from init");
}

/* ── what they say ── */

/* a line of what a command says ("" if it fails) */
static const char* say_of(const char* cmd, char* out, size_t cap) {
    FILE* f = popen(cmd, "r");
    out[0] = 0;
    if (!f) return out;
    if (!fgets(out, (int)cap, f)) out[0] = 0;
    pclose(f);
    out[strcspn(out, "\n")] = 0;
    return out;
}

/* what follows key on its line in /proc/net/interfaces ("" if none) */
static const char* net_value(const char* key, char* out, size_t cap) {
    static char b[8192];
    read_file("/proc/net/interfaces", b, sizeof(b));
    const char* p = strstr(b, key);
    out[0] = 0;
    if (p) { p += strlen(key); snprintf(out, cap, "%.*s", (int)strcspn(p, " \t\n"), p); }
    return out;
}

/* does anyone have a password? -1: only root can tell */
static int any_password(void) {
    static char b[16384];
    if (read_file("/etc/shadow", b, sizeof(b)) < 0) return -1;
    for (char* l = b; *l;) {
        char* c = l + strcspn(l, ":\n");
        if (*c == ':' && c[1] && !strchr(":!*\n", c[1])) return 1;
        l += strcspn(l, "\n");
        if (*l) l++;
    }
    return 0;
}

static void requests(void) {
    FILE* f = fopen("/var/log/apache2/access.log", "r");
    char last[8][124], l[2048];
    unsigned n = 0;
    int start = 1;
    if (!f) return;
    while (fgets(l, sizeof(l), f)) {
        size_t k = strcspn(l, "\n");
        int whole = l[k] == '\n';
        l[k] = 0;
        for (char* c = l; *c; c++) if ((unsigned char)*c < ' ') *c = '?';      /* (a request's text is anyone's) */
        if (start) snprintf(last[n++ % 8], sizeof(last[0]), "%.120s", l);
        start = whole;
    }
    fclose(f);
    printf("       %u requests in /var/log/apache2/access.log\n", n);
    if (n) puts("       recent:");
    for (unsigned i = n > 8 ? n - 8 : 0; i < n; i++) printf("         %s\n", last[i % 8]);
}

static void running(void) {
    int pid = 0, port = 0;
    char v[256], ip[32];
    if (!up(&pid, &port)) { printf("%s: stopped\n", me); return; }
    if (!strcmp(me, "sshd")) {
        printf("sshd: running on port %d - OpenSSH, in ring 3 (process %d)\n", port, pid);
        if (*say_of("/apps/openssh/ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub 2>/dev/null | cut -d' ' -f2", v, sizeof(v))) printf("      host key: ED25519 %s\n", v);
        puts("      settings: /etc/ssh/sshd_config, log: /var/log/sshd.log");
    } else if (!strcmp(me, "rdpd")) {
        printf("rdpd: running on port %d - FreeRDP's shadow server, in ring 3 (process %d)\n", port, pid);
        if (access("/etc/rdp/shadow/shadow.crt", R_OK) == 0 &&
            *say_of("sed -n '/BEGIN CERT/,/END CERT/p' /etc/rdp/shadow/shadow.crt | sed '/^-/d' | base64 -d 2>/dev/null | sha256sum | cut -c1-64 | tr a-f A-F | sed 's/../&:/g; s/:$//'", v, sizeof(v)))
            printf("      certificate: SHA-256 %s\n", v);
        puts("      login: the desktop's user, TLS; log: /var/log/rdpd.log");
    } else {
        net_value("inet ", ip, sizeof(ip));
        printf("httpd: running on port %d, serving /var/www - http://%s", port, *ip ? ip : "127.0.0.1");
        if (port != 80) printf(":%d", port);
        printf("/\n       Apache, in ring 3 as www-data (process %d); settings: /etc/apache2/httpd.conf\n", pid);
        requests();
    }
}

static int own_port(void) { return !strcmp(me, "sshd") ? 22 : !strcmp(me, "rdpd") ? 3389 : 80; }

static int status(void) {
    const char* in = !strcmp(me, "httpd") ? "       " : "      ";
    char b[16];
    running();
    if (!strcmp(rc_get(me), "yes")) printf("%sat boot: enabled\n", in);
    else printf("%sat boot: disabled (`%s enable`)\n", in, me);
    if (strcmp(me, "httpd")) { if (any_password() == 0) printf("%snobody has a password yet: `passwd`\n", in); }
    else if (read_file(EXPOSED, b, sizeof(b)) > 0) printf("%sexposed to the Internet on port %d (router UPnP)\n", in, atoi(b));
    return 0;
}

/* the firewall is on and lets no one in on that port: said */
static void walled(int port) {
    char b[4096], n[16];
    read_file("/proc/net/firewall", b, sizeof(b));
    if (strncmp(b, "Firewall: on", 12)) return;
    char* l = strstr(b, "TCP:");
    snprintf(n, sizeof(n), "%d", port);
    if (l) {
        l[strcspn(l, "\n")] = 0;
        for (char* t = strtok(l + 4, " ,"); t; t = strtok(NULL, " ,")) if (!strcmp(t, n)) return;
    }
    printf("note: the firewall keeps port %d closed - `firewall allow tcp %d` opens it\n", port, port);
}

/* ── httpd expose ── */

static int private_ip(const char* s) {
    struct in_addr a;
    if (inet_pton(AF_INET, s, &a) != 1) return 1;
    unsigned ip = ntohl(a.s_addr), x = ip >> 24, y = ip >> 16 & 255;
    return x == 10 || x == 127 || x == 0 || (x == 172 && (y & 0xF0) == 16) || (x == 192 && y == 168) || (x == 100 && (y & 0xC0) == 64) || (x == 169 && y == 254);
}

/* the router: the default route's gateway */
static void gateway(char* out, size_t cap) {
    char l[256];
    out[0] = 0;
    FILE* f = fopen("/proc/net/route", "r");
    if (!f) return;
    while (fgets(l, sizeof(l), f)) {
        unsigned dst, gw;
        struct in_addr a;
        if (sscanf(l, "%*s %x %x", &dst, &gw) == 2 && !dst && gw) { a.s_addr = gw; inet_ntop(AF_INET, &a, out, (socklen_t)cap); break; }
    }
    fclose(f);
}

static int expose(int ext) {
    int pid = 0, port = 0;
    char ip[32], gw[32], pub[48], err[256], b[16];
    if (!up(&pid, &port)) {
        if (ask(1, 0) || !up(&pid, &port)) return 1;
        printf("httpd: started on port %d\n", port);
    }
    puts("httpd: asking the router (UPnP) to forward the port...");
    fflush(stdout);
    net_value("inet ", ip, sizeof(ip));
    gateway(gw, sizeof(gw));
    if (!*ip) return fail("the network is not configured");
    if (upnp_add_port(ext, port, ip, gw, "Banana OS httpd", pub, sizeof(pub), err, sizeof(err))) {
        fail(err);
        printf("       You can also forward TCP port %d by hand in the router's settings, to %s port %d.\n", ext, ip, port);
        return 1;
    }
    snprintf(b, sizeof(b), "%d\n", ext);
    put_file(EXPOSED, b);
    if (*pub && !private_ip(pub)) {
        printf("httpd: exposed - from the Internet: http://%s", pub);
        if (ext != 80) printf(":%d", ext);
        puts("/");
    } else
        printf("httpd: the router forwards port %d to this machine, but its own address (%s) is not\n"
               "       a public one: your provider has another NAT in front of it (CGNAT), so the\n"
               "       Internet still can't reach it. Ask the provider for a public IPv4 address.\n", ext, *pub ? pub : "unknown");
    puts("       Anyone can now read /var/www (Apache). Undo: httpd unexpose");
    return 0;
}

static int unexpose(int ext) {
    char gw[32], err[256], b[16];
    if (!ext) ext = read_file(EXPOSED, b, sizeof(b)) > 0 ? atoi(b) : 80;
    gateway(gw, sizeof(gw));
    if (upnp_delete_port(ext, gw, err, sizeof(err))) return fail(err);
    unlink(EXPOSED);
    printf("httpd: the router no longer forwards port %d\n", ext);
    return 0;
}

/* ── the commands ── */

static int usage(void) {
    int web = !strcmp(me, "httpd");
    fprintf(stderr, "usage: %s [status | start [port] | stop | enable [port] | disable%s]\n", me, web ? " |\n              expose [internet port] | unexpose [internet port]" : "");
    fputs(web ? "       serves the files in /var/www (default port 80); expose asks the\n       router (UPnP) to make it reachable from the Internet\n"
          : !strcmp(me, "sshd") ? "       SSH server, default port 22; any user with a password logs in (as that user)\n"
          : "       Remote Desktop server, default port 3389; the desktop's user logs in with their\n       password (mstsc, FreeRDP, the Remote Desktop apps). TLS, no NLA.\n", stderr);
    return 2;
}

static int server(int argc, char** argv) {
    const char* c = argc > 1 ? argv[1] : "status";
    int web = !strcmp(me, "httpd"), port = 0, pid = 0, now = 0;
    int start = !strcmp(c, "start"), enable = !strcmp(c, "enable"), stop = !strcmp(c, "stop"), disable = !strcmp(c, "disable");
    int exp = web && !strcmp(c, "expose"), unexp = web && !strcmp(c, "unexpose");
    if (argc > 3 || (argc == 3 && !start && !enable && !exp && !unexp)) return usage();
    if (argc == 3) {
        char* end;
        long v = strtol(argv[2], &end, 10);
        if (*end || end == argv[2] || v < 1 || v > 65535) return fail("bad port number");
        port = (int)v;
    }
    if (!strcmp(c, "status")) return status();
    if (!start && !enable && !stop && !disable && !exp && !unexp) return usage();
    if (as_root()) return 1;
    if (exp) return expose(port ? port : 80);
    if (unexp) return unexpose(port);
    if (stop || disable) {
        if (ask(0, 0)) return 1;
        if (disable && at_boot(0, 0)) return 1;
        printf("%s: stopped%s\n", me, !strcmp(me, "sshd") ? " (open sessions stay until they log out)" : "");
        return 0;
    }
    if (!port) port = up(&pid, &now) ? now : own_port();
    if (!strcmp(me, "rdpd")) { puts("rdpd: starting (the first start generates an RSA key - a moment)..."); fflush(stdout); }
    if (ask(1, port)) return 1;
    if (strcmp(me, "httpd")) walled(port);
    if (enable && at_boot(1, port)) return 1;
    running();
    return 0;
}

static int autologin(int argc, char** argv) {
    int on = argc == 2 && !strcmp(argv[1], "on"), off = argc == 2 && !strcmp(argv[1], "off");
    if (argc > 1 && !on && !off) { fprintf(stderr, "usage: autologin [on|off]\n"); return 2; }
    if (on || off) {
        if (as_root()) return 1;
        if (rc_set("login", on ? "no" : "yes")) { fprintf(stderr, "autologin: %s: %s\n", RC_CONF, strerror(errno)); return 1; }
        sync();
    }
    if (any_password() == 0) puts("autologin: on - no password is set, so none is ever asked (passwd sets one)");
    else puts(strcmp(rc_get("login"), "no") ? "autologin: off - the password is asked at boot" : "autologin: on - Banana OS logs in at boot without the password");
    return 0;
}

int main(int argc, char** argv) {
    me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    g_argc = argc;
    g_argv = argv;
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
    if (!strcmp(me, "autologin")) return autologin(argc, argv);
    if (!strcmp(me, "sshd") || !strcmp(me, "httpd") || !strcmp(me, "rdpd")) return server(argc, argv);
    fprintf(stderr, "srvtools: sshd, httpd, rdpd, autologin\n");
    return 2;
}
