/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pictures in a document: read (stb_image: PNG, JPEG, GIF, BMP) and brought
 * to the size they are shown in */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_MAX_DIMENSIONS 16384
#define STBI_ASSERT(x) ((void)0)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "../../third_party/stb/stb_image.h"
#pragma GCC diagnostic pop

uint32_t* picture_read(const uint8_t* d, size_t n, int w, int h);

/* each pixel: the mean of those it covers (smaller), or between its neighbours (larger); on white */
uint32_t* picture_read(const uint8_t* d, size_t n, int w, int h) {
    int pw, ph, k;
    if (w < 1 || h < 1 || w > 8192 || h > 8192 || n > 0x7FFFFFFF || !stbi_info_from_memory(d, (int)n, &pw, &ph, &k) || (long long)pw * ph > 100000000) return NULL;
    uint8_t* p = stbi_load_from_memory(d, (int)n, &pw, &ph, &k, 4);
    uint32_t* o = p ? malloc((size_t)w * (size_t)h * 4) : NULL;
    for (int y = 0; o && y < h; y++) {
        long long y0 = (long long)y * ph * 256 / h, y1 = (long long)(y + 1) * ph * 256 / h;
        if (y1 - y0 < 256) { y0 = (y0 + y1) / 2 - 128; if (y0 < 0) y0 = 0; y1 = y0 + 256; if (y1 > ph * 256LL) { y1 = ph * 256LL; y0 = y1 - 256; } }
        for (int x = 0; x < w; x++) {
            long long x0 = (long long)x * pw * 256 / w, x1 = (long long)(x + 1) * pw * 256 / w, c[3] = { 0, 0, 0 }, all = 0;
            if (x1 - x0 < 256) { x0 = (x0 + x1) / 2 - 128; if (x0 < 0) x0 = 0; x1 = x0 + 256; if (x1 > pw * 256LL) { x1 = pw * 256LL; x0 = x1 - 256; } }
            for (long long v = y0 / 256; v * 256 < y1; v++) {
                long long hy = (v * 256 + 256 < y1 ? v * 256 + 256 : y1) - (v * 256 > y0 ? v * 256 : y0);
                const uint8_t* q = p + ((size_t)v * (size_t)pw + (size_t)(x0 / 256)) * 4;
                for (long long u = x0 / 256; u * 256 < x1; u++, q += 4) {
                    long long m = hy * ((u * 256 + 256 < x1 ? u * 256 + 256 : x1) - (u * 256 > x0 ? u * 256 : x0));
                    for (int i = 0; i < 3; i++) c[i] += m * (q[i] * q[3] + 255 * (255 - q[3])) / 255;
                    all += m;
                }
            }
            if (!all) all = 1;
            o[(size_t)y * (size_t)w + (size_t)x] = (uint32_t)(c[0] / all) << 16 | (uint32_t)(c[1] / all) << 8 | (uint32_t)(c[2] / all);
        }
    }
    stbi_image_free(p);
    return o;
}
