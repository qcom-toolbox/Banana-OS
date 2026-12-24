/* SPDX-License-Identifier: BSD-2-Clause */
/* mbstate_t under glibc's name for its struct: GNU libstdc++.a has it in the
 * names of its functions (std::streambuf's seekpos): ports/mlibc/either/README.md */
#ifndef BANANA_EITHER_MBSTATE_H
#define BANANA_EITHER_MBSTATE_H
#define __mlibc_mbstate __mbstate_t
#include_next <bits/mbstate.h>
#undef __mlibc_mbstate
#endif
