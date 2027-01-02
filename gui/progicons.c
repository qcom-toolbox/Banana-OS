/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The programs' icons (progicons.h): the desktop's (gui/gui.c) and the
 * Start menu's (apps/startmenu, compiled there as it is). */
#include "progicons.h"
#include "gfx.h"
#include "fs.h"
#include "pkg.h"
#include "image.h"
#include "kheap.h"
#include "kstring.h"
#ifdef BANANA_USER_WORKER
#include <banana.h>
#include <stdlib.h>
#endif

/* the icons' own 3D edge (the icons keep their drawing) */
void progicon_bevel_box(int x, int y, int w, int h, uint32_t base, uint32_t hi, uint32_t lo) {
    if (w <= 2 || h <= 2) return;
    gfx_fill_rect(x, y, w, h, base);
    gfx_fill_rect(x, y, w, 1, hi);
    gfx_fill_rect(x, y, 1, h, hi);
    gfx_fill_rect(x, y + h - 1, w, 1, lo);
    gfx_fill_rect(x + w - 1, y, 1, h, lo);
}

/* The icons: 14x14 drawings, at progicon_scale times their size (1 in the menus,
 * 2 on the desktop). IR: a rectangle in the icon's own coordinates. */
int progicon_scale = 1;
#define IR(dx, dy, w, h, c) gfx_fill_rect(x + (dx) * progicon_scale, y + (dy) * progicon_scale, (w) * progicon_scale, (h) * progicon_scale, (c))
static void icon_bevel(int x, int y, int w, int h, uint32_t base, uint32_t hi, uint32_t lo) {
    progicon_bevel_box(x, y, w * progicon_scale, h * progicon_scale, base, hi, lo);
}

void progicon_terminal(int x, int y, uint32_t bg) {
    (void)bg;
    icon_bevel(x, y, 14, 12, 0x00161D28u, 0x00475A78u, 0x000E1118u);
    gfx_draw_text_cells(x + 2 * progicon_scale, y + 2 * progicon_scale, progicon_scale, ">", 0x00E8EEF6u, 0x00161D28u);
}

void progicon_files(int x, int y, uint32_t bg) {
    (void)bg;
    IR(0, 1, 6, 2, 0x00F4D35Eu);
    IR(0, 3, 14, 9, 0x00F4D35Eu);
    IR(1, 4, 12, 1, 0x00FFF1A8u);
}

/* a sheet of paper with lines */
void progicon_notepad(int x, int y, uint32_t bg) {
    (void)bg;
    IR(1, 0, 11, 12, 0x00F2F2EAu);
    IR(1, 0, 11, 2, 0x005A86C8u);
    for (int i = 0; i < 3; i++) IR(3, 4 + i * 3, 7, 1, 0x00808890u);
}

/* a little globe */
void progicon_browser(int x, int y, uint32_t bg) {
    (void)bg;
    IR(4, 0, 6, 12, 0x003A7BD5u);
    IR(1, 2, 12, 8, 0x003A7BD5u);
    IR(2, 1, 10, 10, 0x003A7BD5u);
    IR(3, 3, 4, 3, 0x0057B65Au);
    IR(8, 6, 3, 3, 0x0057B65Au);
    IR(1, 6, 12, 1, 0x00A9CCF5u);
    IR(6, 0, 1, 12, 0x00A9CCF5u);
}

/* four tiles */
void progicon_apps(int x, int y, uint32_t bg) {
    (void)bg;
    IR(1, 0, 5, 5, 0x003A7BD5u);
    IR(8, 0, 5, 5, 0x0057B65Au);
    IR(1, 7, 5, 5, 0x00F4D35Eu);
    IR(8, 7, 5, 5, 0x00E07040u);
}

/* a little CPU graph */
void progicon_taskmgr(int x, int y, uint32_t bg) {
    (void)bg;
    icon_bevel(x, y, 14, 12, 0x00161D28u, 0x00475A78u, 0x000E1118u);
    IR(2, 7, 2, 3, 0x0057B65Au);
    IR(5, 4, 2, 6, 0x0057B65Au);
    IR(8, 6, 2, 4, 0x0057B65Au);
    IR(11, 2, 2, 8, 0x0057B65Au);
}

/* a screen with a chip in front */
void progicon_devmgr(int x, int y, uint32_t bg) {
    (void)bg;
    icon_bevel(x, y, 14, 10, 0x00C8D2E0u, 0x00EEF2F8u, 0x00566477u);
    IR(2, 2, 10, 6, 0x002F7FD0u);
    IR(5, 10, 4, 2, 0x00566477u);
    IR(3, 12, 8, 2, 0x00566477u);
    IR(7, 6, 7, 7, 0x00263241u);
    IR(9, 8, 3, 3, 0x0057B65Au);
}

/* a disk drive with its partitions */
void progicon_diskmgr(int x, int y, uint32_t bg) {
    (void)bg;
    icon_bevel(x, y + 2, 14, 10, 0x00C8D2E0u, 0x00EEF2F8u, 0x00566477u);
    IR(2, 4, 6, 4, 0x00203F9Au);
    IR(9, 4, 3, 4, 0x00101010u);
    IR(2, 9, 2, 1, 0x003CC35Au);
}

/* a gear */
void progicon_settings(int x, int y, uint32_t bg) {
    const uint32_t c = 0x00C8D2E0u;
    IR(5, 0, 4, 14, c);
    IR(0, 5, 14, 4, c);
    IR(2, 2, 10, 10, c);
    IR(1, 1, 3, 3, c);
    IR(10, 1, 3, 3, c);
    IR(1, 10, 3, 3, c);
    IR(10, 10, 3, 3, c);
    IR(5, 5, 4, 4, bg);
}

void progicon_install(int x, int y, uint32_t bg) {
    (void)bg;
    IR(5, 0, 4, 6, 0x0080E080u);           /* the arrow */
    IR(2, 5, 10, 2, 0x0080E080u);
    IR(4, 7, 6, 1, 0x0080E080u);
    IR(6, 8, 2, 1, 0x0080E080u);
    IR(0, 10, 14, 4, 0x00C8D2E0u);         /* the disk */
    IR(10, 11, 2, 2, 0x0080E080u);
}



/* an installed app's own picture (/apps/<name>/icon.png), decoded once at
 * 28 x 28; the colour of its four corners (when they agree) is see-through */
#define PIC_N 28
#ifdef BANANA_USER_WORKER
#define SAME_FILE(a, b) 1                   /* (kfs: an index is a reused slot) */
#else
#define SAME_FILE(a, b) ((a) == (b))
#endif
#define PIC_CACHE 24
#define PIC_CLEAR 0xFF000000u
typedef struct { char name[PKG_NAME_MAX]; int file; uint32_t size; int ok; uint32_t px[PIC_N * PIC_N]; } app_pic_t;
static app_pic_t* g_pics;
static int        g_pic_next;

static const uint32_t* app_picture(const char* name) {
    if (!name || !name[0] || strlen(name) >= PKG_NAME_MAX) return NULL;
    char path[FS_PATH_LEN];
    ksnprintf(path, sizeof(path), "%s/%s/icon.png", PKG_DIR, name);
    int fi = fs_find_file(path);
    if (fi < 0) return NULL;
    fs_file_t* info = fs_file_info(fi);
    uint32_t size = info ? info->size : 0;
    if (!g_pics) g_pics = (app_pic_t*)kzalloc(sizeof(app_pic_t) * PIC_CACHE);
    if (!g_pics) return NULL;
    for (int i = 0; i < PIC_CACHE; i++)
        if (g_pics[i].name[0] && !strcmp(g_pics[i].name, name)) {
            if (SAME_FILE(g_pics[i].file, fi) && g_pics[i].size == size) return g_pics[i].ok ? g_pics[i].px : NULL;
            g_pics[i].name[0] = 0;                 /* the app was installed again */
        }
    app_pic_t* e = &g_pics[g_pic_next];
    g_pic_next = (g_pic_next + 1) % PIC_CACHE;
    kstrlcpy(e->name, name, sizeof(e->name));
    e->file = fi;
    e->size = size;
    e->ok = 0;
    if (size == 0 || size > (512u << 10)) return NULL;
    image_t img;
    char err[64];
#ifdef BANANA_USER_WORKER
    int got = 0;
    unsigned int* upx = __banana->image_load(path, &img.w, &img.h, err, sizeof(err));
    if (upx && img.w > 0 && img.h > 0 && (img.rgb = (uint8_t*)malloc((size_t)img.w * (size_t)img.h * 3)) != NULL) {
        for (long k = 0; k < (long)img.w * img.h; k++) {
            img.rgb[k * 3] = (uint8_t)(upx[k] >> 16);
            img.rgb[k * 3 + 1] = (uint8_t)(upx[k] >> 8);
            img.rgb[k * 3 + 2] = (uint8_t)upx[k];
        }
        got = 1;
    }
    free(upx);
    if (got) {
#else
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    if (f && f->content && image_decode((const uint8_t*)f->content, f->size, &img, err, sizeof(err)) == 0) {
#endif
        for (int yy = 0; yy < PIC_N; yy++)
            for (int xx = 0; xx < PIC_N; xx++) {
                /* the average of the pixels this one covers */
                int x0 = xx * img.w / PIC_N, x1 = (xx + 1) * img.w / PIC_N, y0 = yy * img.h / PIC_N, y1 = (yy + 1) * img.h / PIC_N;
                if (x1 <= x0) x1 = x0 + 1;
                if (y1 <= y0) y1 = y0 + 1;
                uint32_t r = 0, g = 0, b = 0, n = 0;
                for (int sy = y0; sy < y1 && sy < img.h; sy++)
                    for (int sx = x0; sx < x1 && sx < img.w; sx++) {
                        const uint8_t* q = img.rgb + ((long)sy * img.w + sx) * 3;
                        r += q[0]; g += q[1]; b += q[2]; n++;
                    }
                if (!n) n = 1;
                e->px[yy * PIC_N + xx] = (r / n) << 16 | (g / n) << 8 | (b / n);
            }
        const uint8_t* c = img.rgb;
        const uint8_t* c2 = img.rgb + (long)(img.w - 1) * 3;
        const uint8_t* c3 = img.rgb + (long)(img.h - 1) * img.w * 3;
        const uint8_t* c4 = img.rgb + ((long)img.h * img.w - 1) * 3;
        if (!memcmp(c, c2, 3) && !memcmp(c, c3, 3) && !memcmp(c, c4, 3)) {
            uint32_t key = (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
            for (int k = 0; k < PIC_N * PIC_N; k++) if (e->px[k] == key) e->px[k] = PIC_CLEAR;
        }
#ifdef BANANA_USER_WORKER
        free(img.rgb);
#else
        image_free(&img);
#endif
        e->ok = 1;
    }
#ifndef BANANA_USER_WORKER
    fs_unpin(fi);
#endif
    return e->ok ? e->px : NULL;
}

/* an installed app: its picture, or a little window with its colour and
 * initial from its name */
void progicon_app(const char* name, int x, int y, uint32_t bg) {
    (void)bg;
    const uint32_t* pic = app_picture(name);
    if (pic) {
        int n = 14 * progicon_scale;                          /* 14 or 28 pixels */
        uint32_t half[14 * 14];
        if (n * 2 == PIC_N) {                           /* (four pixels into one, not every second one) */
            for (int yy = 0; yy < n; yy++) for (int xx = 0; xx < n; xx++) {
                uint32_t r = 0, g = 0, b = 0, k = 0;
                for (int i = 0; i < 4; i++) {
                    uint32_t c = pic[(yy * 2 + i / 2) * PIC_N + xx * 2 + i % 2];
                    if (c != PIC_CLEAR) { r += c >> 16 & 255; g += c >> 8 & 255; b += c & 255; k++; }
                }
                half[yy * n + xx] = k < 2 ? PIC_CLEAR : (r / k) << 16 | (g / k) << 8 | b / k;
            }
        }
        for (int yy = 0; yy < n; yy++) {
            const uint32_t* row = n * 2 == PIC_N ? half + yy * n : pic + (yy * PIC_N / n) * PIC_N;
            int wide = n * 2 == PIC_N ? n : PIC_N;
            int xx = 0;
            while (xx < n) {                        /* runs of one colour: one rectangle */
                uint32_t c = row[xx * wide / n];
                int run = 1;
                while (xx + run < n && row[(xx + run) * wide / n] == c) run++;
                if (c != PIC_CLEAR) gfx_fill_rect(x + xx, y + yy, run, 1, c);
                xx += run;
            }
        }
        return;
    }
    static const uint32_t COLORS[6] = { 0x003A7BD5u, 0x0057B65Au, 0x00E07040u, 0x009B59B6u, 0x00D9B44Au, 0x0020A0A0u };
    uint32_t h = 0;
    for (const char* p = name; *p; p++) h = h * 31u + (uint8_t)*p;
    uint32_t c = COLORS[h % 6];
    icon_bevel(x, y, 14, 13, 0x00E8ECF2u, 0x00FFFFFFu, 0x00707888u);
    IR(0, 0, 14, 3, c);
    char ini[2] = { name[0] ? name[0] : '?', 0 };
    if (ini[0] >= 'a' && ini[0] <= 'z') ini[0] = (char)(ini[0] - 32);
    gfx_draw_text_cells(x + 3 * progicon_scale, y + 4 * progicon_scale, progicon_scale, ini, c, 0x00E8ECF2u);
}
