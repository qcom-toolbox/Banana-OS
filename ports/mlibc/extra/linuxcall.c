/* SPDX-License-Identifier: BSD-2-Clause */
/* The system calls of Linux on x86-64, by number, done with this library's
 * own functions: __linux_syscall(number, six arguments) answers as that
 * kernel does - the result, or minus the error's number - and leaves errno
 * alone. For languages whose own runtime makes system calls itself instead
 * of asking the C library (Go: ports/go), and for syscall(). What is not here is -ENOSYS, as
 * on a kernel older than the call; what the system has no such thing for
 * fails as its own function does.
 *
 * Structures and constants are Linux's here already (mlibc's abis/linux);
 * where the kernel's differ from the C library's (sigaction, signal masks,
 * who is told how much was written) they are turned here. */
#define _GNU_SOURCE 1
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <ifaddrs.h>
#include <limits.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>
#include <banana_api.h>

extern const banana_api_t *__banana;

/* the kernel's struct sigaction */
struct ksigaction {
	void *handler;
	unsigned long flags;
	void *restorer;
	uint64_t mask;
};

static void wide(sigset_t *s, uint64_t v) {
	memset(s, 0, sizeof(*s));
	memcpy(s, &v, sizeof(v));
}

static uint64_t low(const sigset_t *s) {
	uint64_t v;
	memcpy(&v, s, sizeof(v));
	return v;
}

static long do_sigaction(int sig, const struct ksigaction *n, struct ksigaction *o) {
	struct sigaction a, b;
	if (sig < 1 || sig > 64 || (n && (sig == SIGKILL || sig == SIGSTOP)))
		return -EINVAL;
	memset(&a, 0, sizeof(a));
	if (n) {
		a.sa_handler = (void (*)(int))n->handler;
		a.sa_flags = (int)(n->flags & ~0x04000000ul);          /* SA_RESTORER */
		wide(&a.sa_mask, n->mask);
	}
	if (sigaction(sig, n ? &a : NULL, o ? &b : NULL) != 0)
		return -errno;
	if (o) {
		o->handler = (void *)b.sa_handler;
		o->flags = (unsigned)b.sa_flags;
		o->restorer = NULL;
		o->mask = low(&b.sa_mask);
	}
	return 0;
}

static long do_futex(volatile int *addr, int op, int val, const struct timespec *ts) {
	int cmd = op & ~(128 | 256);                /* FUTEX_PRIVATE_FLAG, FUTEX_CLOCK_REALTIME */
	if (cmd == 1 || cmd == 10)                  /* FUTEX_WAKE, FUTEX_WAKE_BITSET */
		return val <= 0 ? 0 : __banana->wake(addr, val == INT_MAX ? 0 : val);
	if (cmd != 0 && cmd != 9)                   /* FUTEX_WAIT, FUTEX_WAIT_BITSET */
		return -ENOSYS;
	int ms = -1;
	if (ts) {                                   /* WAIT: a time span; WAIT_BITSET: a deadline */
		long long ns = (long long)ts->tv_sec * 1000000000ll + ts->tv_nsec;
		if (cmd == 9) {
			struct timespec now;
			clock_gettime(op & 256 ? CLOCK_REALTIME : CLOCK_MONOTONIC, &now);
			ns -= (long long)now.tv_sec * 1000000000ll + now.tv_nsec;
		}
		if (ns <= 0)
			return __atomic_load_n(addr, __ATOMIC_SEQ_CST) != val ? -EAGAIN : -ETIMEDOUT;
		ms = ns / 1000000 > 0x7ffffffe ? 0x7fffffff : (int)((ns + 999999) / 1000000);
	}
	if (__atomic_load_n(addr, __ATOMIC_SEQ_CST) != val)
		return -EAGAIN;
	return __banana->wait(addr, val, ms) == 1 ? -ETIMEDOUT : 0;
}

/* the network interfaces and their addresses, as a NETLINK_ROUTE socket
 * answers RTM_GETLINK (18) and RTM_GETADDR (22): there is no such socket
 * here. Number 0x42414e01, for Go's syscall.NetlinkRIB. */
struct nl { uint32_t len; uint16_t type, flags; uint32_t seq, pid; };

static size_t attr(char *out, size_t at, size_t max, int type, const void *data, size_t n) {
	size_t whole = (4 + n + 3) & ~(size_t)3;
	if (at + whole > max)
		return at;
	memset(out + at, 0, whole);
	uint16_t h[2] = {(uint16_t)(4 + n), (uint16_t)type};
	memcpy(out + at, h, 4);
	memcpy(out + at + 4, data, n);
	return at + whole;
}

static int bits(const unsigned char *p, int n) {
	int b = 0;
	for (int i = 0; i < n; i++)
		b += __builtin_popcount(p[i]);
	return b;
}

static long rib(int what, char *out, size_t max) {
	struct ifaddrs *all, *i, *j;
	size_t at = 0;
	if (max < 64)
		return -EINVAL;
	if (getifaddrs(&all) != 0)
		return -errno;
	for (i = all; i && at + 256 < max; i = i->ifa_next) {
		size_t head = at;
		int fam = i->ifa_addr ? i->ifa_addr->sa_family : 0;
		unsigned idx = if_nametoindex(i->ifa_name);
		if (what == 18) {                       /* one for each name */
			for (j = all; j != i; j = j->ifa_next)
				if (!strcmp(j->ifa_name, i->ifa_name))
					break;
			if (j != i)
				continue;
			struct { uint8_t family, pad; uint16_t type; int32_t index; uint32_t flags, change; } m = {
				0, 0, (i->ifa_flags & IFF_LOOPBACK) ? 772 : 1, (int32_t)idx, i->ifa_flags, ~0u};
			memcpy(out + head + 16, &m, sizeof(m));
			at = head + 16 + sizeof(m);
			at = attr(out, at, max, 3 /* IFLA_IFNAME */, i->ifa_name, strlen(i->ifa_name) + 1);
			struct ifreq r;
			memset(&r, 0, sizeof(r));
			strncpy(r.ifr_name, i->ifa_name, IFNAMSIZ - 1);
			uint32_t mtu = (i->ifa_flags & IFF_LOOPBACK) ? 65536 : 1500;
			int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
			if (s >= 0) {
				if (ioctl(s, SIOCGIFMTU, &r) == 0 && r.ifr_mtu > 0)
					mtu = (uint32_t)r.ifr_mtu;
				if (!(i->ifa_flags & IFF_LOOPBACK) && ioctl(s, SIOCGIFHWADDR, &r) == 0)
					at = attr(out, at, max, 1 /* IFLA_ADDRESS */, r.ifr_hwaddr.sa_data, 6);
				close(s);
			}
			at = attr(out, at, max, 4 /* IFLA_MTU */, &mtu, 4);
		} else {
			if (fam != AF_INET && fam != AF_INET6)
				continue;
			int n = fam == AF_INET ? 4 : 16, full = n * 8;
			const char *a = fam == AF_INET ? (char *)&((struct sockaddr_in *)i->ifa_addr)->sin_addr
			                               : (char *)&((struct sockaddr_in6 *)i->ifa_addr)->sin6_addr;
			const char *k = !i->ifa_netmask ? NULL : fam == AF_INET
				? (char *)&((struct sockaddr_in *)i->ifa_netmask)->sin_addr
				: (char *)&((struct sockaddr_in6 *)i->ifa_netmask)->sin6_addr;
			struct { uint8_t family, prefix, flags, scope; uint32_t index; } m = {
				(uint8_t)fam, (uint8_t)(k ? bits((const unsigned char *)k, n) : full), 0, 0, idx};
			memcpy(out + head + 16, &m, sizeof(m));
			at = head + 16 + sizeof(m);
			at = attr(out, at, max, 1 /* IFA_ADDRESS */, a, (size_t)n);
			if (fam == AF_INET)
				at = attr(out, at, max, 2 /* IFA_LOCAL */, a, (size_t)n);
		}
		struct nl h = {(uint32_t)(at - head), (uint16_t)(what == 18 ? 16 : 20), 2, 1, 0};
		memcpy(out + head, &h, sizeof(h));
	}
	freeifaddrs(all);
	struct nl done = {16, 3 /* NLMSG_DONE */, 0, 1, 0};
	if (at + 16 > max)
		return -EINVAL;
	memcpy(out + at, &done, 16);
	return (long)at + 16;
}

static long call(long nr, long a, long b, long c, long d, long e, long f) {
	switch (nr) {
	/* files */
	case SYS_read: return read((int)a, (void *)b, (size_t)c);
	case SYS_write: return write((int)a, (const void *)b, (size_t)c);
	case SYS_open: return open((const char *)a, (int)b, (mode_t)c);
	case SYS_openat: return openat((int)a, (const char *)b, (int)c, (mode_t)d);
	case SYS_close: return close((int)a);
	case SYS_stat: return stat((const char *)a, (struct stat *)b);
	case SYS_lstat: return lstat((const char *)a, (struct stat *)b);
	case SYS_fstat: return fstat((int)a, (struct stat *)b);
	case SYS_newfstatat: return fstatat((int)a, (const char *)b, (struct stat *)c, (int)d);
	case SYS_statx: return statx((int)a, (const char *)b, (int)c, (unsigned)d, (struct statx *)e);
	case SYS_copy_file_range: return copy_file_range((int)a, (off_t *)b, (int)c, (off_t *)d, (size_t)e, (unsigned)f);
	case SYS_lseek: return lseek((int)a, (off_t)b, (int)c);
	case SYS_pread64: return pread((int)a, (void *)b, (size_t)c, (off_t)d);
	case SYS_pwrite64: return pwrite((int)a, (const void *)b, (size_t)c, (off_t)d);
	case SYS_readv: return readv((int)a, (const struct iovec *)b, (int)c);
	case SYS_writev: return writev((int)a, (const struct iovec *)b, (int)c);
	case SYS_preadv: return preadv((int)a, (const struct iovec *)b, (int)c, (off_t)d);
	case SYS_pwritev: return pwritev((int)a, (const struct iovec *)b, (int)c, (off_t)d);
	case SYS_getdents64: return getdents64((int)a, (void *)b, (size_t)(unsigned)c);
	case SYS_access: return access((const char *)a, (int)b);
	case SYS_faccessat: return faccessat((int)a, (const char *)b, (int)c, 0);
	case SYS_faccessat2: return faccessat((int)a, (const char *)b, (int)c, (int)d);
	case SYS_pipe: return pipe2((int *)a, 0);
	case SYS_pipe2: return pipe2((int *)a, (int)b);
	case SYS_dup: return dup((int)a);
	case SYS_dup2: return dup2((int)a, (int)b);
	case SYS_dup3: return dup3((int)a, (int)b, (int)c);
	case SYS_fcntl: return fcntl((int)a, (int)b, c);
	case SYS_ioctl: return ioctl((int)a, (unsigned long)b, c);
	case SYS_flock: return flock((int)a, (int)b);
	case SYS_fsync: return fsync((int)a);
	case SYS_fdatasync: return fdatasync((int)a);
	case SYS_sync: sync(); return 0;
	case SYS_syncfs: return syncfs((int)a);
	case SYS_truncate: return truncate((const char *)a, (off_t)b);
	case SYS_ftruncate: return ftruncate((int)a, (off_t)b);
	case SYS_fallocate: return fallocate((int)a, (int)b, (off_t)c, (off_t)d);
	case SYS_fadvise64: { int r = posix_fadvise((int)a, (off_t)b, (off_t)c, (int)d); if (r) errno = r; return r ? -1 : 0; }
	case SYS_getcwd: return getcwd((char *)a, (size_t)b) ? (long)strlen((char *)a) + 1 : -1;
	case SYS_chdir: return chdir((const char *)a);
	case SYS_fchdir: return fchdir((int)a);
	case SYS_chroot: return chroot((const char *)a);
	case SYS_rename: return rename((const char *)a, (const char *)b);
	case SYS_renameat: return renameat((int)a, (const char *)b, (int)c, (const char *)d);
	case SYS_renameat2: return renameat2((int)a, (const char *)b, (int)c, (const char *)d, (unsigned)e);
	case SYS_mkdir: return mkdir((const char *)a, (mode_t)b);
	case SYS_mkdirat: return mkdirat((int)a, (const char *)b, (mode_t)c);
	case SYS_mknodat: return mknodat((int)a, (const char *)b, (mode_t)c, (dev_t)d);
	case SYS_rmdir: return rmdir((const char *)a);
	case SYS_unlink: return unlink((const char *)a);
	case SYS_unlinkat: return unlinkat((int)a, (const char *)b, (int)c);
	case SYS_link: return link((const char *)a, (const char *)b);
	case SYS_linkat: return linkat((int)a, (const char *)b, (int)c, (const char *)d, (int)e);
	case SYS_symlink: return symlink((const char *)a, (const char *)b);
	case SYS_symlinkat: return symlinkat((const char *)a, (int)b, (const char *)c);
	case SYS_readlink: return readlink((const char *)a, (char *)b, (size_t)c);
	case SYS_readlinkat: return readlinkat((int)a, (const char *)b, (char *)c, (size_t)d);
	case SYS_chmod: return chmod((const char *)a, (mode_t)b);
	case SYS_fchmod: return fchmod((int)a, (mode_t)b);
	case SYS_fchmodat: return fchmodat((int)a, (const char *)b, (mode_t)c, 0);
	case SYS_chown: return chown((const char *)a, (uid_t)b, (gid_t)c);
	case SYS_lchown: return lchown((const char *)a, (uid_t)b, (gid_t)c);
	case SYS_fchown: return fchown((int)a, (uid_t)b, (gid_t)c);
	case SYS_fchownat: return fchownat((int)a, (const char *)b, (uid_t)c, (gid_t)d, (int)e);
	case SYS_umask: return umask((mode_t)a);
	case SYS_utimensat:
		return b ? utimensat((int)a, (const char *)b, (const struct timespec *)c, (int)d)
		         : futimens((int)a, (const struct timespec *)c);
	case SYS_statfs: return statfs((const char *)a, (struct statfs *)b);
	case SYS_fstatfs: return fstatfs((int)a, (struct statfs *)b);
	case SYS_sendfile: return sendfile((int)a, (int)b, (off_t *)c, (size_t)d);
	case SYS_getxattr: return getxattr((const char *)a, (const char *)b, (void *)c, (size_t)d);
	case SYS_lgetxattr: return lgetxattr((const char *)a, (const char *)b, (void *)c, (size_t)d);
	case SYS_fgetxattr: return fgetxattr((int)a, (const char *)b, (void *)c, (size_t)d);
	case SYS_setxattr: return setxattr((const char *)a, (const char *)b, (const void *)c, (size_t)d, (int)e);
	case SYS_lsetxattr: return lsetxattr((const char *)a, (const char *)b, (const void *)c, (size_t)d, (int)e);
	case SYS_fsetxattr: return fsetxattr((int)a, (const char *)b, (const void *)c, (size_t)d, (int)e);
	case SYS_listxattr: return listxattr((const char *)a, (char *)b, (size_t)c);
	case SYS_llistxattr: return llistxattr((const char *)a, (char *)b, (size_t)c);
	case SYS_flistxattr: return flistxattr((int)a, (char *)b, (size_t)c);
	case SYS_removexattr: return removexattr((const char *)a, (const char *)b);
	case SYS_lremovexattr: return lremovexattr((const char *)a, (const char *)b);
	case SYS_fremovexattr: return fremovexattr((int)a, (const char *)b);
	/* memory */
	case SYS_mmap: return (long)mmap((void *)a, (size_t)b, (int)c, (int)d, (int)e, (off_t)f);
	case SYS_munmap: return munmap((void *)a, (size_t)b);
	case SYS_mprotect: return mprotect((void *)a, (size_t)b, (int)c);
	case SYS_mremap: return (long)mremap((void *)a, (size_t)b, (size_t)c, (int)d, (void *)e);
	case SYS_msync: return msync((void *)a, (size_t)b, (int)c);
	case SYS_madvise: return madvise((void *)a, (size_t)b, (int)c);
	case SYS_mincore: return mincore((void *)a, (size_t)b, (unsigned char *)c);
	case SYS_mlock: return mlock((void *)a, (size_t)b);
	case SYS_munlock: return munlock((void *)a, (size_t)b);
	case SYS_mlockall: return mlockall((int)a);
	case SYS_munlockall: return munlockall();
	case SYS_memfd_create: return memfd_create((const char *)a, (unsigned)b);
	/* waiting */
	case SYS_poll: return poll((struct pollfd *)a, (nfds_t)b, (int)c);
	case SYS_ppoll: {
		sigset_t s;
		if (d)
			wide(&s, *(const uint64_t *)d);
		return ppoll((struct pollfd *)a, (nfds_t)b, (const struct timespec *)c, d ? &s : NULL);
	}
	case SYS_select: return select((int)a, (fd_set *)b, (fd_set *)c, (fd_set *)d, (struct timeval *)e);
	case SYS_pselect6: {
		/* (the sixth: a pointer to the mask and its size) */
		const struct { const uint64_t *mask; size_t n; } *m = (const void *)f;
		sigset_t s;
		if (m && m->mask)
			wide(&s, *m->mask);
		return pselect((int)a, (fd_set *)b, (fd_set *)c, (fd_set *)d, (const struct timespec *)e, m && m->mask ? &s : NULL);
	}
	case SYS_epoll_create: return epoll_create1(0);
	case SYS_epoll_create1: return epoll_create1((int)a);
	case SYS_epoll_ctl: return epoll_ctl((int)a, (int)b, (int)c, (struct epoll_event *)d);
	case SYS_epoll_wait: return epoll_wait((int)a, (struct epoll_event *)b, (int)c, (int)d);
	case SYS_epoll_pwait: {
		sigset_t s;
		if (e)
			wide(&s, *(const uint64_t *)e);
		return epoll_pwait((int)a, (struct epoll_event *)b, (int)c, (int)d, e ? &s : NULL);
	}
	case SYS_eventfd: return eventfd((unsigned)a, 0);
	case SYS_eventfd2: return eventfd((unsigned)a, (int)b);
	case SYS_timerfd_create: return timerfd_create((int)a, (int)b);
	case SYS_timerfd_settime: return timerfd_settime((int)a, (int)b, (const struct itimerspec *)c, (struct itimerspec *)d);
	case SYS_timerfd_gettime: return timerfd_gettime((int)a, (struct itimerspec *)b);
	/* sockets */
	case SYS_socket: return socket((int)a, (int)b, (int)c);
	case SYS_socketpair: return socketpair((int)a, (int)b, (int)c, (int *)d);
	case SYS_bind: return bind((int)a, (const struct sockaddr *)b, (socklen_t)c);
	case SYS_connect: return connect((int)a, (const struct sockaddr *)b, (socklen_t)c);
	case SYS_listen: return listen((int)a, (int)b);
	case SYS_accept: return accept((int)a, (struct sockaddr *)b, (socklen_t *)c);
	case SYS_accept4: return accept4((int)a, (struct sockaddr *)b, (socklen_t *)c, (int)d);
	case SYS_getsockname: return getsockname((int)a, (struct sockaddr *)b, (socklen_t *)c);
	case SYS_getpeername: return getpeername((int)a, (struct sockaddr *)b, (socklen_t *)c);
	case SYS_getsockopt: return getsockopt((int)a, (int)b, (int)c, (void *)d, (socklen_t *)e);
	case SYS_setsockopt: return setsockopt((int)a, (int)b, (int)c, (const void *)d, (socklen_t)e);
	case SYS_sendto: return sendto((int)a, (const void *)b, (size_t)c, (int)d, (const struct sockaddr *)e, (socklen_t)f);
	case SYS_recvfrom: return recvfrom((int)a, (void *)b, (size_t)c, (int)d, (struct sockaddr *)e, (socklen_t *)f);
	case SYS_sendmsg: return sendmsg((int)a, (const struct msghdr *)b, (int)c);
	case SYS_recvmsg: return recvmsg((int)a, (struct msghdr *)b, (int)c);
	case SYS_shutdown: return shutdown((int)a, (int)b);
	/* processes and threads */
	case SYS_clone:
		/* (a new process: vfork's sharing of the memory is only a saving.
		 *  Threads: __linux_thread) */
		if (a & 0x10000)                        /* CLONE_THREAD */
			break;
		return fork();
	case SYS_fork: case SYS_vfork: return fork();
	case SYS_execve: return execve((const char *)a, (char *const *)b, (char *const *)c);
	case SYS_exit: case SYS_exit_group: _exit((int)a);
	case SYS_wait4: return wait4((pid_t)a, (int *)b, (int)c, (struct rusage *)d);
	case SYS_waitid: {
		int r = waitid((idtype_t)a, (id_t)b, (siginfo_t *)c, (int)d);
		if (!r && e)
			getrusage(RUSAGE_CHILDREN, (struct rusage *)e);
		return r;
	}
	case SYS_getpid: return getpid();
	case SYS_getppid: return getppid();
	case SYS_gettid: return gettid();
	case SYS_getpgrp: return getpgid(0);
	case SYS_getpgid: return getpgid((pid_t)a);
	case SYS_setpgid: return setpgid((pid_t)a, (pid_t)b);
	case SYS_getsid: return getsid((pid_t)a);
	case SYS_setsid: return setsid();
	case SYS_getuid: return getuid();
	case SYS_geteuid: return geteuid();
	case SYS_getgid: return getgid();
	case SYS_getegid: return getegid();
	case SYS_getresuid: return getresuid((uid_t *)a, (uid_t *)b, (uid_t *)c);
	case SYS_getresgid: return getresgid((gid_t *)a, (gid_t *)b, (gid_t *)c);
	case SYS_setuid: return setuid((uid_t)a);
	case SYS_setgid: return setgid((gid_t)a);
	case SYS_setreuid: return setreuid((uid_t)a, (uid_t)b);
	case SYS_setregid: return setregid((gid_t)a, (gid_t)b);
	case SYS_setresuid: return setresuid((uid_t)a, (uid_t)b, (uid_t)c);
	case SYS_setresgid: return setresgid((gid_t)a, (gid_t)b, (gid_t)c);
	case SYS_getgroups: return getgroups((int)a, (gid_t *)b);
	case SYS_setgroups: return setgroups((size_t)a, (const gid_t *)b);
	case SYS_sched_yield: sched_yield(); return 0;
	case SYS_sched_getaffinity: {
		/* (the kernel says how many bytes it wrote) */
		size_t n = (size_t)b > sizeof(cpu_set_t) ? sizeof(cpu_set_t) : (size_t)b;
		return sched_getaffinity((pid_t)a, n, (cpu_set_t *)c) ? -1 : (long)n;
	}
	case SYS_sched_setaffinity: return sched_setaffinity((pid_t)a, (size_t)b > sizeof(cpu_set_t) ? sizeof(cpu_set_t) : (size_t)b, (const cpu_set_t *)c);
	case SYS_getpriority: {
		errno = 0;
		int r = getpriority((int)a, (id_t)b);
		return r == -1 && errno ? -1 : 20 - r;
	}
	case SYS_setpriority: return setpriority((int)a, (id_t)b, (int)c);
	case SYS_getrlimit: return getrlimit((int)a, (struct rlimit *)b);
	case SYS_setrlimit: return setrlimit((int)a, (const struct rlimit *)b);
	case SYS_prlimit64: return prlimit((pid_t)a, (int)b, (const struct rlimit *)c, (struct rlimit *)d);
	case SYS_getrusage: return getrusage((int)a, (struct rusage *)b);
	case SYS_times: return times((struct tms *)a);
	/* signals */
	case SYS_kill: return kill((pid_t)a, (int)b);
	case SYS_tgkill: return tgkill((int)a, (int)b, (int)c);
	case SYS_tkill: return tgkill(getpid(), (int)a, (int)b);
	case SYS_rt_sigprocmask: {
		sigset_t n, o;
		if (b)
			wide(&n, *(const uint64_t *)b);
		int r = pthread_sigmask((int)a, b ? &n : NULL, &o);
		if (r) {
			errno = r;
			return -1;
		}
		if (c)
			*(uint64_t *)c = low(&o);
		return 0;
	}
	case SYS_rt_sigpending: {
		sigset_t o;
		if (sigpending(&o))
			return -1;
		*(uint64_t *)a = low(&o);
		return 0;
	}
	case SYS_rt_sigsuspend: {
		sigset_t n;
		wide(&n, *(const uint64_t *)a);
		return sigsuspend(&n);
	}
	case SYS_sigaltstack: return sigaltstack((const stack_t *)a, (stack_t *)b);
	case SYS_pause: return pause();
	case SYS_alarm: return alarm((unsigned)a);
	case SYS_getitimer: return getitimer((int)a, (struct itimerval *)b);
	case SYS_setitimer: return setitimer((int)a, (const struct itimerval *)b, (struct itimerval *)c);
	/* time */
	case SYS_clock_gettime: return clock_gettime((clockid_t)a, (struct timespec *)b);
	case SYS_clock_getres: return clock_getres((clockid_t)a, (struct timespec *)b);
	case SYS_clock_settime: return clock_settime((clockid_t)a, (const struct timespec *)b);
	case SYS_clock_nanosleep: {
		int r = clock_nanosleep((clockid_t)a, (int)b, (const struct timespec *)c, (struct timespec *)d);
		if (r)
			errno = r;
		return r ? -1 : 0;
	}
	case SYS_nanosleep: return nanosleep((const struct timespec *)a, (struct timespec *)b);
	case SYS_gettimeofday: return gettimeofday((struct timeval *)a, NULL);
	/* the system */
	case SYS_uname: return uname((struct utsname *)a);
	case SYS_sysinfo: return sysinfo((struct sysinfo *)a);
	case SYS_getrandom: return getrandom((void *)a, (size_t)b, (unsigned)c);
	case SYS_sethostname: return sethostname((const char *)a, (size_t)b);
	case SYS_membarrier: return 0;
	case SYS_prctl:                             /* (naming a mapping: EINVAL, as a kernel without it) */
		if (a == 15 || a == 16 || a == 38 || a == 39)   /* PR_SET_NAME, PR_GET_NAME, PR_*_NO_NEW_PRIVS */
			return 0;
		errno = EINVAL;
		return -1;
	}
	errno = ENOSYS;
	return -1;
}

long __linux_syscall(long nr, long a, long b, long c, long d, long e, long f) {
	int kept = errno;
	long r;
	if (nr == SYS_futex)
		r = do_futex((volatile int *)a, (int)b, (int)c, (const struct timespec *)d);
	else if (nr == SYS_rt_sigaction)
		r = do_sigaction((int)a, (const struct ksigaction *)b, (struct ksigaction *)c);
	else if (nr == 0x42414e01)
		r = rib((int)a, (char *)b, (size_t)c);
	else if ((r = call(nr, a, b, c, d, e, f)) == -1)
		r = -errno;
	errno = kept;
	return r;
}

/* a thread of its own (nobody joins it), as such a runtime starts them:
 * start(arg) on a stack of at least that size. 0, or minus the error */
long __linux_thread(void *(*start)(void *), void *arg, size_t stack) {
	pthread_attr_t at;
	pthread_t t;
	int kept = errno, r = pthread_attr_init(&at);
	if (!r) {
		pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
		if (stack)
			pthread_attr_setstacksize(&at, stack);
		r = pthread_create(&t, &at, start, arg);
		pthread_attr_destroy(&at);
	}
	errno = kept;
	return -r;
}
