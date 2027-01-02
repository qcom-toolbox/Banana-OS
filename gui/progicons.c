/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The programs' icons (progicons.h): the desktop's (gui/gui.c) and the
 * Start menu's (apps/startmenu, compiled there as it is). */
#include "progicons.h"
#include "gfx.h"
#include "vecicon.h"
#include "iconpic.h"
#include "fs.h"
#include "pkg.h"
#include "image.h"
#include "kheap.h"
#include "kstring.h"
#ifdef BANANA_USER_WORKER
#include <banana.h>
#include <stdlib.h>
#endif

/* 16 or 32 pixels, around the 14 or 28 its callers leave for it */
int progicon_scale = 1;
static void draw(vecicon_t k, int x, int y) { vecicon_draw(k, x - progicon_scale, y - progicon_scale, 16 * progicon_scale); }

void progicon_terminal(int x, int y) { draw(VI_TERMINAL, x, y); }
void progicon_files(int x, int y)    { draw(VI_FILES, x, y); }
void progicon_notepad(int x, int y)  { draw(VI_NOTEPAD, x, y); }
void progicon_browser(int x, int y)  { draw(VI_BROWSER, x, y); }
void progicon_apps(int x, int y)     { draw(VI_APPS, x, y); }
void progicon_taskmgr(int x, int y)  { draw(VI_TASKMGR, x, y); }
void progicon_devmgr(int x, int y)   { draw(VI_DEVMGR, x, y); }
void progicon_diskmgr(int x, int y)  { draw(VI_DISKMGR, x, y); }
void progicon_settings(int x, int y) { draw(VI_SETTINGS, x, y); }
void progicon_install(int x, int y)  { draw(VI_INSTALL, x, y); }
void progicon_window(int x, int y)   { draw(VI_PROGRAM, x, y); }

/* an installed app's own picture (/apps/<name>/icon.png), decoded once, at
 * both sizes it is shown at; its corners are see-through (iconpic.h) */
#ifdef BANANA_USER_WORKER
#define SAME_FILE(a, b) 1                   /* (kfs: an index is a reused slot) */
#else
#define SAME_FILE(a, b) ((a) == (b))
#endif
#define PIC_CACHE 24
typedef struct { char name[PKG_NAME_MAX]; int file; uint32_t size; int ok; uint32_t small[16 * 16], big[32 * 32]; } app_pic_t;
static app_pic_t* g_pics;
static int        g_pic_next;

static const app_pic_t* app_picture(const char* name) {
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
            if (SAME_FILE(g_pics[i].file, fi) && g_pics[i].size == size) return g_pics[i].ok ? &g_pics[i] : NULL;
            g_pics[i].name[0] = 0;                 /* the app was installed again */
        }
    app_pic_t* e = &g_pics[g_pic_next];
    g_pic_next = (g_pic_next + 1) % PIC_CACHE;
    kstrlcpy(e->name, name, sizeof(e->name));
    e->file = fi;
    e->size = size;
    e->ok = 0;
    if (size == 0 || size > (512u << 10)) return NULL;
    char err[64];
    int w = 0, h = 0;
    uint32_t* px = NULL;
#ifdef BANANA_USER_WORKER
    px = (uint32_t*)__banana->image_load(path, &w, &h, err, sizeof(err));
#else
    image_t img;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    if (f && f->content && image_decode((const uint8_t*)f->content, f->size, &img, err, sizeof(err)) == 0) {
        w = img.w; h = img.h;
        if ((long)w * h <= 1024L * 1024 && (px = (uint32_t*)kmalloc((size_t)w * (size_t)h * 4)) != NULL)
            for (long k = 0; k < (long)w * h; k++) px[k] = (uint32_t)img.rgb[k * 3] << 16 | (uint32_t)img.rgb[k * 3 + 1] << 8 | img.rgb[k * 3 + 2];
        image_free(&img);
    }
#endif
    if (px && w > 0 && h > 0) {
        iconpic_fit(px, w, h, e->big, 32);
        iconpic_fit(px, w, h, e->small, 16);
        e->ok = 1;
    }
#ifdef BANANA_USER_WORKER
    free(px);
#else
    kfree(px);
#endif
#ifndef BANANA_USER_WORKER
    fs_unpin(fi);
#endif
    return e->ok ? e : NULL;
}

/* an installed app: its picture, or a tile with its colour and initial from
 * its name */
void progicon_app(const char* name, int x, int y) {
    const app_pic_t* pic = app_picture(name);
    int s = progicon_scale;
    if (pic) { vecicon_blit(s > 1 ? pic->big : pic->small, 16 * s, x - s, y - s); return; }
    static const uint32_t COLORS[6] = { 0x003A7BD5u, 0x002FA356u, 0x00DE6B3Au, 0x008E55C0u, 0x00C48F1Eu, 0x00148F93u };
    uint32_t h = 0;
    for (const char* p = name; *p; p++) h = h * 31u + (uint8_t)*p;
    uint32_t c = COLORS[h % 6];
    gfx_round_rect(x, y, 14 * s, 14 * s, 3 * s, c);
    char ini[2] = { name[0] ? name[0] : '?', 0 };
    if (ini[0] >= 'a' && ini[0] <= 'z') ini[0] = (char)(ini[0] - 32);
    gfx_draw_text_cells(x + 3 * s, y + 3 * s, s, ini, 0x00FFFFFFu, c);
}
