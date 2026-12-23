// SPDX-License-Identifier: MIT
// ld.so own table of stubs and font (build.sh generates both files): hidden,
// so ld.so refers to them by relative relocations only (relocateSelf applies
// no others) and libc.so keeps its own
#pragma GCC visibility push(hidden)
#include "abi_table.c"
#include "abi_font.c"
#pragma GCC visibility pop

/* (thread.cpp, not in the dynamic linker: it starts no thread) */
__attribute__((visibility("hidden"))) int __banana_thread_create(int (*fn)(void*), void* arg) {
	(void)fn;
	(void)arg;
	return -1;
}
