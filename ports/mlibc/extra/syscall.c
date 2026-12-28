/* SPDX-License-Identifier: BSD-2-Clause */
/* syscall() for mlibc on Banana OS (ports/mlibc; build.sh adds it to
 * libc.a): the Linux calls programs ask it for by number - libstdc++ and
 * Rust's library wait on atomics with futex, and ask gettid, getrandom... -
 * done by linuxcall.c, with the C library's own functions; the others fail
 * with ENOSYS */
#define _GNU_SOURCE 1
#include <errno.h>
#include <stdarg.h>
#include <sys/syscall.h>

extern long __linux_syscall(long nr, long a, long b, long c, long d, long e, long f);

long syscall(long nr, ...) {
	va_list ap;
	va_start(ap, nr);
	long a1 = va_arg(ap, long), a2 = va_arg(ap, long), a3 = va_arg(ap, long), a4 = va_arg(ap, long);
	long a5 = va_arg(ap, long), a6 = va_arg(ap, long);
	va_end(ap);
	long r = __linux_syscall(nr, a1, a2, a3, a4, a5, a6);
	if (r < 0 && r > -4096) {
		errno = (int)-r;
		return -1;
	}
	return r;
}
