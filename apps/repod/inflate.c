/* SPDX-License-Identifier: GPL-3.0-or-later */
/* inflate.c: a ZIP entry's data (deflate, RFC 1951) read and written a piece
 * at a time: a package may be bigger than the memory there is. */
#include <stdlib.h>
#include <string.h>
#include "inflate.h"

#define WIN  65536u                      /* (twice what a match can reach back) */
#define FAST 10

typedef struct {
    uint16_t fast[1 << FAST];            /* length << 9 | symbol, by the next bits; 0: a longer code */
    uint16_t count[16], sym[288];
} huff_t;

typedef struct {
    inflate_in_t  in;
    inflate_out_t out;
    void*    ctx;
    uint64_t bits;
    int      nbits, fake, io;            /* fake: zero bytes added past the end of the input */
    int      at, have;
    uint32_t pos;                        /* (in win) */
    uint64_t done;                       /* flushed before win[0] */
    huff_t   lit, dist;
    uint8_t  buf[16384], win[WIN];
} inf_t;

static void refill(inf_t* z) {
    while (z->nbits <= 56) {
        if (z->at == z->have) {
            int n = z->fake || z->io ? 0 : z->in(z->ctx, z->buf, sizeof(z->buf));
            if (n < 0) z->io = 1;
            z->at = 0;
            z->have = n > 0 ? n : 0;
            if (n <= 0) { z->fake++; z->nbits += 8; continue; }
        }
        z->bits |= (uint64_t)z->buf[z->at++] << z->nbits;
        z->nbits += 8;
    }
}

/* (n <= 16; the caller has refilled) */
static uint32_t take(inf_t* z, int n) {
    uint32_t v = (uint32_t)(z->bits & ((1u << n) - 1u));
    z->bits >>= n;
    z->nbits -= n;
    return v;
}

/* the code of these lengths: 0, > 0 when codes are left over, < 0 when they are too many */
static int build(huff_t* h, const uint8_t* len, int n) {
    uint16_t offs[16];
    int left = 1, code = 0, k = 0;
    memset(h, 0, sizeof(*h));
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    if (h->count[0] == n) return 0;      /* (none: a symbol read with it is an error) */
    for (int l = 1; l < 16; l++) {
        left = left * 2 - h->count[l];
        if (left < 0) return left;
    }
    offs[1] = 0;
    for (int l = 1; l < 15; l++) offs[l + 1] = (uint16_t)(offs[l] + h->count[l]);
    for (int i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
    for (int l = 1; l <= FAST; l++) {
        for (int i = 0; i < h->count[l]; i++, code++, k++) {
            uint32_t r = 0;
            for (int b = 0; b < l; b++) if (code >> b & 1) r |= 1u << (l - 1 - b);
            for (; r < 1u << FAST; r += 1u << l) h->fast[r] = (uint16_t)(l << 9 | h->sym[k]);
        }
        code <<= 1;
    }
    return left;
}

static int symbol(inf_t* z, const huff_t* h) {
    uint16_t f = h->fast[z->bits & ((1u << FAST) - 1u)];
    if (f) { take(z, f >> 9); return f & 511; }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= (int)(z->bits >> (l - 1) & 1u);
        int c = h->count[l];
        if (code - c < first) { take(z, l); return h->sym[index + (code - first)]; }
        index += c;
        first = (first + c) << 1;
        code <<= 1;
    }
    return -1;
}

static int flush(inf_t* z) {
    if (z->pos && z->out(z->ctx, z->win, z->pos) != 0) { z->io = 1; return -1; }
    z->done += z->pos;
    z->pos = 0;
    return 0;
}

static int data(inf_t* z) {
    static const uint16_t LB[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t  LX[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t DB[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const uint8_t  DX[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
    for (;;) {
        refill(z);                       /* (at most 48 bits a turn) */
        if (z->fake > 8) return -1;      /* (it ended long ago) */
        int s = symbol(z, &z->lit);
        if (s < 0) return -1;
        if (s < 256) {
            z->win[z->pos++] = (uint8_t)s;
            if (z->pos == WIN && flush(z) != 0) return -1;
            continue;
        }
        if (s == 256) return 0;
        if ((s -= 257) >= 29) return -1;
        uint32_t len = LB[s] + take(z, LX[s]);
        int d = symbol(z, &z->dist);
        if (d < 0 || d >= 30) return -1;
        uint32_t back = DB[d] + take(z, DX[d]);
        if (back > z->done + z->pos) return -1;
        while (len--) {
            z->win[z->pos] = z->win[(z->pos - back) & (WIN - 1u)];
            if (++z->pos == WIN && flush(z) != 0) return -1;
        }
    }
}

static int stored(inf_t* z) {
    take(z, z->nbits & 7);
    refill(z);
    uint32_t len = take(z, 16), inv = take(z, 16);
    if ((len ^ inv) != 0xFFFFu) return -1;
    while (len--) {
        if (z->nbits < 8) refill(z);
        if (z->fake > 8) return -1;
        z->win[z->pos++] = (uint8_t)take(z, 8);
        if (z->pos == WIN && flush(z) != 0) return -1;
    }
    return 0;
}

static int fixed(inf_t* z) {
    uint8_t l[320];
    memset(l, 8, 144);
    memset(l + 144, 9, 112);
    memset(l + 256, 7, 24);
    memset(l + 280, 8, 8);
    build(&z->lit, l, 288);
    memset(l, 5, 30);
    build(&z->dist, l, 30);
    return data(z);
}

static int dynamic(inf_t* z) {
    static const uint8_t ORDER[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    uint8_t l[320];
    refill(z);
    int nlen = (int)take(z, 5) + 257, ndist = (int)take(z, 5) + 1, ncode = (int)take(z, 4) + 4, i;
    if (nlen > 286 || ndist > 30) return -1;
    memset(l, 0, sizeof(l));
    for (i = 0; i < ncode; i++) { refill(z); l[ORDER[i]] = (uint8_t)take(z, 3); }
    if (build(&z->lit, l, 19) != 0) return -1;
    for (i = 0; i < nlen + ndist;) {
        refill(z);
        int s = symbol(z, &z->lit), v = 0, n;
        if (s < 0) return -1;
        if (s < 16) { l[i++] = (uint8_t)s; continue; }
        if (s == 16) {
            if (!i) return -1;
            v = l[i - 1];
            n = 3 + (int)take(z, 2);
        } else n = s == 17 ? 3 + (int)take(z, 3) : 11 + (int)take(z, 7);
        if (i + n > nlen + ndist) return -1;
        while (n--) l[i++] = (uint8_t)v;
    }
    if (!l[256]) return -1;                  /* (no end) */
    uint8_t dl[30];
    memcpy(dl, l + nlen, (size_t)ndist);
    /* (codes left over: only with a single one) */
    int r = build(&z->lit, l, nlen);
    if (r && (r < 0 || nlen != z->lit.count[0] + z->lit.count[1])) return -1;
    r = build(&z->dist, dl, ndist);
    if (r && (r < 0 || ndist != z->dist.count[0] + z->dist.count[1])) return -1;
    return data(z);
}

int inflate_raw(inflate_in_t in, inflate_out_t out, void* ctx) {
    inf_t* z = calloc(1, sizeof(*z));
    if (!z) return INFLATE_IO;
    z->in = in;
    z->out = out;
    z->ctx = ctx;
    int last, bad = 0;
    do {
        refill(z);
        last = (int)take(z, 1);
        switch (take(z, 2)) {
        case 0:  bad = stored(z);  break;
        case 1:  bad = fixed(z);   break;
        case 2:  bad = dynamic(z); break;
        default: bad = -1;
        }
        if (z->fake * 8 > z->nbits) bad = -1;             /* (bits used that were not there) */
    } while (!last && !bad);
    if (!bad) bad = flush(z);
    int r = z->io ? INFLATE_IO : bad ? INFLATE_BAD : 0;
    free(z);
    return r;
}
