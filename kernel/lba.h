/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LBA_H
#define LBA_H

#include "types.h"

/* a sector's number on a drive, and how many there are: 32 bits end at 2 TiB */
typedef uint64_t lba_t;

/* how many times two a drive's own sectors are 512 bytes (1024: 1, 4096: 3) */
static inline uint32_t sect_shift(uint32_t bytes) { return bytes >= 4096 ? 3 : bytes >= 2048 ? 2 : bytes >= 1024 ? 1 : 0; }

#endif
