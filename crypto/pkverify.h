/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PKVERIFY_H
#define PKVERIFY_H

#include "types.h"

/*
 * Checking a signature made with somebody's private key, as in certificates
 * (net/x509.c) and in TLS: RSA of 2048 to 4096 bits (PKCS #1 v1.5 and PSS) and
 * ECDSA on NIST P-256, P-384 and P-521, over SHA-256, SHA-384 or SHA-512.
 * Everything here is public: nothing is constant time. Re-entrant; the work
 * space comes from the heap.
 */

enum { PK_NONE, PK_RSA, PK_P256, PK_P384, PK_P521 };
enum { PK_SHA256 = 1, PK_SHA384, PK_SHA512 };

/* a public key, in somebody else's memory. RSA: the modulus and the exponent,
 * big endian without leading zeros; the curves: the point 04 X Y */
typedef struct {
    int            kind;
    const uint8_t *a, *e;
    uint32_t       alen, elen;
} pubkey_t;

/* may this key check anything at all: its size, its exponent */
int pk_usable(const pubkey_t* k);

/* 1: sig is k's over a message with this digest (pss: RSA-PSS with MGF1 and a
 * salt as long as the digest, else PKCS #1 v1.5; ECDSA's is the DER pair).
 * 0: it is not, or there is no memory */
int pk_verify(const pubkey_t* k, int hash, int pss, const uint8_t* digest, const uint8_t* sig, uint32_t len);

uint32_t pk_hash_len(int hash);
void     pk_hash(int hash, const void* data, uint32_t len, uint8_t out[64]);

#endif
