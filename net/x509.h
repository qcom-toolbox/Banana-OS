/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef X509_H
#define X509_H

#include "types.h"
#include "pkverify.h"

/*
 * Is this server who it says it is? The certificates it sent (X.509 v3,
 * RFC 5280) have to lead to an authority the system trusts - Mozilla's list
 * (net/roots.c, made by tools/mkroots.py), and what the computer's owner added
 * to it -, be of today, be meant for a server, and carry the host's name
 * (RFC 6125: in subjectAltName, never the common name).
 *
 * What is not looked at: whether a certificate was withdrawn since (CRL, OCSP).
 */

#define X509_MAX_CHAIN 10                 /* certificates a server may send */

typedef struct { const uint8_t* p; const uint8_t* end; } der_t;

/* a certificate, in the bytes it was read from */
typedef struct {
    der_t    whole, tbs;                  /* all of it; what is signed */
    der_t    issuer, subject;             /* names, with their headers */
    int64_t  from, until;                 /* seconds since 1970, UTC */
    pubkey_t key;                         /* kind PK_NONE: one nobody here can use */
    int      sig_kind, sig_hash, sig_pss; /* 0: not one of ours */
    der_t    sig;
    der_t    names;                       /* subjectAltName's */
    der_t    only, never;                 /* nameConstraints: permitted, excluded */
    int      ca, path_len;                /* basicConstraints; -1: no limit */
    int      usage;                       /* keyUsage's bits (the first is 1), -1: not said */
    int      server;                      /* extKeyUsage: 0 not for a server, else 1 */
    int      unknown;                     /* a critical extension nobody here knows */
} x509_t;

/* 1: c is filled; 0: not a certificate, or a malformed one */
int x509_parse(x509_t* c, const uint8_t* der, uint32_t len);

/* an authority: its name's SHA-256 (the first 8 bytes), its key */
typedef struct {
    uint8_t  name[8];
    uint8_t  kind;                        /* PK_*: the modulus or the point, at `at` */
    uint16_t len;
    uint32_t at;
    uint32_t e;                           /* RSA's exponent */
    uint32_t until;                       /* seconds since 1970 */
} root_t;
extern const root_t   g_roots[];
extern const uint32_t g_nroots;
extern const uint8_t  g_root_keys[];
extern const uint32_t g_roots_date;       /* the list's own date */

/* the owner's own authorities: certificates in PEM text, one after the other
 * (checked after Mozilla's; one that is not an authority is only good for
 * itself). NULL: none. The text is not kept. Returns how many were taken */
int x509_trust(const char* pem, uint32_t len);

/* n certificates (certs[0] the server's own), host as in the URL, now in
 * seconds since 1970 UTC. 1: fine, *key (if given) is the server's public key,
 * inside certs[0]. 0: not, and why says it in words */
int x509_check(const der_t* certs, int n, const char* host, int64_t now, pubkey_t* key, char* why, uint32_t why_len);

/* (for the tests) does a certificate's name cover the host? */
int x509_name_covers(const uint8_t* name, uint32_t len, const char* host);

#endif
