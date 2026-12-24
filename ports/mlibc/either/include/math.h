/* SPDX-License-Identifier: BSD-2-Clause */
/* The classification macros by the compiler, not through mlibc's __fpclassify,
 * which the SDK's library has not: ports/mlibc/either/README.md */
#ifndef BANANA_EITHER_MATH_H
#define BANANA_EITHER_MATH_H
#include_next <math.h>
#undef fpclassify
#undef isfinite
#undef isnan
#undef isinf
#undef isnormal
#undef isunordered
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)
#define isfinite(x) __builtin_isfinite(x)
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf_sign(x)
#define isnormal(x) __builtin_isnormal(x)
#define isunordered(x, y) __builtin_isunordered(x, y)
#endif
