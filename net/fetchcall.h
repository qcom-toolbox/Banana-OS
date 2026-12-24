/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FETCHCALL_H
#define FETCHCALL_H
#include "fetchdev.h"
#include "kstring.h"

/*
 * What both callers of apps/fetchd do with fetchdev.h's frames: the kernel's
 * http_fetch() (net/fetchdev.c) and the web engine's program's, which has a
 * request of its own as a file (/dev/fetch/new: apps/webhost/fetch.c).
 */

static inline uint32_t fetchcall_len0(const char* s) { return s ? (uint32_t)strlen(s) + 1 : 0; }

/* the bytes of url's FETCH_GET: how many, *q filled in */
static uint32_t fetchcall_size(const char* url, const http_request_t* rq, fetch_req_t* q) {
    memset(q, 0, sizeof(*q));
    q->follow = rq->follow_redirects;
    q->max_redirects = rq->max_redirects;
    q->family = rq->address_family;
    q->ciphers = rq->tls_ciphers;
    q->restricted = rq->restricted;
    q->timeout_ms = rq->timeout_ms;
    q->has = (rq->headers_for ? FETCH_HAS_HEADERS : 0) | (rq->allow_url ? FETCH_HAS_URL : 0) | (rq->allow_address ? FETCH_HAS_ADDRESS : 0) |
             (rq->on_info ? FETCH_HAS_INFO : 0) | (rq->on_request ? FETCH_HAS_SENT : 0) | (rq->body ? FETCH_HAS_BODY : 0);
    q->body_len = rq->body ? rq->body_len : 0;
    q->method = fetchcall_len0(rq->method);
    q->url = fetchcall_len0(url);
    q->agent = fetchcall_len0(rq->user_agent);
    q->type = fetchcall_len0(rq->content_type);
    q->headers = fetchcall_len0(rq->extra_headers);
    return (uint32_t)sizeof(*q) + q->method + q->url + q->agent + q->type + q->headers + q->body_len;
}

/* ... written to w */
static void fetchcall_put(uint8_t* w, const char* url, const http_request_t* rq, const fetch_req_t* q) {
#define PUT(p, n) do { if (n) memcpy(w, (p), (n)); w += (n); } while (0)
    PUT(q, sizeof(*q));
    PUT(rq->method, q->method);
    PUT(url, q->url);
    PUT(rq->user_agent, q->agent);
    PUT(rq->content_type, q->type);
    PUT(rq->extra_headers, q->headers);
    PUT(rq->body, q->body_len);
#undef PUT
}

static void fetchcall_ends(http_response_t* r) {
#define END(x) r->x[sizeof(r->x) - 1] = 0
    END(reason); END(content_type); END(location); END(final_url); END(tls_cipher);
#undef END
}

/* a frame that came (not data): its bytes and a 0. 1: it was the last one.
 * answer(at, yes, text): the caller's word on a FETCH_ASK */
static int fetchcall_came(const http_request_t* rq, http_response_t* resp, uint32_t kind, const uint8_t* b, uint32_t n, int* rc, char* err, uint32_t errlen,
                          void (*answer)(void*, int, const char*), void* at) {
    switch (kind) {
    case FETCH_HEAD:
        if (n < sizeof(*resp)) break;
        memcpy(resp, b, sizeof(*resp));
        fetchcall_ends(resp);
        if (rq->on_headers) rq->on_headers(rq->ctx, resp, (const char*)b + sizeof(*resp));
        break;
    case FETCH_INFO: if (rq->on_info) rq->on_info(rq->ctx, (const char*)b); break;
    case FETCH_SENT: if (rq->on_request) rq->on_request(rq->ctx, (const char*)b); break;
    case FETCH_ASK: {
        const char* h = NULL;
        int yes = 0;
        if (n && b[0] == FETCH_ASK_HEADERS && rq->headers_for) { h = rq->headers_for(rq->ctx, (const char*)b + 1); yes = h != NULL; }
        else if (n && b[0] == FETCH_ASK_URL && rq->allow_url) yes = rq->allow_url(rq->ctx, (const char*)b + 1) != 0;
        else if (n == 1 + sizeof(fetch_addr_t) && b[0] == FETCH_ASK_ADDRESS && rq->allow_address) {
            fetch_addr_t a;
            memcpy(&a, b + 1, sizeof(a));
            a.host[sizeof(a.host) - 1] = 0;
            yes = rq->allow_address(rq->ctx, a.host, (uint16_t)a.port, a.family, a.addr) != 0;
        }
        answer(at, yes, h);
        break;
    }
    case FETCH_DONE: {
        const fetch_done_t* d = (const fetch_done_t*)b;
        if (n < sizeof(*d)) { *rc = NET_ERR_PROTO; return 1; }
        *rc = d->rc;
        memcpy(resp, &d->resp, sizeof(*resp));
        fetchcall_ends(resp);
        kstrlcpy(err, d->err, errlen < sizeof(d->err) ? errlen : sizeof(d->err));
        return 1;
    }
    default: break;
    }
    return 0;
}

#endif
