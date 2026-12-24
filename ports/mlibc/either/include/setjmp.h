/* SPDX-License-Identifier: BSD-2-Clause */
/* setjmp and longjmp are functions of both C libraries (mlibc's jmp_buf, 200
 * bytes, has room for the SDK's 64). sigsetjmp is a function in mlibc and a
 * macro in the SDK, and their buffers differ: here it is setjmp and the
 * thread's signal mask, kept beside it (ports/mlibc/either/README.md). */
#ifndef BANANA_EITHER_SETJMP_H
#define BANANA_EITHER_SETJMP_H
#define sigsetjmp __mlibc_only_sigsetjmp
#define siglongjmp __mlibc_only_siglongjmp
#define sigjmp_buf __mlibc_only_sigjmp_buf
#include_next <setjmp.h>
#undef sigsetjmp
#undef siglongjmp
#undef sigjmp_buf
#include <signal.h>
typedef struct {
    jmp_buf __env;
    int __saved;
    sigset_t __mask;
} sigjmp_buf[1];
#ifdef __cplusplus
#define __EITHER_NORETURN [[noreturn]] static inline
#else
#define __EITHER_NORETURN __attribute__((noreturn)) static inline
#endif
static inline int __either_save_mask(sigjmp_buf __b, int __save) {
    __b->__saved = __save;
    return __save ? pthread_sigmask(SIG_SETMASK, (const sigset_t*)0, &__b->__mask) : 0;
}
#define sigsetjmp(env, save) (__either_save_mask((env), (save)), setjmp((env)->__env))
__EITHER_NORETURN void siglongjmp(sigjmp_buf __b, int __v) {
    if (__b->__saved) pthread_sigmask(SIG_SETMASK, &__b->__mask, (sigset_t*)0);
    longjmp(__b->__env, __v);
}
#undef __EITHER_NORETURN
#endif
