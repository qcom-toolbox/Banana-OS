/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Declarations only: the SDK answers getauxval for the page size. */
#ifndef BANANA_LIBJS_AUXV_H
#define BANANA_LIBJS_AUXV_H
#define AT_PAGESZ 6
#define AT_EXECFN 31
#ifdef __cplusplus
extern "C"
#endif
unsigned long getauxval(unsigned long type);
#endif
