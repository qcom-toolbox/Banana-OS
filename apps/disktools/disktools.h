/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DISKTOOLS_H
#define DISKTOOLS_H

extern const char *YELLOW, *RED, *GREEN, *PLAIN;        /* ("" when it is not a terminal's) */

int fail(const char* msg);                              /* "NAME: msg"; 1 */
int window(const char* name);                           /* one of the desktop's windows: does not come back */
/* an order to /proc/diskctl (kernel/diskctl.h): 0, or -1; what it said in out */
#define order dp_order
int dp_order(char* out, int cap, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

int devmgr(int argc, char** argv);

#endif
