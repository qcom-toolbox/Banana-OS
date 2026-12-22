/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POWERCTL_H
#define POWERCTL_H

#include "types.h"
#include "textbuf.h"

/* The machine goes off, restarts or stops. The files are always saved
 * first, and the services stopped (by init, on the 64-bit system). */
enum { POWER_NONE, POWER_OFF, POWER_RESTART, POWER_HALT };

/* now, from where it is called: does not return if it works */
void shell_power(int restart);

/* in `seconds` (0: at once), by the task that drives the consoles; the last
 * one asked for replaces the one before */
void power_schedule(int what, uint32_t seconds);
/* 1 if one was pending */
int  power_cancel(void);
/* the consoles' task, all the time */
void power_poll(void);

/* /proc/power (64-bit): what is pending ("off 57", "none"), and orders, one a
 * write - for shutdown, reboot, halt (apps/power):
 *   off [SECONDS]  restart [SECONDS]  halt  cancel
 * by root or who sits at the computer (the desktop's user); -13 for others,
 * -22 not an order */
void powerctl_text(textbuf_t* tb);
int  powerctl_write(const char* order);

#endif
