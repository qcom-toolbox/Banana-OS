/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REPODEV_H
#define REPODEV_H
#include "types.h"
#include "../sdk/include/banana_api.h"

#define REPO_LIST_MAX 2048                                      /* packages in a "list" */
#define REPO_MOST (5 + REPO_LIST_MAX * sizeof(banana_pkg_t))    /* the longest write there is: that list */

/*
 * The 64-bit kernel's side of the package repositories: /dev/repo, which
 * the program that reads them has open (apps/repod, a service of init's).
 * The App Store and apt make the calls of the app API (repo_install...); the
 * kernel checks who may, passes the call on and waits for its answer. It
 * reads no index, no signature and nothing of a download.
 *
 * One program at a time has it open (root's). A read gives one call:
 *   N VERB\nARGUMENT\n...
 *     update                     the lists of every source
 *     install NAME AGAIN         (AGAIN 1: also the version there is)
 *     upgrade
 *     icon NAME                  a picture: the answer is its path
 *     sources                    a line each: URL, tab, 1 if it has a key, tab, 1 if trusted
 *     addsource URL KEY TRUSTED
 *     rmsource URL
 *     installfile PATH           a package, by its file
 *     remove NAME
 *     settle                     the apps that run from the image (links to
 *                                /system) copied to the disk now: another
 *                                image is about to be written over it, or
 *                                the live system installed itself just now
 *     next                       another image was written over it: the apps
 *                                of that one (/run/next-system) copied for
 *                                the next start
 * A write is one of
 *   done N RESULT\nTEXT          the answer (TEXT: the message)
 *   status N PERCENT TEXT        what call N is at (-1: nothing any more);
 *                                -ECANCELED: who asked is gone (Ctrl+C)
 *   list\nBYTES                  every package there is for this computer:
 *                                banana_pkg_t's, kept here for repo_list
 *   swap NEW\nAT\nOLD            AT becomes OLD (which is not there), and NEW
 *                                AT, with no moment without an AT: an app
 *                                nothing may miss meanwhile, /lib/libc.so's
 *                                among them (fs_replace)
 *   copying DONE ALL\n           how far settle or next is, in MB (0 0: over)
 *   notify TEXT                  a notification on the desktop
 *
 * It is the installer as well: it writes /apps, the kernel does not.
 * (The 32-bit kernel has it all in it: kernel/repo.c, the same source.)
 */
int  repodev_open(void);                       /* 0, or -EBUSY */
void repodev_close(void);
int  repodev_news(void);                       /* 1: a read has something */
int  repodev_read(char* out, int cap);         /* a call (how long), 0: none */
int  repodev_write(const char* p, uint32_t len);   /* 0, or -errno */

/* the packages the program told of: how many, and the i-th (0: no such) */
int  repodev_count(void);
int  repodev_at(int i, banana_pkg_t* out);
int  repodev_find(const char* name, banana_pkg_t* out);

/* a package's file (its whole path) installed: 0, or -1; msg either way */
int  repodev_install(const char* path, char* msg, int mcap);
/* the apps that still run from the image copied to the disk (settle) */
int  repodev_settle(char* msg, int mcap);
/* the apps of the image that starts next copied beside them (next) */
int  repodev_next(char* msg, int mcap);
/* how far either is, in MB (all 0: not known) */
void repodev_copying(uint32_t* done, uint32_t* all);

#endif
