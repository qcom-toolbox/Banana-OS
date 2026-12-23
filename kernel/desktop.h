/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DESKTOP_H
#define DESKTOP_H

/*
 * The desktop's program, seen from the system (64-bit): it is started when
 * the desktop is turned on (startx, or at the start of the computer), as
 * the user who is logged in, and again if it ends - the apps' windows are
 * the system's (kernel/winsrv.h) and are still there. gui/gui.h's calls are
 * answered here: most are a message to the program (kernel/screendev.h).
 *
 * The lock screen and the choice of another user (gui/login.c) are the
 * system's: the program has neither the screen nor the keyboard then.
 */
void desktop_lock(int pick_user);      /* soon, by the console's task */
void desktop_quit(int console);               /* "Exit to shell" */

#endif
