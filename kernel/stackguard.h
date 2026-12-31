/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef STACKGUARD_H
#define STACKGUARD_H
#include "types.h"
/* a new canary; only from a function that never returns (kernel_main), with
 * no other core running yet: those under way would find theirs changed */
extern uintptr_t __stack_chk_guard;
uintptr_t stackguard_pick(void);
#endif
