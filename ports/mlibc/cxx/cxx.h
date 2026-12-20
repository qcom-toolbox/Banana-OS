/* SPDX-License-Identifier: BSD-2-Clause */
/* What GNU libstdc++'s headers - built for glibc on the build machine -
 * expect from the C library, on mlibc (ports/mlibc, banana-mlibc-c++):
 * included before anything else. cxxcompat.c has the functions. */
#ifndef BANANA_MLIBC_CXX_H
#define BANANA_MLIBC_CXX_H
#include <locale.h>
#ifndef __GLIBC_PREREQ
#define __GLIBC_PREREQ(maj, min) 0
#endif
/* glibc's name of locale_t, which libstdc++'s "gnu" locale model uses */
typedef locale_t __locale_t;
/* glibc's character classes as libstdc++'s ctype masks them (little-endian) */
enum { _ISupper = 0x100, _ISlower = 0x200, _ISalpha = 0x400, _ISdigit = 0x800,
       _ISxdigit = 0x1000, _ISspace = 0x2000, _ISprint = 0x4000, _ISgraph = 0x8000,
       _ISblank = 1, _IScntrl = 2, _ISpunct = 4, _ISalnum = 8 };
#endif
