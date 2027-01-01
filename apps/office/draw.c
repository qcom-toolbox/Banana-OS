/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What draws the office programs' windows (parts.h) and the printing one's
 * (../printgui): text, boxes, a line to type in; the names of keys and files. */
#include "parts.h"
#include "font.h"
#include "kbnav.h"

int       W, H;
uint32_t* PX;
uint32_t  g_gen = 1;
int       g_mx, g_my;
char      g_say[240];
int       g_say_bad;
void say(const char* s, int bad) { snprintf(g_say, sizeof(g_say), "%s", s ? s : ""); g_say_bad = bad; g_gen++; }

/* ── text ── */
static int face(int bold) { return bold ? FONT_SANS_BOLD : FONT_SANS; }
static int ascent(int px, int* line) {
    static int a[256], l[256];
    int i = px & 255;
    if (!l[i]) font_metrics(FONT_SANS, px, &a[i], NULL, &l[i]);
    if (line) *line = l[i];
    return a[i];
}
int text_h(int px) { int l; ascent(px, &l); return l; }
int text_up(int px) { return ascent(px, NULL); }
int text_n(const char* s, int n, int font, int px) {                 /* (each measure is a system call: the last ones are kept) */
    static struct { uint64_t key; int w; } kept[4096];
    uint64_t h = 1469598103934665603ull ^ (uint64_t)(px * 8 + font);
    if (n <= 0) return 0;
    for (int i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 1099511628211ull;
    h |= 1;
    int i = (int)(h >> 40) & 4095;
    if (kept[i].key != h) { kept[i].w = font_text_width(font, px, s, (uint32_t)n); kept[i].key = h; }
    return kept[i].w;
}
int text_w(const char* s, int bold, int px) { return text_n(s, (int)strlen(s), face(bold), px); }
void text_foot(int x, int base, int x0, int y0, int x1, int y1, const char* s, int n, int font, int italic, int px, uint32_t color) {
    x0 = most(x0, 0); y0 = most(y0, 0); x1 = least(x1, W); y1 = least(y1, H);
    if (n <= 0 || x0 >= x1 || y0 >= y1) return;
    if (!italic) { font_draw(PX, W, x0, y0, x1, y1, font, px, x, base, s, (uint32_t)n, color, 0); return; }
    /* (the fonts have no slanted face: it is drawn in strips, each a little further to the right) */
    for (int top = base - ascent(px, NULL), end = top + text_h(px) + 2; top < end; top += 3)
        if (top + 3 > y0 && top < y1) font_draw(PX, W, x0, most(top, y0), x1, least(top + 3, y1), font, px, x + (base - top - 1) / 4, base, s, (uint32_t)n, color, 0);
}
void text_at(int x, int y, int x0, int y0, int x1, int y1, const char* s, int bold, int italic, int px, uint32_t color) {
    text_foot(x, y + ascent(px, NULL), x0, y0, x1, y1, s, (int)strlen(s), face(bold), italic, px, color);
}
void box(int x0, int y0, int x1, int y1, uint32_t c) {
    x0 = most(x0, 0); y0 = most(y0, 0); x1 = least(x1, W); y1 = least(y1, H);
    if (x1 > x0 && y1 > y0) gfx_fill_rect(x0, y0, x1 - x0, y1 - y0, c);
}
void shade(int x0, int y0, int x1, int y1, uint32_t c, int alpha) {
    x0 = most(x0, 0); y0 = most(y0, 0); x1 = least(x1, W); y1 = least(y1, H);
    if (x1 > x0 && y1 > y0) gfx_blend_rect(x0, y0, x1 - x0, y1 - y0, c, alpha);
}
void ln(int x0, int y0, int x1, int y1, uint32_t c) { gfx_line_aa16(x0 * 16 + 8, y0 * 16 + 8, x1 * 16 + 8, y1 * 16 + 8, c); }
void letter(int x, int y, const char* s, int bold, int italic, int px, uint32_t c) { text_at(x + (16 - text_w(s, bold, px)) / 2, y + (16 - text_h(px)) / 2, 0, 0, W, H, s, bold, italic, px, c); }

/* ── a line of text to type in ── */
void field_set(field_t* f, const char* s) { snprintf(f->t, sizeof(f->t), "%s", s); f->cur = (int)strlen(f->t); f->all = 1; g_gen++; }
void field_key(field_t* f, int k) {
    int n = (int)strlen(f->t), p = f->cur;
#define BACK(i) do i--; while (i > 0 && ((unsigned char)f->t[i] & 0xC0) == 0x80)
#define NEXT(i) do i++; while (i < n && ((unsigned char)f->t[i] & 0xC0) == 0x80)
    g_gen++;
    if (k == 1) { f->all = 1; return; }
    if (k == 3) { __banana->clipboard_set(f->t, (unsigned long)n); return; }
    if (f->all && (k == '\b' || k == 127 || k == BANANA_KEY_DELETE || k == 22 || (k >= 32 && k < 256))) { f->t[0] = 0; n = p = f->cur = 0; if (k < 32 || k == 127 || k > 255) { f->all = 0; if (k != 22) return; } }
    f->all = 0;
    switch (k) {
    case BANANA_KEY_LEFT: if (p) BACK(p); break;
    case BANANA_KEY_RIGHT: if (p < n) NEXT(p); break;
    case BANANA_KEY_HOME: p = 0; break;
    case BANANA_KEY_END: p = n; break;
    case '\b': case 127: if (p) { int q = p; BACK(p); memmove(f->t + p, f->t + q, (size_t)(n - q) + 1); } break;
    case BANANA_KEY_DELETE: if (p < n) { int q = p; NEXT(q); memmove(f->t + p, f->t + q, (size_t)(n - q) + 1); } break;
    case 22: {
        unsigned long l = 0;
        const char* c = __banana->clipboard_get(&l);
        for (unsigned long i = 0; c && i < l && n < (int)sizeof(f->t) - 1 && c[i] != '\n' && c[i] != '\r'; i++, n++) { memmove(f->t + p + 1, f->t + p, (size_t)(n - p) + 1); f->t[p++] = c[i]; }
        break;
    }
    default: if (k >= 32 && k < 256 && n < (int)sizeof(f->t) - 1) { memmove(f->t + p + 1, f->t + p, (size_t)(n - p) + 1); f->t[p++] = (char)k; }
    }
    f->cur = p;
}
void field_draw(const field_t* f, int x, int y, int w, int h, int on) {
    gfx_round_frame(x, y, w, h, 5, C_FIELD, on ? C_SEL : C_EDGE);
    char t[sizeof(f->t)];
    memcpy(t, f->t, sizeof(t));
    t[f->cur] = 0;
    int cx = text_w(t, 0, 13), off = cx > w - 16 ? cx - (w - 16) : 0, ty = y + (h - text_h(13)) / 2;
    if (on && f->all && *f->t) box(x + 6, ty, least(x + 8 + text_w(f->t, 0, 13), x + w - 4), ty + text_h(13), gfx_mix(C_FIELD, C_SEL, 130));
    text_at(x + 7 - off, ty, x + 5, y, x + w - 5, y + h, f->t, 0, 0, 13, C_INK);
    if (on && !f->all) box(x + 7 - off + cx, ty, x + 8 - off + cx, ty + text_h(13), C_INK);
}

/* ── keys' and files' names ── */
int kb(int k, int mods) {
    switch (k) {
    case BANANA_KEY_UP: return KB_UP;
    case BANANA_KEY_DOWN: return KB_DOWN;
    case BANANA_KEY_LEFT: return KB_LEFT;
    case BANANA_KEY_RIGHT: return KB_RIGHT;
    case BANANA_KEY_HOME: return KB_HOME;
    case BANANA_KEY_END: return KB_END;
    case BANANA_KEY_PGUP: return KB_PGUP;
    case BANANA_KEY_PGDN: return KB_PGDN;
    case BANANA_KEY_DELETE: return KB_DEL;
    case '\r': case '\n': return KB_ENTER;
    case '\t': return mods & BANANA_MOD_SHIFT ? KB_BACKTAB : KB_TAB;
    case 27: return KB_ESC;
    }
    return 0;
}
const char* base(const char* p) { const char* s = strrchr(p, '/'); return s ? s + 1 : p; }
int ends(const char* p, const char* e) { size_t a = strlen(p), b = strlen(e); return a >= b && !strcasecmp(p + a - b, e); }
