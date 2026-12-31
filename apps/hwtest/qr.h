/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A QR code (ISO/IEC 18004) of a text: byte mode, error correction L,
 * versions 1 to 10 - up to 271 bytes. */
#ifndef QR_H
#define QR_H
#include <stdlib.h>
#include <string.h>
#define QR_MAX 57
typedef struct { int n; unsigned char m[QR_MAX][QR_MAX], fixed[QR_MAX][QR_MAX]; } qr_t;

static void qr_set(qr_t* q, int x, int y, int dark) {
    if (x < 0 || y < 0 || x >= q->n || y >= q->n) return;
    q->m[y][x] = (unsigned char)(dark != 0);
    q->fixed[y][x] = 1;
}
static unsigned char qr_mul(unsigned x, unsigned y) {
    unsigned z = 0;
    for (int i = 7; i >= 0; i--) { z = z << 1 ^ (z >> 7) * 0x11Du; z ^= (y >> i & 1) * x; }
    return (unsigned char)z;
}
static void qr_format(qr_t* q, int mask) {
    unsigned d = 1u << 3 | (unsigned)mask, r = d;                   /* (level L: 01) */
    for (int i = 0; i < 10; i++) r = r << 1 ^ (r >> 9) * 0x537u;
    unsigned b = (d << 10 | r) ^ 0x5412u;
    int n = q->n;
#define BIT(i) (b >> (i) & 1)
    for (int i = 0; i <= 5; i++) qr_set(q, 8, i, BIT(i));
    qr_set(q, 8, 7, BIT(6)); qr_set(q, 8, 8, BIT(7)); qr_set(q, 7, 8, BIT(8));
    for (int i = 9; i < 15; i++) qr_set(q, 14 - i, 8, BIT(i));
    for (int i = 0; i < 8; i++) qr_set(q, n - 1 - i, 8, BIT(i));
    for (int i = 8; i < 15; i++) qr_set(q, 8, n - 15 + i, BIT(i));
#undef BIT
    qr_set(q, 8, n - 8, 1);
}
static int qr_mask(int k, int x, int y) {
    switch (k) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}
/* how hard a reader would find it: long runs, blocks, dark against light */
static long qr_penalty(const qr_t* q) {
    long p = 0, dark = 0;
    for (int a = 0; a < q->n; a++) {
        for (int way = 0; way < 2; way++) {
            int run = 0, last = -1;
            for (int b = 0; b < q->n; b++) {
                int v = way ? q->m[b][a] : q->m[a][b];
                run = v == last ? run + 1 : 1;
                last = v;
                if (run == 5) p += 3; else if (run > 5) p++;
            }
        }
        for (int b = 0; b < q->n; b++) {
            dark += q->m[a][b];
            if (a && b && q->m[a][b] == q->m[a - 1][b] && q->m[a][b] == q->m[a][b - 1] && q->m[a][b] == q->m[a - 1][b - 1]) p += 3;
        }
    }
    return p + labs(dark * 20 - (long)q->n * q->n * 10) / (q->n * q->n) * 10;
}

/* 0, or -1: too long */
static int qr_make(qr_t* q, const char* text) {
    static const short TOTAL[] = { 26, 44, 70, 100, 134, 172, 196, 242, 292, 346 };
    static const unsigned char ECC[] = { 7, 10, 15, 20, 26, 18, 20, 24, 30, 18 }, BLOCKS[] = { 1, 1, 1, 1, 1, 2, 2, 2, 2, 4 };
    int len = (int)strlen(text), v = 1;
    for (; v <= 10; v++) if (len + (v < 10 ? 2 : 3) <= TOTAL[v - 1] - ECC[v - 1] * BLOCKS[v - 1]) break;
    if (v > 10) return -1;
    int total = TOTAL[v - 1], ecc = ECC[v - 1], blocks = BLOCKS[v - 1], cap = total - ecc * blocks;
    memset(q, 0, sizeof(*q));
    int n = q->n = v * 4 + 17;

    /* the data: mode, length, bytes, padding */
    unsigned char data[346] = { 0 }, all[346];
    int at = 0;
#define PUT(val, bits) do { for (int b_ = (bits) - 1; b_ >= 0; b_--, at++) if ((unsigned)(val) >> b_ & 1) data[at >> 3] |= (unsigned char)(0x80 >> (at & 7)); } while (0)
    PUT(4, 4);
    PUT(len, v < 10 ? 8 : 16);
    for (int i = 0; i < len; i++) PUT((unsigned char)text[i], 8);
    at = (at + (cap * 8 - at < 4 ? cap * 8 - at : 4) + 7) & ~7;
    for (int i = at / 8, k = 0; i < cap; i++, k ^= 1) data[i] = k ? 0x11 : 0xEC;
#undef PUT

    /* each block's error correction (Reed-Solomon), then all interleaved */
    unsigned char gen[30] = { 0 }, rem[4][30];
    gen[ecc - 1] = 1;
    for (int i = 0, root = 1; i < ecc; i++, root = qr_mul((unsigned)root, 2))
        for (int j = 0; j < ecc; j++) { gen[j] = qr_mul(gen[j], (unsigned)root); if (j + 1 < ecc) gen[j] ^= gen[j + 1]; }
    int little = blocks - total % blocks, size = total / blocks - ecc, from[4], k = 0;
    for (int b = 0, o = 0; b < blocks; b++) {
        int l = size + (b >= little);
        from[b] = o;
        memset(rem[b], 0, sizeof(rem[b]));
        for (int i = 0; i < l; i++) {
            unsigned char f = data[o + i] ^ rem[b][0];
            memmove(rem[b], rem[b] + 1, (size_t)ecc - 1);
            rem[b][ecc - 1] = 0;
            for (int j = 0; j < ecc; j++) rem[b][j] ^= qr_mul(gen[j], f);
        }
        o += l;
    }
    for (int i = 0; i <= size; i++) for (int b = 0; b < blocks; b++) if (i < size || b >= little) all[k++] = data[from[b] + i];
    for (int i = 0; i < ecc; i++) for (int b = 0; b < blocks; b++) all[k++] = rem[b][i];

    /* the fixed patterns */
    for (int i = 0; i < n; i++) { qr_set(q, 6, i, i % 2 == 0); qr_set(q, i, 6, i % 2 == 0); }
    for (int c = 0; c < 3; c++) {
        int cx = c == 1 ? n - 4 : 3, cy = c == 2 ? n - 4 : 3;
        for (int dy = -4; dy <= 4; dy++) for (int dx = -4; dx <= 4; dx++) {
            int d = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
            qr_set(q, cx + dx, cy + dy, d != 2 && d != 4);
        }
    }
    int pos[3] = { 6, v < 7 ? n - 7 : 22 + (v - 7) * 2, n - 7 }, np = v == 1 ? 0 : v < 7 ? 2 : 3;
    for (int i = 0; i < np; i++) for (int j = 0; j < np; j++) {
        if ((!i && !j) || (!i && j == np - 1) || (i == np - 1 && !j)) continue;
        for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++)
            qr_set(q, pos[i] + dx, pos[j] + dy, (abs(dx) > abs(dy) ? abs(dx) : abs(dy)) != 1);
    }
    qr_format(q, 0);
    if (v >= 7) {
        unsigned r = (unsigned)v;
        for (int i = 0; i < 12; i++) r = r << 1 ^ (r >> 11) * 0x1F25u;
        unsigned b = (unsigned)v << 12 | r;
        for (int i = 0; i < 18; i++) { int a = n - 11 + i % 3, c = i / 3; qr_set(q, a, c, b >> i & 1); qr_set(q, c, a, b >> i & 1); }
    }

    /* the bits, up and down in columns of two from the right */
    int i = 0;
    for (int right = n - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < n; vert++) for (int j = 0; j < 2; j++) {
            int x = right - j, y = (right + 1) & 2 ? vert : n - 1 - vert;
            if (q->fixed[y][x]) continue;
            q->m[y][x] = i < total * 8 ? all[i >> 3] >> (7 - (i & 7)) & 1 : 0;
            i++;
        }
    }
    int best = 0;
    long least = -1;
    for (int pass = 0; pass <= 8; pass++) {
        int mk = pass < 8 ? pass : best;
        for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) if (!q->fixed[y][x]) q->m[y][x] ^= (unsigned char)qr_mask(mk, x, y);
        qr_format(q, mk);
        if (pass == 8) break;
        long p = qr_penalty(q);
        if (least < 0 || p < least) { least = p; best = mk; }
        for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) if (!q->fixed[y][x]) q->m[y][x] ^= (unsigned char)qr_mask(mk, x, y);
    }
    return 0;
}
#endif
