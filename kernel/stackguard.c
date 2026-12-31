/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The canary of the kernel's stacks (64-bit: gcc's -fstack-protector-strong):
 * a number nobody outside knows, between a function's arrays and the address
 * it returns to. Something written past an array changes it, and the function
 * stops the system instead of going where the writer wanted. */
#ifdef __x86_64__
#include "idt.h"
#include "kstring.h"
#include "random.h"
#include "stackguard.h"

uintptr_t __stack_chk_guard = 0x5AB3C9D7E14F2600ull;     /* (until random numbers are there) */

__attribute__((no_stack_protector)) uintptr_t stackguard_pick(void) {
    uintptr_t v;
    random_bytes(&v, sizeof(v));
    return v & ~(uintptr_t)0xFF;                    /* (a zero first: no string runs over it unseen) */
}

__attribute__((noreturn)) void __stack_chk_fail(void);
__attribute__((noreturn, no_stack_protector)) void __stack_chk_fail(void) {
    static char what[80];
    ksnprintf(what, sizeof(what), "stack overrun in the function at %lx", (unsigned long)__builtin_return_address(0));
    kernel_panic(what);
}
#endif
