/* SPDX-License-Identifier: GPL-3.0-or-later */
/* emojipick: the emoji panel (Win+.), in ring 3. It was the kernel's
 * (kernel/emojipick.c); the same panel (panel.c), here in a popup window of
 * its own (win_popup): the desktop starts this app as its user, shows the
 * window above the taskbar (BANANA_EV_SHOW), hands it the pointer, the
 * wheel and the keys, and hides it again (BANANA_EV_HIDE). An emoji picked
 * is typed into the window in front once the panel is hidden (guikeys).
 * The emoji used lately are the user's: ~/.config/emoji-recent.
 *
 * `emojipick --search WORDS`: how many emoji the search finds, and the
 * first (for the tests). */
#include <banana.h>
#include <stdio.h>
#include <string.h>
#include "kport.h"
#include "kbnav.h"
#include "gfx.h"
#include "emojipick.h"
#include "popupapp.h"

extern const int EP_PW, EP_PH;
int         ep_search_count(const char* query, const char** first);
const char* ep_take_insert(void);
void        ep_open(void);

static int      g_win = -1, g_w, g_h, g_shown, g_run = 1;
static uint32_t g_gen;

static void target(void) {
    __banana->win_size(g_win, &g_w, &g_h);
    kport_target(__banana->win_pixels(g_win), g_w, g_w, g_h);
    g_gen++;
}

static void clear(void) {
    uint32_t* px = __banana->win_pixels(g_win);
    for (long i = 0; i < (long)g_w * g_h; i++) px[i] = BANANA_CLEAR;
}

static void draw(void) {
    clear();
    ep_draw(NULL, 0);
    __banana->win_update(g_win);
}

int main(int argc, char** argv) {
    if (argc >= 3 && !strcmp(argv[1], "--search")) {
        char q[64] = "";
        for (int i = 2; i < argc; i++) {
            if (i > 2) strncat(q, " ", sizeof(q) - strlen(q) - 1);
            strncat(q, argv[i], sizeof(q) - strlen(q) - 1);
        }
        const char* first = NULL;
        int n = ep_search_count(q, &first);
        printf("%d %s\n", n, first ? first : "-");
        return 0;
    }
    if (!BANANA_HAS(__banana, win_popup)) { fputs("emojipick: this system has no popup windows (win_popup)\n", stderr); return 1; }
    kport_refresh();
    gfx_init();
    g_win = popupapp_open(EP_PW, EP_PH);
    if (g_win < 0) { fputs("emojipick: the desktop's emoji panel: only with the desktop, as its user\n", stderr); return 1; }
    target();
    uint32_t shown_sig = 0, refreshed = __banana->ticks_ms();
    int drawn = 0;
    while (g_run) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: g_run = 0; break;                 /* the desktop quits */
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_SHOW: g_shown = 1; if (!ep_is_open()) ep_open(); break;
            case BANANA_EV_HIDE:                                    /* (cleared: nothing old shows when it opens again) */
                g_shown = 0;
                ep_close();
                clear();
                __banana->win_update(g_win);
                break;
            case BANANA_EV_MOUSE_DOWN: if (ev.button == 1) ep_click(NULL, 0, ev.x, ev.y); break;
            case BANANA_EV_WHEEL: ep_wheel(NULL, 0, 0, 0, ev.y); break;
            case BANANA_EV_KEY: ep_key(popupapp_code(ev.key)); break;
            }
            g_gen++;
        }
        if (!g_run) break;
        if (g_shown && !ep_is_open()) {                          /* (closed by itself: Esc, an emoji picked) */
            g_shown = 0;
            __banana->win_popup_done(g_win);
            clear();
            __banana->win_update(g_win);
            const char* e = ep_take_insert();                   /* (hidden first: it goes to the window in front) */
            if (e) kport_cmd("guikeys %s", e);
        }
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= (g_shown ? 1000u : 3000u)) {         /* the theme, the language */
            refreshed = now;
            if (kport_refresh()) g_gen++;
        }
        if (g_shown && (g_gen != shown_sig || !drawn)) {
            draw();
            shown_sig = g_gen;
            drawn = 1;
        } else if (!any) {
            __banana->sleep_ms(g_shown ? 10 : 30);
        }
        if (!g_shown) drawn = 0;
    }
    __banana->win_close(g_win);
    return 0;
}
