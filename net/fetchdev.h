/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FETCHDEV_H
#define FETCHDEV_H
#include "http.h"

/*
 * Web requests on the 64-bit system: http_fetch() (http.h) asks a program,
 * apps/fetchd, a service of init's. HTTP and TLS are read there, by a
 * process without rights; the kernel passes bytes. Its callers, the app
 * API's http_* calls, see no difference.
 *
 * /dev/fetch (root, one opener) is the service's: a read gives "K\n", a
 * client that has no process yet. It opens /dev/fetch/K, starts one that has
 * it as its descriptor 0, and forgets it. A client is an app (its process'
 * number), or the kernel's own (FETCH_KERNEL; FETCH_NAMES: everyone's DNS
 * queries), so that an app's requests share connections with no other's.
 * What pages ask for by themselves (http_request_t's restricted) is a client
 * of its own for each app: FETCH_RESTRICTED and its number.
 *
 * /dev/fetch/K, both ways: frames, a fetch_frame_t and its len bytes. A
 * read gives bytes of the next ones, 0 when the client is gone; a write is
 * one whole frame, and waits while its request's caller is behind
 * (-ECANCELED: nobody waits for that request any more).
 *
 * /dev/fetch/new, for the web engine's program (apps/webhost), which decides
 * where a page's request may go while it is under way: the caller's side of
 * one request. Its FETCH_GET is written, whole; each read gives one frame,
 * whole, 0 after the last; its FETCH_ANSWERs are written; closed: given up.
 */
#define FETCH_KERNEL      0u
#define FETCH_RESTRICTED  0x80000000u
#define FETCH_NAMES       0xFFFFFFFEu
#define FETCH_PIECE       65536u         /* a frame's bytes, at most (to the kernel) */

typedef struct { uint32_t kind, id, len; } fetch_frame_t;

/* to the program */
#define FETCH_GET     'G'                /* a fetch_req_t, its strings (each with its 0), the body */
#define FETCH_NAME    'N'                /* a dns_ask_t (net.h): FETCH_NAMED is all its answer */
#define FETCH_ANSWER  'A'                /* to its FETCH_ASK: a byte (1: yes, or there is a text), the text */
#define FETCH_CANCEL  'C'
/* from it */
#define FETCH_HEAD    'H'                /* an http_response_t, the headers as they came */
#define FETCH_DATA    'D'
#define FETCH_INFO    'I'                /* (http_request_t's on_info) */
#define FETCH_SENT    'T'                /* (on_request) */
#define FETCH_ASK     'Q'                /* a byte (FETCH_ASK_*) and what it is about: waits for the answer */
#define FETCH_DONE    'K'                /* a fetch_done_t: over */
#define FETCH_NAMED   'V'                /* a dns_told_t: over */

#define FETCH_ASK_HEADERS 'h'            /* the header lines for this URL */
#define FETCH_ASK_URL     'u'            /* may it go to this URL */
#define FETCH_ASK_ADDRESS 'a'            /* ... to this fetch_addr_t */

/* (what the caller has callbacks for) */
#define FETCH_HAS_HEADERS 1
#define FETCH_HAS_URL     2
#define FETCH_HAS_ADDRESS 4
#define FETCH_HAS_INFO    8
#define FETCH_HAS_SENT    16
#define FETCH_HAS_BODY    32

typedef struct {
    int32_t  follow, max_redirects, family, ciphers, restricted, has;
    uint32_t timeout_ms, body_len;
    uint32_t method, url, agent, type, headers;     /* each string's length with its 0; 0: none */
} fetch_req_t;

typedef struct {
    int32_t  family;
    uint32_t port;
    uint8_t  addr[16];                   /* an ip4_t, or an ip6_t */
    char     host[256];
} fetch_addr_t;

typedef struct {
    int32_t  rc;                         /* NET_OK or NET_ERR_* */
    char     err[200];
    http_response_t resp;
} fetch_done_t;

/* the devices (kernel/app.c). which: 0 the service's, else a client's: its
 * place + 1 (fetchdev_open gives it: > 0, or -errno) */
int  fetchdev_open(const char* client);              /* NULL: the service's: 0, or -errno */
int  fetchdev_call(uint32_t client);                 /* /dev/fetch/new: its number, or -errno */
void fetchdev_close(int which);
int  fetchdev_news(int which);                       /* 1: a read has something (or the end) */
long fetchdev_read(int which, void* out, uint32_t cap);        /* bytes; 0: the end; -11: nothing yet */
long fetchdev_write(int which, const void* p, uint32_t len);   /* len; -11: no room yet; -errno */
void fetchdev_client_gone(uint32_t client);          /* the app ended: its requests, and its process */

#endif
