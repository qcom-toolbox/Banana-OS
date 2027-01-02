/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PROGICONS_H
#define PROGICONS_H
#include "types.h"

/* The programs' icons, 16 x 16 (progicon_scale 1: the taskbar, the menus) or
 * 32 x 32 (2: the desktop); x, y: a box of 14 or 28 pixels they are in the middle of */
extern int progicon_scale;
void progicon_terminal(int x, int y);
void progicon_files(int x, int y);
void progicon_notepad(int x, int y);
void progicon_browser(int x, int y);
void progicon_apps(int x, int y);
void progicon_taskmgr(int x, int y);
void progicon_devmgr(int x, int y);
void progicon_diskmgr(int x, int y);
void progicon_settings(int x, int y);
void progicon_install(int x, int y);
void progicon_window(int x, int y);                        /* (a window of none of them) */
/* an installed app: its picture (/apps/NAME/icon.png), else a tile with its
 * colour and initial from its name */
void progicon_app(const char* name, int x, int y);

#endif
