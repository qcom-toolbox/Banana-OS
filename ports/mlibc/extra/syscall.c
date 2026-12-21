/* SPDX-License-Identifier: BSD-2-Clause */
/* syscall() for mlibc on Banana OS (ports/mlibc; build.sh adds it to
 * libc.a): the Linux calls ported code asks it for by number, done as the
 * SDK's own library does (sdk/lib/unix.c) - libstdc++ waits on atomics with
 * futex and asks gettid; the rest fail with ENOSYS */
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <banana_api.h>

extern const banana_api_t *__banana;

long syscall(long nr, ...) {
	va_list ap;
	va_start(ap, nr);
	long a1 = va_arg(ap, long), a2 = va_arg(ap, long), a3 = va_arg(ap, long), a4 = va_arg(ap, long);
	long a5 = va_arg(ap, long), a6 = va_arg(ap, long);
	va_end(ap);
	switch (nr) {
	case SYS_read: return read((int)a1, (void *)a2, (size_t)a3);
	case SYS_write: return write((int)a1, (const void *)a2, (size_t)a3);
	case SYS_close: return close((int)a1);
	case SYS_mmap: {
		void *p = mmap((void *)a1, (size_t)a2, (int)a3, (int)a4, (int)a5, (off_t)a6);
		return p == MAP_FAILED ? -1 : (long)p;
	}
	case SYS_munmap: return munmap((void *)a1, (size_t)a2);
	case SYS_rt_sigprocmask:
		if ((int)a1 != SIG_BLOCK && (int)a1 != SIG_UNBLOCK && (int)a1 != SIG_SETMASK) {
			errno = EINVAL;
			return -1;
		}
		return sigprocmask((int)a1, (const sigset_t *)a2, (sigset_t *)a3);
	case SYS_getpid: return getpid();
	case SYS_gettid:
		return __banana->thread_id() ? __banana->thread_id() + 0x20000000 : __banana->app_id();
	case SYS_getrandom: return getrandom((void *)a1, (size_t)a2, (unsigned)a3);
	case SYS_membarrier: return 0;
	case SYS_futex: {
		volatile int *addr = (volatile int *)a1;
		int op = (int)a2, val = (int)a3;
		const struct timespec *ts = (const struct timespec *)a4;
		int cmd = op & ~(128 | 256);        /* FUTEX_PRIVATE_FLAG, FUTEX_CLOCK_REALTIME */
		if (cmd == 1 || cmd == 10)          /* FUTEX_WAKE, FUTEX_WAKE_BITSET */
			return __banana->wake(addr, val);
		if (cmd != 0 && cmd != 9)           /* FUTEX_WAIT, FUTEX_WAIT_BITSET */
			break;
		int ms = -1;
		if (ts) {                           /* WAIT: a time span; WAIT_BITSET: a deadline */
			long long ns = (long long)ts->tv_sec * 1000000000ll + ts->tv_nsec;
			if (cmd == 9) {
				struct timespec now;
				clock_gettime(op & 256 ? CLOCK_REALTIME : CLOCK_MONOTONIC, &now);
				ns -= (long long)now.tv_sec * 1000000000ll + now.tv_nsec;
			}
			if (ns <= 0) {
				errno = ETIMEDOUT;
				return -1;
			}
			ms = ns / 1000000 > 0x7fffffff ? 0x7fffffff : (int)((ns + 999999) / 1000000);
		}
		if (__atomic_load_n(addr, __ATOMIC_SEQ_CST) != val) {
			errno = EAGAIN;
			return -1;
		}
		if (__banana->wait(addr, val, ms) == 1) {
			errno = ETIMEDOUT;
			return -1;
		}
		return 0;
	}
	}
	errno = ENOSYS;
	return -1;
}
