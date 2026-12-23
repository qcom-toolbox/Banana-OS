/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The desktop's program: what gui/gui.c has of its own in here, and what
 * main.c and shim.c have from each other. */
#ifndef DESK_H
#define DESK_H
#include <stdint.h>

/* gui/gui.c */
void     desk_frame(void);            /* the windows, the mouse, the keys; a frame if something changed */
uint32_t desk_wait(void);             /* ms until something here changes by itself */

/* shim.c: an order in words (kernel/screendev.h, SD_ORDER). 0, or a negative errno */
int      desk_order(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

/* apps/files/fsx.c: another number when a file changed, anywhere */
uint32_t fx_fsgen(void);

#endif
