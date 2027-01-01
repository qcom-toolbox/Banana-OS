/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ipp.h"
#include "mdns.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __BANANA_OS__
#include <banana.h>
#endif

/* ── making a message ── */

static void put(msg_t* m, const void* d, size_t n) {
    if (m->bad) return;
    if (m->n + n > m->cap) {
        size_t cap = (m->n + n) * 2 + 256;
        uint8_t* more = (uint8_t*)realloc(m->d, cap);
        if (!more) { m->bad = 1; return; }
        m->d = more;
        m->cap = cap;
    }
    memcpy(m->d + m->n, d, n);
    m->n += n;
}
static void put8(msg_t* m, int v) { uint8_t b = (uint8_t)v; put(m, &b, 1); }
static void put16(msg_t* m, size_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; put(m, b, 2); }
static void put32(msg_t* m, uint32_t v) { put16(m, v >> 16); put16(m, v & 0xFFFF); }
static void head(msg_t* m, int tag, const char* name, size_t n) {
    put8(m, tag);
    put16(m, strlen(name));
    put(m, name, strlen(name));
    put16(m, n);
}

void ipp_group(msg_t* m, int group) { put8(m, group); }
void ipp_text(msg_t* m, int tag, const char* name, const char* value) {
    size_t n = strlen(value);
    if (n > 1023) n = 1023;
    head(m, tag, name, n);
    put(m, value, n);
}
void ipp_int(msg_t* m, int tag, const char* name, int32_t value) {
    head(m, tag, name, tag == T_BOOLEAN ? 1 : 4);
    if (tag == T_BOOLEAN) put8(m, value != 0); else put32(m, (uint32_t)value);
}
void ipp_range(msg_t* m, const char* name, int32_t from, int32_t to) {
    head(m, T_RANGE, name, 8);
    put32(m, (uint32_t)from);
    put32(m, (uint32_t)to);
}

void ipp_begin(msg_t* m, int op, const char* uri, int job) {
    static uint32_t id;                                   /* (several are asked at the same time: the printing window) */
    struct passwd me, *pw = NULL;
    char room[1024];
    if (getpwuid_r(getuid(), &me, room, sizeof(room), &pw) != 0) pw = NULL;
    m->n = 0;
    m->bad = 0;
    put16(m, 0x0200);
    put16(m, (size_t)op);
    put32(m, __atomic_add_fetch(&id, 1, __ATOMIC_RELAXED));
    ipp_group(m, G_OPERATION);
    ipp_text(m, T_CHARSET, "attributes-charset", "utf-8");
    ipp_text(m, T_LANGUAGE, "attributes-natural-language", "en");
    ipp_text(m, T_URI, "printer-uri", uri);
    if (job) ipp_int(m, T_INTEGER, "job-id", job);
    ipp_text(m, T_NAME, "requesting-user-name", pw ? pw->pw_name : "anonymous");
}

/* ── an address ── */

int uri_parse(const char* s, uri_t* u) {
    memset(u, 0, sizeof(*u));
    u->port = 631;
    if (!strncasecmp(s, "ipp://", 6)) s += 6;
    else if (!strncasecmp(s, "ipps://", 7)) { s += 7; u->tls = 1; }
    else if (!strncasecmp(s, "http://", 7)) { s += 7; u->port = 80; }
    else if (!strncasecmp(s, "https://", 8)) { s += 8; u->tls = 1; u->port = 443; }
    else return 0;
    size_t n;
    if (*s == '[') {                                     /* [an IPv6 address] */
        n = strcspn(++s, "]");
        if (s[n] != ']' || n >= sizeof(u->host)) return 0;
        memcpy(u->host, s, n);
        s += n + 1;
    } else {
        n = strcspn(s, ":/?#");
        if (n >= sizeof(u->host)) return 0;
        memcpy(u->host, s, n);
        s += n;
    }
    if (!u->host[0]) return 0;
    for (const char* c = u->host; *c; c++) if (!isalnum((unsigned char)*c) && !strchr("-._:%", *c)) return 0;
    if (*s == ':') {
        char* end;
        long p = strtol(s + 1, &end, 10);
        if (end == s + 1 || p < 1 || p > 65535) return 0;
        u->port = (int)p;
        s = end;
    }
    if (*s && *s != '/') return 0;
    if (strlen(s) >= sizeof(u->path)) return 0;
    for (const unsigned char* c = (const unsigned char*)s; *c; c++) if (*c <= ' ' || *c >= 127) return 0;       /* (nothing that could begin a header) */
    strcpy(u->path, *s ? s : "/");
    return 1;
}

/* ── HTTP ── */

static int ready(int s, short what, int ms) {
    struct pollfd p = { s, what, 0 };
    int r;
    while ((r = poll(&p, 1, ms)) < 0 && errno == EINTR) {}
    return r > 0;
}

static int connect_to(const uri_t* u, char* err, size_t cap) {
    struct addrinfo hint, *all = NULL;
    struct sockaddr_storage local;
    struct addrinfo one;
    char port[8];
    memset(&hint, 0, sizeof(hint));
    hint.ai_socktype = SOCK_STREAM;
    snprintf(port, sizeof(port), "%d", u->port);
    size_t n = strlen(u->host);
    if (n > 6 && !strcasecmp(u->host + n - 6, ".local")) {                       /* (names the printers themselves answer to) */
        memset(&one, 0, sizeof(one));
        one.ai_addrlen = mdns_address(u->host, u->port, &local);
        one.ai_addr = (struct sockaddr*)&local;
        one.ai_family = local.ss_family;
        one.ai_socktype = SOCK_STREAM;
        if (!one.ai_addrlen) { snprintf(err, cap, _("%s does not answer (is it on?)"), u->host); return -1; }
    } else if (getaddrinfo(u->host, port, &hint, &all) != 0 || !all) { snprintf(err, cap, _("%s is not known"), u->host); return -1; }
    int s = -1, e = ETIMEDOUT;
    for (struct addrinfo* a = all ? all : &one; a && s < 0; a = a->ai_next) {
        socklen_t en = sizeof(e);
        if ((s = socket(a->ai_family, SOCK_STREAM, 0)) < 0) { e = errno; continue; }
        fcntl(s, F_SETFL, O_NONBLOCK);
        e = ETIMEDOUT;
        if (connect(s, a->ai_addr, a->ai_addrlen) == 0) break;
        if (errno != EINPROGRESS) e = errno;
        else if (ready(s, POLLOUT, 8000) && getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &en) == 0 && !e) break;
        close(s);
        s = -1;
    }
    if (all) freeaddrinfo(all);
    if (s < 0) snprintf(err, cap, "%s", e == ETIMEDOUT ? _("no answer (is it on?)") : e == ECONNREFUSED ? _("nothing prints there (the connection was refused)") : e == EHOSTUNREACH || e == ENETUNREACH ? _("this network does not lead to it") : strerror(e));
    return s;
}

/* (a printer takes a picture as fast as it prints: minutes are not too long) */
static int send_all(int s, const void* d, size_t n) {
    const char* p = (const char*)d;
    while (n) {
        ssize_t k = send(s, p, n, MSG_NOSIGNAL);
        if (k > 0) { p += k; n -= (size_t)k; continue; }
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && ready(s, POLLOUT, 600000)) continue;
        return -1;
    }
    return 0;
}

/* what a server sent, a piece at a time */
typedef struct { int s; size_t at, n; char b[4096]; } in_t;
static int get(in_t* in) {
    if (in->at == in->n) {
        ssize_t k;
        do k = ready(in->s, POLLIN, 120000) ? recv(in->s, in->b, sizeof(in->b), 0) : 0;
        while (k < 0 && (errno == EINTR || errno == EAGAIN));
        if (k <= 0) return -1;
        in->at = 0;
        in->n = (size_t)k;
    }
    return (unsigned char)in->b[in->at++];
}
static int get_line(in_t* in, char* out, size_t cap) {
    size_t n = 0;
    int c;
    while ((c = get(in)) >= 0 && c != '\n') if (c != '\r' && n + 1 < cap) out[n++] = (char)c;
    out[n] = 0;
    return c < 0 && !n ? -1 : (int)n;
}

#define ANSWER_MAX (4u << 20)
static int take(in_t* in, msg_t* body, long long n) {    /* n < 0: to the end */
    for (; n; n -= n > 0) {
        int c = get(in);
        if (c < 0) return n < 0 ? 0 : -1;
        if (body->n >= ANSWER_MAX) return -1;
        put8(body, c);
    }
    return body->bad ? -1 : 0;
}

/* POST; the answer's body goes to body: its HTTP status, or -1 and why */
static int post(const uri_t* u, const msg_t* m, int doc, long long size, msg_t* body, char* err, size_t cap) {
    char b[16384];
    int s = connect_to(u, err, cap), status = 0;
    if (s < 0) return -1;
    int v6 = strchr(u->host, ':') != NULL;
    int n = snprintf(b, sizeof(b), "POST %s HTTP/1.1\r\nHost: %s%s%s:%d\r\nUser-Agent: BananaOS IPP/2.0\r\nContent-Type: application/ipp\r\n"
                     "Content-Length: %lld\r\nConnection: close\r\n\r\n", u->path, v6 ? "[" : "", u->host, v6 ? "]" : "", u->port, (long long)m->n + (doc >= 0 ? size : 0));
    int bad = send_all(s, b, (size_t)n) || send_all(s, m->d, m->n);
    for (long long left = doc >= 0 ? size : 0; !bad && left > 0; ) {
        ssize_t k = read(doc, b, left < (long long)sizeof(b) ? (size_t)left : sizeof(b));
        if (k <= 0) { snprintf(err, cap, _("the document could not be read")); close(s); return -1; }
        /* (an answer before it has all: it does not want this one) */
        if (ready(s, POLLIN, 0)) break;
        bad = send_all(s, b, (size_t)k);
        left -= k;
    }
    in_t* in = (in_t*)calloc(1, sizeof(in_t));
    if (!in) { close(s); snprintf(err, cap, _("no memory")); return -1; }
    in->s = s;
    long long length = -1;
    int chunked = 0, k;
    do {                                                 /* (after "100 Continue" comes the one meant) */
        length = -1;
        chunked = 0;
        if (get_line(in, b, sizeof(b)) < 0 || sscanf(b, "HTTP/%*d.%*d %d", &status) != 1) { status = -1; break; }
        while ((k = get_line(in, b, sizeof(b))) > 0) {
            if (!strncasecmp(b, "Content-Length:", 15)) length = atoll(b + 15);
            if (!strncasecmp(b, "Transfer-Encoding:", 18) && strstr(b + 18, "chunked")) chunked = 1;
        }
    } while (status >= 100 && status < 200);
    if (status < 0) snprintf(err, cap, "%s", bad ? _("it hung up") : _("it does not answer as a printer does"));
    else if (chunked) {
        while (get_line(in, b, sizeof(b)) >= 0) {
            long size2 = strtol(b, NULL, 16);
            if (size2 <= 0) break;
            if (take(in, body, size2) || get_line(in, b, sizeof(b)) < 0) { status = -1; break; }
        }
    } else if (take(in, body, length)) status = -1;
    if (status < 0 && !err[0]) snprintf(err, cap, _("its answer was cut short"));
    free(in);
    close(s);
    return status;
}

/* ipps:// - the system's own HTTPS, which checks who answers */
static int post_tls(const uri_t* u, const msg_t* m, int doc, long long size, msg_t* body, char* err, size_t cap) {
#ifdef __BANANA_OS__
    char url[420];
    banana_http_req_t q;
    banana_http_resp_t r;
    size_t n = m->n + (doc >= 0 ? (size_t)size : 0);
    uint8_t* d = (uint8_t*)malloc(n ? n : 1);
    if (!d) { snprintf(err, cap, _("no memory")); return -1; }
    memcpy(d, m->d, m->n);
    for (size_t at = m->n; at < n; ) {
        ssize_t k = read(doc, d + at, n - at);
        if (k <= 0) { free(d); snprintf(err, cap, _("the document could not be read")); return -1; }
        at += (size_t)k;
    }
    snprintf(url, sizeof(url), strchr(u->host, ':') ? "https://[%s]:%d%s" : "https://%s:%d%s", u->host, u->port, u->path);
    memset(&q, 0, sizeof(q));
    memset(&r, 0, sizeof(r));
    q.method = "POST";
    q.url = url;
    q.body = (const char*)d;
    q.body_len = n;
    q.content_type = "application/ipp";
    q.timeout_ms = 120000;
    int rc = banana_http_fetch(&q, &r);
    free(d);
    if (rc != 0) { snprintf(err, cap, "%s", r.err); return -1; }
    put(body, r.data, r.len);
    free(r.data);
    return r.status;
#else
    (void)u; (void)m; (void)doc; (void)size; (void)body;
    snprintf(err, cap, _("no TLS here"));
    return -1;
#endif
}

int ipp_ask(const char* uri, msg_t* m, int doc, long long size, reply_t* r, char* err, size_t cap) {
    uri_t u;
    memset(r, 0, sizeof(*r));
    if (cap) err[0] = 0;
    if (!uri_parse(uri, &u)) { snprintf(err, cap, _("%s is not a printer's address (ipp://...)"), uri); return -1; }
    put8(m, G_END);
    if (m->bad) { snprintf(err, cap, _("no memory")); return -1; }
    off_t from = doc >= 0 ? lseek(doc, 0, SEEK_CUR) : 0;
    for (int old = 0; ; old = 1) {
        msg_t body = { 0 };
        int http = u.tls ? post_tls(&u, m, doc, size, &body, err, cap) : post(&u, m, doc, size, &body, err, cap);
        if (http < 0) { free(body.d); return -1; }
        if (http != 200 || body.n < 8) {
            snprintf(err, cap, http == 200 ? _("it does not answer as a printer does") : http == 404 ? _("there is no printer at this address") : http == 401 || http == 403 ? _("it wants a name and a password")
                     : _("it has a fault (HTTP %d)"), http);
            free(body.d);
            return -1;
        }
        r->d = body.d;
        r->n = body.n;
        r->status = body.d[2] << 8 | body.d[3];
        if (r->status != 0x0503 || old || (doc >= 0 && lseek(doc, from, SEEK_SET) < 0)) return 0;
        free(body.d);                                    /* (one that knows IPP 1.1 only) */
        m->d[0] = m->d[1] = 1;
    }
}

const char* ipp_status(int s) {
    static const struct { int s; const char* t; } ALL[] = {
        { 0x0400, N_("it does not understand the request") }, { 0x0401, N_("it does not allow this") }, { 0x0402, N_("it wants a name and a password") },
        { 0x0403, N_("it does not allow this to you") }, { 0x0404, N_("it is too late for this") }, { 0x0405, N_("it gave up waiting") }, { 0x0406, N_("there is no such job or printer") },
        { 0x0407, N_("it is not there any more") }, { 0x0408, N_("the document is too large for it") }, { 0x040A, N_("it does not know this kind of document") },
        { 0x040B, N_("it cannot do what was asked") }, { 0x040E, N_("one of the options is not for it") }, { 0x0411, N_("it cannot read this document") },
        { 0x0500, N_("it has a fault") }, { 0x0501, N_("it cannot do this") }, { 0x0502, N_("it does not take jobs now") }, { 0x0504, N_("it has a fault") },
        { 0x0505, N_("it has a fault for now") }, { 0x0506, N_("it does not take jobs now") }, { 0x0507, N_("it is busy") }, { 0x0508, N_("the job was cancelled") },
    };
    for (size_t i = 0; i < sizeof(ALL) / sizeof(ALL[0]); i++) if (ALL[i].s == s) return _(ALL[i].t);
    return s < 0x100 ? _("done") : s < 0x500 ? _("it refuses") : _("it has a fault");
}

/* ── reading an answer ── */

void ipp_first(attr_t* a, const reply_t* r) {
    memset(a, 0, sizeof(*a));
    a->p = r->d + (r->n < 8 ? r->n : 8);
    a->end = r->d + r->n;
}

int ipp_next(attr_t* a) {
    while (a->p < a->end) {
        int tag = *a->p++;
        if (tag < 0x10) {
            a->group = tag;
            a->depth = 0;
            if (tag == G_END) return 0;
            continue;
        }
        if (a->end - a->p < 2) return 0;
        size_t nn = (size_t)(a->p[0] << 8 | a->p[1]);
        a->p += 2;
        if ((size_t)(a->end - a->p) < nn + 2) return 0;
        const uint8_t* name = a->p;
        a->p += nn;
        size_t vn = (size_t)(a->p[0] << 8 | a->p[1]);
        a->p += 2;
        if ((size_t)(a->end - a->p) < vn) return 0;
        const uint8_t* v = a->p;
        a->p += vn;
        if (nn && !a->depth) {
            if (nn >= sizeof(a->path)) nn = sizeof(a->path) - 1;
            memcpy(a->path, name, nn);
            a->path[nn] = 0;
        }
        if (tag == T_COLLECTION) {
            if (a->depth == (int)(sizeof(a->at) / sizeof(a->at[0]))) return 0;
            a->at[a->depth++] = strlen(a->path);
            continue;
        }
        if (tag == T_COLLECTION_END) {
            if (a->depth) a->path[a->at[--a->depth]] = 0;
            continue;
        }
        if (tag == T_MEMBER) {
            if (!a->depth) return 0;
            size_t at = a->at[a->depth - 1];
            snprintf(a->path + at, sizeof(a->path) - at, ".%.*s", (int)vn, (const char*)v);
            continue;
        }
        a->tag = tag;
        a->v = v;
        a->n = vn;
        if ((tag == 0x35 || tag == 0x36) && vn >= 4) {   /* text with its language first */
            size_t l = (size_t)(v[0] << 8 | v[1]);
            if (l + 4 <= vn) { a->v = v + l + 4; a->n = vn - l - 4; }
        }
        return 1;
    }
    return 0;
}

int ipp_is(const attr_t* a, const char* text) { return a->n == strlen(text) && !memcmp(a->v, text, a->n); }
long ipp_number(const attr_t* a, int i) {
    if (a->tag == T_BOOLEAN) return a->n ? a->v[0] : 0;
    const uint8_t* v = a->v + 4 * i;
    return a->n < (size_t)(4 * i + 4) ? 0 : (long)(int32_t)((uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 | (uint32_t)v[2] << 8 | v[3]);
}
char* ipp_copy(const attr_t* a, char* out, size_t cap) { return text_clean(a->v, a->n, out, cap); }
char* text_clean(const uint8_t* s, size_t len, char* out, size_t cap) {
    size_t n = 0;
    for (size_t i = 0; i < len; ) {
        const uint8_t* u = s + i;
        size_t k = *u < 0x80 ? 1 : *u >= 0xC2 && *u < 0xE0 ? 2 : *u >= 0xE0 && *u < 0xF0 ? 3 : *u >= 0xF0 && *u < 0xF5 ? 4 : 0;
        int whole = k && i + k <= len;
        for (size_t j = 1; whole && j < k; j++) whole = (u[j] & 0xC0) == 0x80;
        if (whole && k == 1 && (*u < ' ' || *u == 127)) { i++; continue; }
        if (whole && k == 2 && u[0] == 0xC2 && u[1] < 0xA0) { i += 2; continue; }
        if (n + (whole ? k : 1) + 1 > cap) break;
        if (whole) { memcpy(out + n, u, k); n += k; i += k; } else { out[n++] = '?'; i++; }
    }
    out[n] = 0;
    return out;
}
