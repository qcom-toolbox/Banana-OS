// SPDX-License-Identifier: MIT
// the descriptors this library makes itself (ufd.cpp): the calls on a
// descriptor ask these first. Weak: the dynamic linker's copy of
// sysdeps.cpp has no ufd.cpp
#pragma once
#include <poll.h>
#include <stddef.h>
#include <sys/types.h>
struct stat;

extern "C" {
[[gnu::weak]] int __banana_ufd_is(int fd);
[[gnu::weak]] int __banana_ufd_read(int fd, void *buf, size_t size, ssize_t *ret);
[[gnu::weak]] int __banana_ufd_write(int fd, const void *buf, size_t size, ssize_t *ret);
[[gnu::weak]] int __banana_ufd_close(int fd);
[[gnu::weak]] int __banana_ufd_dup(int fd, int from, int cloexec, int *newfd);
[[gnu::weak]] int __banana_ufd_poll(struct pollfd *fds, nfds_t n, int timeout, int *count);
// (EPOLLET) a call on a system descriptor took or gave all it could: POLLIN / POLLOUT
[[gnu::weak]] void __banana_ufd_rearm(int fd, int dir);
// ... and a poll() of system descriptors has answered
[[gnu::weak]] void __banana_ufd_polled(const struct pollfd *fds, nfds_t n);
// newfd is a dup() of fd (both the system's)
[[gnu::weak]] void __banana_ufd_same(int fd, int newfd);
// a system descriptor is about to close: no epoll set watches that number any more
[[gnu::weak]] void __banana_ufd_gone(int fd);
[[gnu::weak]] int __banana_ufd_any(const struct pollfd *fds, nfds_t n);
[[gnu::weak]] int __banana_ufd_fcntl(int fd, int cmd, long arg, int *result);
[[gnu::weak]] int __banana_ufd_ioctl(int fd, unsigned long req, void *arg, int *result);
[[gnu::weak]] int __banana_ufd_stat(int fd, struct stat *st);
}

namespace banana {
// a read (dir POLLIN) or write (POLLOUT) of n bytes gave r: nothing left there now?
// (0, the end of a file: it stays ready, and is told once)
inline void ran_dry(int fd, int dir, long r, size_t n, bool again) {
	if ((again || (r > 0 && (size_t)r < n)) && __banana_ufd_rearm)
		__banana_ufd_rearm(fd, dir);
}
inline bool is_ufd(int fd) { return fd >= 256 && __banana_ufd_is && __banana_ufd_is(fd); }
}
