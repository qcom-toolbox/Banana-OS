/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The on-screen keyboard (osk.h). */
#include "osk.h"
#include "font.h"
#include "gfx.h"
#include "i18n.h"
#include "kblayouts.h"
#include "keyboard.h"
#include "kstring.h"
#include "settings.h"
#include "theme.h"
#include "timer.h"
#include "touchscreen.h"
#include "utf8.h"

/* ── its keys ── set-1 scancodes; widths in quarters of a key, 60 a row */
enum { CHAR, KEY, EXT, MOD, CAPS, ESC, MOVE, HIDE, NAME };
typedef struct { uint8_t sc, w, kind; const char* face; } okey_t;
enum { M_SHIFT, M_CTRL, M_ALT, M_ALTGR, MODS };
static const struct { uint8_t sc, ext; } MOD_SC[MODS] = { { 0x2A, 0 }, { 0x1D, 0 }, { 0x38, 0 }, { 0x38, 1 } };

#define C(sc) { sc, 4, CHAR, 0 }
static const okey_t ROWS[][16] = {
    { { 0x01, 5, ESC, "Esc" }, { 0, 45, NAME, 0 }, { 0, 5, MOVE, 0 }, { 0, 5, HIDE, 0 } },
    { C(0x29), C(0x02), C(0x03), C(0x04), C(0x05), C(0x06), C(0x07), C(0x08), C(0x09), C(0x0A), C(0x0B), C(0x0C), C(0x0D),
      { 0x0E, 8, KEY, "\xE2\x8C\xAB" } },
    { { 0x0F, 6, KEY, "\xE2\x87\xA5" }, C(0x10), C(0x11), C(0x12), C(0x13), C(0x14), C(0x15), C(0x16), C(0x17), C(0x18), C(0x19), C(0x1A), C(0x1B),
      { 0x53, 6, EXT, "\xE2\x8C\xA6" } },
    { { 0x3A, 7, CAPS, "\xE2\x87\xAA" }, C(0x1E), C(0x1F), C(0x20), C(0x21), C(0x22), C(0x23), C(0x24), C(0x25), C(0x26), C(0x27), C(0x28), C(0x2B),
      { 0x1C, 5, KEY, "\xE2\x86\xB5" } },
    { { M_SHIFT, 6, MOD, "\xE2\x87\xA7" }, C(0x56), C(0x2C), C(0x2D), C(0x2E), C(0x2F), C(0x30), C(0x31), C(0x32), C(0x33), C(0x34), C(0x35),
      { 0x48, 4, EXT, "\xE2\x86\x91" }, { M_SHIFT, 6, MOD, "\xE2\x87\xA7" } },
    { { M_CTRL, 7, MOD, "Ctrl" }, { M_ALT, 6, MOD, "Alt" }, { 0x39, 29, KEY, "" }, { M_ALTGR, 6, MOD, "AltGr" },
      { 0x4B, 4, EXT, "\xE2\x86\x90" }, { 0x50, 4, EXT, "\xE2\x86\x93" }, { 0x4D, 4, EXT, "\xE2\x86\x92" } },
};
#define NROWS ((int)(sizeof(ROWS) / sizeof(ROWS[0])))
#define GAP   4
#define FIRST_MS 450                         /* a key held: again after that, then every ... */
#define AGAIN_MS 45
#define TWICE_MS 400                         /* a modifier pressed twice: it stays */

static int      g_on, g_top, g_dirty;
static int      g_x, g_y, g_w, g_h, g_kh, g_sh;    /* where it is; a row's height, the first one's */
static int      g_mod[MODS];                 /* 0 up, 1 for one key, 2 until it is pressed again */
static uint32_t g_mod_ms;
static int      g_mod_last = -1;
static int      g_row = -1, g_col;           /* the key that is pressed */
static uint32_t g_next_ms;
static int      g_was_down, g_mine;
static int      g_by;                        /* who presses it: 0 the pointer, or a finger */
static int      g_sw, g_scrh;                /* the screen's size */
/* what the fingers did since the last look (written by the touchscreen's driver) */
static struct { int by, x, y; } g_touch[16];
static volatile uint32_t g_touch_in, g_touch_out;

/* a key of a real keyboard goes down, or up (the keyboard's own interrupt not in the middle of it) */
static void feed(int sc, int ext, int down) {
    uintptr_t fl;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(fl) :: "memory");
    if (ext) keyboard_feed_set1(0xE0);
    keyboard_feed_set1((uint8_t)(down ? sc : sc | 0x80));
    if (fl & 0x200) __asm__ volatile("sti" ::: "memory");
}

static void mod_set(int m, int v) {
    if (!g_mod[m] != !v) feed(MOD_SC[m].sc, MOD_SC[m].ext, v != 0);
    g_mod[m] = v;
}

/* ── what a key gives now ── */
static const kb_layout_desc_t* layout(void) {
    const char* name = keyboard_layout_name();
    for (int i = 0; i < kb_layout_count; i++) if (!strcmp(kb_layouts[i].name, name)) return &kb_layouts[i];
    return &kb_layouts[0];
}

static uint32_t gives(const kb_layout_desc_t* l, int sc, int shift, int altgr) {
    if (!l->keys) return altgr ? 0 : (uint8_t)keyboard_us_char(sc, shift);
    for (int i = 0; i < l->nkeys; i++) {
        const kb_key_t* k = &l->keys[i];
        if (k->sc == sc) return altgr ? (shift && k->sag ? k->sag : k->ag) : shift ? k->s : k->n;
    }
    return 0;
}

static int has_102nd(const kb_layout_desc_t* l) { return gives(l, 0x56, 0, 0) != 0; }

/* its capital is on Shift: one letter on the key, in the middle */
static int is_letter(uint32_t n, uint32_t s) { return n && !IS_DEAD(n) && n != s && keyboard_caps_flip(n) == s; }

static int g_button = -2;                    /* the setting: 1, 0, -1 none (-2: not read yet) */
int osk_button(void) {
    char v[8];
    if (g_button == -2) g_button = settings_get("osk_button", v, sizeof(v)) ? v[0] != '0' : -1;
    return g_button >= 0 ? g_button : tsc_found() > 0;
}
void osk_set_button(int on) {
    g_button = on != 0;
    settings_set("osk_button", on ? "1" : "0");
}

/* ── where it is ── */
int  osk_shown(void) { return g_on; }
int  osk_take_dirty(void) { int d = g_dirty; g_dirty = 0; return d; }
void osk_rect(int* x, int* y, int* w, int* h) { *x = g_x; *y = g_y; *w = g_on ? g_w : 0; *h = g_on ? g_h : 0; }
int  osk_bottom_h(void) { return g_on && !g_top ? g_h : 0; }

static void let_go(void) {
    if (g_row < 0) return;
    const okey_t* k = &ROWS[g_row][g_col];
    if (k->kind == CHAR || k->kind == KEY || k->kind == EXT || k->kind == ESC) {
        feed(k->sc, k->kind == EXT, 0);
        for (int m = 0; m < MODS; m++) if (g_mod[m] == 1) mod_set(m, 0);      /* (they were for this key) */
    } else if (k->kind == CAPS) feed(k->sc, 0, 0);
    g_row = -1;
    g_dirty = 1;
}

void osk_show(int on) {
    if (!g_on == !on) return;
    let_go();
    for (int m = 0; m < MODS; m++) mod_set(m, 0);
    g_on = on != 0;
    g_mod_last = -1;
    g_dirty = 1;
}

void osk_place(const fb_info_t* fi, int bar) {
    int sw = (int)fi->width, sh = (int)fi->height;
    g_sw = sw;
    g_scrh = sh;
    g_w = sw > 1120 ? 1120 : sw;
    g_kh = sh / 14;
    if (g_kh > 54) g_kh = 54;
    if (g_kh < 26) g_kh = 26;
    g_sh = g_kh < 34 ? 24 : 28;
    g_h = GAP + g_sh + (NROWS - 1) * (g_kh + GAP) + GAP + GAP;
    g_x = (sw - g_w) / 2;
    g_y = g_top ? 0 : sh - bar - g_h;
    if (g_y < 0) g_y = 0;
}

/* the key in row r, column c: 0 if there is none */
static int key_rect(const kb_layout_desc_t* l, int r, int c, int* x, int* y, int* w, int* h) {
    const okey_t* row = ROWS[r];
    int q = 0, wide = 0, no102 = !has_102nd(l);
    for (int i = 0; i <= c; i++) {
        if (i >= 16 || !row[i].w) return 0;
        q += wide;
        wide = row[i].w;
        if (no102 && r == 4) { if (i == 0) wide += 4; else if (row[i].sc == 0x56) wide = 0; }     /* (no such key: a longer Shift) */
    }
    if (!wide) return 0;
    int in = g_w - 2 * GAP;
    *x = g_x + GAP + q * in / 60;
    *w = g_x + GAP + (q + wide) * in / 60 - *x - GAP;
    *y = r ? g_y + GAP + g_sh + GAP + (r - 1) * (g_kh + GAP) : g_y + GAP;
    *h = r ? g_kh : g_sh;
    return 1;
}

static int key_at(int mx, int my, int* r, int* c) {
    const kb_layout_desc_t* l = layout();
    for (*r = 0; *r < NROWS; (*r)++)
        for (*c = 0; *c < 16 && ROWS[*r][*c].w; (*c)++) {
            int x, y, w, h;
            if (!key_rect(l, *r, *c, &x, &y, &w, &h)) continue;
            if (mx >= x - GAP / 2 && mx < x + w + GAP / 2 && my >= y - GAP / 2 && my < y + h + GAP / 2) return ROWS[*r][*c].kind != NAME;
        }
    return 0;
}

/* ── drawing ── */
static void face(int cx, int cy, int px, const char* s, uint32_t color) {
    int stride, w, h;
    uint32_t* t = fb_target(&stride, &w, &h);
    uint32_t n = (uint32_t)strlen(s);
    if (t) font_draw(t, stride, 0, 0, w, h, FONT_SANS, px, cx - font_text_width(FONT_SANS, px, s, n) / 2, cy + px * 36 / 100, s, n, color, 0);
}

static void face_cp(int cx, int cy, int px, uint32_t cp, uint32_t color) {
    char s[8];
    s[u8_encode(cp & 0xFFFF, s)] = 0;
    face(cx, cy, px, s, color);
}

void osk_draw(void) {
    if (!g_on) return;
    const kb_layout_desc_t* l = layout();
    uint32_t bg = TC(0x12161C), key = TC(0x2B3340), other = TC(0x1E242D), held = TC(0x3A7BD5), fg = TC(0xF2F5FA), dim = TC(0x9AA6B6);
    int shift = g_mod[M_SHIFT] != 0, altgr = g_mod[M_ALTGR] != 0, caps = keyboard_caps_lock();
    int px = g_kh * 42 / 100, small = px * 62 / 100 < 10 ? 10 : px * 62 / 100;
    gfx_fill_rect(g_x, g_y, g_w, g_h, bg);
    gfx_fill_rect(g_x, g_top ? g_y + g_h - 1 : g_y, g_w, 1, TC(0x434D5E));
    for (int r = 0; r < NROWS; r++)
        for (int c = 0; c < 16 && ROWS[r][c].w; c++) {
            const okey_t* k = &ROWS[r][c];
            int x, y, w, h;
            if (!key_rect(l, r, c, &x, &y, &w, &h)) continue;
            int cx = x + w / 2, cy = y + h / 2;
            if (k->kind == NAME) { face(cx, cy, 13, _(l->label), dim); continue; }
            int down = (r == g_row && c == g_col) || (k->kind == MOD && g_mod[k->sc]) || (k->kind == CAPS && caps);
            uint32_t color = down ? 0x00FFFFFFu : fg;
            gfx_round_rect(x, y, w, h, 5, down ? held : k->kind == CHAR || k->sc == 0x39 ? key : other);
            if (k->kind == MOD && g_mod[k->sc] == 2) gfx_fill_rect(x + 8, y + h - 5, w - 16, 2, 0x00FFFFFFu);      /* (it stays) */
            if (k->kind == MOVE) gfx_chevron(cx, cy, 0, g_top ? 1 : -1, 10, color);
            else if (k->kind == HIDE) face(cx, cy, 15, "\xC3\x97", color);
            else if (k->kind == CHAR) {
                uint32_t n = gives(l, k->sc, 0, 0), s = gives(l, k->sc, 1, 0), a = gives(l, k->sc, shift, 1);
                if (altgr) { if (a) face_cp(cx, cy, px, a, color); continue; }
                int letter = is_letter(n, s);
                uint32_t v = shift ? s : n;
                if (caps && !IS_DEAD(v)) v = keyboard_caps_flip(v);
                if (v) face_cp(letter ? cx : cx - w / 8, cy + (letter ? 0 : h / 10), px, v, color);
                if (!letter && !shift && s) face_cp(x + w * 3 / 4, y + h / 4, small, s, down ? color : dim);
                if (a && !shift) face_cp(x + w * 3 / 4, y + h * 3 / 4, small, a, down ? color : dim);
            } else {
                char name[16];
                kstrlcpy(name, k->face, sizeof(name));
                if (k->kind == MOD && k->sc == M_CTRL) { tr_key("Ctrl+", name, sizeof(name)); if (strchr(name, '+')) *strchr(name, '+') = 0; }
                face(cx, cy, (uint8_t)name[0] >= 0x80 ? px * 5 / 4 : k->kind == ESC ? 13 : px * 75 / 100, name, color);
            }
        }
}

/* ── the pointer ── */
static void press(int r, int c) {
    const okey_t* k = &ROWS[r][c];
    uint32_t now = timer_ms();
    g_row = r;
    g_col = c;
    g_next_ms = now + FIRST_MS;
    g_dirty = 1;
    if (k->kind != MOD) g_mod_last = -1;
    switch (k->kind) {
    case CHAR: case KEY: case ESC: case CAPS: feed(k->sc, 0, 1); break;
    case EXT: feed(k->sc, 1, 1); break;
    case MOD: {
        int twice = g_mod_last == k->sc && g_mod[k->sc] == 1 && now - g_mod_ms < TWICE_MS;
        mod_set(k->sc, twice ? 2 : g_mod[k->sc] ? 0 : 1);
        g_mod_last = k->sc;
        g_mod_ms = now;
        break;
    }
    case MOVE: g_row = -1; g_top = !g_top; break;
    case HIDE: g_row = -1; osk_show(0); break;
    default: break;
    }
}

/* held: again and again, as a keyboard does */
static void again(void) {
    if (g_row < 0 || (int32_t)(timer_ms() - g_next_ms) < 0) return;
    const okey_t* k = &ROWS[g_row][g_col];
    if (k->kind == CHAR || k->kind == KEY || k->kind == EXT) feed(k->sc, k->kind == EXT, 1);
    g_next_ms = timer_ms() + AGAIN_MS;
}

static void touched(int by, int x, int y) {
    uint32_t in = g_touch_in;
    if (in - g_touch_out >= sizeof(g_touch) / sizeof(g_touch[0])) return;
    g_touch[in % (sizeof(g_touch) / sizeof(g_touch[0]))].by = by;
    g_touch[in % (sizeof(g_touch) / sizeof(g_touch[0]))].x = x;
    g_touch[in % (sizeof(g_touch) / sizeof(g_touch[0]))].y = y;
    __atomic_store_n(&g_touch_in, in + 1, __ATOMIC_RELEASE);
}

int osk_touch(int x, int y) {
    static int number;
    if (!g_on || !g_sw) return 0;
    x = (int)((int64_t)x * (g_sw - 1) / 65535);
    y = (int)((int64_t)y * (g_scrh - 1) / 65535);
    if (x < g_x || x >= g_x + g_w || y < g_y || y >= g_y + g_h) return 0;
    number = number % 1000000 + 1;
    touched(number, x, y);
    return number;
}
void osk_lift(int finger) { touched(-finger, 0, 0); }

static void fingers(void) {
    while (g_touch_out != __atomic_load_n(&g_touch_in, __ATOMIC_ACQUIRE)) {
        int r, c, by = g_touch[g_touch_out % 16].by, x = g_touch[g_touch_out % 16].x, y = g_touch[g_touch_out % 16].y;
        g_touch_out++;
        if (by < 0) { if (g_by == -by) { let_go(); g_by = 0; } }
        else if (g_on && key_at(x, y, &r, &c)) { let_go(); g_by = by; press(r, c); }
    }
}

int osk_mouse(int x, int y, int down) {
    fingers();
    if (!g_on) { g_was_down = down; if (!down) g_mine = 0; return g_mine; }
    int edge = down && !g_was_down;
    g_was_down = down;
    if (!down) { if (!g_by) let_go(); again(); g_mine = 0; return 0; }
    if (edge) {
        int r, c;
        g_mine = x >= g_x && x < g_x + g_w && y >= g_y && y < g_y + g_h;
        if (g_mine && key_at(x, y, &r, &c)) { let_go(); g_by = 0; press(r, c); }
    } else again();
    return g_mine;
}
