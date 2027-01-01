/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Smooth shapes and lines into pixels: how much of a pixel one covers is how
 * much of its colour the pixel gets */
#include "raster.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }

int raster_on(raster_t* r, uint32_t* px, int w, int h) {
    memset(r, 0, sizeof(*r));
    r->px = px; r->w = w; r->h = h;
    r->mask = calloc((size_t)w + 2, (size_t)h);
    r->row = malloc(((size_t)w + 2) * sizeof(float));
    if (r->mask && r->row) return 0;
    raster_off(r);
    return -1;
}
void raster_off(raster_t* r) { free(r->mask); free(r->row); free(r->cross); memset(r, 0, sizeof(*r)); }

static void dye(uint32_t* p, uint32_t c, int a) {                    /* a: of 256 */
    uint32_t o = *p, rb = ((o & 0xFF00FF) * (uint32_t)(256 - a) + (c & 0xFF00FF) * (uint32_t)a) >> 8, g = ((o & 0xFF00) * (uint32_t)(256 - a) + (c & 0xFF00) * (uint32_t)a) >> 8;
    *p = (rb & 0xFF00FF) | (g & 0xFF00);
}
/* the bounds of n points, `more` wider, inside the pixels: 0 nothing of them is */
static int around(const raster_t* r, const double* q, int n, double more, int* x0, int* y0, int* x1, int* y1) {
    double a = INFINITY, b = INFINITY, c = -INFINITY, d = -INFINITY;
    for (int i = 0; i < n; i++) { a = fmin(a, q[i * 2]); c = fmax(c, q[i * 2]); b = fmin(b, q[i * 2 + 1]); d = fmax(d, q[i * 2 + 1]); }
    if (!isfinite(a + b + c + d)) return 0;
    *x0 = (int)fmax(0, fmin(r->w, floor(a - more))); *x1 = (int)fmax(0, fmin(r->w, ceil(c + more)));
    *y0 = (int)fmax(0, fmin(r->h, floor(b - more))); *y1 = (int)fmax(0, fmin(r->h, ceil(d + more)));
    return *x1 > *x0 && *y1 > *y0;
}

void raster_shape(raster_t* r, const double* q, int n, uint32_t c) {
    int x0, y0, x1, y1;
    if (!r->px || n < 3 || !around(r, q, n, 0, &x0, &y0, &x1, &y1)) return;
    if (n > r->room) { double* m = realloc(r->cross, (size_t)n * sizeof(double)); if (!m) return; r->cross = m; r->room = n; }
    int rows = y1 - y0 > 64 ? 4 : 8;                                 /* (in each pixel's height) */
    for (int y = y0; y < y1; y++) {
        memset(r->row + x0, 0, (size_t)(x1 - x0 + 2) * sizeof(float));
        for (int k = 0; k < rows; k++) {
            double at = y + (k + 0.5) / rows;
            int m = 0;
            for (int i = 0, j = n - 1; i < n; j = i++) {
                double ya = q[j * 2 + 1], yb = q[i * 2 + 1];
                if ((ya <= at) == (yb <= at)) continue;
                double x = q[j * 2] + (at - ya) * (q[i * 2] - q[j * 2]) / (yb - ya);
                int p = m++;
                for (; p && r->cross[p - 1] > x; p--) r->cross[p] = r->cross[p - 1];
                r->cross[p] = x;
            }
            for (int i = 0; i + 1 < m; i += 2) {
                double a = fmax(r->cross[i], x0), b = fmin(r->cross[i + 1], x1);
                if (b <= a) continue;
                int p = (int)a, e = (int)b;
                if (p == e) { r->row[p] += (float)(b - a); continue; }
                r->row[p] += (float)(p + 1 - a);
                for (int x = p + 1; x < e; x++) r->row[x] += 1;
                r->row[e] += (float)(b - e);
            }
        }
        uint32_t* line = r->px + (size_t)y * (size_t)r->w;
        for (int x = x0; x < x1; x++) { int a = (int)(r->row[x] * 256 / (float)rows + 0.5f); if (a > 0) dye(&line[x], c, least(a, 256)); }
    }
}

void raster_line(raster_t* r, const double* q, int n, double wide, uint32_t c) {
    int x0, y0, x1, y1;
    double half = wide / 2, far = half + 1;
    if (!r->px || n < 1 || !around(r, q, n, far, &x0, &y0, &x1, &y1)) return;
    for (int i = 0; i < (n > 1 ? n - 1 : 1); i++) {
        const double *a = q + i * 2, *b = n > 1 ? a + 2 : a;
        double dx = b[0] - a[0], dy = b[1] - a[1], l2 = dx * dx + dy * dy, reach = fabs(dy) > 1e-6 ? far * sqrt(l2) / fabs(dy) : INFINITY;
        int top = most(y0, (int)floor(fmin(a[1], b[1]) - far)), end = least(y1, (int)ceil(fmax(a[1], b[1]) + far));
        int left = most(x0, (int)floor(fmin(a[0], b[0]) - far)), right = least(x1, (int)ceil(fmax(a[0], b[0]) + far));
        for (int y = top; y < end; y++) {
            int s = left, e = right;
            if (isfinite(reach)) {                                   /* (a steep one: only what is near it) */
                double m = a[0] + (y + 0.5 - a[1]) * dx / dy;
                s = most(s, (int)fmax(floor(m - reach), -1)); e = least(e, (int)fmin(ceil(m + reach) + 1, r->w));
            }
            uint8_t* k = r->mask + (size_t)y * (size_t)r->w;
            for (int x = s; x < e; x++) {
                double px = x + 0.5 - a[0], py = y + 0.5 - a[1], t = l2 > 0 ? (px * dx + py * dy) / l2 : 0;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                px -= t * dx; py -= t * dy;
                double v = half + 0.5 - sqrt(px * px + py * py);
                if (v <= 0) continue;
                int was = k[x], now = v >= 1 ? 255 : (int)(v * 255);
                if (now > was) k[x] = (uint8_t)now;
            }
        }
    }
    for (int y = y0; y < y1; y++) {
        uint8_t* k = r->mask + (size_t)y * (size_t)r->w;
        uint32_t* line = r->px + (size_t)y * (size_t)r->w;
        for (int x = x0; x < x1; x++) if (k[x]) { dye(&line[x], c, k[x] + (k[x] >> 7)); k[x] = 0; }
    }
}
