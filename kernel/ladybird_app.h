/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LADYBIRD_APP_H
#define LADYBIRD_APP_H
/* the boot's: the installed app (/apps/ladybird), or the image's folder at
 * /opt/ladybird - copied into the app in the background (kernel/ladybird_app.c) */
void ladybird_app_boot(void);
/* 1 if /apps/ladybird is the copy of this image's Ladybird */
int ladybird_app_current(void);
#endif
