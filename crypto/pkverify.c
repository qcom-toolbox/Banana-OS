/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pkverify.h"
#include "sha256.h"
#include "sha512.h"
#include "kheap.h"
#include "kstring.h"

/* see pkverify.h. Numbers are little-endian arrays of 32-bit words; products
 * modulo m go through Montgomery's multiplication (CIOS), as in rsa.c. */

#define MAXW 128                           /* 4096 bits */

typedef struct {
    int      n;                            /* words */
    uint32_t m[MAXW], rr[MAXW];            /* rr = R^2 mod m, R = 2^(32 n) */
    uint32_t inv;                          /* -m^-1 mod 2^32 */
    uint32_t t[MAXW + 2];
} mod_t;

static int cmp(const uint32_t* a, const uint32_t* b, int n) {
    for (int i = n - 1; i >= 0; i--) if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return 0;
}

static uint32_t add(uint32_t* r, const uint32_t* a, const uint32_t* b, int n) {
    uint64_t c = 0;
    for (int i = 0; i < n; i++) { c += (uint64_t)a[i] + b[i]; r[i] = (uint32_t)c; c >>= 32; }
    return (uint32_t)c;
}

static uint32_t sub(uint32_t* r, const uint32_t* a, const uint32_t* b, int n) {
    uint64_t borrow = 0;
    for (int i = 0; i < n; i++) {
        uint64_t t = (uint64_t)a[i] - b[i] - borrow;
        r[i] = (uint32_t)t;
        borrow = (t >> 63) & 1;
    }
    return (uint32_t)borrow;
}

static int is_zero(const uint32_t* a, int n) {
    uint32_t x = 0;
    for (int i = 0; i < n; i++) x |= a[i];
    return x == 0;
}

static void zero(uint32_t* a, int n) { for (int i = 0; i < n; i++) a[i] = 0; }
static void copy(uint32_t* a, const uint32_t* b, int n) { for (int i = 0; i < n; i++) a[i] = b[i]; }

/* len big-endian bytes into n words: 0 when they do not fit */
static int from_be(uint32_t* w, int n, const uint8_t* b, uint32_t len) {
    zero(w, n);
    for (uint32_t i = 0; i < len; i++) {
        uint8_t v = b[len - 1 - i];
        if (i / 4 >= (uint32_t)n) { if (v) return 0; continue; }
        w[i / 4] |= (uint32_t)v << (8 * (i % 4));
    }
    return 1;
}

static void to_be(uint8_t* b, uint32_t len, const uint32_t* w) {
    for (uint32_t i = 0; i < len; i++) b[len - 1 - i] = (uint8_t)(w[i / 4] >> (8 * (i % 4)));
}

/* m (odd) is already in M->m */
static void mod_setup(mod_t* M, int n) {
    M->n = n;
    uint32_t x = 1;                        /* m^-1 mod 2^32 by Newton's iteration */
    for (int i = 0; i < 5; i++) x *= 2 - M->m[0] * x;
    M->inv = 0 - x;
    /* 1 doubled 64 n times, reduced each time */
    zero(M->rr, n);
    M->rr[0] = 1;
    for (int k = 0; k < 64 * n; k++) {
        uint32_t c = add(M->rr, M->rr, M->rr, n);
        if (c || cmp(M->rr, M->m, n) >= 0) sub(M->rr, M->rr, M->m, n);
    }
}

/* r = a b / R mod m */
static void mul(mod_t* M, uint32_t* r, const uint32_t* a, const uint32_t* b) {
    int n = M->n;
    uint32_t* t = M->t;
    zero(t, n + 2);
    for (int i = 0; i < n; i++) {
        uint64_t c = 0, s;
        for (int j = 0; j < n; j++) {
            s = (uint64_t)a[j] * b[i] + t[j] + c;
            t[j] = (uint32_t)s;
            c = s >> 32;
        }
        s = (uint64_t)t[n] + c;
        t[n] = (uint32_t)s;
        t[n + 1] = (uint32_t)(s >> 32);
        uint32_t u = t[0] * M->inv;
        s = (uint64_t)u * M->m[0] + t[0];
        c = s >> 32;
        for (int j = 1; j < n; j++) {
            s = (uint64_t)u * M->m[j] + t[j] + c;
            t[j - 1] = (uint32_t)s;
            c = s >> 32;
        }
        s = (uint64_t)t[n] + c;
        t[n - 1] = (uint32_t)s;
        t[n] = t[n + 1] + (uint32_t)(s >> 32);
    }
    if (t[n] || cmp(t, M->m, n) >= 0) sub(t, t, M->m, n);
    copy(r, t, n);
}

static void mod_add(const mod_t* M, uint32_t* r, const uint32_t* a, const uint32_t* b) {
    if (add(r, a, b, M->n) || cmp(r, M->m, M->n) >= 0) sub(r, r, M->m, M->n);
}
static void mod_sub(const mod_t* M, uint32_t* r, const uint32_t* a, const uint32_t* b) {
    if (sub(r, a, b, M->n)) add(r, r, M->m, M->n);
}

/* ── hashes ─────────────────────────────────────────────────────── */

uint32_t pk_hash_len(int hash) { return hash == PK_SHA256 ? 32 : hash == PK_SHA384 ? 48 : hash == PK_SHA512 ? 64 : 0; }

void pk_hash(int hash, const void* data, uint32_t len, uint8_t out[64]) {
    if (hash == PK_SHA256) { sha256(data, len, out); return; }
    sha512_ctx_t c;
    if (hash == PK_SHA384) sha384_init(&c); else sha512_init(&c);
    sha512_update(&c, data, len);
    uint8_t h[SHA512_LEN];
    sha512_final(&c, h);
    memcpy(out, h, pk_hash_len(hash));
}

/* ── RSA (RFC 8017) ─────────────────────────────────────────────── */

typedef struct {
    mod_t    M;
    uint32_t s[MAXW], x[MAXW], y[MAXW];
    uint8_t  em[MAXW * 4], want[MAXW * 4];
} rsa_t;

static uint32_t rsa_bits(const pubkey_t* k) {
    uint32_t b = k->alen * 8;
    if (!b) return 0;
    for (uint8_t t = k->a[0]; !(t & 0x80); t = (uint8_t)(t << 1)) { b--; if (!t) return 0; }
    return b;
}

/* MGF1 over seed, xored into out */
static void mgf_xor(int hash, const uint8_t* seed, uint32_t hl, uint8_t* out, uint32_t n) {
    uint8_t b[64 + 4], h[64];
    memcpy(b, seed, hl);
    for (uint32_t i = 0, c = 0; i < n; c++) {
        b[hl] = (uint8_t)(c >> 24); b[hl + 1] = (uint8_t)(c >> 16); b[hl + 2] = (uint8_t)(c >> 8); b[hl + 3] = (uint8_t)c;
        pk_hash(hash, b, hl + 4, h);
        for (uint32_t j = 0; j < hl && i < n; j++) out[i++] ^= h[j];
    }
}

static int rsa_check(rsa_t* W, const pubkey_t* k, int hash, int pss, const uint8_t* digest, const uint8_t* sig, uint32_t len) {
    uint32_t bits = rsa_bits(k), kl = k->alen, hl = pk_hash_len(hash), e = 0;
    int n = (int)(kl + 3) / 4;
    if (len != kl || !from_be(W->M.m, n, k->a, kl) || !from_be(W->s, n, sig, len) || cmp(W->s, W->M.m, n) >= 0) return 0;
    for (uint32_t i = 0; i < k->elen; i++) e = e << 8 | k->e[i];
    /* s^e mod n */
    mod_setup(&W->M, n);
    mul(&W->M, W->x, W->s, W->M.rr);
    copy(W->y, W->x, n);
    int top = 31;
    while (!(e >> top & 1)) top--;
    while (top--) {
        mul(&W->M, W->y, W->y, W->y);
        if (e >> top & 1) mul(&W->M, W->y, W->y, W->x);
    }
    zero(W->x, n);
    W->x[0] = 1;
    mul(&W->M, W->y, W->y, W->x);
    to_be(W->em, kl, W->y);

    if (!pss) {
        /* the whole block as it must be, compared: 00 01 FF.. 00 DigestInfo digest */
        static const uint8_t INFO[19] = { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20 };
        uint32_t tl = 19 + hl;
        uint8_t* w = W->want;
        memset(w, 0xFF, kl);
        w[0] = 0; w[1] = 1; w[kl - tl - 1] = 0;
        memcpy(w + kl - tl, INFO, 19);
        w[kl - tl + 1] = (uint8_t)(17 + hl);
        w[kl - tl + 14] = (uint8_t)hash;       /* (2.16.840.1.101.3.4.2.1, .2 and .3) */
        w[kl - tl + 18] = (uint8_t)hl;
        memcpy(w + kl - hl, digest, hl);
        return memcmp(w, W->em, kl) == 0;
    }
    /* EMSA-PSS-VERIFY (9.1.2), the salt as long as the digest */
    uint32_t eb = bits - 1, el = (eb + 7) / 8;
    uint8_t *em = W->em + (kl - el), m[8 + 64 + 64], h[64];
    if (el < kl && W->em[0]) return 0;
    if (el < 2 * hl + 2 || em[el - 1] != 0xBC) return 0;
    uint32_t dl = el - hl - 1;
    uint8_t spare = (uint8_t)(0xFF << (8 - (8 * el - eb)));
    if (em[0] & spare) return 0;
    mgf_xor(hash, em + dl, hl, em, dl);
    em[0] &= (uint8_t)~spare;
    for (uint32_t i = 0; i < dl - hl - 1; i++) if (em[i]) return 0;
    if (em[dl - hl - 1] != 1) return 0;
    memset(m, 0, 8);
    memcpy(m + 8, digest, hl);
    memcpy(m + 8 + hl, em + dl - hl, hl);
    pk_hash(hash, m, 8 + 2 * hl, h);
    return memcmp(h, em + dl, hl) == 0;
}

/* ── ECDSA (FIPS 186-4) on y^2 = x^3 - 3x + b ───────────────────── */

#define ECW 17                             /* 521 bits */
typedef uint32_t fe[ECW];
typedef struct { fe X, Y, Z; } pt;         /* Jacobian, in Montgomery's form; Z = 0: infinity */

typedef struct {
    mod_t P, N;                            /* the field, the order */
    fe    b, one, t1, t2, t3, t4, t5, t6, t7, t8, t9;
    pt    G, Q, GQ, R;
} ec_t;

static const uint8_t C256[5][32] = {       /* p, n, b, Gx, Gy */
    { 0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff },
    { 0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xbc,0xe6,0xfa,0xad,0xa7,0x17,0x9e,0x84,0xf3,0xb9,0xca,0xc2,0xfc,0x63,0x25,0x51 },
    { 0x5a,0xc6,0x35,0xd8,0xaa,0x3a,0x93,0xe7,0xb3,0xeb,0xbd,0x55,0x76,0x98,0x86,0xbc,0x65,0x1d,0x06,0xb0,0xcc,0x53,0xb0,0xf6,0x3b,0xce,0x3c,0x3e,0x27,0xd2,0x60,0x4b },
    { 0x6b,0x17,0xd1,0xf2,0xe1,0x2c,0x42,0x47,0xf8,0xbc,0xe6,0xe5,0x63,0xa4,0x40,0xf2,0x77,0x03,0x7d,0x81,0x2d,0xeb,0x33,0xa0,0xf4,0xa1,0x39,0x45,0xd8,0x98,0xc2,0x96 },
    { 0x4f,0xe3,0x42,0xe2,0xfe,0x1a,0x7f,0x9b,0x8e,0xe7,0xeb,0x4a,0x7c,0x0f,0x9e,0x16,0x2b,0xce,0x33,0x57,0x6b,0x31,0x5e,0xce,0xcb,0xb6,0x40,0x68,0x37,0xbf,0x51,0xf5 },
};
static const uint8_t C384[5][48] = {
    { 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
      0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xfe,0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff },
    { 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
      0xc7,0x63,0x4d,0x81,0xf4,0x37,0x2d,0xdf,0x58,0x1a,0x0d,0xb2,0x48,0xb0,0xa7,0x7a,0xec,0xec,0x19,0x6a,0xcc,0xc5,0x29,0x73 },
    { 0xb3,0x31,0x2f,0xa7,0xe2,0x3e,0xe7,0xe4,0x98,0x8e,0x05,0x6b,0xe3,0xf8,0x2d,0x19,0x18,0x1d,0x9c,0x6e,0xfe,0x81,0x41,0x12,
      0x03,0x14,0x08,0x8f,0x50,0x13,0x87,0x5a,0xc6,0x56,0x39,0x8d,0x8a,0x2e,0xd1,0x9d,0x2a,0x85,0xc8,0xed,0xd3,0xec,0x2a,0xef },
    { 0xaa,0x87,0xca,0x22,0xbe,0x8b,0x05,0x37,0x8e,0xb1,0xc7,0x1e,0xf3,0x20,0xad,0x74,0x6e,0x1d,0x3b,0x62,0x8b,0xa7,0x9b,0x98,
      0x59,0xf7,0x41,0xe0,0x82,0x54,0x2a,0x38,0x55,0x02,0xf2,0x5d,0xbf,0x55,0x29,0x6c,0x3a,0x54,0x5e,0x38,0x72,0x76,0x0a,0xb7 },
    { 0x36,0x17,0xde,0x4a,0x96,0x26,0x2c,0x6f,0x5d,0x9e,0x98,0xbf,0x92,0x92,0xdc,0x29,0xf8,0xf4,0x1d,0xbd,0x28,0x9a,0x14,0x7c,
      0xe9,0xda,0x31,0x13,0xb5,0xf0,0xb8,0xc0,0x0a,0x60,0xb1,0xce,0x1d,0x7e,0x81,0x9d,0x7a,0x43,0x1d,0x7c,0x90,0xea,0x0e,0x5f },
};
static const uint8_t C521[5][66] = {
    { 0x01,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
      0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
      0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff },
    { 0x01,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
      0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xfa,0x51,0x86,0x87,0x83,0xbf,0x2f,0x96,0x6b,0x7f,0xcc,0x01,0x48,0xf7,0x09,
      0xa5,0xd0,0x3b,0xb5,0xc9,0xb8,0x89,0x9c,0x47,0xae,0xbb,0x6f,0xb7,0x1e,0x91,0x38,0x64,0x09 },
    { 0x00,0x51,0x95,0x3e,0xb9,0x61,0x8e,0x1c,0x9a,0x1f,0x92,0x9a,0x21,0xa0,0xb6,0x85,0x40,0xee,0xa2,0xda,0x72,0x5b,0x99,0xb3,
      0x15,0xf3,0xb8,0xb4,0x89,0x91,0x8e,0xf1,0x09,0xe1,0x56,0x19,0x39,0x51,0xec,0x7e,0x93,0x7b,0x16,0x52,0xc0,0xbd,0x3b,0xb1,
      0xbf,0x07,0x35,0x73,0xdf,0x88,0x3d,0x2c,0x34,0xf1,0xef,0x45,0x1f,0xd4,0x6b,0x50,0x3f,0x00 },
    { 0x00,0xc6,0x85,0x8e,0x06,0xb7,0x04,0x04,0xe9,0xcd,0x9e,0x3e,0xcb,0x66,0x23,0x95,0xb4,0x42,0x9c,0x64,0x81,0x39,0x05,0x3f,
      0xb5,0x21,0xf8,0x28,0xaf,0x60,0x6b,0x4d,0x3d,0xba,0xa1,0x4b,0x5e,0x77,0xef,0xe7,0x59,0x28,0xfe,0x1d,0xc1,0x27,0xa2,0xff,
      0xa8,0xde,0x33,0x48,0xb3,0xc1,0x85,0x6a,0x42,0x9b,0xf9,0x7e,0x7e,0x31,0xc2,0xe5,0xbd,0x66 },
    { 0x01,0x18,0x39,0x29,0x6a,0x78,0x9a,0x3b,0xc0,0x04,0x5c,0x8a,0x5f,0xb4,0x2c,0x7d,0x1b,0xd9,0x98,0xf5,0x44,0x49,0x57,0x9b,
      0x44,0x68,0x17,0xaf,0xbd,0x17,0x27,0x3e,0x66,0x2c,0x97,0xee,0x72,0x99,0x5e,0xf4,0x26,0x40,0xc5,0x50,0xb9,0x01,0x3f,0xad,
      0x07,0x61,0x35,0x3c,0x70,0x86,0xa2,0x72,0xc2,0x40,0x88,0xbe,0x94,0x76,0x9f,0xd1,0x66,0x50 },
};

/* r = a^(m - 2) = a^-1, all in Montgomery's form; one: 1 in it */
static void inverse(mod_t* M, uint32_t* r, const uint32_t* a, const uint32_t* one) {
    fe e, x, two;
    int n = M->n;
    zero(two, n);
    two[0] = 2;
    sub(e, M->m, two, n);
    copy(x, a, n);
    copy(r, one, n);
    for (int i = 32 * n - 1; i >= 0; i--) {
        mul(M, r, r, r);
        if (e[i / 32] >> (i % 32) & 1) mul(M, r, r, x);
    }
}

static void twice(ec_t* E, pt* r, const pt* p) {
    mod_t* M = &E->P;
    int n = M->n;
    if (is_zero(p->Z, n)) { *r = *p; return; }
    uint32_t *delta = E->t1, *gamma = E->t2, *beta = E->t3, *alpha = E->t4, *t = E->t5, *u = E->t6, *x = E->t7;
    mul(M, delta, p->Z, p->Z);
    mul(M, gamma, p->Y, p->Y);
    mul(M, beta, p->X, gamma);
    mod_sub(M, t, p->X, delta);
    mod_add(M, u, p->X, delta);
    mul(M, t, t, u);
    mod_add(M, alpha, t, t);
    mod_add(M, alpha, alpha, t);                     /* 3 (X - delta)(X + delta) */
    mod_add(M, t, beta, beta);
    mod_add(M, t, t, t);                             /* 4 beta */
    mod_add(M, u, t, t);
    mul(M, x, alpha, alpha);
    mod_sub(M, x, x, u);                             /* X' = alpha^2 - 8 beta */
    mod_add(M, u, p->Y, p->Z);
    mul(M, u, u, u);
    mod_sub(M, u, u, gamma);
    mod_sub(M, r->Z, u, delta);
    mod_sub(M, t, t, x);
    mul(M, t, alpha, t);
    mul(M, gamma, gamma, gamma);
    for (int i = 0; i < 3; i++) mod_add(M, gamma, gamma, gamma);
    mod_sub(M, r->Y, t, gamma);
    copy(r->X, x, n);
}

static void plus(ec_t* E, pt* r, const pt* p, const pt* q) {
    mod_t* M = &E->P;
    int n = M->n;
    if (is_zero(p->Z, n)) { *r = *q; return; }
    if (is_zero(q->Z, n)) { *r = *p; return; }
    uint32_t *z1 = E->t1, *z2 = E->t2, *u1 = E->t3, *u2 = E->t4, *s1 = E->t5, *s2 = E->t6, *h = E->t7, *hh = E->t8, *v = E->t9;
    mul(M, z1, p->Z, p->Z);
    mul(M, z2, q->Z, q->Z);
    mul(M, u1, p->X, z2);
    mul(M, u2, q->X, z1);
    mul(M, s1, p->Y, q->Z); mul(M, s1, s1, z2);
    mul(M, s2, q->Y, p->Z); mul(M, s2, s2, z1);
    if (!cmp(u1, u2, n)) {
        if (!cmp(s1, s2, n)) { twice(E, r, p); return; }
        zero(r->X, n); zero(r->Y, n); zero(r->Z, n);
        return;
    }
    mod_sub(M, h, u2, u1);
    mod_sub(M, s2, s2, s1);                          /* r */
    mul(M, hh, h, h);
    mul(M, v, u1, hh);
    mul(M, u1, p->Z, q->Z);
    mul(M, u2, hh, h);                               /* H^3 */
    mul(M, r->Z, u1, h);
    mul(M, z1, s2, s2);
    mod_sub(M, z1, z1, u2);
    mod_sub(M, z1, z1, v);
    mod_sub(M, r->X, z1, v);                         /* r^2 - H^3 - 2 V */
    mod_sub(M, v, v, r->X);
    mul(M, v, s2, v);
    mul(M, s1, s1, u2);
    mod_sub(M, r->Y, v, s1);
}

/* one INTEGER of ECDSA's pair, above 0, in the shortest form */
static const uint8_t* ec_int(const uint8_t* p, const uint8_t* end, uint32_t* w, int n) {
    if (end - p < 3 || p[0] != 2 || p[1] == 0 || p[1] > 0x7F || p[1] > end - p - 2) return NULL;
    uint32_t l = p[1];
    p += 2;
    if (p[0] & 0x80 || (l > 1 && !p[0] && !(p[1] & 0x80)) || !from_be(w, n, p, l)) return NULL;
    return p + l;
}

static int ec_setup(ec_t* E, const pubkey_t* k) {
    int n = k->kind == PK_P256 ? 8 : k->kind == PK_P384 ? 12 : 17;
    uint32_t bl = (k->alen - 1) / 2;
    const uint8_t* c[5];
    for (int i = 0; i < 5; i++) c[i] = n == 8 ? C256[i] : n == 12 ? C384[i] : C521[i];
    from_be(E->P.m, n, c[0], bl);
    from_be(E->N.m, n, c[1], bl);
    mod_setup(&E->P, n);
    mod_setup(&E->N, n);
    fe t, x;
    zero(t, n);
    t[0] = 1;
    mul(&E->P, E->one, t, E->P.rr);
    from_be(t, n, c[2], bl); mul(&E->P, E->b, t, E->P.rr);
    from_be(t, n, c[3], bl); mul(&E->P, E->G.X, t, E->P.rr);
    from_be(t, n, c[4], bl); mul(&E->P, E->G.Y, t, E->P.rr);
    copy(E->G.Z, E->one, n);
    /* the key: a point of the curve (then not at infinity; the curve has no small subgroup) */
    from_be(t, n, k->a + 1, bl);
    if (cmp(t, E->P.m, n) >= 0) return 0;
    mul(&E->P, E->Q.X, t, E->P.rr);
    from_be(t, n, k->a + 1 + bl, bl);
    if (cmp(t, E->P.m, n) >= 0) return 0;
    mul(&E->P, E->Q.Y, t, E->P.rr);
    copy(E->Q.Z, E->one, n);
    mul(&E->P, x, E->Q.X, E->Q.X);
    mul(&E->P, x, x, E->Q.X);
    for (int i = 0; i < 3; i++) mod_sub(&E->P, x, x, E->Q.X);
    mod_add(&E->P, x, x, E->b);
    mul(&E->P, t, E->Q.Y, E->Q.Y);
    return !cmp(t, x, n);
}

static int ec_check(ec_t* E, const pubkey_t* k, int hash, const uint8_t* digest, const uint8_t* sig, uint32_t len) {
    if (!ec_setup(E, k)) return 0;
    mod_t* N = &E->N;
    int n = N->n;
    fe r, s, e, w, u1, u2, t;
    const uint8_t *p = sig, *end = sig + len;
    /* SEQUENCE { r, s }: 139 bytes at most */
    uint32_t head = len > 8 && p[1] == 0x81 ? 3 : 2;
    if (len < 8 || p[0] != 0x30 || p[head - 1] != len - head || (head == 3) != (p[head - 1] >= 0x80)) return 0;
    if (!(p = ec_int(p + head, end, r, n)) || !(p = ec_int(p, end, s, n)) || p != end) return 0;
    if (is_zero(r, n) || is_zero(s, n) || cmp(r, N->m, n) >= 0 || cmp(s, N->m, n) >= 0) return 0;
    uint32_t hl = pk_hash_len(hash);
    if (hl > (uint32_t)n * 4) hl = (uint32_t)n * 4;  /* (the leftmost bits) */
    from_be(e, n, digest, hl);
    if (cmp(e, N->m, n) >= 0) sub(e, e, N->m, n);
    /* w = s^-1, u1 = e w, u2 = r w */
    fe one;
    zero(t, n);
    t[0] = 1;
    mul(N, one, t, N->rr);
    mul(N, s, s, N->rr);
    inverse(N, w, s, one);
    mul(N, u1, e, w);                                /* (w is in Montgomery's form: the products are not) */
    mul(N, u2, r, w);
    /* R = u1 G + u2 Q, both at once */
    plus(E, &E->GQ, &E->G, &E->Q);
    memset(&E->R, 0, sizeof(E->R));
    for (int i = 32 * n - 1; i >= 0; i--) {
        twice(E, &E->R, &E->R);
        int a = (int)(u1[i / 32] >> (i % 32) & 1), b = (int)(u2[i / 32] >> (i % 32) & 1);
        if (a | b) plus(E, &E->R, &E->R, a && b ? &E->GQ : a ? &E->G : &E->Q);
    }
    if (is_zero(E->R.Z, n)) return 0;
    /* its x, modulo the order, is r */
    inverse(&E->P, w, E->R.Z, E->one);
    mul(&E->P, w, w, w);
    mul(&E->P, w, E->R.X, w);
    mul(&E->P, w, w, t);                             /* (t is still 1: out of Montgomery's form) */
    if (cmp(w, N->m, n) >= 0) sub(w, w, N->m, n);
    return !cmp(w, r, n);
}

/* ── both ───────────────────────────────────────────────────────── */

int pk_usable(const pubkey_t* k) {
    if (k->kind == PK_P256) return k->alen == 65 && k->a[0] == 4;
    if (k->kind == PK_P384) return k->alen == 97 && k->a[0] == 4;
    if (k->kind == PK_P521) return k->alen == 133 && k->a[0] == 4;
    if (k->kind != PK_RSA || k->alen > MAXW * 4) return 0;
    uint32_t b = rsa_bits(k);
    return b >= 2048 && b > (k->alen - 1) * 8 && (k->a[k->alen - 1] & 1) && k->elen >= 1 && k->elen <= 4 && k->e[0] &&
           (k->e[k->elen - 1] & 1) && !(k->elen == 1 && k->e[0] == 1);
}

int pk_verify(const pubkey_t* k, int hash, int pss, const uint8_t* digest, const uint8_t* sig, uint32_t len) {
    if (!pk_usable(k) || !pk_hash_len(hash)) return 0;
    void* w = kmalloc(k->kind == PK_RSA ? sizeof(rsa_t) : sizeof(ec_t));
    if (!w) return 0;
    int ok = k->kind == PK_RSA ? rsa_check(w, k, hash, pss, digest, sig, len) : ec_check(w, k, hash, digest, sig, len);
    kfree(w);
    return ok;
}
