/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GFX_H
#define GFX_H

#include "types.h"

void gfx_init(void);
int  gfx_available(void);

void gfx_clear(uint32_t rgb);
void gfx_fill_rect(int x, int y, int w, int h, uint32_t rgb);
void gfx_draw_char(int x, int y, char c, uint32_t fg, uint32_t bg);   /* c: ASCII or Latin-1 */
/* a Unicode character: the 8x8 font has ASCII and Latin-1, the rest comes
 * from DejaVu Sans Mono ('?' without it) */
void gfx_draw_char_cp(int x, int y, uint32_t cp, uint32_t fg, uint32_t bg);
void gfx_draw_text(int x, int y, const char* s, uint32_t fg, uint32_t bg);
void gfx_draw_char_scaled(int x, int y, int scale, char c, uint32_t fg, uint32_t bg);
void gfx_draw_char_scaled_cp(int x, int y, int scale, uint32_t cp, uint32_t fg, uint32_t bg);
void gfx_draw_text_scaled(int x, int y, int scale, const char* s, uint32_t fg, uint32_t bg);
/* the dotted resize grip of a window whose bottom-right corner is (right, bottom) */
void gfx_draw_grip(int right, int bottom);

/* UI text in DejaVu Sans Mono (1, the default) or the classic 8x8 bitmap font */
void gfx_set_smooth_text(int on);
int  gfx_smooth_text(void);

/* Text size (Settings > Fonts): 0 normal (8x8 cells) .. 3 largest. Terminal
 * windows and Notepad draw their text in cells of this size (in the
 * interface font, or the classic one scaled up); desktop icon names grow
 * with it too. */
#define GFX_TEXT_SIZES 4
void gfx_set_text_size(int size);
int  gfx_text_size(void);
const char* gfx_text_size_name(int size);
int  gfx_cell_w(void);
int  gfx_cell_h(void);
/* how many cells a character takes (u8_wcwidth: an emoji or CJK
 * character two, a combining mark none); a wide one is drawn across both */
int  gfx_char_cols(uint32_t cp);
/* one terminal / Notepad cell: c is ASCII or Latin-1 */
void gfx_draw_cell_char(int x, int y, char c, uint32_t fg, uint32_t bg);
void gfx_draw_cell_cp(int x, int y, uint32_t cp, uint32_t fg, uint32_t bg);
int  gfx_label_px(void);

/* a desktop icon's name: centred on cx, wrapped onto up to two lines max_w wide,
 * straight on the wallpaper with a dark shadow (or on highlight, if not 0);
 * returns its height */
int  gfx_draw_label(int cx, int y, int max_w, const char* s, uint32_t fg, uint32_t highlight);

/* the interface text's width in pixels (the proportional interface font, or
 * 8 a cell), how many bytes of s fit in max_w, and s drawn cut to max_w
 * with ".." */
int  gfx_text_width(const char* s);
int  gfx_text_width_n(const char* s, int n);
int  gfx_text_fit(const char* s, int max_w);
void gfx_draw_text_clip(int x, int y, const char* s, int max_w, uint32_t fg, uint32_t bg);
/* text a glyph per 8 * scale cell, in a fixed-width face (what icons with a
 * letter on them use, so they look the same whatever the interface font) */
void gfx_draw_text_cells(int x, int y, int scale, const char* s, uint32_t fg, uint32_t bg);

/* ── modern drawing ── colours mixed (t 0..256 from a to b), pixels and
 * rectangles blended (alpha 0..256) into what is drawn */
uint32_t gfx_mix(uint32_t a, uint32_t b, int t);
void gfx_blend_px(int x, int y, uint32_t rgb, int alpha);
void gfx_blend_rect(int x, int y, int w, int h, uint32_t rgb, int alpha);
/* anti-aliased rounded rectangles; which: the corners rounded (bit 0
 * top-left, 1 top-right, 2 bottom-left, 3 bottom-right) */
void gfx_round_rect_ex(int x, int y, int w, int h, int r, uint32_t c, int alpha, int which);
void gfx_round_rect(int x, int y, int w, int h, int r, uint32_t c);
void gfx_round_frame(int x, int y, int w, int h, int r, uint32_t fill, uint32_t line);
/* the old 3D bevel's arguments, drawn as a flat rounded box with a quiet line */
void gfx_bevel(int x, int y, int w, int h, uint32_t base, uint32_t hi, uint32_t lo);
/* an anti-aliased line, its ends in 1/16 pixel */
void gfx_line_aa16(int x0, int y0, int x1, int y1, uint32_t c);
/* a chevron n pixels wide around (x, y), that points to (dx, dy): one of them 0, the other 1 or -1 */
void gfx_chevron(int x, int y, int dx, int dy, int n, uint32_t c);
/* a soft shadow around a rounded rectangle */
void gfx_soft_shadow(int x, int y, int w, int h, int r, int spread, int dy, int alpha);

#endif

