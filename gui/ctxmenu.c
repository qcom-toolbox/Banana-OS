/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ctxmenu.h"
#include "theme.h"
#include "gfx.h"
#include "fb.h"
#include "kstring.h"
#include "kbnav.h"
#include "i18n.h"

#define ITEM_H 20
#define SEP_H  7
#define PAD    3

static int      g_open;
static int      g_x, g_y, g_w, g_h;
static int      g_n, g_hover = -1;
static char     g_label[CTX_MAX_ITEMS][64];
static char     g_key[CTX_MAX_ITEMS][28];
static int      g_id[CTX_MAX_ITEMS], g_dis[CTX_MAX_ITEMS], g_chk[CTX_MAX_ITEMS];
static int      g_lx;                   /* the labels' left: after the check marks, when there are any */
static ctx_cb_t g_cb;
static void*    g_arg;
static uint32_t g_gen;

static int is_sep(int i) { return strcmp(g_label[i], CTX_SEP) == 0; }

static int item_y(int i) {
    int y = g_y + PAD;
    for (int k = 0; k < i; k++) y += is_sep(k) ? SEP_H : ITEM_H;
    return y;
}

void ctxmenu_open(int x, int y, const ctx_item_t* items, int n, ctx_cb_t cb, void* arg) {
    if (n > CTX_MAX_ITEMS) n = CTX_MAX_ITEMS;
    int maxl = 0, maxk = 0;
    g_n = n;
    g_lx = 16;
    for (int i = 0; i < n; i++) {
        const char *l0 = items[i].label, *tab = strchr(l0, '\t');
        char name[64];
        kstrlcpy(name, l0, tab && (size_t)(tab - l0) < sizeof(name) ? (size_t)(tab - l0) + 1 : sizeof(name));
        kstrlcpy(g_label[i], tr(name), sizeof(g_label[i]));
        tr_key(tab ? tab + 1 : "", g_key[i], sizeof(g_key[i]));
        g_chk[i] = items[i].disabled & CTX_CHECK;
        if (g_chk[i]) g_lx = 30;
        g_id[i] = items[i].id;
        g_dis[i] = items[i].disabled & 1;
        int l = gfx_text_width(g_label[i]);
        if (l > maxl) maxl = l;
        l = gfx_text_width(g_key[i]);
        if (l > maxk) maxk = l;
    }
    g_w = g_lx + maxl + 24 + (maxk ? maxk + 14 : 0);
    if (g_w < 140) g_w = 140;
    g_h = PAD * 2;
    for (int i = 0; i < n; i++) g_h += is_sep(i) ? SEP_H : ITEM_H;
    const fb_info_t* fi = fb_info();
    int sw = fi ? (int)fi->width : 800, sh = fi ? (int)fi->height : 600;
    if (x + g_w > sw) x = sw - g_w;
    if (y + g_h > sh) y = y - g_h > 0 ? y - g_h : sh - g_h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    g_x = x;
    g_y = y;
    g_cb = cb;
    g_arg = arg;
    g_hover = -1;
    g_open = 1;
    g_gen++;
}

void ctxmenu_close(void) {
    if (!g_open) return;
    g_open = 0;
    g_gen++;
}

int ctxmenu_is_open(void) { return g_open; }

static int item_at(int mx, int my) {
    if (mx < g_x || mx >= g_x + g_w) return -1;
    for (int i = 0; i < g_n; i++) {
        int y = item_y(i), h = is_sep(i) ? SEP_H : ITEM_H;
        if (my >= y && my < y + h) return is_sep(i) ? -1 : i;
    }
    return -1;
}

int ctxmenu_click(int mx, int my) {
    if (!g_open) return 0;
    int inside = mx >= g_x && mx < g_x + g_w && my >= g_y && my < g_y + g_h;
    int i = item_at(mx, my);
    if (inside && (i < 0 || g_dis[i])) return 1;     /* a separator / greyed item: stay open */
    ctx_cb_t cb = g_cb;
    void* arg = g_arg;
    ctxmenu_close();
    if (i >= 0 && cb) cb(g_id[i], arg);
    return 1;
}

void ctxmenu_hover(int mx, int my) {
    if (!g_open) return;
    int i = item_at(mx, my);
    if (i >= 0 && g_dis[i]) i = -1;
    if (i != g_hover) { g_hover = i; g_gen++; }
}

void ctxmenu_draw(void) {
    if (!g_open) return;
    /* a soft shadow, a rounded panel with a hairline edge */
    gfx_soft_shadow(g_x, g_y, g_w, g_h, 8, 12, 3, 110);
    gfx_round_frame(g_x, g_y, g_w, g_h, 8, TC(0x232A35), TC(0x3E4757));
    for (int i = 0; i < g_n; i++) {
        int y = item_y(i);
        if (is_sep(i)) {
            gfx_fill_rect(g_x + 10, y + 3, g_w - 20, 1, TC(0x353D4A));
            continue;
        }
        uint32_t bg = (i == g_hover) ? TC(0x34405A) : TC(0x232A35);
        if (i == g_hover) gfx_round_rect(g_x + 4, y, g_w - 8, ITEM_H, 5, bg);
        uint32_t fg = g_dis[i] ? TC(0x707A88) : TC(0xE8EEF6);
        if (g_chk[i]) { gfx_line_aa16((g_x + 14) * 16, (y + 10) * 16, (g_x + 17) * 16, (y + 13) * 16, fg); gfx_line_aa16((g_x + 17) * 16, (y + 13) * 16, (g_x + 23) * 16, (y + 6) * 16, fg); }
        gfx_draw_text(g_x + g_lx, y + 6, g_label[i], fg, bg);
        if (g_key[i][0]) gfx_draw_text(g_x + g_w - 16 - gfx_text_width(g_key[i]), y + 6, g_key[i], g_dis[i] ? fg : TC(0x98A4B5), bg);
    }
}

/* Up / Down choose, Enter (or Space, Right) does it, Esc (or Left) closes */
int ctxmenu_key(int code) {
    if (!g_open) return 0;
    if (code == KB_UP || code == KB_DOWN || code == KB_TAB || code == KB_BACKTAB || code == KB_HOME || code == KB_END) {
        int dir = code == KB_UP || code == KB_BACKTAB || code == KB_END ? -1 : 1;
        int i = g_hover;
        if (code == KB_HOME) i = -1;
        if (code == KB_END) i = g_n;
        for (int k = 0; k < g_n; k++) {
            i += dir;
            if (i < 0) i = g_n - 1;
            if (i >= g_n) i = 0;
            if (!is_sep(i) && !g_dis[i]) break;
        }
        g_hover = i;
        g_gen++;
        return 1;
    }
    if (code == KB_ENTER || code == KB_SPACE || code == KB_RIGHT) {
        if (g_hover < 0 || is_sep(g_hover) || g_dis[g_hover]) return 1;
        ctx_cb_t cb = g_cb;
        void* arg = g_arg;
        int id = g_id[g_hover];
        ctxmenu_close();
        if (cb) cb(id, arg);
        return 1;
    }
    if (code == KB_ESC || code == KB_LEFT) { ctxmenu_close(); return 1; }
    return 1;                                       /* anything else: the menu keeps the keys */
}

uint32_t ctxmenu_signature(void) {
    return g_open ? (g_gen * 2654435761u ^ (uint32_t)(g_x << 16 | g_y) ^ (uint32_t)(g_hover + 2)) : 0;
}

int ctxmenu_contains(int mx, int my) {
    return g_open && mx >= g_x && mx < g_x + g_w && my >= g_y && my < g_y + g_h;
}

/* opened from the keyboard: the first item chosen */
void ctxmenu_select_first(void) {
    for (int i = 0; i < g_n; i++) if (!is_sep(i) && !g_dis[i]) { g_hover = i; g_gen++; return; }
}
