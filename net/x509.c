/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "x509.h"
#include "sha256.h"
#include "net.h"
#include "ipv6.h"
#include "kheap.h"
#include "kstring.h"

/* see x509.h. Section numbers: RFC 5280. Everything read here comes from
 * somebody unknown: a der_t never leaves the one it was cut from. */

/* ── DER ────────────────────────────────────────────────────────── */

#define T_BOOL   0x01
#define T_INT    0x02
#define T_BITS   0x03
#define T_OCTETS 0x04
#define T_OID    0x06
#define T_UTC    0x17
#define T_GTIME  0x18
#define T_SEQ    0x30

static uint32_t der_len(const der_t* d) { return (uint32_t)(d->end - d->p); }

/* the next value: its tag (0: none, or malformed), its content, and the whole of it */
static int der_any(der_t* d, der_t* in, der_t* all) {
    const uint8_t* p = d->p;
    if (d->end - p < 2 || !p[0] || (p[0] & 0x1F) == 0x1F) return 0;
    int tag = p[0];
    uint32_t l = p[1];
    p += 2;
    if (l & 0x80) {
        uint32_t k = l & 0x7F;
        if (!k || k > 3 || (uint32_t)(d->end - p) < k || !p[0]) return 0;
        for (l = 0; k; k--) l = l << 8 | *p++;
        if (l < 0x80) return 0;
    }
    if ((uint32_t)(d->end - p) < l) return 0;
    if (all) { all->p = d->p; all->end = p + l; }
    in->p = p;
    in->end = p + l;
    d->p = p + l;
    return tag;
}

/* the next value, which has to be this one */
static int der_want(der_t* d, int tag, der_t* in) { return der_any(d, in, NULL) == tag; }
/* the next value if it is this one, else nothing is taken. -1: malformed */
static int der_maybe(der_t* d, int tag, der_t* in) {
    if (d->p == d->end || d->p[0] != tag) return 0;
    return der_want(d, tag, in) ? 1 : -1;
}
static int der_same(const der_t* a, const der_t* b) { return der_len(a) == der_len(b) && !memcmp(a->p, b->p, der_len(a)); }
static int der_is(const der_t* a, const char* b, uint32_t n) { return der_len(a) == n && !memcmp(a->p, b, n); }
#define OID_IS(d, s) der_is(d, s, sizeof(s) - 1)

/* TRUE or FALSE; -1: neither */
static int der_bool(const der_t* d) { return der_len(d) != 1 ? -1 : *d->p == 0xFF ? 1 : *d->p == 0 ? 0 : -1; }

/* a BIT STRING of whole bytes */
static int der_bytes(der_t* d) {
    if (der_len(d) < 2 || d->p[0]) return 0;
    d->p++;
    return 1;
}

/* an INTEGER above 0: without the byte that says so */
static int der_positive(der_t* d) {
    if (!der_len(d) || d->p[0] & 0x80) return 0;
    if (!d->p[0]) {
        if (der_len(d) < 2 || !(d->p[1] & 0x80)) return 0;
        d->p++;
    }
    return 1;
}

/* ── a certificate (4.1) ────────────────────────────────────────── */

static int64_t days(int y, int m, int d) {           /* since 1970 (Howard Hinnant's) */
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400, doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return (int64_t)era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

/* YYMMDDHHMMSSZ or YYYYMMDDHHMMSSZ (4.1.2.5) */
static int der_time(der_t* d, int64_t* t) {
    der_t v;
    int tag = der_any(d, &v, NULL), y = 0, f[5];
    uint32_t n = tag == T_UTC ? 13 : tag == T_GTIME ? 15 : 0;
    if (!n || der_len(&v) != n || v.p[n - 1] != 'Z') return 0;
    for (uint32_t i = 0; i < n - 1; i++) if (v.p[i] < '0' || v.p[i] > '9') return 0;
    for (; der_len(&v) > 11; v.p++) y = y * 10 + *v.p - '0';
    if (tag == T_UTC) y += y < 50 ? 2000 : 1900;
    for (int i = 0; i < 5; i++, v.p += 2) f[i] = (v.p[0] - '0') * 10 + v.p[1] - '0';
    if (y < 1900 || f[0] < 1 || f[0] > 12 || f[1] < 1 || f[1] > 31 || f[2] > 23 || f[3] > 59 || f[4] > 59) return 0;
    *t = days(y, f[0], f[1]) * 86400 + f[2] * 3600 + f[3] * 60 + f[4];
    return 1;
}

/* an AlgorithmIdentifier of a signature: what it means, if it is one of ours */
static int parse_sig_alg(der_t a, x509_t* c) {
    static const struct { const char* oid; uint8_t n, kind, hash; } ALG[] = {
        { "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x0b", 9, PK_RSA,  PK_SHA256 },
        { "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x0c", 9, PK_RSA,  PK_SHA384 },
        { "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x0d", 9, PK_RSA,  PK_SHA512 },
        { "\x2a\x86\x48\xce\x3d\x04\x03\x02",     8, PK_P256, PK_SHA256 },      /* (or another curve: the key says) */
        { "\x2a\x86\x48\xce\x3d\x04\x03\x03",     8, PK_P256, PK_SHA384 },
        { "\x2a\x86\x48\xce\x3d\x04\x03\x04",     8, PK_P256, PK_SHA512 },
    };
    der_t oid;
    if (!der_want(&a, T_OID, &oid)) return 0;
    for (unsigned i = 0; i < sizeof(ALG) / sizeof(ALG[0]); i++)
        if (der_is(&oid, ALG[i].oid, ALG[i].n)) { c->sig_kind = ALG[i].kind; c->sig_hash = ALG[i].hash; return 1; }
    if (!OID_IS(&oid, "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x0a")) return 1;
    /* RSASSA-PSS (RFC 4055): [0] hash, [1] MGF1 with a hash, [2] salt length; the
     * defaults are SHA-1's, so all three have to be there, and to agree */
    static const char HASH[] = "\x60\x86\x48\x01\x65\x03\x04\x02";
    der_t p, x, s, o, h;
    int hash[2];
    if (!der_want(&a, T_SEQ, &p)) return 1;
    for (int i = 0; i < 2; i++) {
        if (!der_want(&p, 0xA0 + i, &x) || !der_want(&x, T_SEQ, &s) || !der_want(&s, T_OID, &o)) return 1;
        if (i) {
            if (!OID_IS(&o, "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x08") || !der_want(&s, T_SEQ, &h) || !der_want(&h, T_OID, &o)) return 1;
        }
        if (der_len(&o) != 9 || memcmp(o.p, HASH, 8) || o.p[8] < 1 || o.p[8] > 3) return 1;
        hash[i] = o.p[8];
    }
    if (hash[0] != hash[1] || !der_want(&p, 0xA2, &x) || !der_want(&x, T_INT, &s) || der_len(&s) != 1 || s.p[0] != pk_hash_len(hash[0])) return 1;
    c->sig_kind = PK_RSA;
    c->sig_hash = hash[0];
    c->sig_pss = 1;
    return 1;
}

static int parse_key(der_t k, x509_t* c) {
    der_t alg, oid, par, bits, seq, n, e;
    if (!der_want(&k, T_SEQ, &alg) || !der_want(&k, T_BITS, &bits) || k.p != k.end || !der_bytes(&bits) || !der_want(&alg, T_OID, &oid)) return 0;
    if (OID_IS(&oid, "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x01")) {
        if (!der_want(&bits, T_SEQ, &seq) || bits.p != bits.end || !der_want(&seq, T_INT, &n) || !der_want(&seq, T_INT, &e) ||
            seq.p != seq.end || !der_positive(&n) || !der_positive(&e)) return 0;
        c->key.kind = PK_RSA;
        c->key.a = n.p; c->key.alen = der_len(&n);
        c->key.e = e.p; c->key.elen = der_len(&e);
    } else if (OID_IS(&oid, "\x2a\x86\x48\xce\x3d\x02\x01")) {
        if (!der_want(&alg, T_OID, &par)) return 1;
        int kind = OID_IS(&par, "\x2a\x86\x48\xce\x3d\x03\x01\x07") ? PK_P256 : OID_IS(&par, "\x2b\x81\x04\x00\x22") ? PK_P384 : OID_IS(&par, "\x2b\x81\x04\x00\x23") ? PK_P521 : PK_NONE;
        if (kind == PK_NONE) return 1;
        c->key.kind = kind;
        c->key.a = bits.p; c->key.alen = der_len(&bits);
    }
    if (c->key.kind != PK_NONE && !pk_usable(&c->key)) c->key.kind = PK_NONE;
    return 1;
}

static int parse_extension(der_t x, x509_t* c, uint32_t* seen) {
    der_t oid, v, in, t;
    int critical = 0, r;
    if (!der_want(&x, T_OID, &oid)) return 0;
    if ((r = der_maybe(&x, T_BOOL, &v)) < 0 || (r && (critical = der_bool(&v)) < 0)) return 0;
    if (!der_want(&x, T_OCTETS, &v) || x.p != x.end) return 0;
    int id = der_len(&oid) == 3 && oid.p[0] == 0x55 && oid.p[1] == 0x1D ? oid.p[2] : 0;
    if (id && id < 64) {                             /* (no extension twice: 4.2) */
        uint32_t bit = 1u << (id & 31);
        if (seen[id >> 5] & bit) return 0;
        seen[id >> 5] |= bit;
    }
    switch (id) {
    case 19:                                         /* basicConstraints */
        if (!der_want(&v, T_SEQ, &in) || v.p != v.end) return 0;
        if ((r = der_maybe(&in, T_BOOL, &t)) < 0 || (r && (c->ca = der_bool(&t)) < 0)) return 0;
        if ((r = der_maybe(&in, T_INT, &t)) < 0) return 0;
        if (r) {
            if (!der_len(&t) || t.p[0] & 0x80) return 0;
            c->path_len = der_len(&t) == 1 ? t.p[0] : 255;
        }
        return in.p == in.end;
    case 15:                                         /* keyUsage */
        if (!der_want(&v, T_BITS, &in) || v.p != v.end || der_len(&in) < 2 || in.p[0] > 7) return 0;
        c->usage = 0;
        for (int i = 0; i < 8; i++) if (in.p[1] & (0x80 >> i)) c->usage |= 1 << i;
        return 1;
    case 37:                                         /* extKeyUsage: serverAuth, or anything */
        if (!der_want(&v, T_SEQ, &in) || v.p != v.end || in.p == in.end) return 0;
        c->server = 0;
        while (in.p != in.end) {
            if (!der_want(&in, T_OID, &t)) return 0;
            if (OID_IS(&t, "\x2b\x06\x01\x05\x05\x07\x03\x01") || OID_IS(&t, "\x55\x1d\x25\x00")) c->server = 1;
        }
        return 1;
    case 17:                                         /* subjectAltName */
        return der_want(&v, T_SEQ, &c->names) && v.p == v.end;
    case 30:                                         /* nameConstraints */
        if (!der_want(&v, T_SEQ, &in) || v.p != v.end) return 0;
        if (der_maybe(&in, 0xA0, &c->only) < 0 || der_maybe(&in, 0xA1, &c->never) < 0) return 0;
        return in.p == in.end;
    case 32:                                         /* certificatePolicies: none is asked for */
        return 1;
    }
    if (critical) c->unknown = 1;
    return 1;
}

int x509_parse(x509_t* c, const uint8_t* der, uint32_t len) {
    memset(c, 0, sizeof(*c));
    c->path_len = c->usage = -1;
    c->server = 1;
    c->whole.p = der;
    c->whole.end = der + len;
    der_t d = c->whole, all, t, alg, alg2, v, x, e;
    int r, version = 0;
    if (!der_want(&d, T_SEQ, &all) || d.p != d.end) return 0;
    if (der_any(&all, &t, &c->tbs) != T_SEQ || !der_want(&all, T_SEQ, &alg) || !der_want(&all, T_BITS, &c->sig) || all.p != all.end) return 0;
    if (!der_bytes(&c->sig)) return 0;
    if ((r = der_maybe(&t, 0xA0, &v)) < 0) return 0;
    if (r) {
        if (!der_want(&v, T_INT, &x) || v.p != v.end || der_len(&x) != 1 || x.p[0] > 2) return 0;
        version = x.p[0];
    }
    if (!der_want(&t, T_INT, &v) || !der_len(&v)) return 0;      /* the serial number */
    if (!der_want(&t, T_SEQ, &alg2) || !der_same(&alg, &alg2) || !parse_sig_alg(alg, c)) return 0;
    if (der_any(&t, &v, &c->issuer) != T_SEQ) return 0;
    if (!der_want(&t, T_SEQ, &v) || !der_time(&v, &c->from) || !der_time(&v, &c->until) || v.p != v.end) return 0;
    if (der_any(&t, &v, &c->subject) != T_SEQ) return 0;
    if (!der_want(&t, T_SEQ, &v) || !parse_key(v, c)) return 0;
    if (der_maybe(&t, 0x81, &v) < 0 || der_maybe(&t, 0x82, &v) < 0) return 0;      /* (the unique identifiers of version 2) */
    if ((r = der_maybe(&t, 0xA3, &v)) < 0) return 0;
    if (r) {
        uint32_t seen[2] = { 0, 0 };
        if (version != 2 || !der_want(&v, T_SEQ, &x) || v.p != v.end) return 0;
        while (x.p != x.end) if (!der_want(&x, T_SEQ, &e) || !parse_extension(e, c, seen)) return 0;
    }
    return t.p == t.end;
}

/* ── names (4.2.1.6, 4.2.1.10, RFC 6125) ────────────────────────── */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int same_text(const uint8_t* a, const char* b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) if (lower(a[i]) != lower((uint8_t)b[i])) return 0;
    return 1;
}

/* (the dot that may end a name is not part of it) */
static uint32_t host_len(const char* h) {
    uint32_t n = (uint32_t)strlen(h);
    return n && h[n - 1] == '.' ? n - 1 : n;
}

int x509_name_covers(const uint8_t* name, uint32_t len, const char* host) {
    uint32_t n = host_len(host);
    if (!len || !n) return 0;
    if (len == n && name[0] != '*') return same_text(name, host, n);
    /* "*.example.com": one label, all of it, above two others at least */
    if (len < 5 || name[0] != '*' || name[1] != '.') return 0;
    uint32_t dots = 0, first = 0;
    for (uint32_t i = 2; i < len; i++) { if (name[i] == '*') return 0; dots += name[i] == '.'; }
    while (first < n && host[first] != '.') first++;
    return dots && first && n - first == len - 1 && same_text(name + 1, host + first, len - 1);
}

/* the host as an address: 4 or 16 bytes into a, or 0 */
static uint32_t host_address(const char* host, uint8_t a[16]) {
    ip6_t six;
    ip4_t four;
    if (strchr(host, ':')) {
        if (!ip6_parse(host, &six)) return 0;
        memcpy(a, &six, 16);
        return 16;
    }
    if (!str_to_ip4(host, &four)) return 0;
    for (int i = 0; i < 4; i++) a[i] = (uint8_t)(four >> (24 - 8 * i));
    return 4;
}

#define N_DNS 0x82
#define N_IP  0x87

static int names_cover(der_t names, const char* host) {
    uint8_t a[16];
    uint32_t al = host_address(host, a);
    der_t v;
    int tag;
    while ((tag = der_any(&names, &v, NULL))) {
        if (al ? tag == N_IP && der_len(&v) == al && !memcmp(v.p, a, al)
               : tag == N_DNS && x509_name_covers(v.p, der_len(&v), host)) return 1;
    }
    return 0;
}

/* an authority's limits: may the ones below it speak for this host? */
static int within(const x509_t* c, const char* host) {
    uint8_t a[16];
    uint32_t al = host_address(host, a), n = host_len(host);
    for (int k = 0; k < 2; k++) {
        der_t l = k ? c->never : c->only, s, v;
        int mine = 0, in = 0;
        while (l.p != l.end) {
            if (!l.p || !der_want(&l, T_SEQ, &s)) { if (!l.p) break; return 0; }
            int tag = der_any(&s, &v, NULL);
            uint32_t m = der_len(&v), i;
            if (!tag || s.p != s.end) return 0;      /* (a minimum or a maximum: never in use) */
            if (tag == N_DNS && !al) {
                mine = 1;
                if (m && v.p[0] == '.') { v.p++; m--; }
                if (!m || (m <= n && same_text(v.p, host + n - m, m) && (m == n || host[n - m - 1] == '.'))) in = 1;
            } else if (tag == N_IP && al) {
                mine = 1;
                if (m != 2 * al) continue;
                for (i = 0; i < al && !((a[i] ^ v.p[i]) & v.p[al + i]); i++) { }
                if (i == al) in = 1;
            }
        }
        if (k ? in : mine && !in) return 0;
    }
    return 1;
}

/* ── the way to an authority (6.1) ──────────────────────────────── */

#define MAX_OWN    64
#define MAX_TRIES  24                      /* signatures looked at for one server */

static struct own { uint8_t* der; uint32_t len; } g_own[MAX_OWN];
static int g_nown;

enum { OK_ = 0, NOT_KNOWN, SIGNATURE, OLD_, EARLY, NOT_CA, LIMITS, UNKNOWN_EXT, WEAK, BUSY };

typedef struct {
    x509_t      c[X509_MAX_CHAIN], own;
    int         n, tries, why;
    uint8_t     used[X509_MAX_CHAIN];
    const char* host;
    int64_t     now;
} walk_t;

static int signed_by(walk_t* w, const x509_t* c, const pubkey_t* key) {
    uint8_t h[64];
    if (!c->sig_kind || key->kind == PK_NONE || (c->sig_kind == PK_RSA) != (key->kind == PK_RSA)) { w->why = WEAK; return 0; }
    if (w->tries++ >= MAX_TRIES) { w->why = BUSY; return 0; }
    pk_hash(c->sig_hash, c->tbs.p, der_len(&c->tbs), h);
    if (pk_verify(key, c->sig_hash, c->sig_pss, h, c->sig.p, der_len(&c->sig))) return 1;
    w->why = SIGNATURE;
    return 0;
}

static int in_time(walk_t* w, int64_t from, int64_t until) {
    if (w->now >= from && w->now <= until) return 1;
    w->why = w->now < from ? EARLY : OLD_;
    return 0;
}

/* may a sign the one below it, with `below` authorities in between? */
static int may_sign(walk_t* w, const x509_t* a, int below) {
    if (!a->ca || (a->usage >= 0 && !(a->usage & 0x20)) || (a->path_len >= 0 && below > a->path_len) || !a->server) { w->why = NOT_CA; return 0; }
    if (a->unknown) { w->why = UNKNOWN_EXT; return 0; }
    if (!within(a, w->host)) { w->why = LIMITS; return 0; }
    return in_time(w, a->from, a->until);
}

static int reaches(walk_t* w, const x509_t* c, int depth) {
    uint8_t h[32];
    int found = 0;
    sha256(c->issuer.p, der_len(&c->issuer), h);
    for (uint32_t i = 0; i < g_nroots; i++) {
        const root_t* r = &g_roots[i];
        if (memcmp(r->name, h, 8)) continue;
        uint8_t e[3] = { (uint8_t)(r->e >> 16), (uint8_t)(r->e >> 8), (uint8_t)r->e };
        int z = e[0] ? 0 : e[1] ? 1 : 2;
        pubkey_t k = { r->kind, g_root_keys + r->at, e + z, r->len, (uint32_t)(3 - z) };
        found = 1;
        if (signed_by(w, c, &k) && in_time(w, 0, r->until)) return 1;
    }
    for (int i = 0; i < g_nown; i++) {
        x509_t* o = &w->own;
        if (!x509_parse(o, g_own[i].der, g_own[i].len) || !der_same(&o->subject, &c->issuer)) continue;
        found = 1;
        if (der_same(&o->whole, &c->whole) ? 1 : signed_by(w, c, &o->key) && may_sign(w, o, depth)) return 1;
    }
    for (int i = 1; i < w->n && depth < X509_MAX_CHAIN; i++) {
        const x509_t* a = &w->c[i];
        if (w->used[i] || !der_same(&a->subject, &c->issuer) || der_same(&a->issuer, &a->subject)) continue;
        found = 1;
        /* (one that names itself as its issuer between two others does not count, 4.2.1.9: none is taken) */
        if (!may_sign(w, a, depth) || !signed_by(w, c, &a->key)) continue;
        w->used[i] = 1;
        if (reaches(w, a, depth + 1)) return 1;
        w->used[i] = 0;
    }
    if (!found) w->why = NOT_KNOWN;
    return 0;
}

static void date_words(int64_t t, char* out, uint32_t n) {
    int64_t z = t / 86400 + 719468;
    int era = (int)(z / 146097), doe = (int)(z - (int64_t)era * 146097);
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int m = mp < 10 ? mp + 3 : mp - 9;
    ksnprintf(out, n, "%04d-%02d-%02d", yoe + era * 400 + (m <= 2), m, doy - (153 * mp + 2) / 5 + 1);
}

int x509_check(const der_t* certs, int n, const char* host, int64_t now, pubkey_t* key, char* why, uint32_t why_len) {
    if (why_len) why[0] = 0;
    if (n < 1) { ksnprintf(why, why_len, "the server sent no certificate"); return 0; }
    walk_t* w = (walk_t*)kzalloc(sizeof(*w));
    if (!w) { ksnprintf(why, why_len, "out of memory"); return 0; }
    x509_t* c = &w->c[0];
    char day[16], today[16];
    int ok = 0;
    w->host = host;
    w->now = now;
    if (!x509_parse(c, certs[0].p, der_len(&certs[0]))) { ksnprintf(why, why_len, "the server's certificate is malformed"); goto out; }
    /* (one of the others that cannot be read is as if it had not been sent) */
    for (int i = w->n = 1; i < n && w->n < X509_MAX_CHAIN; i++) w->n += x509_parse(&w->c[w->n], certs[i].p, der_len(&certs[i]));
    date_words(now, today, sizeof(today));
    if (!names_cover(c->names, host)) { ksnprintf(why, why_len, "the certificate is for another name than %s", host); goto out; }
    if (!in_time(w, c->from, c->until)) {
        date_words(w->why == OLD_ ? c->until : c->from, day, sizeof(day));
        ksnprintf(why, why_len, "the certificate is %s %s (today is %s%s)", w->why == OLD_ ? "out of date since" : "not valid before", day, today,
                  now < (int64_t)g_roots_date ? " to this computer: set its clock" : "");
        goto out;
    }
    if (c->unknown || c->key.kind == PK_NONE) { ksnprintf(why, why_len, "the certificate is of a kind this system does not know"); goto out; }
    if (!c->server || (c->usage >= 0 && !(c->usage & 1))) { ksnprintf(why, why_len, "the certificate is not meant for a server"); goto out; }
    w->why = NOT_KNOWN;
    ok = reaches(w, c, 0);
    if (ok) { if (key) *key = c->key; goto out; }
    static const char* const WHY[] = {
        [NOT_KNOWN]   = "the certificate is not from an authority this system trusts",
        [SIGNATURE]   = "the certificate's signature is wrong",
        [OLD_]        = "an authority above the certificate is out of date",
        [EARLY]       = "an authority above the certificate is not valid yet",
        [NOT_CA]      = "the certificate is signed by one that may not sign it",
        [LIMITS]      = "the certificate's authority may not speak for this name",
        [UNKNOWN_EXT] = "the certificate's authority has limits this system does not know",
        [WEAK]        = "the certificate is signed in a way that is no longer safe, or not known here",
        [BUSY]        = "the certificate has too many ways to an authority",
    };
    if (w->why == NOT_KNOWN && der_same(&c->issuer, &c->subject)) ksnprintf(why, why_len, "the server signed its certificate itself");
    else ksnprintf(why, why_len, "%s", WHY[w->why]);
out:
    kfree(w);
    return ok;
}

/* ── the owner's own authorities ────────────────────────────────── */

static int b64(int ch) {
    return ch >= 'A' && ch <= 'Z' ? ch - 'A' : ch >= 'a' && ch <= 'z' ? ch - 'a' + 26 : ch >= '0' && ch <= '9' ? ch - '0' + 52 : ch == '+' ? 62 : ch == '/' ? 63 : -1;
}

/* s (within end) starts with t */
static int starts(const char* s, const char* end, const char* t) {
    uint32_t n = (uint32_t)strlen(t);
    return (uint32_t)(end - s) >= n && !memcmp(s, t, n);
}

int x509_trust(const char* pem, uint32_t len) {
    for (int i = 0; i < g_nown; i++) kfree(g_own[i].der);
    g_nown = 0;
    if (!pem) return 0;
    const char *p = pem, *end = pem + len;
    x509_t* c = (x509_t*)kmalloc(sizeof(*c));
    if (!c) return 0;
    while (p < end && g_nown < MAX_OWN) {
        if (!starts(p, end, "-----BEGIN CERTIFICATE-----")) { p++; continue; }
        p += 27;
        const char* q = p;
        while (q < end && *q != '-') q++;
        uint32_t n = 0, v = 0;
        int bits = 0;
        uint8_t* d = (uint8_t*)kmalloc((uint32_t)(q - p) / 4 * 3 + 4);
        if (!d) break;
        for (; p < q; p++) {
            int x = b64((uint8_t)*p);
            if (x < 0) continue;                     /* (the ends of lines, and =) */
            v = v << 6 | (uint32_t)x;
            if ((bits += 6) >= 8) { bits -= 8; d[n++] = (uint8_t)(v >> bits); }
        }
        if (starts(q, end, "-----END CERTIFICATE-----") && x509_parse(c, d, n)) { g_own[g_nown].der = d; g_own[g_nown++].len = n; }
        else kfree(d);
    }
    kfree(c);
    return g_nown;
}
