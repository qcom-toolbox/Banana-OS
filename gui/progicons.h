/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PROGICONS_H
#define PROGICONS_H
#include "types.h"

/* The programs' icons: 14 x 14 drawings at progicon_scale times their size
 * (1 in the menus and on the taskbar, 2 on the desktop and in the Start
 * menu's big list), x, y their top left; bg what is behind them. */
extern int progicon_scale;
void progicon_bevel_box(int x, int y, int w, int h, uint32_t base, uint32_t hi, uint32_t lo);
void progicon_terminal(int x, int y, uint32_t bg);
void progicon_files(int x, int y, uint32_t bg);
void progicon_notepad(int x, int y, uint32_t bg);
void progicon_browser(int x, int y, uint32_t bg);
void progicon_apps(int x, int y, uint32_t bg);
void progicon_taskmgr(int x, int y, uint32_t bg);
void progicon_devmgr(int x, int y, uint32_t bg);
void progicon_diskmgr(int x, int y, uint32_t bg);
void progicon_settings(int x, int y, uint32_t bg);
void progicon_install(int x, int y, uint32_t bg);
/* an installed app: its picture (/apps/NAME/icon.png), else a little
 * window with a colour and the initial from its name */
void progicon_app(const char* name, int x, int y, uint32_t bg);

#endif
