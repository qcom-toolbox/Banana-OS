/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HWCTL_H
#define HWCTL_H

#include "textbuf.h"

/* The hardware's state and switches, for laptop, usbc, gamepad, drivers,
 * gpu, gpu3d, irqaffinity, vmtools, latency, prof... (apps/hwtools).
 *
 * /proc/hw/ is what there is to see: laptop, usbc, gamepads, irqs, drivers,
 * gpu, gpu3d, gpuload, vmtools, latency, usb.
 *
 * One order a write to /proc/hw/ctl. Who sits at the computer, or root, may:
 *   gpubench | prof SECONDS | gpu3d test | latency on|off|sample
 * Root may:
 *   usbc-role PORT source|sink
 *   irq IRQ|all CPU            irq-bh on|off
 *   driver-load FILE
 *   gpu3d on|off
 *   gpu experimental on|off    gpu radeon dump FOLDER
 *   gpu radeon 3d              gpu radeon power WHAT [VALUE]
 *   vmtools on|off
 * Read, it is what the calling process's last order said (ctl.h). */
extern const char* const hwctl_files[];         /* "ctl" and the others; NULL */

int  hwctl_write(const char* order);            /* 0, or -errno */
void hwctl_text(const char* name, textbuf_t* tb);

#endif
