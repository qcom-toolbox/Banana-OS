/* SPDX-License-Identifier: BSD-2-Clause */
/* errno through the function both C libraries have (mlibc's own errno is a
 * variable of its thread, by name): ports/mlibc/either/README.md */
#ifndef BANANA_EITHER_ERRNO_H
#define BANANA_EITHER_ERRNO_H
#include_next <errno.h>
#undef errno
#define errno (*__errno_location())
#endif
