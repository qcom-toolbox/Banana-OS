/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The administrator prompt's window (eprompt.h). */
#include "eprompt.h"
#include "appwin.h"
#include "elevate.h"
#include "gfx.h"
#include "i18n.h"
#include "kstring.h"
#include "osk.h"
#include "theme.h"

/* ── the administrator prompt (kernel/elevate.c) ──────────────────────
 * Not over the whole screen and stopping nothing: a small window in the
 * bottom-right corner, over the others, until it is answered. Yes / No for
 * an administrator (a password if Settings asks for one); a standard user
 * picks an administrator and types that one's password. Its keys only
 * once clicked into (or when it shows a password field). */
static int ep_btn(const elevate_prompt_t* e, int which, int* bx, int* by, int* bw) {
    *bw = 76;
    *by = e->y + e->h - 34;
    *bx = which ? e->x + e->w - 12 - *bw : e->x + e->w - 12 - 2 * *bw - 8;
    return 0;
}

void eprompt_draw(const fb_info_t* fi) {
    elevate_prompt_t* e = elevate_prompt();
    if (!e->open) return;
    char asks[96], what[96];
    ksnprintf(asks, sizeof(asks), _("%s wants to"), e->app);
    ksnprintf(what, sizeof(what), "%s.", _(e->what));
    int w = 360, h = 122 + (e->admin_pick ? 22 : 0) + (e->need_password ? 30 : 0) + (e->err[0] ? 16 : 0);
    if (gfx_text_width(asks) + 28 > w) w = gfx_text_width(asks) + 28;     /* as wide as its words */
    if (gfx_text_width(what) + 28 > w) w = gfx_text_width(what) + 28;
    if (e->err[0] && gfx_text_width(_(e->err)) + 28 > w) w = gfx_text_width(_(e->err)) + 28;
    if (w > (int)fi->width) w = (int)fi->width;
    int x = (int)fi->width - w - 14, y = (int)fi->height - APPWIN_BAR_H - osk_bottom_h() - h - 14;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    e->x = x; e->y = y; e->w = w; e->h = h;
    uint32_t bg = TC(0x1D232C), edge = elevate_prompt_focused() ? TC(0xF0B429) : TC(0x505E74);
    gfx_fill_rect(x + 4, y + 4, w, h, TC(0x080A0E));
    gfx_bevel(x, y, w, h, bg, edge, TC(0x10151D));
    gfx_fill_rect(x + 1, y + 1, w - 2, 24, TC(0x3A3320));
    /* a shield */
    gfx_fill_rect(x + 10, y + 6, 10, 9, TC(0xF0B429));
    gfx_fill_rect(x + 12, y + 15, 6, 3, TC(0xF0B429));
    gfx_draw_text(x + 28, y + 8, _("Administrator rights"), TC(0xFFFFFF), TC(0x3A3320));
    gfx_draw_text_clip(x + 14, y + 36, asks, w - 20, TC(0xE8EEF6), bg);
    gfx_draw_text_clip(x + 14, y + 52, what, w - 20, TC(0xE8EEF6), bg);
    int yy = y + 72;
    if (e->admin_pick) {
        char line[96];
        ksnprintf(line, sizeof(line), "%s %s  >", _("As:"), e->admin[0] ? e->admin : "?");
        gfx_draw_text(x + 14, yy, line, TC(0x9AC8FF), bg);
        yy += 22;
    }
    if (e->need_password) {
        gfx_fill_rect(x + 14, yy, w - 28, 22, TC(0xFFFFFF));
        gfx_fill_rect(x + 14, yy + 21, w - 28, 1, TC(0x1A73E8));
        char dots[40];
        int n = (int)strlen(e->typed);
        if (n > 38) n = 38;
        for (int i = 0; i < n; i++) dots[i] = '*';
        dots[n] = 0;
        if (n) gfx_draw_text(x + 20, yy + 7, dots, TC(0x101010), TC(0xFFFFFF));
        else gfx_draw_text(x + 20, yy + 7, elevate_prompt_focused() ? "" : _("password - click here"), TC(0x8A929E), TC(0xFFFFFF));
        if (elevate_prompt_focused()) gfx_fill_rect(x + 20 + n * 8, yy + 4, 1, 14, TC(0x202020));
        yy += 30;
    }
    if (e->err[0]) gfx_draw_text_clip(x + 14, yy, _(e->err), w - 20, TC(0xF08070), bg);
    int bx, by, bw;
    ep_btn(e, 0, &bx, &by, &bw);
    gfx_bevel(bx, by, bw, 24, TC(0x405478), TC(0x6B7892), TC(0x222A36));
    gfx_draw_text(bx + (bw - gfx_text_width(_("Yes"))) / 2, by + 8, _("Yes"), TC(0xFFFFFF), TC(0x405478));
    ep_btn(e, 1, &bx, &by, &bw);
    gfx_bevel(bx, by, bw, 24, TC(0x303740), TC(0x535D6E), TC(0x15191F));
    gfx_draw_text(bx + (bw - gfx_text_width(_("No"))) / 2, by + 8, _("No"), TC(0xE8EEF6), TC(0x303740));
}

/* 1 if the click was the prompt's (a click elsewhere: its keys go back) */
int eprompt_click(int mx, int my) {
    elevate_prompt_t* e = elevate_prompt();
    if (!e->open) return 0;
    if (mx < e->x || mx >= e->x + e->w || my < e->y || my >= e->y + e->h) {
        if (!e->need_password) elevate_prompt_focus(0);       /* (a password being typed keeps them) */
        return 0;
    }
    int bx, by, bw;
    ep_btn(e, 0, &bx, &by, &bw);
    if (mx >= bx && mx < bx + bw && my >= by && my < by + 24) { elevate_prompt_answer(1); return 1; }
    ep_btn(e, 1, &bx, &by, &bw);
    if (mx >= bx && mx < bx + bw && my >= by && my < by + 24) { elevate_prompt_answer(0); return 1; }
    if (e->admin_pick && my >= e->y + 68 && my < e->y + 90) { elevate_prompt_next_admin(); return 1; }
    elevate_prompt_focus(1);
    return 1;
}

void eprompt_key(char c) {
    elevate_prompt_t* e = elevate_prompt();
    if (!e->open) return;
    if (c == '\n' || c == '\r') { elevate_prompt_answer(1); return; }
    if (c == 27) { elevate_prompt_answer(0); return; }
    if (c == '\t' && e->admin_pick) { elevate_prompt_next_admin(); return; }
    if (!e->need_password) {                                   /* (Yes / No: y or n, and the language's own letters) */
        char k = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
        if (k == 'y' || k == (_("Yes")[0] | 32)) elevate_prompt_answer(1);
        else if (k == 'n') elevate_prompt_answer(0);
        return;
    }
    size_t n = strlen(e->typed);
    if (c == '\b' || c == 127) { if (n) e->typed[n - 1] = 0; }
    else if ((unsigned char)c >= 32 && n + 1 < sizeof(e->typed)) { e->typed[n] = c; e->typed[n + 1] = 0; }
    e->err[0] = 0;
}
