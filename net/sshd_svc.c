/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The SSH server on the 64-bit system: OpenSSH's sshd (ports/openssh), in
 * ring 3, started and watched here behind the same calls as the kernel's
 * own server (net/sshd.h) - Settings > Remote access, boot.
 * The 32-bit kernel keeps its own server (net/sshd.c). */
#ifdef __x86_64__
#include "sshd.h"
#include "../kernel/svc.h"
#include "../kernel/users.h"
#include "../fs/fs.h"
#include "../kernel/kstring.h"
#include "../kernel/kheap.h"
#include "../gui/terminal.h"
#include "../drivers/serial.h"
#include "../kernel/config.h"
#include "sha256.h"
#include "ed25519.h"
#include "random.h"

#define HOSTKEY     "/etc/ssh/ssh_host_ed25519_key"
#define CONFIG      "/etc/ssh/sshd_config"
#define LOGFILE     "/var/log/sshd.log"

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

/* (its folders, settings and host key: init's, apps/init/sshd.svc) */
int sshd_start(uint16_t port, char* err, int errcap) {
    convert_old_key();
    if (svc_ask("sshd", 1, port, 90000, err, errcap) != 0) return -1;
    cfg_persist();
    return 0;
}
void sshd_boot(void) { convert_old_key(); }
void sshd_stop(void) { char e[96]; svc_ask("sshd", 0, 0, 20000, e, sizeof(e)); }
int sshd_running(void) { return svc_up("sshd", NULL, NULL); }
uint16_t sshd_port(void) { int port = 0; svc_up("sshd", NULL, &port); return (uint16_t)port; }

#endif
