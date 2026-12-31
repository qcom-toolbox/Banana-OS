/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SETTINGS_H
#define SETTINGS_H

#include "types.h"

/*
 * The system's settings (their window: apps/settings, in ring 3; what it
 * reads and changes: kernel/sysconf.c) - the preferences in one window - wallpaper, sound
 * volume, keyboard layout, network, date & time, the installed apps
 * (open, stop, update, uninstall) and information about the computer. Open it from the desktop, the Start menu or `settings`
 * in a terminal.
 *
 * Volume and keyboard layout are kept in /etc/settings.conf and applied
 * at boot (wallpaper and network keep their own files, see wallpaper.h
 * and net/netconf.h), so on an installed disk they survive a reboot.
 */

#define CFG_SETTINGS "/etc/settings.conf"

#define SETTINGS_PAGE_DISPLAY 0
#define SETTINGS_PAGE_THEMES  1
#define SETTINGS_PAGE_FONTS   2
#define SETTINGS_PAGE_SCREEN  3
#define SETTINGS_PAGE_SOUND   5
#define SETTINGS_PAGE_KEYBOARD 6
#define SETTINGS_PAGE_MOUSE   8
#define SETTINGS_PAGE_LANGUAGE 7
#define SETTINGS_PAGE_NETWORK 9
#define SETTINGS_PAGE_TIME    10
#define SETTINGS_PAGE_TASKBAR 4
#define SETTINGS_PAGE_STARTUP 11
#define SETTINGS_PAGE_APPS    12
#define SETTINGS_PAGE_ABOUT   13
#define SETTINGS_PAGE_WIFI    14
#define SETTINGS_PAGE_POWER   15
#define SETTINGS_PAGE_UPDATE  16
#define SETTINGS_PAGE_USERS   17
#define SETTINGS_PAGE_FIREWALL 18
/* a .ttf file becomes an installed font (copied to FONT_DIR); 0, or -1 -
 * msg says what happened either way */
int  settings_install_font(const char* path, char* msg, int cap);

/* applies /etc/settings.conf (boot, once the filesystem is there) */
void settings_boot(void);

/* saves one setting in /etc/settings.conf (and on the installed disk) */
void settings_set(const char* key, const char* value);
int  settings_get(const char* key, char* out, int cap);

#endif
