/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FILES_EXPLORER_H
#define FILES_EXPLORER_H
/* Files (apps/files): the explorer (explorer.c) - main.c drives it */
#include "types.h"
#include "winframe.h"
#include "fb.h"
#include "fs.h"

void explorer_open(const char* path);   /* NULL: home folder; "::thispc" */
void explorer_close(void);
void explorer_select(const char* name);
int  explorer_is_open(void);
void explorer_draw(const fb_info_t* fi);
int  explorer_contains(int mx, int my);
void explorer_click(int mx, int my);
void explorer_mouse(int mx, int my, int left);
void explorer_rclick(int mx, int my);
void explorer_menu_key(void);
void explorer_drag_over(int mx, int my);
int  explorer_drop(const char (*paths)[FS_PATH_LEN], int n, int mx, int my, int copy);
int  explorer_launch(const char* path);  /* 1: it wants the window */
void explorer_start_rename(void);
void explorer_refresh(void);
void explorer_key(char c);
void explorer_fkey(int k);
uint32_t explorer_signature(void);
void explorer_wheel(int mx, int my, int dz);
void explorer_poll(void);                /* an administrator's answer, a finished install */
void explorer_title(char* out, int cap);
const char* explorer_path(void);
void explorer_resize(int w, int h);
win_geom_t* explorer_geom(void);
#endif
