/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SYSLOAD_H
#define SYSLOAD_H
#include "types.h"
/* /proc/sysload: what the Task Manager shows (kernel/sysload.c); the bytes written */
uint32_t sysload_print(char* out, uint32_t cap);
#endif
