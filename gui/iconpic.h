/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ICONPIC_H
#define ICONPIC_H

/*
 * An app's own picture (icon.png) made the size it is shown at: for the
 * desktop, the Start menu (gui/progicons.c) and the App Store. Who includes it
 * has uint32_t already (types.h, stdint.h).
 */

/* px: 0x00RRGGBB, w x h of them, its opacity lost when it was read. When its
 * four corners have one colour, what they reach of it is see-through (marked
 * in the top byte of px). out: size x size, the opacity in the top byte. */
static inline void iconpic_fit(uint32_t* px, int w, int h, uint32_t* out, int size) {
    const uint32_t CLEAR = 0xFF000000u;
    uint32_t key = px[0] & 0xFFFFFFu;
    long last = (long)w * h - 1;
    for (long i = 0; i <= last; i++) px[i] &= 0xFFFFFFu;
    if (px[w - 1] == key && px[last] == key && px[last - w + 1] == key) {
        px[0] = px[w - 1] = px[last] = px[last - w + 1] = CLEAR;
        for (int more = 1, turn = 0; more && turn < 64; turn++) {          /* (there and back until nothing is new: a few times) */
            more = 0;
            for (long i = 0; i <= last; i++) {
                if (px[i] != key) continue;
                int x = (int)(i % w);
                if ((x && px[i - 1] == CLEAR) || (x < w - 1 && px[i + 1] == CLEAR) || (i >= w && px[i - w] == CLEAR) || (i + w <= last && px[i + w] == CLEAR)) { px[i] = CLEAR; more = 1; }
            }
            for (long i = last; i >= 0; i--) {
                if (px[i] != key) continue;
                int x = (int)(i % w);
                if ((x && px[i - 1] == CLEAR) || (x < w - 1 && px[i + 1] == CLEAR) || (i >= w && px[i - w] == CLEAR) || (i + w <= last && px[i + w] == CLEAR)) { px[i] = CLEAR; more = 1; }
            }
        }
    }
    int sub = w / size > h / size ? w / size : h / size;                    /* samples along a pixel's side */
    sub = sub < 4 ? 4 : sub > 16 ? 16 : sub;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            uint32_t r = 0, g = 0, b = 0, n = 0;
            for (int j = 0; j < sub; j++) {
                const uint32_t* row = px + (long)((y * sub + j) * 2 + 1) * h / (size * sub * 2) * w;
                for (int i = 0; i < sub; i++) {
                    uint32_t c = row[(long)((x * sub + i) * 2 + 1) * w / (size * sub * 2)];
                    if (c == CLEAR) continue;
                    r += c >> 16 & 255; g += c >> 8 & 255; b += c & 255; n++;
                }
            }
            out[y * size + x] = n ? n * 255u / (uint32_t)(sub * sub) << 24 | r / n << 16 | g / n << 8 | b / n : 0;
        }
}

#endif
