/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Remote Desktop server on the 64-bit system: FreeRDP's shadow server
 * (ports/freerdp) sharing this screen, in ring 3, started and watched here
 * behind the same calls as the kernel's own server (net/rdpd.h) - `rdpd
 * start`, Settings > Remote access, boot. It runs as root (it reads the
 * screen and puts in the keys and the mouse: screen_read, input_inject),
 * TLS only (FreeRDP's NLA wants NT hashes the system does not keep), and
 * lets in the user logged in on the desktop with that user's password.
 * The 32-bit kernel keeps its own server (net/rdpd.c). */
#ifdef __x86_64__
#include "rdpd.h"
#include "../kernel/svc.h"
#include "../kernel/fs.h"
#include "../kernel/kstring.h"
#include "../kernel/terminal.h"
#include "../kernel/serial.h"
#include "../kernel/config.h"
#include "sha256.h"

#define FRDP        "/apps/freerdp"
#define SHADOW_BIN  FRDP "/freerdp-shadow-cli"
#define CERT        "/etc/rdp/shadow/shadow.crt"
#define KEY         "/etc/rdp/shadow/shadow.key"
#define PIDFILE     "/run/rdpd.pid"
#define LOGFILE     "/var/log/rdpd.log"

static svc_t    g_svc = SVC_NONE;
static uint16_t g_port;

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* "SHA-256 AB:CD:.." of the certificate FreeRDP made (/etc/rdp/shadow) */
int rdpd_fingerprint(char* out, int cap) {
    int fi = fs_find_file(CERT);
    if (fi < 0) return -1;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    const char* t = f->content;
    uint32_t n = f->size;
    static uint8_t der[4096];
    int dn = 0, bits = 0, in = 0;
    uint32_t v = 0;
    for (uint32_t i = 0; t && i < n && dn < (int)sizeof(der); i++) {
        if (!in) {
            if (t[i] == '\n' && i >= 5 && !memcmp(t + i - 5, "-----", 5)) in = 1;   /* (after BEGIN's line) */
            continue;
        }
        if (t[i] == '-') break;                                            /* END */
        int d = b64_val(t[i]);
        if (d < 0) continue;
        v = v << 6 | (uint32_t)d;
        bits += 6;
        if (bits >= 8) { bits -= 8; der[dn++] = (uint8_t)(v >> bits); }
    }
    fs_unpin(fi);
    if (dn < 64) return -1;
    uint8_t h[32];
    sha256(der, (uint32_t)dn, h);
    int o = ksnprintf(out, (size_t)cap, "SHA-256 ");
    for (int i = 0; i < 32 && o + 3 < cap; i++) o += ksnprintf(out + o, (size_t)(cap - o), i ? ":%02X" : "%02X", h[i]);
    return 0;
}

int rdpd_start(uint16_t port, char* err, int errcap) {
    if (svc_up(&g_svc)) {
        if (port == g_port) return 0;
        svc_stop(&g_svc);
    }
    if (fs_find_file(SHADOW_BIN) < 0) { ksnprintf(err, (size_t)errcap, "FreeRDP is not installed (%s)", SHADOW_BIN); return -1; }
    fs_mkdir_p("/etc/rdp");
    fs_chown("/etc/rdp", 0, 0);
    fs_chmod("/etc/rdp", 0755);
    fs_mkdir_p("/run");
    fs_mkdir_p("/var/log");
    svc_own_file(LOGFILE, 0);
    fs_chmod(LOGFILE, 0600);
    char ps[16];
    ksnprintf(ps, sizeof(ps), "/port:%u", port);
    /* (--banana-service: its log, and the pid file once it listens; TLS
     * only; the first start makes its certificate: RSA, a while) */
    char* argv[] = { SHADOW_BIN, "--banana-service", ps, "/sec:tls" };
    if (svc_start(&g_svc, 0, SHADOW_BIN, 4, argv, PIDFILE, LOGFILE, 60000, err, errcap) != 0) return -1;
    g_port = port;
    /* (the private key: root's alone) */
    if (fs_find_file(KEY) >= 0) { fs_chown(KEY, 0, 0); fs_chmod(KEY, 0600); }
    cfg_persist();
    return 0;
}

void rdpd_stop(void) { svc_stop(&g_svc); }
int rdpd_running(void) { return svc_up(&g_svc); }
uint16_t rdpd_port(void) { return g_port; }

void rdpd_print_status(void) {
    char line[160];
    if (!svc_up(&g_svc)) {
        terminal_writeln("rdpd: stopped");
        return;
    }
    ksnprintf(line, sizeof(line), "rdpd: running on port %u - FreeRDP's shadow server, in ring 3 (app %d)", g_port, g_svc.app);
    terminal_writeln(line);
    char fp[160];
    if (rdpd_fingerprint(fp, sizeof(fp)) == 0) {
        ksnprintf(line, sizeof(line), "      certificate: %s", fp);
        terminal_writeln(line);
    }
    ksnprintf(line, sizeof(line), "      login: the desktop's user, TLS; log: %s", LOGFILE);
    terminal_writeln(line);
}
#endif
