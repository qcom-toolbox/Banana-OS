/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CLOCKCTL_H
#define CLOCKCTL_H

#include "textbuf.h"

/* The clock and the time zone as text and as orders: /proc/clock and
 * /proc/timezones (kernel/procfs.c), for timezone and ntp (apps/timeconf)
 * and clock_settime (ports/mlibc).
 *
 * Orders, one a write to /proc/clock (root):
 *   utc SECONDS     the time, in seconds since 1970 (or SECONDS.FRACTION)
 *   zone ID         the time zone (Europe/Paris): the time does not change
 *   chip utc|local  what the clock chip keeps */
void clockctl_clock(textbuf_t* tb);
void clockctl_zones(textbuf_t* tb);

/* 0, or -errno: -22 not an order, -2 no such zone, -34 outside 2000-2099.
 * Who may is the caller's to check. */
int  clockctl_write(const char* order);

#endif
