/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DESKCTL_H
#define DESKCTL_H

#include "textbuf.h"

/* The desktop's orders, for its commands (apps/desktools: deskctl, sysconf,
 * settings, files...) and its apps in ring 3 (apps/kport). What there is to
 * see is in /proc/sysconf, /proc/sysload and /proc/nettray.
 *
 * One order a write to /proc/deskctl, a line as the shell takes it:
 *   VERB [ARG...]     an ARG with spaces in quotes ("..." or '...')
 * The verbs are the desktop's (deskctl.c has the list). Most are for the
 * desktop's user and root; sysadm, fileop and the elevation settings are an
 * administrator's - asked on the desktop when the program has no terminal,
 * refused otherwise (it runs itself again by doas).
 *
 * Read, it is what the last order of the same process said. */
int  deskctl_write(const char* order);          /* 0, or -errno */
void deskctl_answer(textbuf_t* tb);

#endif
