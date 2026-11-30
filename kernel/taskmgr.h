/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TASKMGR_H
#define TASKMGR_H

#include "types.h"
#include "winframe.h"
#include "fb.h"

/*
 * Task Manager: Overview (a live card a device - CPU, memory, disk,
 * network, GPU - and the chosen one's graph and details), Processes (the
 * apps and the system's tasks, their CPU and memory; Switch to, End task)
 * and Tasks (every kernel task, its state, core, CPU time and priority).
 * Open it from the desktop, the Start menu, a right-click on the taskbar,
 * or `taskmgr` in a terminal.
 */

void taskmgr_open(void);
void taskmgr_show_perf(int what);        /* Overview: 0 CPU, 1 each core, 2 GPU */
void taskmgr_close(void);
int  taskmgr_is_open(void);
void taskmgr_draw(const fb_info_t* fi);
int  taskmgr_contains(int mx, int my);
void taskmgr_click(int mx, int my);
void taskmgr_mouse(int mx, int my, int left);
void taskmgr_rclick(int mx, int my);
void taskmgr_wheel(int mx, int my, int dz);
uint32_t taskmgr_signature(void);

int  taskmgr_navkey(int code);       /* kbnav.h keys */
void taskmgr_key(char c);            /* typing: the lists' filter; Esc */

/* its window's geometry, for the window manager (kernel/gui.c) */
win_geom_t* taskmgr_geom(void);

#endif
