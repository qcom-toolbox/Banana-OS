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
[[gnu::weak]] void __banana_ufd_rearm(int fd);
[[gnu::weak]] int __banana_ufd_any(const struct pollfd *fds, nfds_t n);
[[gnu::weak]] int __banana_ufd_fcntl(int fd, int cmd, long arg, int *result);
[[gnu::weak]] int __banana_ufd_ioctl(int fd, unsigned long req, void *arg, int *result);
[[gnu::weak]] int __banana_ufd_stat(int fd, struct stat *st);
}

namespace banana {
inline bool is_ufd(int fd) { return fd >= 256 && __banana_ufd_is && __banana_ufd_is(fd); }
}
