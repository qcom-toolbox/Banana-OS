/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * files: the Files window (explorer.c) - `files [PATH]`, the desktop's
 * Files icon, a folder opened anywhere on the desktop.
 *
 *   files [--select NAME | --rename NAME] [PATH | ::thispc]
 *   files --launch PATH      a file opened as a double click would: no
 *                            window unless it wants one (a folder)
 */
#include <banana.h>
#include <stdio.h>
#include <string.h>
#include "i18n.h"
#include "kport.h"
#include "explorer.h"
#include "fsx.h"
#include "kbnav.h"
#include "ctxmenu.h"
#include "keyboard.h"
#include "gfx.h"

static int g_win;

static void target(void) {
    int w = 0, h = 0;
    __banana->win_size(g_win, &w, &h);
    kport_target(__banana->win_pixels(g_win), w, w, h);
    explorer_resize(w, h);
}

static int nav_code(int k) {
    switch (k) {
    case BANANA_KEY_UP: return KB_UP;
    case BANANA_KEY_DOWN: return KB_DOWN;
    case '\t': return (__banana->key_mods() & BANANA_MOD_SHIFT) ? KB_BACKTAB : KB_TAB;
    case '\r': case '\n': return KB_ENTER;
    case 27: return KB_ESC;
    default: return 0;
    }
}

/* a key as the desktop gave it to the kernel's Files: arrows as ESC [ X */
static void key(int k) {
    const char* seq = NULL;
    switch (k) {
    case BANANA_KEY_UP: seq = "A"; break;
    case BANANA_KEY_DOWN: seq = "B"; break;
    case BANANA_KEY_RIGHT: seq = "C"; break;
    case BANANA_KEY_LEFT: seq = "D"; break;
    case BANANA_KEY_HOME: seq = "H"; break;
    case BANANA_KEY_END: seq = "F"; break;
    case BANANA_KEY_DELETE: seq = "P"; break;
    }
    if (seq) { explorer_key(27); explorer_key('['); explorer_key(seq[0]); return; }
    if (k >= BANANA_KEY_F1 && k <= BANANA_KEY_F12) {
        int n = k - BANANA_KEY_F1, m = __banana->key_mods();
        if (n == 9 && (m & BANANA_MOD_SHIFT)) { explorer_menu_key(); if (ctxmenu_is_open()) ctxmenu_select_first(); return; }   /* Shift+F10 */
        explorer_fkey(KEYF_F1 + n);
        return;
    }
    if (k == 27) { explorer_key(27); explorer_key(0); return; }     /* (a lone Esc) */
    if (k == '\r') k = '\n';
    if (k > 0 && k < 256) explorer_key((char)k);
}

static uint32_t g_seen_gen, g_seen_mtime;
static char g_seen_path[FS_PATH_LEN];

/* files changed by others (a terminal, the desktop): read the folder again */
static void watch(void) {
    uint32_t gen = fx_fsgen(), mt = fx_mtime(explorer_path());
    if (strcmp(g_seen_path, explorer_path())) {
        snprintf(g_seen_path, sizeof(g_seen_path), "%s", explorer_path());
        g_seen_gen = gen; g_seen_mtime = mt;
        return;
    }
    if (gen != g_seen_gen || mt != g_seen_mtime) {
        g_seen_gen = gen; g_seen_mtime = mt;
        explorer_refresh();
    }
}

int main(int argc, char** argv) {
    const char *path = NULL, *sel = NULL, *ren = NULL;
    int launch = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--launch")) launch = 1;
        else if (!strcmp(argv[i], "--select") && i + 1 < argc) sel = argv[++i];
        else if (!strcmp(argv[i], "--rename") && i + 1 < argc) ren = argv[++i];
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            puts("usage: files [--select NAME | --rename NAME] [PATH | ::thispc]\n       files --launch PATH");
            return 0;
        }
        else path = argv[i];
    }
    kport_refresh();
    if (launch) {
        if (!path) { fputs("files: --launch PATH\n", stderr); return 1; }
        if (!explorer_launch(path)) return 0;      /* (handed to its app) */
    }
    g_win = __banana->win_open(_("Files"), 760, 500);
    if (g_win < 0) { fputs("files: the Files window is part of the desktop (startx) - `ls` lists files here\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 560, 330);
    __banana->win_wheel(g_win);
    target();
    gfx_init();
    if (!launch) explorer_open(path);
    if (sel || ren) explorer_select(sel ? sel : ren);
    if (ren) explorer_start_rename();
    uint32_t shown = 0, refreshed = __banana->ticks_ms();
    char title[96], shown_title[96] = "";
    int left = 0;
    while (explorer_is_open()) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: explorer_close(); break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_MOUSE_DOWN:
                if (ctxmenu_is_open()) { if (ev.button == 1) ctxmenu_click(ev.x, ev.y); else ctxmenu_close(); break; }
                if (ev.button == 2) explorer_rclick(ev.x, ev.y);
                else if (ev.button == 1) { left = 1; explorer_click(ev.x, ev.y); }
                break;
            case BANANA_EV_MOUSE_UP:
                if (ev.button == 1 && left) { left = 0; explorer_mouse(ev.x, ev.y, 0); }
                break;
            case BANANA_EV_MOUSE_MOVE:
                if (ctxmenu_is_open()) { ctxmenu_hover(ev.x, ev.y); break; }
                if (left && !(ev.buttons & 1)) left = 0;
                explorer_mouse(ev.x, ev.y, left);
                break;
            case BANANA_EV_WHEEL: explorer_wheel(ev.x, ev.y, ev.y); break;
            case BANANA_EV_DROP: {
                static char paths[64][FS_PATH_LEN];
                int n = 0;
                for (int i = 0; i < ev.key && n < 64; i++)
                    if (__banana->win_dropped(g_win, i, paths[n], FS_PATH_LEN) > 0) n++;
                if (n) explorer_drop((const char (*)[FS_PATH_LEN])paths, n, ev.x, ev.y, (__banana->key_mods() & BANANA_MOD_CTRL) != 0);
                break;
            }
            case BANANA_EV_KEY: {
                int code = nav_code(ev.key);
                if (ctxmenu_is_open() && code) { ctxmenu_key(code); break; }
                if (ctxmenu_is_open() && ev.key != 27) break;
                key(ev.key);
                break;
            }
            }
        }
        explorer_poll();
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= 1000) {                /* the theme, the language; files changed elsewhere */
            refreshed = now;
            if (kport_refresh()) shown = 0;
            watch();
        }
        if (!explorer_is_open()) break;
        explorer_title(title, sizeof(title));
        if (strcmp(title, shown_title)) {
            snprintf(shown_title, sizeof(shown_title), "%s", title);
            __banana->win_set_title(g_win, title);
        }
        uint32_t sig = explorer_signature() ^ ctxmenu_signature();
        if (sig != shown || !shown) {
            explorer_draw(NULL);
            if (ctxmenu_is_open()) ctxmenu_draw();
            __banana->win_update(g_win);
            shown = sig ? sig : 1;
        } else if (!any) __banana->sleep_ms(30);
    }
    __banana->win_close(g_win);
    return 0;
}
