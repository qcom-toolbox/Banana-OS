/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef STARTMENU_MENU_H
#define STARTMENU_MENU_H
#include "fb.h"
#include "pkg.h"
#include "../launcher/catalog.h"

/* The Start menu (menu.c), drawn in the popup window main.c keeps; the
 * window is the menu, fb_info() its size (kport). */

/* what it asks the desktop for (main.c: deskctl) */
enum { SM_TERMINAL = 1, SM_FILES, SM_BROWSER, SM_NOTEPAD, SM_APPS, SM_TASKMGR, SM_SETTINGS, SM_INSTALL,
       SM_SHUTDOWN, SM_RESTART, SM_LOCK, SM_QUIT, SM_SLEEP, SM_DEVMGR, SM_DISKMGR, SM_SWITCH };

/* from the desktop (deskctl menu) and the package manager (main.c) */
extern int g_installer, g_sleep_ok, g_users;
extern launcher_app_t g_pkgs[48];
extern int g_npkgs;

int  startmenu_own(const char* title);          /* a program the menu lists itself (not from its package) */
void startmenu_reset(void);                     /* opening: the programs, no search */
void startmenu_draw(const fb_info_t* fi);
int  startmenu_contains(const fb_info_t* fi, int mx, int my);
void startmenu_click(const fb_info_t* fi, int mx, int my);
void startmenu_hover(const fb_info_t* fi, int mx, int my);
void startmenu_key(char c);                     /* typing searches, Enter opens */
void startmenu_escape(void);                    /* Esc: clears the search, else closes */
void startmenu_arrow(char code);                /* A B C D: up, down, right, left */
void startmenu_wheel(int dz);
/* the program under the pointer (a right-click): 1, its SM_* (0: an
 * installed app, then app), and its name as the menu shows it */
int  startmenu_program_at(const fb_info_t* fi, int mx, int my, int* sm, char* app, int acap, char* label, int lcap);
uint32_t startmenu_signature(void);
int  startmenu_width(void);

/* main.c does what the menu asks for */
void host_action(int sm);
void host_run_app(const char* name);
void host_open_path(const char* path);
void host_close(void);
void host_program_icon(int sm, const char* app, int x, int y, int big, uint32_t bg);

#endif
