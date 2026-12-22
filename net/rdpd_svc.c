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
#include "../fs/fs.h"
#include "../kernel/kstring.h"
#include "../gui/terminal.h"
#include "../drivers/serial.h"
#include "../kernel/config.h"
#include "sha256.h"

#define CERT        "/etc/rdp/shadow/shadow.crt"
#define LOGFILE     "/var/log/rdpd.log"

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
    if (svc_ask("rdpd", 1, port, 120000, err, errcap) != 0) return -1;
    cfg_persist();
    return 0;
}
void rdpd_stop(void) { char e[96]; svc_ask("rdpd", 0, 0, 20000, e, sizeof(e)); }
int rdpd_running(void) { return svc_up("rdpd", NULL, NULL); }
uint16_t rdpd_port(void) { int port = 0; svc_up("rdpd", NULL, &port); return (uint16_t)port; }

void rdpd_print_status(void) {
    char line[160];
    int pid = 0, port = 0;
    if (!svc_up("rdpd", &pid, &port)) {
        terminal_writeln("rdpd: stopped");
        return;
    }
    ksnprintf(line, sizeof(line), "rdpd: running on port %u - FreeRDP's shadow server, in ring 3 (process %d)", port, pid);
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
