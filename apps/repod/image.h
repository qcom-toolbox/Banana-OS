/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REPOD_IMAGE_H
#define REPOD_IMAGE_H

/* The apps that come with the system (the image's /system) become ordinary
 * folders of an installed system's disk. */

/* in the background, a while after the start: those that are links to the
 * image copied; when there is none, the ones on the disk checked */
void image_start(void);
/* all of them now: the image is about to be replaced (`update`) */
int  image_settle(char* msg, int mcap);
/* the image that starts next is written: its apps copied beside the ones there
 * are (.NAME.next), for init to put in their places at that start */
int  image_next(char* msg, int mcap);
/* the image's app or example name installed (the builtin: source): 0, or -1 */
int  image_install(const char* name, char* msg, int mcap);
/* `repod --copy ...`, `repod --next ...`, `repod --check`: the processes that do the work */
int  image_main(int argc, char** argv);

/* main.c: /apps is being changed (inst.h) */
void repod_apps_lock(void);
void repod_apps_unlock(void);
/* how far the copying is that the kernel waits for, in MB */
void sys_copying(uint32_t done, uint32_t all);
/* a notification on the desktop */
void sys_notify(const char* text);

#endif
