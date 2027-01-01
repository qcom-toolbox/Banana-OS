/* SPDX-License-Identifier: GPL-3.0-or-later */
/* net/x509.c and crypto/pkverify.c as they are, for tools/test_x509.py:
 *   x509 check HOST NOW TRUST.pem|- CHAIN.pem   the answer, in words
 *   x509 sig CERT.pem rsa|pss|ec HASH DATA SIG  a signature made by openssl
 *   x509 fuzz SEED ROUNDS TRUST.pem CHAIN.pem   damaged certificates: never accepted, nothing read outside
 *   x509 names                                  the rules for names */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "x509.h"
#include "net.h"
#include "ipv6.h"
#include "sha256.h"
#include "sha512.h"


int inet_pton(int family, const char* s, void* to);        /* (<arpa/inet.h> and net.h both have htons) */
int ip6_parse(const char* s, ip6_t* out) { return inet_pton(10, s, out->b) == 1; }
int str_to_ip4(const char* s, ip4_t* out) { uint8_t b[4]; if (inet_pton(2, s, b) != 1) return 0; *out = IP4(b[0], b[1], b[2], b[3]); return 1; }

static char* slurp(const char* path, long* n) {
    FILE* f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    rewind(f);
    char* b = malloc((size_t)*n + 1);
    if (fread(b, 1, (size_t)*n, f) != (size_t)*n) exit(2);
    b[*n] = 0;
    fclose(f);
    return b;
}

static int b64(int c) { const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", *p = c ? strchr(a, c) : NULL; return p ? (int)(p - a) : -1; }

/* each certificate in a block of exactly its size (the sanitizer sees one byte too far) */
static int chain(const char* path, der_t* out, int max) {
    long n;
    char *t = slurp(path, &n), *p = t;
    int k = 0;
    while (k < max && (p = strstr(p, "-----BEGIN CERTIFICATE-----"))) {
        p += 27;
        char* e = strstr(p, "-----END");
        uint8_t* d = malloc((size_t)(e - p));
        unsigned v = 0, bits = 0, m = 0;
        for (; p < e; p++) { int x = b64(*p); if (x < 0) continue; v = v << 6 | (unsigned)x; if ((bits += 6) >= 8) { bits -= 8; d[m++] = (uint8_t)(v >> bits); } }
        uint8_t* exact = malloc(m);
        memcpy(exact, d, m);
        free(d);
        out[k].p = exact; out[k++].end = exact + m;
    }
    free(t);
    return k;
}

static void trust(const char* path) {
    long n;
    if (!strcmp(path, "-")) return;
    char* t = slurp(path, &n);
    x509_trust(t, (uint32_t)n);
    free(t);
}

static unsigned long long g_state;
static unsigned rnd(void) { g_state = g_state * 6364136223846793005ull + 1442695040888963407ull; return (unsigned)(g_state >> 33); }

int main(int argc, char** argv) {
    der_t c[X509_MAX_CHAIN + 4];
    char why[200];
    if (argc == 6 && !strcmp(argv[1], "check")) {
        trust(argv[4]);
        pubkey_t k;
        int n = chain(argv[5], c, X509_MAX_CHAIN + 4), ok = x509_check(c, n, argv[2], atoll(argv[3]), &k, why, sizeof(why));
        puts(ok ? "ok" : why);
        while (n--) free((void*)c[n].p);
        x509_trust(NULL, 0);
        return 0;
    }
    if (argc == 7 && !strcmp(argv[1], "sig")) {
        long dn, sn;
        x509_t x;
        uint8_t h[64];
        int hash = atoi(argv[4]) == 256 ? PK_SHA256 : atoi(argv[4]) == 384 ? PK_SHA384 : PK_SHA512;
        char *d = slurp(argv[5], &dn), *s = slurp(argv[6], &sn);
        if (chain(argv[2], c, 1) != 1 || !x509_parse(&x, c[0].p, (uint32_t)(c[0].end - c[0].p))) { puts("unreadable"); return 0; }
        pk_hash(hash, d, (uint32_t)dn, h);
        int pss = !strcmp(argv[3], "pss"), ok = pk_verify(&x.key, hash, pss, h, (uint8_t*)s, (uint32_t)sn), bad = 0;
        /* any bit changed, in the signature or in the digest: refused */
        for (long i = 0; i < sn; i += sn / 16 + 1) { s[i] ^= (char)(1 << i % 8); bad += pk_verify(&x.key, hash, pss, h, (uint8_t*)s, (uint32_t)sn); s[i] ^= (char)(1 << i % 8); }
        for (unsigned i = 0; i < 32; i += 5) { h[i] ^= 4; bad += pk_verify(&x.key, hash, pss, h, (uint8_t*)s, (uint32_t)sn); h[i] ^= 4; }
        bad += pk_verify(&x.key, hash, pss, h, (uint8_t*)s, (uint32_t)sn - 1) + (x.key.kind == PK_RSA && pk_verify(&x.key, hash, !pss, h, (uint8_t*)s, (uint32_t)sn));
        printf("%s %d\n", ok ? "good" : "wrong", bad);
        free(d); free(s); free((void*)c[0].p);
        return 0;
    }
    if (argc == 6 && !strcmp(argv[1], "fuzz")) {
        g_state = (unsigned long long)atoi(argv[2]) * 2654435761ull + 1;
        trust(argv[4]);
        int n = chain(argv[5], c, X509_MAX_CHAIN), rounds = atoi(argv[3]), wrong = 0, read = 0;
        const int64_t now = (int64_t)time(NULL) + 3600;
        if (!x509_check(c, n, "www.example.test", now, NULL, why, sizeof(why))) { printf("not good to start with: %s\n", why); return 1; }
        for (int r = 0; r < rounds; r++) {
            int w = (int)(rnd() % (unsigned)n), how = (int)(rnd() % 4);
            der_t was = c[w];
            uint32_t len = (uint32_t)(was.end - was.p), m = len;
            if (how == 0) m = rnd() % len;                                 /* cut */
            uint8_t* d = malloc(m + 1);
            memcpy(d, was.p, m);
            uint8_t* x = realloc(d, m ? m : 1);
            if (how && m) for (int k = (int)(rnd() % 3) + 1; k--;) {
                uint32_t at = rnd() % m;
                x[at] = how == 1 ? (uint8_t)rnd() : how == 2 ? (uint8_t)(x[at] + (rnd() & 1 ? 1 : -1)) : x[rnd() % m];
            }
            c[w].p = x; c[w].end = x + m;
            x509_t t;
            read += x509_parse(&t, x, m);
            int same = m == len && !memcmp(x, was.p, m);
            if (!same && x509_check(c, n, "www.example.test", now, NULL, why, sizeof(why))) {
                /* the signature's own unused spots do not exist: a changed chain is never good */
                wrong++;
                printf("accepted: seed %s round %d certificate %d\n", argv[2], r, w);
            }
            free(x);
            c[w] = was;
        }
        printf("fuzz: %d rounds, %d still readable, %d accepted\n", rounds, read, wrong);
        for (int i = 0; i < n; i++) free((void*)c[i].p);
        x509_trust(NULL, 0);
        return wrong != 0;
    }
    if (argc == 2 && !strcmp(argv[1], "names")) {
        static const struct { const char *name, *host; int yes; } T[] = {
            { "example.com", "example.com", 1 }, { "EXAMPLE.com", "example.COM", 1 }, { "example.com", "example.com.", 1 },
            { "example.com", "www.example.com", 0 }, { "*.example.com", "www.example.com", 1 }, { "*.example.com", "a.b.example.com", 0 },
            { "*.example.com", "example.com", 0 }, { "*.example.com", ".example.com", 0 }, { "*.com", "example.com", 0 }, { "*", "com", 0 },
            { "w*.example.com", "www.example.com", 0 }, { "*.*.com", "a.b.com", 0 }, { "", "example.com", 0 }, { "example.co", "example.com", 0 },
            { "*.example.com", "wwwXexample.com", 0 }, { "www.example.com", "ww.example.com", 0 }, { "*", "*", 0 },
        };
        int bad = 0;
        for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++)
            if (x509_name_covers((const uint8_t*)T[i].name, (uint32_t)strlen(T[i].name), T[i].host) != T[i].yes) { bad++; printf("%s for %s\n", T[i].name, T[i].host); }
        bad += x509_name_covers((const uint8_t*)"example.com\0.evil.test", 22, "example.com");
        puts(bad ? "wrong" : "ok");
        return bad != 0;
    }
    return 2;
}
