/* SPDX-License-Identifier: GPL-3.0-or-later */
/* C11 Unicode character types; C++ has them built in. */
#ifndef BANANA_LIBJS_UCHAR_H
#define BANANA_LIBJS_UCHAR_H
#include <stdint.h>
#ifndef __cplusplus
typedef uint_least16_t char16_t;
typedef uint_least32_t char32_t;
#endif
#endif
