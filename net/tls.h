/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TLS_H
#define TLS_H

#include "tcp.h"

/*
 * TLS 1.3 client (RFC 8446) over a connected TCP stream, for HTTPS.
 *
 * Key exchange: X25519, or NIST P-256 when the server asks for it with a
 * HelloRetryRequest (Mojang's servers, some CDNs). Ciphers: TLS_AES_128_GCM_SHA256 and
 * TLS_CHACHA20_POLY1305_SHA256. The handshake transcript, Finished MACs
 * and all record protection are fully verified, and so is who the server is:
 * its certificates have to lead to an authority the system trusts and to carry
 * its name (x509.h), and it has to have the key they are about
 * (CertificateVerify).
 */

typedef struct tls_conn tls_conn_t;

/* ciphers to offer (curl --tls13-ciphers) */
#define TLS_CIPHERS_ALL    0
#define TLS_CIPHERS_AES    1   /* TLS_AES_128_GCM_SHA256 only */
#define TLS_CIPHERS_CHACHA 2   /* TLS_CHACHA20_POLY1305_SHA256 only */

/* Performs the handshake. On failure returns NULL, sets *err (NET_ERR_*)
 * and writes a human readable reason into errmsg. `tcp` stays owned by
 * the caller either way. insecure: whoever answers is fine (curl -k). */
tls_conn_t* tls_connect(tcp_conn_t* tcp, const char* server_name, int ciphers, int insecure, uint32_t timeout_ms,
                        int* err, char* errmsg, uint32_t errmsg_len);

/* >0 bytes, 0 = orderly end of stream (close_notify or TCP FIN), <0 NET_ERR_* */
int  tls_read(tls_conn_t* t, void* buf, uint32_t max, uint32_t timeout_ms);
/* returns len or NET_ERR_* */
int  tls_write(tls_conn_t* t, const void* data, uint32_t len, uint32_t timeout_ms);
/* sends close_notify and frees the TLS state (not the TCP connection) */
void tls_close(tls_conn_t* t);

const char* tls_cipher_name(const tls_conn_t* t);

/* the authorities the computer's owner added to Mozilla's (PEM text, a
 * certificate after the other) */
#ifndef TLS_OWN_ROOTS
#define TLS_OWN_ROOTS "/etc/trusted-certificates.pem"
#endif
/* reads them, once. A program with threads calls it before it starts them */
void tls_own_roots(void);

#endif
