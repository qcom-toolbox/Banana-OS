/* SPDX-License-Identifier: GPL-3.0-or-later */
/* webhost: http_fetch() (net/http.h) for web/browser.c, over /dev/fetch/new:
 * apps/fetchd does the request, in a process without rights. What it asks
 * while it does - this address too? these cookies? - is answered here. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "host.h"
#include "fetchcall.h"
#include "timer.h"

static void answer(void* at, int yes, const char* text) {
    size_t n = text ? strlen(text) : 0;
    uint8_t* m = malloc(sizeof(fetch_frame_t) + 1 + n);
    if (!m) return;                                      /* (it gives up by itself) */
    fetch_frame_t f = { FETCH_ANSWER, 0, (uint32_t)n + 1 };
    memcpy(m, &f, sizeof(f));
    m[sizeof(f)] = (uint8_t)yes;
    if (n) memcpy(m + sizeof(f) + 1, text, n);
    while (write(*(int*)at, m, sizeof(f) + 1 + n) < 0 && errno == EINTR) { }
    free(m);
}

int http_fetch(const char* url, const http_request_t* rq, http_response_t* resp, char* err, uint32_t errlen) {
    fetch_req_t q;
    fetch_frame_t f = { FETCH_GET, 0, fetchcall_size(url, rq, &q) };
    size_t all = sizeof(f) + f.len, room = sizeof(f) + FETCH_PIECE + 1;
    uint8_t* b = malloc(all > room ? all : room);
    int fd = -1, rc = NET_ERR_NOTREADY, over = 0;
    ssize_t n = -1;
    memset(resp, 0, sizeof(*resp));
    err[0] = 0;
    if (!b) { snprintf(err, errlen, "out of memory"); return NET_ERR_NOMEM; }
    memcpy(b, &f, sizeof(f));
    fetchcall_put(b + sizeof(f), url, rq, &q);
    host_unlock();
    for (int i = 0; i < 400 && (fd = open("/dev/fetch/new", O_RDWR | O_CLOEXEC)) < 0 && (errno == EAGAIN || errno == EINTR); i++) usleep(50000);
    if (fd >= 0) while ((n = write(fd, b, all)) < 0 && errno == EINTR) { }
    int e = errno;
    host_lock();
    if (n < 0) {
        snprintf(err, errlen, "%s", e == ENOBUFS || e == EAGAIN ? "too many requests at once" : e == ENOMEM ? "out of memory" :
                 "the program for web requests does not run (service fetchd)");
        if (fd >= 0) close(fd);
        free(b);
        return e == ENOMEM ? NET_ERR_NOMEM : NET_ERR_NOTREADY;
    }
    /* (the program has its own limits: this one is for one that does nothing any more) */
    int quiet = 60000 + 10 * (int)(rq->timeout_ms ? rq->timeout_ms : 20000);
    while (!over) {
        struct pollfd p = { fd, POLLIN, 0 };
        host_unlock();
        int r;
        while ((r = poll(&p, 1, quiet)) < 0 && errno == EINTR) { }
        while ((n = r > 0 ? read(fd, b, room - 1) : -1) < 0 && r > 0 && errno == EINTR) { }
        host_lock();
        if (r <= 0 || (n < 0 && errno == ETIMEDOUT)) { snprintf(err, errlen, "the program for web requests does not answer (service fetchd)"); rc = NET_ERR_NOTREADY; break; }
        if (n < (ssize_t)sizeof(f)) { snprintf(err, errlen, "the program for web requests stopped"); rc = NET_ERR_PROTO; break; }
        memcpy(&f, b, sizeof(f));
        uint8_t* d = b + sizeof(f);
        d[f.len] = 0;
        if (f.kind == FETCH_DATA) {
            resp->body_bytes += f.len;
            if (rq->on_body && rq->on_body(rq->ctx, d, f.len) < 0) { snprintf(err, errlen, "transfer aborted"); rc = NET_ERR_INTR; break; }
            if (rq->on_progress) rq->on_progress(rq->ctx, resp->body_bytes, resp->content_length);
        } else over = fetchcall_came(rq, resp, f.kind, d, f.len, &rc, err, errlen, answer, &fd);
    }
    close(fd);
    free(b);
    return rc;
}
