/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef BANANA_LIBJS_COMPAT_H
#define BANANA_LIBJS_COMPAT_H
#include "../../llvm/include/cxx_compat.h"
#ifndef _POSIX_SEM_VALUE_MAX
#define _POSIX_SEM_VALUE_MAX 32767
#endif
/* llvm-libc names the default environment; Ladybird math never installs it. */
#ifndef FE_DFL_ENV
#define FE_DFL_ENV ((const fenv_t*)-1)
#endif
#endif
