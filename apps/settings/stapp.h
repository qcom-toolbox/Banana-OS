/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef STAPP_H
#define STAPP_H
/* Settings' window (settings.c), for the app's main.c */
#include <stdint.h>
#include "fb.h"
#include "winframe.h"

void settings_open(void);
void settings_open_page(int page);          /* SETTINGS_PAGE_* (settings.h) */
void settings_show_app(const char* name);   /* Apps, with it selected */
void settings_show_status(const char* msg);
void settings_close(void);
int  settings_is_open(void);
int  settings_contains(int mx, int my);
void settings_size(int w, int h);           /* the window's inside */
void settings_draw(const fb_info_t* fi);
uint32_t settings_signature(void);          /* changes when it must be drawn again */
void settings_click(int mx, int my);
void settings_rclick(int mx, int my);
void settings_mouse(int mx, int my, int left);
void settings_wheel(int mx, int my, int dz);
void settings_key(char c);
int  settings_navkey(int code);             /* kbnav.h codes: 1 if it took it */
win_geom_t* settings_geom(void);
#endif
