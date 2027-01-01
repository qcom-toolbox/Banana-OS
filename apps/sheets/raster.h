/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Smooth shapes and lines into pixels (raster.c) */
#ifndef SHEETS_RASTER_H
#define SHEETS_RASTER_H
#include <stdint.h>

typedef struct { uint32_t* px; int w, h; uint8_t* mask; float* row; double* cross; int room; } raster_t;
int  raster_on(raster_t* r, uint32_t* px, int w, int h);             /* 0; -1 no memory */
void raster_off(raster_t* r);
void raster_shape(raster_t* r, const double* xy, int n, uint32_t c);              /* filled: n corners, each at x, y */
void raster_line(raster_t* r, const double* xy, int n, double wide, uint32_t c);  /* through n points, round at its ends and bends */
#endif
