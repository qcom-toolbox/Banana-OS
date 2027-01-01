/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "mdns.h"
#include "ipp.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

enum { A = 1, PTR = 12, TXT = 16, AAAA = 28, SRV = 33 };
#define IPP_TCP "_ipp._tcp.local"

/* what was heard: a name's record. Names are text, a dot in a label as "\." */
typedef struct { int type, n; char name[256]; uint8_t d[512]; char to[256]; int port; } rec_t;
typedef struct { rec_t* r; int n, cap; } heard_t;
#define HEARD_MAX 1024

static long long now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* the name at p of a message; where the next thing begins, NULL: not a name */
static const uint8_t* name_at(const uint8_t* m, size_t n, const uint8_t* p, char* out, size_t cap) {
    const uint8_t *end = m + n, *after = NULL;
    size_t k = 0;
    for (int jumps = 0; p < end; ) {
        int l = *p++;
        if (!l) { out[k] = 0; return after ? after : p; }
        if ((l & 0xC0) == 0xC0) {
            if (p >= end || ++jumps > 32) return NULL;
            size_t at = (size_t)((l & 0x3F) << 8 | *p++);
            if (!after) after = p;
            if (at >= n) return NULL;
            p = m + at;
            continue;
        }
        if (l > 63 || end - p < l) return NULL;
        if (k + 1 < cap && k) out[k++] = '.';
        for (int i = 0; i < l; i++, p++) {
            if (k + 3 >= cap) return NULL;
            if (*p == '.' || *p == '\\') out[k++] = '\\';
            out[k++] = (char)*p;
        }
    }
    return NULL;
}

static void hear(heard_t* h, const uint8_t* m, size_t n) {
    if (n < 12 || !(m[2] & 0x80)) return;                /* (a question) */
    int q = m[4] << 8 | m[5], all = (m[6] << 8 | m[7]) + (m[8] << 8 | m[9]) + (m[10] << 8 | m[11]);
    const uint8_t *p = m + 12, *end = m + n;
    char name[256];
    while (q-- > 0) if (!(p = name_at(m, n, p, name, sizeof(name))) || end - p < 4) return; else p += 4;
    while (all-- > 0) {
        if (!(p = name_at(m, n, p, name, sizeof(name))) || end - p < 10) return;
        int type = p[0] << 8 | p[1], len = p[8] << 8 | p[9];
        p += 10;
        if (end - p < len) return;
        rec_t r;
        memset(&r, 0, sizeof(r));
        r.type = type;
        strcpy(r.name, name);
        int good = 0;
        if (type == A) good = len == 4;
        else if (type == AAAA) good = len == 16;
        else if (type == TXT) good = 1;
        else if (type == PTR) good = name_at(m, n, p, r.to, sizeof(r.to)) != NULL;
        else if (type == SRV && len > 6) { r.port = p[4] << 8 | p[5]; good = name_at(m, n, p + 6, r.to, sizeof(r.to)) != NULL; }
        if (good) {
            r.n = len < (int)sizeof(r.d) ? len : (int)sizeof(r.d);
            memcpy(r.d, p, (size_t)r.n);
            int known = 0;
            for (int i = 0; i < h->n && !known; i++)
                known = h->r[i].type == type && h->r[i].n == r.n && !strcasecmp(h->r[i].name, name) && !strcasecmp(h->r[i].to, r.to) && !memcmp(h->r[i].d, r.d, (size_t)r.n);
            if (!known && h->n == h->cap && h->cap < HEARD_MAX) {
                int cap = h->cap ? h->cap * 2 : 32;
                rec_t* more = (rec_t*)realloc(h->r, (size_t)cap * sizeof(rec_t));
                if (more) { h->r = more; h->cap = cap; }
            }
            if (!known && h->n < h->cap) h->r[h->n++] = r;
        }
        p += len;
    }
}

static const rec_t* find(const heard_t* h, int type, const char* name) {
    for (int i = 0; i < h->n; i++) if (h->r[i].type == type && !strcasecmp(h->r[i].name, name)) return &h->r[i];
    return NULL;
}

/* one question; the answer comes to our own port ("QU", RFC 6762 5.4) */
static void ask(int s, const struct sockaddr_in* to, int type, const char* name) {
    uint8_t m[300] = { 0, 0, 0, 0, 0, 1 };
    size_t n = 12;
    for (const char* p = name; *p; ) {
        size_t at = n++, l = 0;
        for (; *p && *p != '.'; p++) {
            if (*p == '\\' && p[1]) p++;
            if (n >= sizeof(m) - 8 || ++l > 63) return;
            m[n++] = (uint8_t)*p;
        }
        m[at] = (uint8_t)l;
        if (*p) p++;
    }
    m[n++] = 0;
    m[n++] = (uint8_t)(type >> 8); m[n++] = (uint8_t)type;
    m[n++] = 0x80; m[n++] = 1;
    sendto(s, m, n, 0, (const struct sockaddr*)to, sizeof(*to));
}

static int opened(struct sockaddr_in* to, const char* of) {
    memset(to, 0, sizeof(*to));
    to->sin_family = AF_INET;
    to->sin_port = htons(5353);
    inet_pton(AF_INET, "224.0.0.251", &to->sin_addr);
    if (of) {
        char b[64];
        snprintf(b, sizeof(b), "%s", of);
        char* c = strchr(b, ':');
        if (c) { *c = 0; to->sin_port = htons((uint16_t)atoi(c + 1)); }
        if (inet_pton(AF_INET, b, &to->sin_addr) != 1) return -1;
    }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    unsigned char ttl = 255;
    if (s >= 0) setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    return s;
}

static void listen_for(int s, heard_t* h, int ms) {
    static uint8_t m[9000];
    long long until = now() + ms;
    for (long long left; (left = until - now()) > 0; ) {
        struct pollfd p = { s, POLLIN, 0 };
        if (poll(&p, 1, (int)left) <= 0) { if (errno == EINTR) continue; return; }
        ssize_t n = recv(s, m, sizeof(m), 0);
        if (n > 0) hear(h, m, (size_t)n);
    }
}

/* KEY=value of a TXT record */
static int txt(const rec_t* r, const char* key, char* out, size_t cap) {
    size_t k = strlen(key);
    out[0] = 0;
    for (int i = 0; r && i < r->n; i += r->d[i] + 1) {
        size_t l = r->d[i];
        if (i + 1 + (int)l > r->n) break;
        const char* s = (const char*)r->d + i + 1;
        if (l <= k || s[k] != '=' || strncasecmp(s, key, k)) continue;
        text_clean(r->d + i + 1 + k + 1, l - k - 1, out, cap);
        return 1;
    }
    return 0;
}

int mdns_printers(found_t* out, int max, int ms, const char* of) {
    struct sockaddr_in to;
    heard_t h = { 0 };
    int s = opened(&to, of), n = 0;
    if (s < 0) return -1;
    /* asked three times: a packet may be lost, and one that sleeps wakes up */
    for (int turn = 0; turn < 3; turn++) {
        ask(s, &to, PTR, IPP_TCP);
        for (int i = 0, all = h.n; i < all; i++) {       /* (what came without the rest) */
            if (h.r[i].type == SRV && !find(&h, A, h.r[i].to)) ask(s, &to, A, h.r[i].to);
            if (h.r[i].type != PTR || strcasecmp(h.r[i].name, IPP_TCP)) continue;
            if (!find(&h, SRV, h.r[i].to)) ask(s, &to, SRV, h.r[i].to);
            if (!find(&h, TXT, h.r[i].to)) ask(s, &to, TXT, h.r[i].to);
        }
        listen_for(s, &h, ms / 3);
    }
    close(s);
    for (int i = 0; i < h.n && n < max; i++) {
        const rec_t *p = &h.r[i], *v, *t;
        if (p->type != PTR || strcasecmp(p->name, IPP_TCP) || !(v = find(&h, SRV, p->to))) continue;
        found_t* f = &out[n];
        memset(f, 0, sizeof(*f));
        /* the name: its first label */
        char first[256];
        size_t k = 0;
        for (const char* c = p->to; *c && *c != '.'; c++) { if (*c == '\\' && c[1]) c++; first[k++] = *c; }
        text_clean((const uint8_t*)first, k, f->name, sizeof(f->name));
        t = find(&h, TXT, p->to);
        char rp[200];
        if (!txt(t, "rp", rp, sizeof(rp))) strcpy(rp, "ipp/print");
        const rec_t* a = find(&h, A, v->to);
        /* (its name stays when its address changes - unless only one printer was asked) */
        char host[256];
        if (of && a) inet_ntop(AF_INET, a->d, host, sizeof(host)); else snprintf(host, sizeof(host), "%.200s", v->to);
        snprintf(f->uri, sizeof(f->uri), "ipp://%s:%d/%s", host, v->port, rp[0] == '/' ? rp + 1 : rp);
        if (!txt(t, "ty", f->make, sizeof(f->make))) txt(t, "product", f->make, sizeof(f->make));
        txt(t, "note", f->where, sizeof(f->where));
        uri_t u;
        int twice = !uri_parse(f->uri, &u);              /* (or no address at all) */
        for (int j = 0; j < n; j++) twice |= !strcmp(out[j].uri, f->uri);
        n += !twice;
    }
    free(h.r);
    return n;
}

socklen_t mdns_address(const char* host, int port, struct sockaddr_storage* a) {
    struct sockaddr_in to;
    heard_t h = { 0 };
    socklen_t n = 0;
    int s = opened(&to, NULL);
    memset(a, 0, sizeof(*a));
    for (int turn = 0; s >= 0 && turn < 10 && !n; turn++) {
        if (turn % 3 == 0) ask(s, &to, A, host);
        listen_for(s, &h, turn ? 300 : 60);
        const rec_t* r = find(&h, A, host);
        if (!r) continue;
        struct sockaddr_in* in = (struct sockaddr_in*)a;
        in->sin_family = AF_INET;
        in->sin_port = htons((uint16_t)port);
        memcpy(&in->sin_addr, r->d, 4);
        n = sizeof(*in);
    }
    if (s >= 0) close(s);
    free(h.r);
    return n;
}
