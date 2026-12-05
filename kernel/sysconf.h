/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SYSCONF_H
#define SYSCONF_H
#include "types.h"
/* Settings' window (apps/settings) reads these (kernel/sysconf.c) */
void sysconf_print(char* buf, uint32_t cap);         /* /proc/sysconf */
void sysconf_thumbs_print(char* buf, uint32_t cap);  /* /proc/wpthumbs */
void sysconf_apps_print(char* buf, uint32_t cap);    /* /proc/sysapps */
void sysconf_net_print(char* buf, uint32_t cap);     /* /proc/nettray */
/* ...and changes the system with these commands: 1 if argv[0] was one */
int  sysconf_command(int argc, char** argv);         /* sysconf, sysadm */
/* the open window: show this page (SETTINGS_PAGE_*, -1 none), message, app */
void sysconf_request(int page, const char* status, const char* app);
/* a secret in a file (a password: on no command line), read with the caller's
 * rights, then wiped and deleted; its lines into out[], how many (-1: unreadable) */
int  sysconf_read_secret(const char* path, char out[][72], int max);
#endif
