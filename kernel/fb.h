/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FB_H
#define FB_H

#include "types.h"

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t pitch;   /* bytes per row */
    uint8_t  bpp;     /* bits per pixel */
    uint8_t  type;    /* 1 = RGB */
    uintptr_t addr;   /* framebuffer physical address (identity-mapped here) */
} fb_info_t;

int  fb_init_multiboot2(uint32_t mb2_info_addr);
int  fb_available(void);
/* the screen sizes the firmware offers (from Banana Boot), smallest first */
int  fb_boot_modes(int* w, int* h, int max);
const fb_info_t* fb_info(void);
/* a new mode on the same framebuffer (gpu/display.c) */
void fb_reconfigure(uint32_t width, uint32_t height, uint32_t pitch);
/* the screen is now this memory (a graphics driver set it up) */
void fb_set_framebuffer(uintptr_t addr, uint32_t width, uint32_t height, uint32_t pitch);

void fb_putpixel(int x, int y, uint32_t rgb);
void fb_fill_rect(int x, int y, int w, int h, uint32_t rgb);

/* Optional backbuffer to reduce flicker */
void fb_set_backbuffer(uint32_t* buf, uint32_t buf_width, uint32_t buf_height);
void fb_clear_backbuffer(void);
void fb_scanout_addr(uintptr_t addr); /* driver changed the visible page, same geometry */
void fb_invalidate_damage(void);
void fb_present_damage(void);       /* exact RAM shadow comparison, desktop only */
void fb_present(void);              /* copy backbuffer -> framebuffer */
void fb_putpixel_direct(int x, int y, uint32_t rgb); /* always to framebuffer */
/* copies one rectangle of the backbuffer to the screen */
void fb_present_rect(int x, int y, int w, int h);
/* ... the last frame shown (fb_present_damage), whatever has been drawn since */
void fb_present_shown(int x, int y, int w, int h);
/* ... and it is part of the frame shown from now on */
void fb_present_part(int x, int y, int w, int h);

/* The buffer drawing currently goes to: the backbuffer when one is set,
 * else the framebuffer itself. Returns NULL without a framebuffer. */
uint32_t* fb_target(int* stride_px, int* w, int* h);
/* the picture on the screen, to read: the last frame shown whole, where there is one
 * (the back buffer may be half drawn: another program's), or fb_target's */
const uint32_t* fb_shown(int* stride_px, int* w, int* h);

/* Moves rows [top+dy, top+height) up by dy pixels and fills the freed
 * strip at the bottom (fast console scrolling). */
void fb_scroll_up(int top, int height, int dy, uint32_t fill);

#endif

