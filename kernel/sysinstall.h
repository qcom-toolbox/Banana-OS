/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SYSINSTALL_H
#define SYSINSTALL_H
#include "types.h"
/* The live CD's installer (its window: apps/installer; kernel/sysinstall.c) */
int  installer_available(void);                     /* started from the CD */
void sysinstall_print(char* buf, uint32_t cap);     /* /proc/sysinstall */
int  sysinstall_command(int argc, char** argv);     /* `sysinstall ...`: 1 if argv[0] was it */
int sysinstall_running(void);

#endif
