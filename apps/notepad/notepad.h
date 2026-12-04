/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NOTEPAD_H
#define NOTEPAD_H

#include "types.h"
#include "winframe.h"
#include "fb.h"

/*
 * Notepad (apps/notepad): the text editor, the kernel's old window code in
 * a ring-3 app - mouse and keyboard editing, selection, cut/copy/paste
 * through the system clipboard, undo, find, open/save, scrollbars. main.c
 * gives it the window's events.
 */

void notepad_open(const char* path);   /* NULL: keep what is open (or a new text) */
void notepad_close(void);
int  notepad_is_open(void);
void notepad_request_close(void);      /* the close button: "save changes?" first */

void notepad_draw(const fb_info_t* fi);
int  notepad_contains(int mx, int my);
void notepad_click(int mx, int my);
void notepad_mouse(int mx, int my, int left);
uint32_t notepad_signature(void);

void notepad_key(char c);           /* a keystroke (ESC sequences come byte by byte) */
void notepad_fkey(int k);          /* F3, F5 (KEYF_*) */
void notepad_paste(void);
void notepad_context_menu(int mx, int my);
void notepad_wheel(int mx, int my, int dz);   /* scrolls the text (+ = down) */

void notepad_resize(int w, int h);             /* the window's client area */
void notepad_title(char* out, int cap);        /* "*name - Notepad" */

/* main.c: whether its window has the keyboard; the rest of an arrow key's
 * ESC [ X (0 when there is none) */
int  gui_notepad_focused(void);
char keyboard_try_getchar(void);

#endif
