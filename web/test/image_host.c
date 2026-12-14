/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Compile the actual kernel decoder against host heap/string shims. */
#include "types.h"
#include "kheap.h"
#include "kstring.h"
static uint32_t kheap_largest_free(void) { return 0xffffffffu; }
#define BANANA_USER_WORKER
#include "../../kernel/image.c"
