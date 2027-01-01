/* SPDX-License-Identifier: GPL-3.0-or-later */
/* net/tls.c as it is, over this PC's sockets, for tools/test_x509.py:
 *   tls get NAME PORT CIPHERS INSECURE     a page of the server at 127.0.0.1:PORT, or why not
 *   tls proof CERT.pem OTHER.pem ALG SIG   CertificateVerify: SIG is over a hash of 32 bytes of 7 */
#include <poll.h>
#include <stdlib.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

void random_bytes(void* b, unsigned n);
#include "../../net/tls.c"

struct tcp_conn { int fd; };
int tcp_send(tcp_conn_t* c, const void* d, uint32_t n, uint32_t ms) {
    (void)ms;
    for (uint32_t k = 0; k < n;) { ssize_t w = write(c->fd, (const char*)d + k, n - k); if (w <= 0) return NET_ERR_CLOSED; k += (uint32_t)w; }
    return (int)n;
}
int tcp_recv(tcp_conn_t* c, void* b, uint32_t max, uint32_t ms) {
    struct pollfd p = { c->fd, POLLIN, 0 };
    if (poll(&p, 1, (int)ms) <= 0) return NET_ERR_TIMEOUT;
    ssize_t n = read(c->fd, b, max);
    return n < 0 ? NET_ERR_CLOSED : (int)n;
}
tcp_state_t tcp_state(const tcp_conn_t* c) { (void)c; return TCP_ESTABLISHED; }
const char* net_strerror(int e) { return e == NET_ERR_TIMEOUT ? "timed out" : e == NET_ERR_CLOSED ? "closed" : "error"; }
void random_bytes(void* b, uint32_t n) { if (getrandom(b, n, 0) != (ssize_t)n) abort(); }
void task_maybe_yield(void) { }
uint32_t rtc_now_utc(void) { return (uint32_t)time(NULL); }
int inet_pton(int family, const char* s, void* to);
int ip6_parse(const char* s, ip6_t* out) { return inet_pton(10, s, out->b) == 1; }
int str_to_ip4(const char* s, ip4_t* out) { uint8_t b[4]; if (inet_pton(2, s, b) != 1) return 0; *out = IP4(b[0], b[1], b[2], b[3]); return 1; }

static uint32_t slurp(const char* path, uint8_t* b, uint32_t cap) { FILE* f = fopen(path, "rb"); if (!f) exit(2); uint32_t n = (uint32_t)fread(b, 1, cap, f); fclose(f); return n; }

int main(int argc, char** argv) {
    static tls_conn_t t;
    char why[200] = "";
    if (argc == 6 && !strcmp(argv[1], "get")) {
        /* (the socket is standard input: the script connected it) */
        tcp_conn_t c = { 0 };
        int err;
        tls_conn_t* s = tls_connect(&c, argv[2], atoi(argv[4]), atoi(argv[5]), 20000, &err, why, sizeof(why));
        if (!s) { printf("%s\n", why); x509_trust(NULL, 0); return 0; }
        static const char Q[] = "GET / HTTP/1.0\r\n\r\n";
        static char b[8192];
        int n = 0, r;
        tls_write(s, Q, sizeof(Q) - 1, 20000);
        while (n < (int)sizeof(b) - 1 && (r = tls_read(s, b + n, sizeof(b) - 1 - (uint32_t)n, 20000)) > 0) n += r;
        printf("%s %s\n", strstr(b, "HTTP/1.0 200 ok") ? "ok" : "no page", tls_cipher_name(s));
        tls_close(s);
        x509_trust(NULL, 0);
        return 0;
    }
    if (argc == 6 && !strcmp(argv[1], "proof")) {
        static uint8_t cert[2][8192], m[1024];
        x509_t x[2];
        uint8_t th[32];
        for (int i = 0; i < 2; i++) { uint32_t n = slurp(argv[2 + i], cert[i], sizeof(cert[i])); if (!x509_parse(&x[i], cert[i], n)) { puts("unreadable"); return 0; } }
        uint32_t alg = (uint32_t)strtoul(argv[4], NULL, 16), n = slurp(argv[5], m + 8, sizeof(m) - 8);
        m[0] = HS_CERT_VERIFY; m[4] = (uint8_t)(alg >> 8); m[5] = (uint8_t)alg; m[6] = (uint8_t)(n >> 8); m[7] = (uint8_t)n;
        memset(th, 7, 32);
        int good = check_possession(&t, m, n + 8, &x[0].key, th) == NET_OK, bad = 0;
        bad += check_possession(&t, m, n + 8, &x[1].key, th) == NET_OK;           /* another's key */
        th[31] ^= 1; bad += check_possession(&t, m, n + 8, &x[0].key, th) == NET_OK; th[31] ^= 1;    /* another handshake */
        m[5] ^= 1; bad += check_possession(&t, m, n + 8, &x[0].key, th) == NET_OK; m[5] ^= 1;        /* another algorithm */
        m[4] = 4; m[5] = 1; bad += check_possession(&t, m, n + 8, &x[0].key, th) == NET_OK;          /* one for certificates only */
        m[4] = (uint8_t)(alg >> 8); m[5] = (uint8_t)alg;
        m[8 + n / 2] ^= 1; bad += check_possession(&t, m, n + 8, &x[0].key, th) == NET_OK; m[8 + n / 2] ^= 1;
        bad += check_possession(&t, m, n + 7, &x[0].key, th) == NET_OK;
        printf("%s %d\n", good ? "good" : "wrong", bad);
        return 0;
    }
    return 2;
}
