/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "font.h"
#include "kstring.h"
#include "gfx.h"
#include "fb.h"
#include "font8x8.h"
#include "utf8.h"

static int g_ok = 0;

void gfx_init(void) {
    g_ok = fb_available();
}

int gfx_available(void) {
    return g_ok;
}

void gfx_clear(uint32_t rgb) {
    if (!g_ok) return;
    const fb_info_t* fi = fb_info();
    fb_fill_rect(0, 0, (int)fi->width, (int)fi->height, rgb);
}

void gfx_fill_rect(int x, int y, int w, int h, uint32_t rgb) {
    if (!g_ok) return;
    fb_fill_rect(x, y, w, h, rgb);
}

/* the 8x8 bitmap of a character: ASCII and Latin-1 have one (NULL: none) */
static const uint8_t* bitmap_of(uint32_t cp) {
    if (cp < 0x80) return font8x8_basic[cp];
    if (cp >= 0xA0 && cp <= 0xFF) return font8x8_latin1[cp - 0xA0];
    return NULL;
}

/* a wide character (an emoji): as tall as its cells - an emoji's ink is
 * about one em, square, so it fills the two cells' width too - its
 * baseline where that ink sits centred in them */
static int wide_px(int h) { return h < 6 ? 6 : h + h / 8; }
static int wide_base(int y, int h, int px) { return y + h / 2 + px * 3 / 8; }

/* a character the 8x8 font has not, drawn with DejaVu Sans Mono into the
 * w x h cell at (x, y) (its background already filled; for a wide
 * character - an emoji, CJK - w spans both its cells): 0 if there is no
 * such font, or it has nothing to draw */
static int ttf_cell(int x, int y, int w, int h, uint32_t cp, uint32_t fg) {
    if (!font_available(FONT_MONO) || cp < 0x20 || cp == 0xFFFF) return 0;
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    if (!t) return 0;
    char u[4];
    uint32_t n = (uint32_t)u8_encode(cp, u);
    int px = h * 13 / 8, a, d, wide = gfx_char_cols(cp) == 2;
    if (wide) px = wide_px(h);
    int adv = font_text_width(FONT_MONO, px, u, n);
    if (adv > w + 1) {                            /* still wider than its cells: smaller, to fit */
        px = px * w / adv;
        if (px < 6) px = 6;
        adv = font_text_width(FONT_MONO, px, u, n);
    }
    font_metrics(FONT_MONO, px, &a, &d, NULL);
    int base = wide ? wide_base(y, h, px) : y + (h - (a + d)) / 2 + a;
    font_draw(t, stride, x, y, x + w, y + h, FONT_MONO, px, x + (w - adv) / 2, base, u, n, fg, 0);
    return 1;
}

void gfx_draw_char(int x, int y, char c, uint32_t fg, uint32_t bg) { gfx_draw_char_cp(x, y, (uint8_t)c, fg, bg); }

void gfx_draw_char_cp(int x, int y, uint32_t cp, uint32_t fg, uint32_t bg) {
    if (!g_ok) return;
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    if (!t) return;
    if (cp >= 0x80 && cp < 0xA0) cp = '?';

    /* Blank cells (most of any terminal) are a plain fill. */
    if (cp == ' ' || cp == 0 || cp == 0xA0) { fb_fill_rect(x, y, 8, 8, bg); return; }
    const uint8_t* glyph = bitmap_of(cp);
    if (!glyph) {                               /* (beyond Latin-1: the TrueType font, else '?') */
        int cw = 8 * gfx_char_cols(cp);         /* (a wide character: two cells, full size) */
        fb_fill_rect(x, y, cw, 8, bg);
        if (ttf_cell(x, y, cw, 8, cp, fg)) return;
        glyph = font8x8_basic['?'];
    }

    /* Clip once per glyph, then write rows straight into the target
     * instead of 64 bounds-checked fb_putpixel() calls. */
    int gx0 = x < 0 ? -x : 0, gx1 = (x + 8 > tw) ? tw - x : 8;
    int gy0 = y < 0 ? -y : 0, gy1 = (y + 8 > th) ? th - y : 8;
    if (gx0 >= gx1 || gy0 >= gy1) return;
    for (int gy = gy0; gy < gy1; gy++) {
        uint8_t row = glyph[gy];
        uint32_t* p = t + (uint32_t)(y + gy) * (uint32_t)stride + (uint32_t)x;
        for (int gx = gx0; gx < gx1; gx++) p[gx] = (row & (1u << gx)) ? fg : bg;
    }
}

void gfx_draw_char_scaled(int x, int y, int scale, char c, uint32_t fg, uint32_t bg) {
    gfx_draw_char_scaled_cp(x, y, scale, (uint8_t)c, fg, bg);
}

void gfx_draw_char_scaled_cp(int x, int y, int scale, uint32_t cp, uint32_t fg, uint32_t bg) {
    if (!g_ok) return;
    if (scale <= 1) { gfx_draw_char_cp(x, y, cp, fg, bg); return; }

    if (cp >= 0x80 && cp < 0xA0) cp = '?';
    const uint8_t* glyph = bitmap_of(cp);
    if (!glyph) {
        int cw = 8 * scale * gfx_char_cols(cp);
        fb_fill_rect(x, y, cw, 8 * scale, bg);
        if (ttf_cell(x, y, cw, 8 * scale, cp, fg)) return;
        glyph = font8x8_basic['?'];
    }

    for (int gy = 0; gy < 8; gy++) {
        uint8_t row = glyph[gy];
        for (int gx = 0; gx < 8; gx++) {
            uint32_t col = (row & (1u << gx)) ? fg : bg;
            int px = x + gx * scale;
            int py = y + gy * scale;
            fb_fill_rect(px, py, scale, scale, col);
        }
    }
}

/* ── smooth UI text: DejaVu Sans Mono, one glyph per 8-pixel cell (so every
 * layout made for the 8x8 font still fits), UTF-8 aware ── */
static int g_smooth = 1;

void gfx_set_smooth_text(int on) { g_smooth = on; }
int  gfx_smooth_text(void) { return g_smooth && font_available(FONT_MONO); }

/* a proportional interface font (DejaVu Sans, the default, or one the user
 * installed): text is drawn at its own width, not a glyph per cell */
static int prop_ui(void) { return gfx_smooth_text() && font_ui() != FONT_MONO; }

/* the interface font's line: its baseline in an 8 * scale row at y */
static int prop_base(int y, int scale, int px) {
    int a, d;
    font_metrics(FONT_UI, px, &a, &d, NULL);
    return y + (8 * scale - (a + d)) / 2 + a + scale;
}

/* proportional text: the background under it is filled as wide as the text,
 * the glyphs at their own
 * advance */
static void prop_text(int x, int y, int scale, const char* s, uint32_t fg, uint32_t bg) {
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    if (!t) return;
    int cell = 8 * scale, px = 13 * scale;
    const char* e = s + strlen(s);
    while (s < e) {
        const char* line_end = s;
        while (line_end < e && *line_end != '\n') line_end++;
        int w = font_text_width(FONT_UI, px, s, (uint32_t)(line_end - s));
        fb_fill_rect(x, y, w + 1, cell, bg);           /* (just the text: not the cells it would have had) */
        if (line_end > s) font_draw(t, stride, 0, 0, tw, th, FONT_UI, px, x, prop_base(y, scale, px), s, (uint32_t)(line_end - s), fg, 0);
        s = line_end;
        if (s < e && *s == '\n') { s++; y += cell; }
    }
}

int gfx_text_width(const char* s) {
    if (!s) return 0;
    int len = (int)strlen(s);
    if (prop_ui()) return font_text_width(FONT_UI, 13, s, (uint32_t)len);
    int n = 0;
    for (const char* q = s; q < s + len; ) n += gfx_char_cols(utf8_next(&q, s + len));
    return n * 8;
}

int gfx_text_width_n(const char* s, int n) {
    if (!s || n <= 0) return 0;
    if (prop_ui()) return font_text_width(FONT_UI, 13, s, (uint32_t)n);
    int c = 0;
    for (const char* q = s; q < s + n; ) c += gfx_char_cols(utf8_next(&q, s + n));
    return c * 8;
}

int gfx_text_fit(const char* s, int max_w) {
    if (!s || max_w <= 0) return 0;
    int len = (int)strlen(s);
    if (prop_ui()) return (int)font_fit(FONT_UI, 13, s, (uint32_t)len, max_w);
    int cells = 0;
    const char* q = s;
    while (q < s + len) {
        const char* p = q;
        int c = gfx_char_cols(utf8_next(&q, s + len));
        if ((cells + c) * 8 > max_w) return (int)(p - s);
        cells += c;
    }
    return len;
}

void gfx_draw_text_clip(int x, int y, const char* s, int max_w, uint32_t fg, uint32_t bg) {
    if (!s || max_w <= 0) return;
    int len = (int)strlen(s);
    if (gfx_text_width(s) <= max_w) { gfx_draw_text(x, y, s, fg, bg); return; }
    int dots = gfx_text_width("..");
    int n = gfx_text_fit(s, max_w - dots);
    char buf[256];
    if (n > (int)sizeof(buf) - 3) n = (int)sizeof(buf) - 3;
    if (n > len) n = len;
    memcpy(buf, s, (uint32_t)n);
    buf[n] = '.'; buf[n + 1] = '.'; buf[n + 2] = 0;
    gfx_draw_text(x, y, buf, fg, bg);
}

/* cell: 8 * scale; the glyphs are a little taller than the cell, centered on it */
static void cell_text(int x, int y, int scale, const char* s, uint32_t fg, uint32_t bg, int face) {
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    if (!t) return;
    int cell = 8 * scale, px = 13 * scale, base = y + 8 * scale;
    if (face != FONT_MONO && !(face == FONT_UI && font_ui() == FONT_MONO)) {   /* another font: its baseline where Mono's would be */
        int a, d;
        font_metrics(face, px, &a, &d, NULL);
        base = y + (cell - (a + d)) / 2 + a + scale;
    }
    const char* e = s + strlen(s);
    int cx = x;
    while (s < e) {
        const char* start = s;
        const char* line_end = s;
        while (line_end < e && *line_end != '\n') line_end++;
        int n = 0;
        for (const char* q = start; q < line_end; ) n += gfx_char_cols(utf8_next(&q, line_end));
        fb_fill_rect(cx, y, n * cell, cell, bg);
        while (s < line_end) {
            const char* g = s;
            uint32_t cp = utf8_next(&s, line_end);
            int cells = gfx_char_cols(cp);      /* (an emoji or CJK character: two) */
            if (cp != ' ' && cells) {
                int adv = font_text_width(face, px, g, (uint32_t)(s - g));
                font_draw(t, stride, 0, 0, tw, th, face, px, cx + (cell * cells - adv) / 2, base, g, (uint32_t)(s - g), fg, 0);
            }
            cx += cell * cells;
        }
        if (s < e && *s == '\n') { s++; cx = x; y += cell; base += cell; }
    }
}

static void smooth_text(int x, int y, int scale, const char* s, uint32_t fg, uint32_t bg) {
    if (prop_ui()) { prop_text(x, y, scale, s, fg, bg); return; }
    cell_text(x, y, scale, s, fg, bg, FONT_UI);
}

/* text a glyph per 8 * scale cell, the way the interface drew it before the
 * proportional font: icons drawn with a letter keep their look */
void gfx_draw_text_cells(int x, int y, int scale, const char* s, uint32_t fg, uint32_t bg) {
    if (!g_ok || !s) return;
    if (scale < 1) scale = 1;
    if (gfx_smooth_text()) { cell_text(x, y, scale, s, fg, bg, font_ui() == FONT_SANS ? FONT_MONO : FONT_UI); return; }
    int cx = x, len = (int)strlen(s), step = 8 * scale;
    for (int i = 0; i < len; ) {
        if (s[i] == '\n') { cx = x; y += step; i++; continue; }
        uint32_t cp = u8_decode(s, len, &i);
        int cells = gfx_char_cols(cp);
        if (!cells) continue;
        gfx_draw_char_scaled_cp(cx, y, scale, cp, fg, bg);
        cx += step * cells;
    }
}

/* ── the text size: Terminal and Notepad cells, desktop icon names ── */
static int g_tsize = 1;          /* Large: smooth 9x16 cells (Normal is the 8x8 bitmap font) */
/* per size: the smooth cell (w, h, pixels per em), the classic one (w, h,
 * x and y scale of the 8x8 glyphs), the icon names' size */
static const struct { int sw, sh, px, cw, ch, sx, sy, label; const char* name; } TSIZE[GFX_TEXT_SIZES] = {
    {  8,  8, 13,  8,  8, 1, 1, 12, "Normal" },
    {  9, 16, 14,  8, 16, 1, 2, 13, "Large" },
    { 11, 20, 17, 16, 16, 2, 2, 14, "Larger" },
    { 14, 26, 22, 16, 24, 2, 3, 15, "Huge" },
};

void gfx_set_text_size(int size) { g_tsize = size < 0 ? 0 : size >= GFX_TEXT_SIZES ? GFX_TEXT_SIZES - 1 : size; }
int  gfx_text_size(void) { return g_tsize; }
const char* gfx_text_size_name(int size) { return size >= 0 && size < GFX_TEXT_SIZES ? TSIZE[size].name : ""; }
int  gfx_cell_w(void) { return gfx_smooth_text() ? TSIZE[g_tsize].sw : TSIZE[g_tsize].cw; }
int  gfx_cell_h(void) { return gfx_smooth_text() ? TSIZE[g_tsize].sh : TSIZE[g_tsize].ch; }
int  gfx_label_px(void) { return TSIZE[g_tsize].label; }

void gfx_draw_cell_char(int x, int y, char c, uint32_t fg, uint32_t bg) { gfx_draw_cell_cp(x, y, (uint8_t)c, fg, bg); }

int gfx_char_cols(uint32_t cp) { return u8_wcwidth(cp); }

void gfx_draw_cell_cp(int x, int y, uint32_t cp, uint32_t fg, uint32_t bg) {
    if (!g_ok) return;
    if (g_tsize == 0) { gfx_draw_char_cp(x, y, cp, fg, bg); return; }     /* the classic 8x8 cells */
    int cw = gfx_cell_w(), ch = gfx_cell_h();
    if (gfx_char_cols(cp) == 2) cw *= 2;       /* a wide character fills two cells */
    fb_fill_rect(x, y, cw, ch, bg);
    if (cp == ' ' || cp == 0 || cp == 0xA0) return;
    if (cp >= 0x80 && cp < 0xA0) cp = '?';
    if (gfx_smooth_text()) {
        int stride, tw, th;
        uint32_t* t = fb_target(&stride, &tw, &th);
        if (!t) return;
        char u[4];
        uint32_t n = (uint32_t)u8_encode(cp, u);
        int px = TSIZE[g_tsize].px, a, d, wide = gfx_char_cols(cp) == 2;
        /* cells want a fixed-width font: the interface's own unless it is
         * the proportional default, then DejaVu Sans Mono */
        int face = font_ui() == FONT_SANS ? FONT_MONO : FONT_UI;
        if (wide) px = wide_px(ch);
        int adv = font_text_width(face, px, u, n);
        if (adv > cw + 2) {                       /* still wider than its cells: smaller, to fit */
            px = px * (cw + 2) / adv;
            if (px < 6) px = 6;
            adv = font_text_width(face, px, u, n);
        }
        font_metrics(face, px, &a, &d, NULL);
        font_draw(t, stride, x, y, x + cw + 2, y + ch, face, px, x + (cw - adv) / 2, wide ? wide_base(y, ch, px) : y + (ch - (a + d)) / 2 + a, u, n, fg, 0);
        return;
    }
    const uint8_t* glyph = bitmap_of(cp);
    if (!glyph) {
        if (ttf_cell(x, y, cw, ch, cp, fg)) return;
        glyph = font8x8_basic['?'];
    }
    int sx = TSIZE[g_tsize].sx, sy = TSIZE[g_tsize].sy;
    int ox = x + (cw - 8 * sx) / 2, oy = y + (ch - 8 * sy) / 2;
    for (int gy = 0; gy < 8; gy++)
        for (int gx = 0; gx < 8; gx++)
            if (glyph[gy] & (1u << gx)) fb_fill_rect(ox + gx * sx, oy + gy * sy, sx, sy, fg);
}

void gfx_draw_text(int x, int y, const char* s, uint32_t fg, uint32_t bg) {
    if (!g_ok || !s) return;
    if (gfx_smooth_text()) { smooth_text(x, y, 1, s, fg, bg); return; }
    int cx = x, len = (int)strlen(s);
    for (int i = 0; i < len; ) {
        if (s[i] == '\n') { cx = x; y += 8; i++; continue; }
        uint32_t cp = u8_decode(s, len, &i);
        int cells = gfx_char_cols(cp);
        if (!cells) continue;
        gfx_draw_char_cp(cx, y, cp, fg, bg);      /* (a whole UTF-8 character a cell, a wide one two) */
        cx += 8 * cells;
    }
}

void gfx_draw_text_scaled(int x, int y, int scale, const char* s, uint32_t fg, uint32_t bg) {
    if (!g_ok || !s) return;
    if (scale <= 1) { gfx_draw_text(x, y, s, fg, bg); return; }
    if (gfx_smooth_text()) { smooth_text(x, y, scale, s, fg, bg); return; }
    int cx = x, len = (int)strlen(s);
    int step = 8 * scale;
    for (int i = 0; i < len; ) {
        if (s[i] == '\n') { cx = x; y += step; i++; continue; }
        uint32_t cp = u8_decode(s, len, &i);
        int cells = gfx_char_cols(cp);
        if (!cells) continue;
        gfx_draw_char_scaled_cp(cx, y, scale, cp, fg, bg);
        cx += step * cells;
    }
}


void gfx_draw_grip(int right, int bottom) {
    /* three diagonal rows of dots, like most desktops */
    for (int row = 0; row < 3; row++)
        for (int k = 0; k <= row; k++)
            gfx_fill_rect(right - 5 - (row - k) * 4, bottom - 5 - k * 4, 2, 2, 0x008A96AAu);
}

/* ── desktop icon labels: no background - the text straight on the
 * wallpaper with a dark shadow, so it reads on light and dark pictures
 * alike - centred under the icon, wrapped onto up to two lines ── */

/* one line, centred on cx, drawn transparently (fg) */
static void label_line(int cx, int y, const char* s, uint32_t n, uint32_t fg, int px) {
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    if (!t || !n) return;
    if (font_available(FONT_SANS)) {
        int asc, desc, lh;
        font_metrics(FONT_SANS, px, &asc, &desc, &lh);
        int w = font_text_width(FONT_SANS, px, s, n);
        font_draw(t, stride, 0, 0, tw, th, FONT_SANS, px, cx - w / 2, y + asc, s, n, fg, 0);
        return;
    }
    /* no TrueType font: the 8x8 one, only its set pixels */
    int x = cx - (int)n * 4;
    for (uint32_t i = 0; i < n; i++, x += 8) {
        uint8_t uc = (uint8_t)s[i];
        if (uc >= 128) uc = '?';
        const uint8_t* g = font8x8_basic[uc];
        for (int gy = 0; gy < 8; gy++)
            for (int gx = 0; gx < 8; gx++)
                if (g[gy] & (1u << gx)) fb_fill_rect(x + gx, y + gy, 1, 1, fg);
    }
}

static int label_w(const char* s, uint32_t n, int px) {
    return font_available(FONT_SANS) ? font_text_width(FONT_SANS, px, s, n) : (int)n * 8;
}

/* a word too wide for its line: how much of it goes there (before a dot or a
 * dash when there is one not far) */
#define LABEL_SLACK 16                           /* (a little too wide is drawn whole: it is centred) */
static uint32_t label_cut(const char* s, uint32_t n, int max_w, int px) {
    uint32_t k = n;
    while (k > 1 && (label_w(s, k, px) > max_w || ((uint8_t)s[k] & 0xC0) == 0x80)) k--;
    for (uint32_t m = k; m > k / 2; m--) if (s[m] == '.' || s[m] == '-' || s[m] == '_') return m;
    return k;
}

int gfx_draw_label(int cx, int y, int max_w, const char* s, uint32_t fg, uint32_t highlight) {
    if (!g_ok || !s) return 0;
    const int px = gfx_label_px();
    int lh = px + 2;
    if (font_available(FONT_SANS)) { int a, d; font_metrics(FONT_SANS, px, &a, &d, &lh); }
    /* the lines: as many words as fit, at most two (the second cut short with "..") */
    uint32_t len = (uint32_t)strlen(s), start[2] = { 0, 0 }, cnt[2] = { 0, 0 };
    int lines = 0;
    uint32_t p = 0;
    while (p < len && lines < 2) {
        while (p < len && s[p] == ' ') p++;
        uint32_t best = 0, q = p;
        while (q <= len) {
            if (q == len || s[q] == ' ') {
                if (label_w(s + p, q - p, px) <= max_w || !best) best = q - p;
                else break;
                if (q == len) break;
            }
            q++;
        }
        if (!best) break;
        if (!lines && label_w(s + p, best, px) > max_w + LABEL_SLACK) best = label_cut(s + p, best, max_w, px);
        start[lines] = p;
        cnt[lines] = best;
        lines++;
        p += best;
    }
    char tail[64];
    const char* l2 = s + start[1];
    if (lines == 2 && (start[1] + cnt[1] < len || label_w(l2, cnt[1], px) > max_w + LABEL_SLACK)) {          /* more than fits: ".." */
        uint32_t n = cnt[1] < sizeof(tail) - 3 ? cnt[1] : sizeof(tail) - 3;
        while (n && (label_w(l2, n, px) + label_w("..", 2, px) > max_w || ((uint8_t)l2[n] & 0xC0) == 0x80)) n--;
        memcpy(tail, s + start[1], n);
        tail[n] = '.'; tail[n + 1] = '.'; tail[n + 2] = 0;
        l2 = tail;
        cnt[1] = n + 2;
    }
    for (int i = 0; i < lines; i++) {
        const char* ls = i ? l2 : s + start[0];
        int w = label_w(ls, cnt[i], px), ly = y + i * lh;
        if (highlight) gfx_fill_rect(cx - w / 2 - 2, ly - 1, w + 4, lh + 1, highlight);
        else label_line(cx + 1, ly + 1, ls, cnt[i], 0x00000000u, px);   /* the shadow */
        label_line(cx, ly, ls, cnt[i], fg, px);
    }
    return lines * lh;
}

/* ── modern drawing: blending, anti-aliased rounded rectangles, lines ──
 * Corners and lines are blended into what is already drawn under them. */

static inline uint32_t blend_px(uint32_t d, uint32_t s, int a) {       /* a: 0..256 */
    uint32_t ia = (uint32_t)(256 - a), ua = (uint32_t)a;
    uint32_t r = (((d >> 16) & 255u) * ia + ((s >> 16) & 255u) * ua) >> 8;
    uint32_t g = (((d >> 8) & 255u) * ia + ((s >> 8) & 255u) * ua) >> 8;
    uint32_t b = ((d & 255u) * ia + (s & 255u) * ua) >> 8;
    return (r << 16) | (g << 8) | b;
}

uint32_t gfx_mix(uint32_t a, uint32_t b, int t) {
    if (t < 0) t = 0;
    if (t > 256) t = 256;
    return blend_px(a, b, t);
}

void gfx_blend_px(int x, int y, uint32_t rgb, int alpha) {
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    if (!t || x < 0 || y < 0 || x >= tw || y >= th || alpha <= 0) return;
    uint32_t* p = t + (uint32_t)y * (uint32_t)stride + (uint32_t)x;
    *p = alpha >= 256 ? rgb : blend_px(*p, rgb, alpha);
}

void gfx_blend_rect(int x, int y, int w, int h, uint32_t rgb, int alpha) {
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    if (!t || alpha <= 0 || w <= 0 || h <= 0) return;
    if (alpha >= 256) { gfx_fill_rect(x, y, w, h, rgb); return; }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > tw) w = tw - x;
    if (y + h > th) h = th - y;
    for (int r = 0; r < h; r++) {
        uint32_t* p = t + (uint32_t)(y + r) * (uint32_t)stride + (uint32_t)x;
        for (int i = 0; i < w; i++) p[i] = blend_px(p[i], rgb, alpha);
    }
}

/* how much of corner pixel (i, j) (0..r-1, counted from the corner's outer
 * edge) a circle of radius r centred at (r, r) covers: 0..16 (4x4 samples) */
static int corner_cov_calc(int i, int j, int r) {
    int c = r * 8, rr = c * c, n = 0;
    for (int sy = 0; sy < 4; sy++) {
        int dy = j * 8 + 1 + sy * 2 - c;
        for (int sx = 0; sx < 4; sx++) {
            int dx = i * 8 + 1 + sx * 2 - c;
            if (dx * dx + dy * dy <= rr) n++;
        }
    }
    return n;
}

/* worked out once per radius (every window draws its corners every frame) */
#define COV_RMAX 16
static uint8_t g_cov[COV_RMAX + 1][COV_RMAX][COV_RMAX];
static uint8_t g_cov_done[COV_RMAX + 1];
static int corner_cov(int i, int j, int r) {
    if (r > COV_RMAX) return corner_cov_calc(i, j, r);
    if (!g_cov_done[r]) {
        for (int b = 0; b < r; b++)
            for (int a = 0; a < r; a++) g_cov[r][b][a] = (uint8_t)corner_cov_calc(a, b, r);
        g_cov_done[r] = 1;
    }
    return g_cov[r][j][i];
}

/* the four r x r corners of a rounded rectangle; which: bit 0 top-left,
 * 1 top-right, 2 bottom-left, 3 bottom-right (a cleared bit: square) */
static void round_corners(int x, int y, int w, int h, int r, uint32_t c, int alpha, int which) {
    for (int j = 0; j < r; j++)
        for (int i = 0; i < r; i++) {
            int cov = corner_cov(i, j, r);
            if (!cov) continue;
            int a = alpha * cov / 16;
            if (which & 1) gfx_blend_px(x + i, y + j, c, a);
            if (which & 2) gfx_blend_px(x + w - 1 - i, y + j, c, a);
            if (which & 4) gfx_blend_px(x + i, y + h - 1 - j, c, a);
            if (which & 8) gfx_blend_px(x + w - 1 - i, y + h - 1 - j, c, a);
        }
    if (!(which & 1)) gfx_blend_rect(x, y, r, r, c, alpha);
    if (!(which & 2)) gfx_blend_rect(x + w - r, y, r, r, c, alpha);
    if (!(which & 4)) gfx_blend_rect(x, y + h - r, r, r, c, alpha);
    if (!(which & 8)) gfx_blend_rect(x + w - r, y + h - r, r, r, c, alpha);
}

void gfx_round_rect_ex(int x, int y, int w, int h, int r, uint32_t c, int alpha, int which) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0 || !which) { gfx_blend_rect(x, y, w, h, c, alpha); return; }
    gfx_blend_rect(x + r, y, w - 2 * r, r, c, alpha);              /* top, between the corners */
    gfx_blend_rect(x, y + r, w, h - 2 * r, c, alpha);              /* the middle, full width */
    gfx_blend_rect(x + r, y + h - r, w - 2 * r, r, c, alpha);      /* bottom */
    round_corners(x, y, w, h, r, c, alpha, which);
}

void gfx_round_rect(int x, int y, int w, int h, int r, uint32_t c) {
    gfx_round_rect_ex(x, y, w, h, r, c, 256, 15);
}

/* a filled rounded rectangle with a 1-pixel line around it */
void gfx_round_frame(int x, int y, int w, int h, int r, uint32_t fill, uint32_t line) {
    if (w <= 2 || h <= 2) { gfx_fill_rect(x, y, w, h, fill); return; }
    gfx_round_rect(x, y, w, h, r, line);
    gfx_round_rect(x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : 0, fill);
}

static int lum8(uint32_t c) { return (int)((((c >> 16) & 255) * 3 + ((c >> 8) & 255) * 6 + (c & 255)) / 10); }

/* what used to be a 3D bevel (a light and a dark edge), drawn flat: a softly
 * rounded box with a quiet 1-pixel line, lighter than the box when it was
 * raised (a button), from the lighter edge when it was sunken (a field) */
void gfx_bevel(int x, int y, int w, int h, uint32_t base, uint32_t hi, uint32_t lo) {
    if (w <= 0 || h <= 0) return;
    if (w < 6 || h < 6) { gfx_fill_rect(x, y, w, h, base); return; }
    int raised = lum8(hi) >= lum8(lo);
    uint32_t edge = raised ? hi : lo;
    uint32_t line = gfx_mix(base, edge, raised ? 110 : 150);
    int r = (w >= 40 && h >= 40) ? 6 : 4;
    gfx_round_frame(x, y, w, h, r, base, line);
}

/* anti-aliased line, 1 pixel wide (Xiaolin Wu); coordinates in 1/16 pixel */
void gfx_line_aa16(int x0, int y0, int x1, int y1, uint32_t c) {
    int dx = x1 - x0, dy = y1 - y0;
    int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    if (adx >= ady) {
        if (x0 > x1) { int t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; dy = -dy; dx = -dx; }
        if (!dx) return;
        for (int x = (x0 + 8) >> 4; x <= (x1 - 8) >> 4; x++) {
            int yy = y0 + (x * 16 + 8 - x0) * dy / dx - 8;
            int yi = yy >> 4, f = yy & 15;
            gfx_blend_px(x, yi, c, (16 - f) * 16);
            gfx_blend_px(x, yi + 1, c, f * 16);
        }
    } else {
        if (y0 > y1) { int t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; dy = -dy; dx = -dx; }
        if (!dy) return;
        for (int y = (y0 + 8) >> 4; y <= (y1 - 8) >> 4; y++) {
            int xx = x0 + (y * 16 + 8 - y0) * dx / dy - 8;
            int xi = xx >> 4, f = xx & 15;
            gfx_blend_px(xi, y, c, (16 - f) * 16);
            gfx_blend_px(xi + 1, y, c, f * 16);
        }
    }
}

void gfx_chevron(int x, int y, int dx, int dy, int n, uint32_t c) {
    int s = 16 * n / 2;
    x = x * 16 + 8; y = y * 16 + 8;
    for (int k = 0; k < 2; k++) {
        int o = k * 8;
        if (dy) { gfx_line_aa16(x - s, y - dy * s / 2 + o, x, y + dy * s / 2 + o, c); gfx_line_aa16(x, y + dy * s / 2 + o, x + s, y - dy * s / 2 + o, c); }
        else { gfx_line_aa16(x - dx * s / 2 + o, y - s, x + dx * s / 2 + o, y, c); gfx_line_aa16(x + dx * s / 2 + o, y, x - dx * s / 2 + o, y + s, c); }
    }
}

static int isqrt_u(uint32_t v) {
    uint32_t r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return (int)r;
}

/* a soft shadow around a rounded rectangle (under a window): spread pixels
 * wide, dropped dy, alpha (0..256) at its edge fading out quadratically */
void gfx_soft_shadow(int x, int y, int w, int h, int r, int spread, int dy, int alpha) {
    int stride, tw, th;
    uint32_t* t = fb_target(&stride, &tw, &th);
    if (!t || w <= 0 || h <= 0 || spread <= 0) return;
    y += dy;
    /* in 1/4 pixels: half sizes, the centre, the corner radius, the spread */
    int hx = w * 2, hy = h * 2, cx = x * 4 + hx, cy = y * 4 + hy, rr = r * 4, S = spread * 4;
    int x0 = x - spread, x1 = x + w + spread, y0 = y - spread, y1 = y + h + spread;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > tw) x1 = tw;
    if (y1 > th) y1 = th;
    for (int py = y0; py < y1; py++) {
        int inner_row = py >= y + r && py < y + h - r;
        uint32_t* row = t + (uint32_t)py * (uint32_t)stride;
        for (int px = x0; px < x1; px++) {
            if (inner_row && px >= x + r && px < x + w - r) { px = x + w - r - 1; continue; }   /* (under the window) */
            int qx = px * 4 + 2 - cx; if (qx < 0) qx = -qx; qx -= hx - rr;
            int qy = py * 4 + 2 - cy; if (qy < 0) qy = -qy; qy -= hy - rr;
            int ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
            int in = qx > qy ? qx : qy;
            /* (along the straight edges one of them is 0: no square root) */
            int len = !ox ? oy : !oy ? ox : isqrt_u((uint32_t)(ox * ox + oy * oy));
            int d = len + (in < 0 ? in : 0) - rr;
            if (d < 0) d = 0;
            if (d >= S) continue;
            int f = S - d;
            int a = alpha * f / S * f / S;
            if (a > 0) row[px] = blend_px(row[px], 0, a);
        }
    }
}
