/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the desktop knows of the system: the last look at /dev/screen
 * (kernel/screendev.h), which shim.c answers gui/'s questions from. */
#ifndef SHIM_H
#define SHIM_H
#include "screendev.h"

extern sd_look_t L;

int  shim_open(void);                             /* /dev/screen: 0, -1 */
int  shim_req(unsigned long req, void* arg);      /* 0, or a negative errno */
/* waits (at most ms) for something new, and takes it in: 0, or a negative errno */
int  shim_look(uint32_t ms);
int  shim_map(void);                              /* the shared picture is where gui/ draws from now on */

#endif
