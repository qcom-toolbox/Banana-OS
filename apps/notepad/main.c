/* SPDX-License-Identifier: GPL-3.0-or-later */
/* notepad [FILE]: the text editor's window (notepad.c) */
#include <banana.h>
#include <stdio.h>
#include <string.h>
#include "i18n.h"
#include "kport.h"
#include "notepad.h"
#include "ctxmenu.h"
#include "kbnav.h"
#include "keyboard.h"
#include "gfx.h"

static int g_win, g_focused = 1;
static const char* g_rest;               /* an arrow key's ESC [ X, the part not read yet */

int  gui_notepad_focused(void) { return g_focused; }
char keyboard_try_getchar(void) { return g_rest && *g_rest ? *g_rest++ : 0; }

static void target(void) {
    int w = 0, h = 0;
    __banana->win_size(g_win, &w, &h);
    kport_target(__banana->win_pixels(g_win), w, w, h);
    notepad_resize(w, h);
}

/* a key as the kernel's keyboard gave it to Notepad: arrows and the like as ESC [ ... */
static void key(int k) {
    const char* seq = NULL;
    switch (k) {
    case BANANA_KEY_UP: seq = "\033[A"; break;
    case BANANA_KEY_DOWN: seq = "\033[B"; break;
    case BANANA_KEY_RIGHT: seq = "\033[C"; break;
    case BANANA_KEY_LEFT: seq = "\033[D"; break;
    case BANANA_KEY_HOME: seq = "\033[H"; break;
    case BANANA_KEY_END: seq = "\033[F"; break;
    case BANANA_KEY_PGUP: seq = "\033[5~"; break;
    case BANANA_KEY_PGDN: seq = "\033[6~"; break;
    case BANANA_KEY_DELETE: seq = "\033[3~"; break;
    }
    if (seq) {
        g_rest = seq + 1;
        notepad_key(27);
        while (g_rest && *g_rest) notepad_key(*g_rest++);   /* (what a dialog did not take) */
        g_rest = NULL;
        return;
    }
    if (k >= BANANA_KEY_F1 && k <= BANANA_KEY_F12) { notepad_fkey(KEYF_F1 + (k - BANANA_KEY_F1)); return; }
    if (k == 27) {                                /* a lone Esc: the kernel's copy saw it end with the next key */
        notepad_key(27);
        notepad_key(0);
        return;
    }
    if (k == '\r') k = '\n';
    if (k == 127) k = '\b';
    if (k > 0 && k < 256) notepad_key((char)k);
}

int main(int argc, char** argv) {
    kport_refresh();                                 /* (the theme, and the language: the title is in it) */
    g_win = __banana->win_open(_("Notepad"), 640, 460);
    if (g_win < 0) { fputs("notepad: Notepad is part of the desktop - run `startx` first (or use `edit`)\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 300, 180);
    __banana->win_wheel(g_win);
    target();
    gfx_init();
    notepad_open(argc > 1 ? argv[1] : NULL);
    uint32_t shown = 0, refreshed = __banana->ticks_ms();
    char title[160] = "", t[160];
    int left = 0;
    while (notepad_is_open()) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: notepad_request_close(); break;
            case BANANA_EV_RESIZE: target(); shown = 0; break;
            case BANANA_EV_FOCUS: g_focused = ev.x; shown = 0; break;
            case BANANA_EV_MOUSE_DOWN:
                if (ctxmenu_is_open() && ev.button == 1) { ctxmenu_click(ev.x, ev.y); break; }
                if (ev.button == 2) notepad_context_menu(ev.x, ev.y);
                else if (ev.button == 1) { left = 1; notepad_click(ev.x, ev.y); }
                break;
            case BANANA_EV_MOUSE_UP: if (ev.button == 1) left = 0; notepad_mouse(ev.x, ev.y, left); break;
            case BANANA_EV_MOUSE_MOVE:
                if (ctxmenu_is_open()) ctxmenu_hover(ev.x, ev.y);
                notepad_mouse(ev.x, ev.y, left);
                break;
            case BANANA_EV_WHEEL: notepad_wheel(ev.x, ev.y, ev.y); break;
            case BANANA_EV_DROP: {                    /* a file dropped on it: opened */
                char p[512];
                if (__banana->win_dropped(g_win, 0, p, sizeof(p)) == 0) notepad_open(p);
                break;
            }
            case BANANA_EV_KEY:
                if (ctxmenu_is_open()) {
                    int code = ev.key == BANANA_KEY_UP ? KB_UP : ev.key == BANANA_KEY_DOWN ? KB_DOWN :
                               ev.key == '\r' || ev.key == '\n' ? KB_ENTER : ev.key == 27 ? KB_ESC : 0;
                    if (code) { ctxmenu_key(code); break; }
                }
                key(ev.key);
                break;
            }
        }
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= 1000) {                /* the theme, the language */
            refreshed = now;
            if (kport_refresh()) shown = 0;
        }
        if (!notepad_is_open()) break;
        notepad_title(t, sizeof(t));
        if (strcmp(t, title)) { strcpy(title, t); __banana->win_set_title(g_win, title); }
        uint32_t sig = notepad_signature() ^ ctxmenu_signature();
        if (sig != shown || !shown) {
            notepad_draw(NULL);
            if (ctxmenu_is_open()) ctxmenu_draw();
            __banana->win_update(g_win);
            shown = sig ? sig : 1;
        } else if (!any) __banana->sleep_ms(30);
    }
    __banana->win_close(g_win);
    return 0;
}
