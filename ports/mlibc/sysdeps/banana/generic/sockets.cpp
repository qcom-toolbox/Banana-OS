// SPDX-License-Identifier: MIT
// Sockets (API version 18: Linux's constants and struct sockaddr; -errno)
// and poll.
#include "common.hpp"
#include "ufd.hpp"
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <frg/vector.hpp>
#include <mlibc/allocator.hpp>
#include <poll.h>
#include <sys/socket.h>

namespace {

using banana::err;

void nonblock_cloexec(int fd, int flags) {
	if (flags & SOCK_NONBLOCK)
		__banana->sock_ctl(fd, 1, 1);
	if (flags & SOCK_CLOEXEC)
		__banana->fd_fcntl(fd, F_SETFD, FD_CLOEXEC);
}

size_t iov_total(const struct msghdr *h) {
	size_t n = 0;
	for (size_t i = 0; i < (size_t)h->msg_iovlen; i++)
		n += h->msg_iov[i].iov_len;
	return n;
}

} // namespace

namespace mlibc {

int Sysdeps<Socket>::operator()(int family, int type, int protocol, int *fd) {
	int r = __banana->sock_open(family, type, protocol);
	if (r < 0)
		return err(r, EAFNOSUPPORT);
	*fd = r;
	return 0;
}

int Sysdeps<Socketpair>::operator()(int domain, int type_and_flags, int proto, int *fds) {
	(void)proto;
	if (domain != AF_UNIX)
		return EAFNOSUPPORT;
	int r = __banana->fd_socketpair(fds, type_and_flags & (SOCK_NONBLOCK | SOCK_CLOEXEC));
	return r < 0 ? err(r, EMFILE) : 0;
}

int Sysdeps<Bind>::operator()(int fd, const struct sockaddr *addr_ptr, socklen_t addr_length) {
	int r = __banana->sock_bind(fd, addr_ptr, (int)addr_length);
	return r < 0 ? err(r, EINVAL) : 0;
}

int Sysdeps<Connect>::operator()(int fd, const struct sockaddr *addr_ptr, socklen_t addr_length) {
	int r = __banana->sock_connect(fd, addr_ptr, (int)addr_length);
	return r < 0 ? err(r, ECONNREFUSED) : 0;
}

int Sysdeps<Listen>::operator()(int fd, int backlog) {
	int r = __banana->sock_listen(fd, backlog);
	return r < 0 ? err(r, EINVAL) : 0;
}

int Sysdeps<Accept>::operator()(int fd, int *newfd, struct sockaddr *addr_ptr, socklen_t *addr_length, int flags) {
	int l = addr_length ? (int)*addr_length : 0;
	int r = __banana->sock_accept(fd, addr_ptr, addr_length ? &l : nullptr);
	if (r < 0)
		return err(r, EINVAL);
	if (addr_length)
		*addr_length = (socklen_t)l;
	nonblock_cloexec(r, flags);
	*newfd = r;
	return 0;
}

int Sysdeps<MsgSend>::operator()(int fd, const struct msghdr *hdr, int flags, ssize_t *length) {
	const void *buf;
	size_t n;
	frg::vector<char, MemoryAllocator> joined{getAllocator()};
	if (hdr->msg_iovlen == 1) {
		buf = hdr->msg_iov[0].iov_base;
		n = hdr->msg_iov[0].iov_len;
	} else {
		n = iov_total(hdr);
		joined.resize(n);
		size_t k = 0;
		for (size_t i = 0; i < (size_t)hdr->msg_iovlen; i++) {
			memcpy(joined.data() + k, hdr->msg_iov[i].iov_base, hdr->msg_iov[i].iov_len);
			k += hdr->msg_iov[i].iov_len;
		}
		buf = joined.data();
	}
	long r = __banana->sock_send(fd, buf, n, flags, hdr->msg_name, (int)hdr->msg_namelen);
	if (r < 0)
		return err(r, EPIPE);
	*length = r;
	return 0;
}

int Sysdeps<MsgRecv>::operator()(int fd, struct msghdr *hdr, int flags, ssize_t *length) {
	int salen = (int)hdr->msg_namelen;
	long r;
	if (hdr->msg_iovlen == 1) {
		r = __banana->sock_recv(fd, hdr->msg_iov[0].iov_base, hdr->msg_iov[0].iov_len, flags,
				hdr->msg_name, hdr->msg_name ? &salen : nullptr);
	} else {
		size_t n = iov_total(hdr);
		frg::vector<char, MemoryAllocator> joined{getAllocator()};
		joined.resize(n);
		r = __banana->sock_recv(fd, joined.data(), n, flags, hdr->msg_name, hdr->msg_name ? &salen : nullptr);
		size_t k = 0;
		for (size_t i = 0; r > 0 && i < (size_t)hdr->msg_iovlen && k < (size_t)r; i++) {
			size_t c = hdr->msg_iov[i].iov_len < (size_t)r - k ? hdr->msg_iov[i].iov_len : (size_t)r - k;
			memcpy(hdr->msg_iov[i].iov_base, joined.data() + k, c);
			k += c;
		}
	}
	if (r < 0)
		return err(r, ECONNRESET);
	if (hdr->msg_name)
		hdr->msg_namelen = (socklen_t)salen;
	hdr->msg_controllen = 0;
	hdr->msg_flags = 0;
	*length = r;
	return 0;
}

int Sysdeps<Shutdown>::operator()(int sockfd, int how) {
	int r = __banana->sock_shutdown(sockfd, how);
	return r < 0 ? err(r, ENOTCONN) : 0;
}

int Sysdeps<GetSockopt>::operator()(int fd, int layer, int number, void *__restrict buffer, socklen_t *__restrict size) {
	int l = (int)*size;
	int r = __banana->sock_opt(fd, 0, layer, number, buffer, &l);
	if (r < 0)
		return err(r, ENOPROTOOPT);
	*size = (socklen_t)l;
	return 0;
}

int Sysdeps<SetSockopt>::operator()(int fd, int layer, int number, const void *buffer, socklen_t size) {
	int l = (int)size;
	int r = __banana->sock_opt(fd, 1, layer, number, const_cast<void *>(buffer), &l);
	return r < 0 ? err(r, ENOPROTOOPT) : 0;
}

int Sysdeps<Sockname>::operator()(int fd, struct sockaddr *addr_ptr, socklen_t max_addr_length, socklen_t *actual_length) {
	int l = (int)max_addr_length;
	int r = __banana->sock_name(fd, 0, addr_ptr, &l);
	if (r < 0)
		return err(r, ENOTSOCK);
	*actual_length = (socklen_t)l;
	return 0;
}

int Sysdeps<Peername>::operator()(int fd, struct sockaddr *addr_ptr, socklen_t max_addr_length, socklen_t *actual_length) {
	int l = (int)max_addr_length;
	int r = __banana->sock_name(fd, 1, addr_ptr, &l);
	if (r < 0)
		return err(r, ENOTCONN);
	*actual_length = (socklen_t)l;
	return 0;
}

int Sysdeps<Poll>::operator()(struct pollfd *fds, nfds_t count, int timeout, int *num_events) {
	if (__banana_ufd_any && __banana_ufd_any(fds, count))
		return __banana_ufd_poll(fds, count, timeout, num_events);
	int r = __banana->poll(fds, (int)count, timeout);
	if (r < 0)
		return err(r, EINVAL);
	*num_events = r;
	return 0;
}

} // namespace mlibc
