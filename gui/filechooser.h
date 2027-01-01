/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FILECHOOSER_H
#define FILECHOOSER_H

#include "types.h"

/*
 * "Choose a file": a panel drawn inside another window (Settings uses it to
 * pick a wallpaper picture and a font to install). Places on the left
 * (Home, Documents, Pictures, Downloads, each drive, the whole disk), the
 * folder's path, each part of it a button, its folders and the files the
 * filter accepts, by name, date or size; a double click (or Open) chooses,
 * Esc or Cancel closes it.
 */

typedef int  (*fc_filter_t)(const char* name);
typedef void (*fc_done_t)(const char* path);

void     fc_open(const char* title, const char* start_dir, fc_filter_t filter, fc_done_t done);
/* Save As: a file name to type (name: the one to start with), the folder to
 * pick, the program's kind of file or all files; done gets the path (a name
 * that is taken asks to replace it first) */
void     fc_save(const char* title, const char* start_dir, const char* name, fc_done_t done);
/* that kind, before fc_save: "Workbook", ".xlsx" (Text Documents, ".txt" if never said) */
void     fc_types(const char* kind, const char* ext);
int      fc_active(void);
void     fc_close(void);
void     fc_draw(int x, int y, int w, int h);
int      fc_click(int mx, int my);          /* (inside the last drawn panel) */
/* the mouse moved, or its button went up (down: the left one is held): 1 if it must be drawn again */
int      fc_mouse(int mx, int my, int down);
void     fc_wheel(int dz);
void     fc_key(char c);
int      fc_nav(int code);                  /* kbnav.h keys: arrows, Enter, Esc, Tab (places) */
uint32_t fc_generation(void);               /* changes when it must be drawn again */

#endif
