/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the windows of the office programs are made of (parts.h) */
#include <ctype.h>
#include <unistd.h>
#include "parts.h"
#include "filechooser.h"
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

/* ── a line of text to type in ── */
field_t g_find;
int     g_finding;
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

/* ── a question ── */
static struct { char text[400]; const char* b[3]; int n, at; answer_t done; int x, y, w, h, bx[3], bw[3], by; } Q;
int g_pop;

void ask(answer_t done, const char* b0, const char* b1, const char* b2, const char* fmt, const char* what) {
    snprintf(Q.text, sizeof(Q.text), fmt, what);
    Q.b[0] = b0; Q.b[1] = b1; Q.b[2] = b2;
    Q.n = b2 ? 3 : b1 ? 2 : 1;
    Q.at = 0;
    Q.done = done;
    g_pop = P_ASK;
    g_gen++;
}
static void answer(int i) { g_pop = P_NONE; g_gen++; if (Q.done) Q.done(i); }
void ask_draw(void) {
    char line[8][160];
    int n = 0, w = 360;
    for (const char* s = Q.text; *s && n < 8; n++) {                 /* cut at spaces */
        size_t end = 0, fit = 0;
        while (s[end] && s[end] != '\n' && end < sizeof(line[0]) - 1) {
            end++;
            if (!s[end] || s[end] == ' ' || s[end] == '\n') { snprintf(line[n], sizeof(line[n]), "%.*s", (int)end, s); if (fit && text_w(line[n], 0, 13) > w - 40) break; fit = end; }
        }
        snprintf(line[n], sizeof(line[n]), "%.*s", (int)(fit ? fit : end), s);
        s += fit ? fit : end;
        while (*s == ' ') s++;
        if (*s == '\n') s++;
        if (!fit && !end) break;
    }
    int bw = 0;
    for (int i = 0; i < Q.n; i++) bw += Q.bw[i] = most(76, text_w(Q.b[i], 0, 13) + 28), bw += i ? 8 : 0;
    w = most(w, bw + 40);
    Q.w = w; Q.h = 34 + n * 20 + 44;
    Q.x = (W - Q.w) / 2; Q.y = most(10, (H - Q.h) / 3);
    gfx_blend_rect(0, 0, W, H, 0x000000, 90);
    gfx_soft_shadow(Q.x, Q.y, Q.w, Q.h, 10, 18, 5, 150);
    gfx_round_frame(Q.x, Q.y, Q.w, Q.h, 10, C_BAR, C_EDGE);
    for (int i = 0; i < n; i++) text_at(Q.x + 20, Q.y + 18 + i * 20, Q.x, Q.y, Q.x + Q.w - 6, Q.y + Q.h, line[i], 0, 0, 13, C_INK);
    int x = Q.x + Q.w - 20 - bw;
    Q.by = Q.y + Q.h - 42;
    for (int i = 0; i < Q.n; x += Q.bw[i++] + 8) {
        Q.bx[i] = x;
        gfx_round_frame(x, Q.by, Q.bw[i], 28, 6, i == Q.at ? C_SEL : C_FIELD, i == Q.at ? C_SEL : C_EDGE);
        text_at(x + (Q.bw[i] - text_w(Q.b[i], 0, 13)) / 2, Q.by + (28 - text_h(13)) / 2, x, Q.by, x + Q.bw[i], Q.by + 28, Q.b[i], 0, 0, 13, i == Q.at ? 0xFFFFFF : C_INK);
    }
}

void ask_key(int code, int k) {
    if (code == KB_ENTER || k == ' ') answer(Q.at);
    else if (code == KB_ESC) answer(Q.n - 1);
    else if (code == KB_RIGHT || code == KB_TAB) Q.at = (Q.at + 1) % Q.n;
    else if (code == KB_LEFT || code == KB_BACKTAB) Q.at = (Q.at + Q.n - 1) % Q.n;
    g_gen++;
}
void ask_click(int x, int y) { if (y >= Q.by && y < Q.by + 28) for (int i = 0; i < Q.n; i++) if (x >= Q.bx[i] && x < Q.bx[i] + Q.bw[i]) { answer(i); return; } }

/* ── menus ── */
int g_menu = -1;
static int g_menu_x[17];
const item_t* item(int cmd) { for (int i = 0; i < NITEMS; i++) if (ITEMS[i].cmd == cmd) return &ITEMS[i]; return NULL; }
void do_command(int id, void* arg) { (void)arg; do_it(id); }
void open_at(int x, int y, const int* cmds, int n) {
    ctx_item_t it[CTX_MAX_ITEMS];
    char t[CTX_MAX_ITEMS][100];
    n = least(n, CTX_MAX_ITEMS);
    for (int i = 0; i < n; i++) {
        const item_t* m = cmds[i] ? item(cmds[i]) : NULL;
        if (!m) { it[i] = (ctx_item_t){ CTX_SEP, 0, 0 }; continue; }
        snprintf(t[i], sizeof(t[i]), "%s%s%s", m->name, m->key ? "\t" : "", m->key ? m->key : "");
        it[i] = (ctx_item_t){ t[i], m->cmd, (off(m->cmd) ? 1 : 0) | (on(m->cmd) ? CTX_CHECK : 0) };
    }
    ctxmenu_open(x, y, it, n, do_command, NULL);
    g_gen++;
}
void menus_draw(void) {
    box(0, 0, W, MENU_H, C_BAR);
    int x = 6;
    for (int i = 0; i < NMENUS; i++) {
        const char* n = _(MENUS[i].name);
        int w = text_w(n, 0, 13) + 18;
        g_menu_x[i] = x;
        if ((g_menu == i && ctxmenu_is_open()) || (!ctxmenu_is_open() && in(g_mx, g_my, x, 0, w, MENU_H))) gfx_round_rect(x, 2, w, MENU_H - 3, 5, C_FIELD);
        text_at(x + 9, (MENU_H - text_h(13)) / 2, x, 0, x + w, MENU_H, n, 0, 0, 13, C_INK);
        x += w;
    }
    g_menu_x[NMENUS] = x;
}
int menu_at(int x, int y) { if (y < MENU_H) for (int i = 0; i < NMENUS; i++) if (x >= g_menu_x[i] && x < g_menu_x[i + 1]) return i; return -1; }
void menu_open(int i) { if (!menu_ready()) return; g_menu = i; open_at(g_menu_x[i], MENU_H, MENUS[i].m, MENUS[i].n); }

/* ── the buttons ── */
#define TOOL_W 27
void ln(int x0, int y0, int x1, int y1, uint32_t c) { gfx_line_aa16(x0 * 16 + 8, y0 * 16 + 8, x1 * 16 + 8, y1 * 16 + 8, c); }
void letter(int x, int y, const char* s, int bold, int italic, int px, uint32_t c) { text_at(x + (16 - text_w(s, bold, px)) / 2, y + (16 - text_h(px)) / 2, 0, 0, W, H, s, bold, italic, px, c); }
static void icon(int cmd, int x, int y, uint32_t c) {                /* 16 x 16 */
    if (icon_own(cmd, x, y, c)) return;
#define LN(a, b, d, e) ln(x + (a), y + (b), x + (d), y + (e), c)
    switch (cmd) {
    case CMD_NEW: LN(3, 1, 9, 1); LN(9, 1, 13, 5); LN(13, 5, 13, 14); LN(13, 14, 3, 14); LN(3, 14, 3, 1); LN(9, 1, 9, 5); LN(9, 5, 13, 5); break;
    case CMD_OPEN: LN(1, 13, 1, 3); LN(1, 3, 6, 3); LN(6, 3, 8, 5); LN(8, 5, 13, 5); LN(13, 5, 13, 7); LN(1, 13, 4, 7); LN(4, 7, 15, 7); LN(15, 7, 12, 13); LN(12, 13, 1, 13); break;
    case CMD_SAVE: LN(2, 2, 11, 2); LN(11, 2, 14, 5); LN(14, 5, 14, 14); LN(14, 14, 2, 14); LN(2, 14, 2, 2); box(x + 5, y + 2, x + 11, y + 6, c); LN(5, 14, 5, 9); LN(5, 9, 11, 9); LN(11, 9, 11, 14); break;
    case CMD_UNDO: LN(2, 6, 6, 2); LN(2, 6, 6, 10); LN(2, 6, 10, 6); LN(10, 6, 13, 8); LN(13, 8, 13, 11); LN(13, 11, 10, 13); LN(10, 13, 6, 13); break;
    case CMD_REDO: LN(14, 6, 10, 2); LN(14, 6, 10, 10); LN(14, 6, 6, 6); LN(6, 6, 3, 8); LN(3, 8, 3, 11); LN(3, 11, 6, 13); LN(6, 13, 10, 13); break;
    case CMD_BOLD: letter(x, y, "B", 1, 0, 15, c); break;
    case CMD_ITALIC: letter(x, y, "I", 0, 1, 15, c); break;
    case CMD_UNDERLINE: letter(x, y - 1, "U", 0, 0, 14, c); box(x + 3, y + 14, x + 13, y + 15, c); break;
    case CMD_COLOR: letter(x, y - 2, "A", 1, 0, 13, c); box(x + 2, y + 13, x + 14, y + 16, ink_now() == COLOR_NONE ? C_INK : ink_now()); break;
    case CMD_LEFT: case CMD_CENTER: case CMD_RIGHT: for (int i = 0; i < 4; i++) { int w = i % 2 ? 8 : 13, o = cmd == CMD_LEFT ? 1 : cmd == CMD_RIGHT ? 14 - w : 1 + (13 - w) / 2; box(x + o, y + 2 + i * 4, x + o + w, y + 3 + i * 4, c); } break;
    case CMD_STRIKE: letter(x, y, "S", 0, 0, 14, c); box(x + 2, y + 8, x + 14, y + 9, c); break;
    case CMD_BIGGER: letter(x - 2, y, "A", 0, 0, 15, c); LN(11, 5, 15, 5); LN(13, 3, 13, 7); break;
    case CMD_SMALLER: letter(x - 2, y + 1, "A", 0, 0, 12, c); LN(11, 5, 15, 5); break;
    }
#undef LN
}
static int tool_w(int cmd) { char t[80]; int w = cmd ? tool_text(cmd, t, sizeof(t)) : 9; return w ? w : TOOL_W; }
int tool_at(int x, int y) {
    if (y < MENU_H || y >= MENU_H + TOOL_H) return 0;
    int at = 6;
    for (int i = 0; i < NTOOLS; i++) { int w = tool_w(TOOLS[i]); if (TOOLS[i] && x >= at && x < at + w && at + w <= W) return TOOLS[i]; at += w; }
    return 0;
}
void tools_draw(void) {
    int x = 6, y = MENU_H, hot = ctxmenu_is_open() || g_pop || fc_active() ? 0 : tool_at(g_mx, g_my);
    box(0, y, W, y + TOOL_H, C_BAR);
    box(0, y, W, y + 1, C_LINE);
    for (int i = 0; i < NTOOLS; i++) {
        int c = TOOLS[i], w = tool_w(c);
        char t[80];
        if (x + w > W) break;
        if (!c) box(x + 4, y + 8, x + 5, y + TOOL_H - 8, C_EDGE);
        else if (tool_text(c, t, sizeof(t))) {
            gfx_round_frame(x, y + 5, w - 4, TOOL_H - 10, 5, C_FIELD, hot == c ? C_SEL : C_EDGE);
            text_at(x + 8, y + (TOOL_H - text_h(13)) / 2, x, y, x + w - 20, y + TOOL_H, t, 0, 0, 13, C_INK);
            for (int k = 0; k < 4; k++) box(x + w - 17 + k, y + 15 + k, x + w - 9 - k, y + 16 + k, C_DIM);
        } else {
            if (on(c)) gfx_round_frame(x, y + 4, w - 1, TOOL_H - 8, 5, gfx_mix(C_BAR, C_SEL, 90), C_SEL);
            else if (hot == c) gfx_round_rect(x, y + 4, w - 1, TOOL_H - 8, 5, C_FIELD);
            icon(c, x + 5, y + 9, off(c) ? C_EDGE : C_INK);
        }
        x += w;
    }
}
int tool_x(int cmd) { for (int i = 0, at = 6; i < NTOOLS; i++) { if (TOOLS[i] == cmd) return at; at += tool_w(TOOLS[i]); } return 8; }
const char* tool_says(void) {
    static char t[200];
    const item_t* m = ctxmenu_is_open() || g_pop || fc_active() ? NULL : item(tool_at(g_mx, g_my));
    if (!m) return NULL;
    char key[40];
    tr_key(m->key ? m->key : "", key, sizeof(key));
    snprintf(t, sizeof(t), "%s%s%s%s", _(m->name), m->key ? "  (" : "", key, m->key ? ")" : "");
    return t;
}
/* ── finding ── */
static int g_fx, g_fy, g_fw;
void find_box(int right, int y, int on) {
    if (!g_finding) return;
    int w = least(300, W - 40), x = right - w;
    g_fx = x; g_fy = y; g_fw = w;
    gfx_soft_shadow(x, y, w, 36, 7, 10, 3, 110);
    gfx_round_frame(x, y, w, 36, 7, C_BAR, C_EDGE);
    field_draw(&g_find, x + 6, y + 6, w - 96, 24, on);
    if (!*g_find.t) text_at(x + 14, y + 6 + (24 - text_h(13)) / 2, x, y, x + w - 96, y + 36, _("Find"), 0, 0, 13, C_DIM);
    gfx_round_frame(x + w - 84, y + 6, 50, 24, 5, C_FIELD, C_EDGE);
    const char* n = _("Next");
    text_at(x + w - 84 + (50 - text_w(n, 0, 12)) / 2, y + 6 + (24 - text_h(12)) / 2, x + w - 84, y, x + w - 34, y + 36, n, 0, 0, 12, C_INK);
    ln(x + w - 22, y + 13, x + w - 13, y + 22, C_INK);
    ln(x + w - 13, y + 13, x + w - 22, y + 22, C_INK);
}
int find_hit(int x, int y) {
    if (!g_finding || !in(x, y, g_fx, g_fy, g_fw, 36)) return 0;
    return x >= g_fx + g_fw - 28 ? 3 : x >= g_fx + g_fw - 84 ? 2 : 1;
}

/* ── the colours, the keys ── */
static int g_px, g_py;                   /* where they are */
void colors_open(int pop) { g_pop = pop; g_px = least(most(8, g_mx - 20), W - 8 * 24 - 24); g_py = MENU_H + TOOL_H + 2; g_gen++; }
static const uint32_t COLORS[] = {
    0x000000, 0x434343, 0x666666, 0x999999, 0xB7B7B7, 0xD9D9D9, 0xF3F3F3, 0xFFFFFF,
    0xC00000, 0xE03E2D, 0xF1883A, 0xF5C542, 0x3DA35D, 0x23A6B5, 0x3A7BD5, 0x8E5BD0,
    0xF4B6B0, 0xF8D0B0, 0xFBE7A8, 0xC9E7C4, 0xBFE6EA, 0xC3D9F7, 0xDCCBF3, 0xF6C9DF,
    0x7B1E16, 0x8A4B12, 0x7D6408, 0x1E5B33, 0x125D66, 0x1D4686, 0x4F2E7F, 0x7E2453,
};
void colors_draw(void) {
    int w = 8 * 24 + 12, h = 4 * 24 + 42;
    gfx_soft_shadow(g_px, g_py, w, h, 7, 12, 3, 130);
    gfx_round_frame(g_px, g_py, w, h, 7, C_BAR, C_EDGE);
    const char* n = g_pop == P_COLOR ? _("Automatic") : _("No color");
    if (in(g_mx, g_my, g_px + 6, g_py + 6, w - 12, 24)) gfx_round_rect(g_px + 6, g_py + 6, w - 12, 24, 5, C_FIELD);
    text_at(g_px + (w - text_w(n, 0, 13)) / 2, g_py + 6 + (24 - text_h(13)) / 2, 0, 0, W, H, n, 0, 0, 13, C_INK);
    for (int i = 0; i < N(COLORS); i++) {
        int x = g_px + 6 + i % 8 * 24, y = g_py + 36 + i / 8 * 24;
        gfx_round_frame(x + 2, y + 2, 20, 20, 4, COLORS[i], in(g_mx, g_my, x, y, 24, 24) ? C_INK : C_EDGE);
    }
}
int colors_click(int x, int y, uint32_t* c) {
    g_pop = P_NONE;
    g_gen++;
    *c = COLOR_NONE;
    if (in(x, y, g_px + 6, g_py + 6, 8 * 24, 24)) return 1;
    int i = (x - g_px - 6) / 24, k = (y - g_py - 36) / 24;
    if (x < g_px + 6 || y < g_py + 36 || i >= 8 || k >= 4) return 0;
    *c = COLORS[k * 8 + i];
    return 1;
}
void keys_draw(const char* const (*keys)[2], int n) {
    int a = 0, b = 0;
    for (int i = 0; i < n; i++) { a = most(a, text_w(keys[i][0], 1, 13)); b = most(b, text_w(_(keys[i][1]), 0, 13)); }
    int w = least(a + b + 60, W - 8), h = n * 22 + 52, x = (W - w) / 2, y = most(4, (H - h) / 2);
    gfx_blend_rect(0, 0, W, H, 0x000000, 90);
    gfx_soft_shadow(x, y, w, h, 10, 18, 5, 150);
    gfx_round_frame(x, y, w, h, 10, C_BAR, C_EDGE);
    text_at(x + 20, y + 14, 0, 0, W, H, _("Keys"), 1, 0, 15, C_INK);
    for (int i = 0; i < n; i++) {
        text_at(x + 20, y + 42 + i * 22, x, y, x + 24 + a, y + h, keys[i][0], 1, 0, 13, C_INK);
        text_at(x + 40 + a, y + 42 + i * 22, x, y, x + w - 8, y + h, _(keys[i][1]), 0, 0, 13, C_DIM);
    }
}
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

/* ── files' names ── */
const char* base(const char* p) { const char* s = strrchr(p, '/'); return s ? s + 1 : p; }
int ends(const char* p, const char* e) { size_t a = strlen(p), b = strlen(e); return a >= b && !strcasecmp(p + a - b, e); }
const char* folder(const char* path) {
    static char d[1024];
    if (*path) { snprintf(d, sizeof(d), "%s", path); char* s = strrchr(d, '/'); if (s) { s[s == d] = 0; return d; } }
    const char* h = getenv("HOME");
    snprintf(d, sizeof(d), "%s/Documents", h && *h ? h : "/home");
    if (access(d, X_OK)) snprintf(d, sizeof(d), "%s", h && *h ? h : "/");
    return d;
}
const char* lost_text(const char* lost) {
    static char out[600];
    char all[400], *rest = all, *one;
    size_t n = 0;
    snprintf(all, sizeof(all), "%s", lost);
    for (*out = 0; (one = rest) && n < sizeof(out); ) {
        if ((rest = strstr(one, ", "))) { *rest = 0; rest += 2; }
        n += (size_t)snprintf(out + n, sizeof(out) - n, "%s%s", n ? ", " : "", _(one));
    }
    return out;
}

/* ── the file ── */
char g_path[1024];
int  g_quit;
static enum { A_NONE, A_NEW, A_OPEN, A_OPEN_PATH, A_CLOSE } g_after;  /* what the save (or not) is for */
static char g_wanted[1024];              /* A_OPEN_PATH; and a path being asked about */
static int  g_told, g_lost_told;         /* it was said already what this file will not keep */
static void go_on(void);
static void save_as(void);
static int  save_now(void);

void file_taken(const char* path) { snprintf(g_path, sizeof(g_path), "%s", path); g_told = g_lost_told = 0; g_gen++; }
static const char* named(void) { return *g_path ? base(g_path) : _(FILES.unnamed); }
static int write_to(const char* path) {
    char err[200] = "", t[300];
    if (FILES.save(path, err, sizeof(err))) { snprintf(t, sizeof(t), "%s: %s", base(path), _(err)); say(t, 1); return 0; }
    if (path != g_path) snprintf(g_path, sizeof(g_path), "%s", path);
    snprintf(t, sizeof(t), _("Saved: %s"), base(path));
    say(t, 0);
    return 1;
}
static void text_answer(int i) {
    if (i == 0) { g_told = 1; if (save_now()) go_on(); }
    else if (i == 1) save_as();
    else g_after = A_NONE;
}
static void lost_answer(int i) {
    if (i == 0) { g_lost_told = 1; if (save_now()) go_on(); }
    else if (i == 1) save_as();
    else g_after = A_NONE;
}
/* 1: saved; 0: something is asked first, or it did not work */
static int save_now(void) {
    if (!*g_path) { save_as(); return 0; }
    const char* lost = FILES.lost();
    if (!ends(g_path, FILES.type) && !g_told && FILES.more()) {
        ask(text_answer, _("Save"), _("Save As..."), _("Cancel"), _(FILES.only), base(g_path));
        return 0;
    }
    if (*lost && !g_lost_told) {
        ask(lost_answer, _("Save"), _("Save As..."), _("Cancel"), _(FILES.without), lost_text(lost));
        return 0;
    }
    return write_to(g_path);
}
static void replace_answer(int i) { if (i) { g_after = A_NONE; return; } g_told = 1; if (write_to(g_wanted)) go_on(); }
/* ── as a PDF: a file beside it, which is not the one in the window ── */
static void pdf_write(const char* path) {
    char err[200] = "", t[1300];
    int bad = FILES.pdf(path, err, sizeof(err));
    if (bad) snprintf(t, sizeof(t), "%s: %s", base(path), _(err)); else snprintf(t, sizeof(t), _("Saved: %s"), base(path));
    say(t, bad);
}
static void pdf_answer(int i) { if (!i) pdf_write(g_wanted); }
static void pdf_done(const char* path) {
    int has = ends(path, ".pdf");
    snprintf(g_wanted, sizeof(g_wanted), "%s%s", path, has ? "" : ".pdf");
    if (!has && !access(g_wanted, F_OK)) ask(pdf_answer, _("Replace"), _("Cancel"), NULL, _("%s already exists. Replace it?"), base(g_wanted));
    else pdf_write(g_wanted);
}
static void pdf_as(void) {
    char n[300];
    snprintf(n, sizeof(n), "%s", named());
    char* dot = strrchr(n, '.');
    if (dot && dot != n) *dot = 0;
    strncat(n, ".pdf", sizeof(n) - strlen(n) - 1);
    fc_types("PDF", ".pdf");
    fc_save(_("Export as PDF"), folder(g_path), n, pdf_done);
    g_gen++;
}

static void save_done(const char* path) {
    if (ends(path, ".pdf")) { g_after = A_NONE; pdf_done(path); return; }      /* (that is what is meant) */
    snprintf(g_wanted, sizeof(g_wanted), "%s", path);
    if (!file_ours(path)) {
        snprintf(g_wanted, sizeof(g_wanted), "%s%s", path, FILES.type);
        if (!access(g_wanted, F_OK)) { ask(replace_answer, _("Replace"), _("Cancel"), NULL, _("%s already exists. Replace it?"), base(g_wanted)); return; }
    }
    char t[1024];
    memcpy(t, g_wanted, sizeof(t));
    if (write_to(t)) go_on();
}
static void save_as(void) {
    char n[300];
    snprintf(n, sizeof(n), "%s", named());
    if (!strchr(n, '.')) strncat(n, FILES.type, sizeof(n) - strlen(n) - 1);
    fc_types(FILES.unnamed, FILES.type);
    fc_save(_("Save As"), folder(g_path), n, save_done);
    g_gen++;
}
int file_ours(const char* n) { for (const char* const* e = FILES.types; *e; e++) if (ends(n, *e)) return 1; return 0; }
static void go_on(void) {
    int a = (int)g_after;
    g_after = A_NONE;
    switch (a) {
    case A_NEW: FILES.fresh(); file_taken(""); say("", 0); break;
    case A_OPEN: fc_open(_(FILES.open), folder(g_path), file_ours, FILES.load); break;
    case A_OPEN_PATH: FILES.load(g_wanted); break;
    case A_CLOSE: g_quit = 1; break;
    }
    g_gen++;
}
static void keep_answer(int i) {
    if (i == 0) { if (save_now()) go_on(); }
    else if (i == 1) go_on();
    else g_after = A_NONE;
}
static void leave_for(int what) {                                    /* this one goes: first, is it saved? */
    if (!menu_ready()) return;
    g_after = what;
    if (FILES.dirty()) ask(keep_answer, _("Save"), _("Don't Save"), _("Cancel"), _("Save the changes to %s?"), named());
    else go_on();
}
void file_open(const char* path) { snprintf(g_wanted, sizeof(g_wanted), "%s", path); leave_for(A_OPEN_PATH); }
int file_do(int cmd) {
    switch (cmd) {
    case CMD_NEW: leave_for(A_NEW); return 1;
    case CMD_OPEN: leave_for(A_OPEN); return 1;
    case CMD_CLOSE: leave_for(A_CLOSE); return 1;
    case CMD_SAVE: g_after = A_NONE; save_now(); return 1;
    case CMD_SAVE_AS: g_after = A_NONE; save_as(); return 1;
    case CMD_PDF: g_after = A_NONE; pdf_as(); return 1;
    }
    return 0;
}
void file_first(const char* arg) {
    char d[600];
    if (*arg == '/') snprintf(g_wanted, sizeof(g_wanted), "%s", arg);
    else snprintf(g_wanted, sizeof(g_wanted), "%s/%s", getcwd(d, sizeof(d)) ? d : ".", arg);
    if (access(g_wanted, F_OK) && file_ours(g_wanted)) snprintf(g_path, sizeof(g_path), "%s", g_wanted);                      /* (a new one, by that name) */
    else FILES.load(g_wanted);
}
void file_title(int win, const char* program) {
    static char title[1100];
    char t[1100];
    snprintf(t, sizeof(t), "%s%s - %s", FILES.dirty() ? "*" : "", named(), program);
    if (strcmp(t, title)) { strcpy(title, t); __banana->win_set_title(win, title); }
}

/* ── what is over the window ── */
void over_draw(const char* const (*keys)[2], int nkeys) {
    if (g_pop == P_COLOR || g_pop == P_PAPER) colors_draw();
    if (fc_active()) {
        int w = least(W - 32, 660), h = least(H - 28, 460), x = (W - w) / 2, y = (H - h) / 2;
        gfx_blend_rect(0, 0, W, H, 0x000000, 90);
        gfx_soft_shadow(x, y, w, h, 10, 18, 5, 150);
        gfx_round_frame(x, y, w, h, 10, TC(0x1D232C), C_EDGE);
        fc_draw(x + 12, y + 10, w - 24, h - 20);
    }
    if (g_pop == P_KEYS) keys_draw(keys, nkeys);
    if (g_pop == P_ASK) ask_draw();
    if (ctxmenu_is_open()) ctxmenu_draw();
}
int over_any(void) { return g_pop || ctxmenu_is_open() || fc_active(); }
int over_key(int k, int mods) {
    int code = kb(k, mods);
    if (g_pop == P_ASK) { ask_key(code, k); return 1; }
    if (ctxmenu_is_open()) {
        if ((code == KB_LEFT || code == KB_RIGHT) && g_menu >= 0) { ctxmenu_close(); menu_open((g_menu + (code == KB_RIGHT ? 1 : NMENUS - 1)) % NMENUS); ctxmenu_select_first(); return 1; }
        if (code) ctxmenu_key(code);
        return 1;
    }
    if (fc_active()) {
        if (code == KB_ENTER) { if (!fc_nav(code)) fc_key('\n'); }
        else if (!code || !fc_nav(code)) { if (code == KB_DEL) fc_key(127); else if (k > 0 && k < 256) fc_key((char)k); }
        if (!fc_active() && g_after && !*g_say) g_after = A_NONE;
        return 1;
    }
    if (g_pop && g_pop < P_OWN) { g_pop = P_NONE; return 1; }
    return 0;
}
int over_click(int x, int y) {
    if (g_pop == P_ASK) { ask_click(x, y); return 1; }
    if (ctxmenu_is_open()) {
        int other = menu_at(x, y);
        if (ctxmenu_click(x, y) && other < 0) return 1;
        if (other >= 0) { int was = g_menu; ctxmenu_close(); if (other != was) menu_open(other); }
        return 1;
    }
    if (fc_active()) { fc_click(x, y); if (!fc_active() && !g_pop && g_after && FILES.dirty()) g_after = A_NONE; return 1; }
    if (g_pop == P_KEYS) { g_pop = P_NONE; return 1; }
    return 0;
}
void over_close(void) { if (g_pop != P_ASK) { fc_close(); ctxmenu_close(); leave_for(A_CLOSE); } }
int over_moved(int x, int y) {
    int tool = tool_at(g_mx, g_my), m = menu_at(g_mx, g_my), o = menu_at(x, y);
    g_mx = x; g_my = y;
    if (ctxmenu_is_open()) { ctxmenu_hover(x, y); if (g_menu >= 0 && o >= 0 && o != g_menu) { ctxmenu_close(); menu_open(o); } }
    return tool_at(x, y) != tool || o != m || g_pop == P_COLOR || g_pop == P_PAPER;
}
uint32_t over_sig(void) { return g_gen * 2654435761u ^ ctxmenu_signature() ^ fc_generation() * 40503u; }
