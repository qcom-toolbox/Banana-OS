/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef STARTMENU_H
#define STARTMENU_H

#include "types.h"

/* The Start button: a round orb with a banana, Windows 7 style. The menu it
 * opens is apps/startmenu, a popup window in ring 3 (kernel/gui.c shows it
 * above the button and hands it the pointer and the keys). */

/* the Start button at x, y in a bar of height h */
void startmenu_draw_orb(int x, int y, int h, int pressed, int hover);
#define STARTMENU_ORB_W 44

#endif
