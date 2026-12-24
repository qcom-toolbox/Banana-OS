/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REPOD_INFLATE_H
#define REPOD_INFLATE_H
#include <stdint.h>

/* the next bytes (at most cap): how many, 0 at the end, -1 failed */
typedef int (*inflate_in_t)(void* ctx, uint8_t* b, int cap);
/* bytes that came out: 0 to go on */
typedef int (*inflate_out_t)(void* ctx, const uint8_t* d, uint32_t n);

#define INFLATE_BAD (-1)                 /* not deflate data, or cut short */
#define INFLATE_IO  (-2)                 /* in or out failed, or no memory */
int inflate_raw(inflate_in_t in, inflate_out_t out, void* ctx);

#endif
