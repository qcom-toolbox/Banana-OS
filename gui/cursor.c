/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cursor.h"
#include "fb.h"
#include "gpu.h"
#include "kstring.h"
#include "theme.h"

static int g_x = 100, g_y = 100;                     /* where it is */
static volatile int g_drawn_x = -1, g_drawn_y = -1;  /* where it is on the screen (-1: not drawn) */
static volatile int g_w, g_h;                        /* the screen */

/* Shapes: the arrow, the arrow with an hourglass (the browser is loading)
 * and a diagonal double arrow (resizing a window). */
#define CURSOR_X0 (-8)                /* the area any shape covers, around the hot spot */
#define CURSOR_Y0 (-8)
#define CURSOR_W  30
#define CURSOR_H  32

static const char* const CUR_ARROW_BITS[] = {
    "B...........",
    "BB..........",
    "BWB.........",
    "BWWB........",
    "BWWWB.......",
    "BWWWWB......",
    "BWWWWWB.....",
    "BWWWWWWB....",
    "BWWWWWWWB...",
    "BWWWWWWWWB..",
    "BWWWWWWWWWB.",
    "BWWWWWWBBBBB",
    "BWWWBWWB....",
    "BWWBBWWB....",
    "BWB..BWWB...",
    "BB...BWWB...",
    "B.....BWWB..",
    "......BWWB..",
    ".......BB...",
};
static const char* const CUR_HOURGLASS_BITS[] = {
    "BBBBBBBBB",
    "BWWWWWWWB",
    ".BWWWWWB.",
    "..BWWWB..",
    "...BWB...",
    "...BWB...",
    "..BW.WB..",
    ".BW...WB.",
    "BWWWWWWWB",
    "BBBBBBBBB",
};

static void cursor_bits(int x, int y, const char* const* rows, int n) {
    for (int r = 0; r < n; r++)
        for (int c = 0; rows[r][c]; c++) {
            char ch = rows[r][c];
            if (ch == 'B') fb_putpixel_direct(x + c, y + r, TC(0x000000));
            else if (ch == 'W') fb_putpixel_direct(x + c, y + r, TC(0xFFFFFF));
        }
}

/* a diagonal double arrow, 15x15 around the hot spot */
static int resize_white(int x, int y) {
    if (x < 0 || y < 0 || x > 14 || y > 14) return 0;
    int d = x - y;
    return x + y <= 6 || (14 - x) + (14 - y) <= 6 || (d >= -1 && d <= 1);
}

static void draw_shape(int mx, int my, int shape) {
    if (shape == CUR_RESIZE) {
        for (int y = -1; y <= 15; y++)
            for (int x = -1; x <= 15; x++) {
                if (resize_white(x, y)) { fb_putpixel_direct(mx - 7 + x, my - 7 + y, TC(0xFFFFFF)); continue; }
                int edge = 0;
                for (int dy = -1; dy <= 1 && !edge; dy++)
                    for (int dx = -1; dx <= 1; dx++) if (resize_white(x + dx, y + dy)) { edge = 1; break; }
                if (edge) fb_putpixel_direct(mx - 7 + x, my - 7 + y, TC(0x000000));
            }
        return;
    }
    cursor_bits(mx, my, CUR_ARROW_BITS, (int)(sizeof(CUR_ARROW_BITS) / sizeof(CUR_ARROW_BITS[0])));
    if (shape == CUR_BUSY)
        cursor_bits(mx + 12, my + 14, CUR_HOURGLASS_BITS, (int)(sizeof(CUR_HOURGLASS_BITS) / sizeof(CUR_HOURGLASS_BITS[0])));
}

/* what is under the pointer comes from the frame shown last: on the 64-bit
 * system the picture is the desktop program's, half drawn at any moment */
#ifdef __x86_64__
#define UNCOVER fb_present_shown
#else
#define UNCOVER fb_present_rect
#endif

/* the pointer in hardware (gpu/gpu.h), when the display has one: its
 * image is the shape, and the display moves it - nothing to restore */
static int g_hw_shape = -1;               /* the image the hardware has (-1: none) */
static int g_hw_failed;

static void img_bits(uint32_t* img, int x, int y, const char* const* rows, int n) {
    for (int r = 0; r < n; r++)
        for (int c = 0; rows[r][c]; c++) {
            int px = x + c, py = y + r;
            if (px < 0 || py < 0 || px >= 32 || py >= 32) continue;
            if (rows[r][c] == 'B') img[py * 32 + px] = 0xFF000000u;
            else if (rows[r][c] == 'W') img[py * 32 + px] = 0xFFFFFFFFu;
        }
}

static void shape_image(int shape, uint32_t* img, int* hx, int* hy) {
    memset(img, 0, 32 * 32 * 4);
    if (shape == CUR_RESIZE) {
        for (int y = -1; y <= 15; y++)
            for (int x = -1; x <= 15; x++) {
                uint32_t* p = &img[(y + 1) * 32 + (x + 1)];
                if (resize_white(x, y)) { *p = 0xFFFFFFFFu; continue; }
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) if (resize_white(x + dx, y + dy)) *p = 0xFF000000u;
            }
        *hx = 8;
        *hy = 8;
        return;
    }
    img_bits(img, 0, 0, CUR_ARROW_BITS, (int)(sizeof(CUR_ARROW_BITS) / sizeof(CUR_ARROW_BITS[0])));
    if (shape == CUR_BUSY) img_bits(img, 12, 14, CUR_HOURGLASS_BITS, (int)(sizeof(CUR_HOURGLASS_BITS) / sizeof(CUR_HOURGLASS_BITS[0])));
    *hx = 0;
    *hy = 0;
}

/* 1 if the hardware shows the pointer at (mx, my) */
static int hw_cursor(int mx, int my, int shape) {
    if (g_hw_failed || !gpu_has_hw_cursor()) return 0;
    if (shape != g_hw_shape) {
        static uint32_t img[32 * 32];
        int hx, hy;
        shape_image(shape, img, &hx, &hy);
        if (gpu_cursor_image(img, 32, 32, hx, hy) < 0) { g_hw_failed = 1; return 0; }
        g_hw_shape = shape;
    }
    gpu_cursor_move(mx, my, 1);
    return 1;
}

static int g_drawn_shape;

void cursor_hide(void) {
    if (g_hw_shape >= 0) gpu_cursor_move(0, 0, 0);
    g_hw_shape = -1;
}

void cursor_screen(int w, int h) { g_w = w; g_h = h; }
void cursor_pos(int* x, int* y) { *x = g_x; *y = g_y; }

static void place(int x, int y) {
    if (x > g_w - 1) x = g_w - 1;
    if (y > g_h - 1) y = g_h - 1;
    g_x = x < 0 ? 0 : x;
    g_y = y < 0 ? 0 : y;
}
void cursor_set(int x, int y) { place(x, y); }

void cursor_feed(const mouse_state_t* m, int* x, int* y) {
    int nx = g_x, ny = g_y;
    if (m->abs) {                            /* a tablet says where the pointer is */
        /* (rounded: truncating put the pointer a pixel or two short of
         * the host's at the right and bottom of large screens) */
        nx = (int)(((int64_t)m->ax * (g_w - 1) + 32767) / 65535);
        ny = (int)(((int64_t)m->ay * (g_h - 1) + 32767) / 65535);
    }
    place(nx + m->dx, ny - m->dy);
    *x = g_x;
    *y = g_y;
}

void cursor_lost(void) { g_drawn_x = -1; }
void cursor_image_lost(void) { g_hw_shape = -1; }

void cursor_uncover(void) {
    if (g_hw_shape < 0 && g_drawn_x >= 0)
        UNCOVER(g_drawn_x + CURSOR_X0, g_drawn_y + CURSOR_Y0, CURSOR_W, CURSOR_H);
}

void cursor_draw(int x, int y, int shape) {
    if (shape < 0) cursor_hide();
    else {
        g_drawn_shape = shape;
        if (!hw_cursor(x, y, shape)) draw_shape(x, y, shape);
    }
    g_drawn_x = x;
    g_drawn_y = y;
}

void cursor_follow(int x, int y, int shape) {
    if (x == g_drawn_x && y == g_drawn_y && shape == g_drawn_shape) return;
    UNCOVER(g_drawn_x + CURSOR_X0, g_drawn_y + CURSOR_Y0, CURSOR_W, CURSOR_H);
    cursor_draw(x, y, shape);
}

/* The timer interrupt, every millisecond: when the mouse moved and no task
 * is drawing the desktop, the pointer is moved here - restored spot, drawn
 * anew, on the presented frame - so it follows the hand at full speed
 * even while another task keeps the CPU (saving files, a heavy page).
 * Clicks, the wheel and what the pointer is over are still the desktop
 * loop's, next time it runs; it finds the pointer already in place. */
void cursor_tick(void) {
    if (g_drawn_x < 0 || g_w <= 0 || g_h <= 0) return;
    int dx, dy;
    if (!mouse_irq_motion(&dx, &dy)) return;
    place(g_x + dx, g_y - dy);
    if (g_x == g_drawn_x && g_y == g_drawn_y) return;
    if (g_hw_shape >= 0) {                    /* the hardware pointer: only moved */
        gpu_t* gp = gpu_active();
        if (!gp || !gp->cursor_irq_safe) return;   /* (moved by the desktop loop instead) */
        gpu_cursor_move(g_x, g_y, 1);
    } else {
        UNCOVER(g_drawn_x + CURSOR_X0, g_drawn_y + CURSOR_Y0, CURSOR_W, CURSOR_H);
        draw_shape(g_x, g_y, g_drawn_shape);
    }
    g_drawn_x = g_x;
    g_drawn_y = g_y;
}
