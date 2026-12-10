/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The SSH server on the 64-bit system: OpenSSH's sshd (ports/openssh), in
 * ring 3, started and watched here behind the same calls as the kernel's
 * own server (net/sshd.h) - `sshd start`, Settings > Remote access, boot.
 * The 32-bit kernel keeps its own server (net/sshd.c). */
#ifdef __x86_64__
#include "sshd.h"
#include "../kernel/svc.h"
#include "../kernel/users.h"
#include "../kernel/fs.h"
#include "../kernel/kstring.h"
#include "../kernel/kheap.h"
#include "../kernel/terminal.h"
#include "../kernel/serial.h"
#include "../kernel/config.h"
#include "sha256.h"
#include "ed25519.h"
#include "random.h"

#define OSSH        "/apps/openssh"
#define SSHD_BIN    OSSH "/sshd"
#define KEYGEN_BIN  OSSH "/ssh-keygen"
#define HOSTKEY     "/etc/ssh/ssh_host_ed25519_key"
#define CONFIG      "/etc/ssh/sshd_config"
#define PIDFILE     "/run/sshd.pid"
#define LOGFILE     "/var/log/sshd.log"

static svc_t    g_svc = SVC_NONE;
static uint16_t g_port;

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_enc(const uint8_t* in, int n, char* out, int pad) {
    int o = 0;
    for (int i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = B64[v >> 18 & 63];
        out[o++] = B64[v >> 12 & 63];
        if (i + 1 < n) out[o++] = B64[v >> 6 & 63]; else if (pad) out[o++] = '=';
        if (i + 2 < n) out[o++] = B64[v & 63]; else if (pad) out[o++] = '=';
    }
    out[o] = 0;
    return o;
}

static int b64_val(char c) {
    const char* p = c ? strchr(B64, c) : NULL;
    return p ? (int)(p - B64) : -1;
}

static int b64_dec(const char* in, uint8_t* out, int cap) {
    int o = 0, bits = 0;
    uint32_t v = 0;
    for (; *in && *in != ' ' && *in != '\n' && *in != '='; in++) {
        int d = b64_val(*in);
        if (d < 0) return -1;
        v = v << 6 | (uint32_t)d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap) return -1;
            out[o++] = (uint8_t)(v >> bits);
        }
    }
    return o;
}

static void put32(uint8_t* b, int* n, uint32_t v) {
    b[(*n)++] = (uint8_t)(v >> 24); b[(*n)++] = (uint8_t)(v >> 16);
    b[(*n)++] = (uint8_t)(v >> 8);  b[(*n)++] = (uint8_t)v;
}
static void putstr(uint8_t* b, int* n, const void* s, uint32_t len) {
    put32(b, n, len);
    memcpy(b + *n, s, len);
    *n += (int)len;
}

/* The kernel's server kept its Ed25519 host key as the seed in hex; written
 * again in OpenSSH's format (openssh-key-v1, not encrypted), so clients that
 * know this machine see the same key */
static void convert_old_key(void) {
    int fi = fs_find_file(HOSTKEY);
    if (fi < 0) return;
    fs_file_t* f = fs_get_file(fi);
    if (!f || f->size < 64 || f->size > 66 || !f->content) return;
    uint8_t seed[32], pk[32];
    for (int i = 0; i < 32; i++) {
        int l;
        char a = f->content[2 * i], c = f->content[2 * i + 1];
        int x = a >= '0' && a <= '9' ? a - '0' : a >= 'a' && a <= 'f' ? a - 'a' + 10 : -1;
        l = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (x < 0 || l < 0) return;                       /* (already OpenSSH's) */
        seed[i] = (uint8_t)(x * 16 + l);
    }
    ed25519_public_key(pk, seed);
    uint8_t pub[64];
    int pn = 0;
    putstr(pub, &pn, "ssh-ed25519", 11);
    putstr(pub, &pn, pk, 32);
    uint8_t priv[256];
    int vn = 0;
    uint32_t check;
    random_bytes(&check, 4);
    put32(priv, &vn, check);
    put32(priv, &vn, check);
    putstr(priv, &vn, "ssh-ed25519", 11);
    putstr(priv, &vn, pk, 32);
    uint8_t sk[64];
    memcpy(sk, seed, 32);
    memcpy(sk + 32, pk, 32);
    putstr(priv, &vn, sk, 64);
    putstr(priv, &vn, "root@banana-os", 14);
    for (uint8_t pad = 1; vn % 8; pad++) priv[vn++] = pad;
    uint8_t blob[512];
    int bn = 0;
    memcpy(blob, "openssh-key-v1", 15);
    bn = 15;
    putstr(blob, &bn, "none", 4);
    putstr(blob, &bn, "none", 4);
    putstr(blob, &bn, "", 0);
    put32(blob, &bn, 1);
    putstr(blob, &bn, pub, (uint32_t)pn);
    putstr(blob, &bn, priv, (uint32_t)vn);
    char b64[800], text[1000];
    int tn = b64_enc(blob, bn, b64, 1);
    int o = ksnprintf(text, sizeof(text), "-----BEGIN OPENSSH PRIVATE KEY-----\n");
    for (int i = 0; i < tn; i += 70) {
        int k = tn - i < 70 ? tn - i : 70;
        memcpy(text + o, b64 + i, (size_t)k);
        o += k;
        text[o++] = '\n';
    }
    o += ksnprintf(text + o, sizeof(text) - (size_t)o, "-----END OPENSSH PRIVATE KEY-----\n");
    fs_write_path(HOSTKEY, text, (uint32_t)o);
    fs_chown(HOSTKEY, 0, 0);
    fs_chmod(HOSTKEY, 0600);
    char pubtext[200];
    char pb[120];
    b64_enc(pub, pn, pb, 1);
    int m = ksnprintf(pubtext, sizeof(pubtext), "ssh-ed25519 %s root@banana-os\n", pb);
    fs_write_path(HOSTKEY ".pub", pubtext, (uint32_t)m);
    fs_chmod(HOSTKEY ".pub", 0644);
    memset(seed, 0, sizeof(seed));
    memset(sk, 0, sizeof(sk));
    memset(priv, 0, sizeof(priv));
    memset(blob, 0, sizeof(blob));
    memset(text, 0, sizeof(text));
    klog("sshd: the kernel server's host key written in OpenSSH's format\n");
}

/* what sshd needs before it starts: its folders, its configuration, a host key */
static int prepare(char* err, int errcap) {
    if (fs_find_file(SSHD_BIN) < 0) { ksnprintf(err, (size_t)errcap, "OpenSSH is not installed (%s)", SSHD_BIN); return -1; }
    fs_mkdir_p("/etc/ssh");
    fs_mkdir_p("/var/empty");
    fs_chown("/var/empty", 0, 0);
    fs_chmod("/var/empty", 0755);
    fs_mkdir_p("/run");
    fs_mkdir_p("/var/log");
    if (fs_find_file(CONFIG) < 0) {
        int fi = fs_find_file(OSSH "/sshd_config");
        if (fi >= 0) {
            fs_pin(fi);
            fs_file_t* f = fs_get_file(fi);
            fs_write_path(CONFIG, f->content, f->size);
            fs_unpin(fi);
            fs_chmod(CONFIG, 0644);
        }
    }
    convert_old_key();
    if (fs_find_file(HOSTKEY) < 0) {
        char* argv[] = { "ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "root@banana-os", "-f", HOSTKEY };
        int rc = svc_run(0, KEYGEN_BIN, 10, argv, 30000);
        if (rc != 0 || fs_find_file(HOSTKEY) < 0) { ksnprintf(err, (size_t)errcap, "could not make a host key (ssh-keygen: %d)", rc); return -1; }
        klog("sshd: generated a new ed25519 host key\n");
    }
    /* (sshd refuses a private key others may read) */
    fs_chown(HOSTKEY, 0, 0);
    fs_chmod(HOSTKEY, 0600);
    cfg_persist();
    return 0;
}

int sshd_start(uint16_t port, char* err, int errcap) {
    if (svc_up(&g_svc)) {
        if (port == g_port) return 0;
        svc_stop(&g_svc);
    }
    if (prepare(err, errcap) != 0) return -1;
    svc_own_file(LOGFILE, 0);
    fs_chmod(LOGFILE, 0600);
    char ps[8];
    ksnprintf(ps, sizeof(ps), "%u", port);
    /* -D: stays in front (the kernel watches it), -E: its log */
    char* argv[] = { SSHD_BIN, "-D", "-E", LOGFILE, "-p", ps };
    if (svc_start(&g_svc, 0, SSHD_BIN, 6, argv, PIDFILE, LOGFILE, 15000, err, errcap) != 0) return -1;
    g_port = port;
    return 0;
}

void sshd_stop(void) { svc_stop(&g_svc); }
int sshd_running(void) { return svc_up(&g_svc); }
uint16_t sshd_port(void) { return g_port; }

int sshd_fingerprint(char* out, int cap) {
    int fi = fs_find_file(HOSTKEY ".pub");
    if (fi < 0) return -1;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    char text[200];
    uint32_t n = f->size < sizeof(text) - 1 ? f->size : sizeof(text) - 1;
    memcpy(text, f->content, n);
    text[n] = 0;
    fs_unpin(fi);
    char* sp = strchr(text, ' ');
    if (!sp) return -1;
    uint8_t blob[128], h[32];
    int bn = b64_dec(sp + 1, blob, sizeof(blob));
    if (bn <= 0) return -1;
    sha256(blob, (uint32_t)bn, h);
    char s[48];
    b64_enc(h, 32, s, 0);
    ksnprintf(out, (size_t)cap, "SHA256:%s", s);
    return 0;
}

void sshd_print_status(void) {
    char line[160];
    if (!svc_up(&g_svc)) {
        terminal_writeln("sshd: stopped");
        return;
    }
    ksnprintf(line, sizeof(line), "sshd: running on port %u - OpenSSH, in ring 3 (app %d)", g_port, g_svc.app);
    terminal_writeln(line);
    char fp[64];
    if (sshd_fingerprint(fp, sizeof(fp)) == 0) {
        ksnprintf(line, sizeof(line), "      host key: ED25519 %s", fp);
        terminal_writeln(line);
    }
    ksnprintf(line, sizeof(line), "      settings: %s, log: %s", CONFIG, LOGFILE);
    terminal_writeln(line);
}
#endif
