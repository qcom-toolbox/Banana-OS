/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ONLINE_H
#define ONLINE_H
#include <signal.h>
#include <stddef.h>

/* The new versions on the Internet: the releases of the Banana OS
 * repository on GitHub, "build-N" each, with an image for each kind of
 * system (Banana_OS.iso, -mesa, -full) and, by GitHub, its size and SHA-256.
 * /etc/update.conf may say otherwise:
 *   url=https://...      the list (GitHub's API, or a server that answers as it does)
 *   channel=stable       only the release marked "Latest"; else every build */
#define UPDATE_CONF "/etc/update.conf"

typedef struct {
    int       n;                        /* its build number */
    long long size;
    char      file[48], url[600], sha[65], date[12];
} release_t;

/* the newest release in a list (or the only one, not in a list) that has
 * this image: 1; 0 none; -1: that is no list of releases */
int online_parse(const char* json, const char* image, release_t* r);
/* the same, asked for on the Internet; -1: why */
int online_find(const char* image, release_t* r, char* err, int cap);
/* the image into path; what is there from an interrupted time is kept, the
 * rest is asked for. 0; -1: why; -2: stopped */
int online_get(const release_t* r, const char* path, void (*progress)(long long done, long long total), char* err, int cap);
/* the file is the one the release has: 1; 0 it is not; -1: not readable; -2: stopped */
/* does /etc/update.conf let the desktop look once a day? */
int online_daily(void);
int online_check(const release_t* r, const char* path, void (*progress)(long long done, long long total));

extern volatile sig_atomic_t online_stop;       /* set by a signal: the above end soon */
#endif
