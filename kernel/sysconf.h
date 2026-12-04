/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SYSCONF_H
#define SYSCONF_H
#include "types.h"
/* Settings' window (apps/settings) reads these (kernel/sysconf.c) */
void sysconf_print(char* buf, uint32_t cap);         /* /proc/sysconf */
void sysconf_thumbs_print(char* buf, uint32_t cap);  /* /proc/wpthumbs */
void sysconf_apps_print(char* buf, uint32_t cap);    /* /proc/sysapps */
/* ...and changes the system with these commands: 1 if argv[0] was one */
int  sysconf_command(int argc, char** argv);         /* sysconf, sysadm */
/* the open window: show this page (SETTINGS_PAGE_*, -1 none), message, app */
void sysconf_request(int page, const char* status, const char* app);
#endif
