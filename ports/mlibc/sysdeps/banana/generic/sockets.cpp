// SPDX-License-Identifier: MIT
// Sockets (API version 18: Linux's constants and struct sockaddr; -errno)
// and poll.
#include "common.hpp"
#include <strings.h>
#include <sys/select.h>
#include <signal.h>
#include "ufd.hpp"
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <frg/vector.hpp>
#include <mlibc/allocator.hpp>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/un.h>

namespace {

using banana::err;

void nonblock_cloexec(int fd, int flags) {
	if (flags & SOCK_NONBLOCK)
		__banana->sock_ctl(fd, 1, 1);
	if (flags & SOCK_CLOEXEC)
		__banana->fd_fcntl(fd, F_SETFD, FD_CLOEXEC);
}

// what fd_sendfds and fd_recvfds take and give beside the descriptors, with
// this flag: a message's address (AF_UNIX sockets of messages only: others,
// and older systems, leave it as it is)
#define FDS_NAMED 0x20000000
struct fds_named {
	int fds[BANANA_FDS_MAX];
	int salen;
	unsigned char sa[128];
};

size_t iov_total(const struct msghdr *h) {
	size_t n = 0;
	for (size_t i = 0; i < (size_t)h->msg_iovlen; i++)
		n += h->msg_iov[i].iov_len;
	return n;
}

} // namespace

mode_t __banana_umask();        // (files.cpp)

// the mode fchmod() gave a socket (+ 1; 0: none): that of the file bind()
// makes of it, as on Linux - what a program that wants its socket for itself
// alone does before bind()
static uint16_t g_sock_mode[256];

int __banana_sock_chmod(int fd, mode_t mode) {
	banana_fdinfo_t fi;
	if (fd < 0 || fd >= 256 || !BANANA_HAS(__banana, fd_info) || __banana->fd_info(fd, &fi) != 0 ||
	    !(fi.is_sock || fi.type == BANANA_FD_SOCK))
		return EBADF;
	g_sock_mode[fd] = (uint16_t)((mode & 07777) + 1);
	return 0;
}

namespace mlibc {

int Sysdeps<Socket>::operator()(int family, int type, int protocol, int *fd) {
	int r = __banana->sock_open(family, type, protocol);
	if (r < 0)
		return err(r, EAFNOSUPPORT);
	if (r < 256)
		g_sock_mode[r] = 0;
	*fd = r;
	return 0;
}

int Sysdeps<Socketpair>::operator()(int domain, int type_and_flags, int proto, int *fds) {
	(void)proto;
	if (domain != AF_UNIX)
		return EAFNOSUPPORT;
	int type = type_and_flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (type != SOCK_STREAM && type != SOCK_DGRAM && type != SOCK_SEQPACKET)
		return ESOCKTNOSUPPORT;
	// (a stream is what an older system makes, which knows no other)
	int r = __banana->fd_socketpair(fds, (type_and_flags & (SOCK_NONBLOCK | SOCK_CLOEXEC)) | (type == SOCK_STREAM ? 0 : type));
	return r < 0 ? type != SOCK_STREAM && r == -EINVAL ? ESOCKTNOSUPPORT : err(r, EMFILE) : 0;
}

int Sysdeps<Bind>::operator()(int fd, const struct sockaddr *addr_ptr, socklen_t addr_length) {
	int r = __banana->sock_bind(fd, addr_ptr, (int)addr_length);
	if (r < 0)
		return -r;
	// a named socket's file: its owner's only until it has the mode the umask leaves
	constexpr size_t head = offsetof(struct sockaddr_un, sun_path);
	if (addr_ptr->sa_family == AF_UNIX && addr_length > head && addr_length - head <= sizeof(sockaddr_un::sun_path)) {
		char path[sizeof(sockaddr_un::sun_path) + 1] = {};
		memcpy(path, reinterpret_cast<const char *>(addr_ptr) + head, addr_length - head);
		if (path[0] && BANANA_HAS(__banana, fs_chmod))
			__banana->fs_chmod(path, (fd < 256 && g_sock_mode[fd] ? g_sock_mode[fd] - 1 : 0777) & ~__banana_umask());
	}
	return 0;
}

int Sysdeps<Connect>::operator()(int fd, const struct sockaddr *addr_ptr, socklen_t addr_length) {
	int r = BCAN(sock_connect)(fd, addr_ptr, (int)addr_length);
	for (int d : {POLLIN, POLLOUT})      // (an epoll set that watched it before: ready anew)
		banana::ran_dry(fd, d, 0, 0, true);
	return r < 0 ? -r : 0;
}

int Sysdeps<Listen>::operator()(int fd, int backlog) {
	int r = __banana->sock_listen(fd, backlog);
	return r < 0 ? err(r, EINVAL) : 0;
}

int Sysdeps<Accept>::operator()(int fd, int *newfd, struct sockaddr *addr_ptr, socklen_t *addr_length, int flags) {
	int l = addr_length ? (int)*addr_length : 0;
	int r = BCAN(sock_accept)(fd, addr_ptr, addr_length ? &l : nullptr);
	if (r < 0) {
		banana::ran_dry(fd, POLLIN, 0, 0, err(r, EINVAL) == EAGAIN);
		return err(r, EINVAL);
	}
	if (addr_length)
		*addr_length = (socklen_t)l;
	nonblock_cloexec(r, flags);
	*newfd = r;
	return 0;
}

// the descriptors of a message's SCM_RIGHTS parts (at most BANANA_FDS_MAX): how many, -1 bad
static int rights_of(const struct msghdr *m, int *fds) {
	int n = 0;
	if (!m->msg_control || m->msg_controllen < sizeof(struct cmsghdr))
		return 0;
	for (struct cmsghdr *c = CMSG_FIRSTHDR(m); c; c = CMSG_NXTHDR(const_cast<struct msghdr *>(m), c)) {
		if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
			continue;
		if (c->cmsg_len < CMSG_LEN(0))
			return -1;
		size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		if (n + k > BANANA_FDS_MAX)
			return -1;
		memcpy(fds + n, CMSG_DATA(c), k * sizeof(int));
		n += (int)k;
	}
	return n;
}

int Sysdeps<MsgSend>::operator()(int fd, const struct msghdr *hdr, int flags, ssize_t *length) {
	struct fds_named along;
	int *fds = along.fds;
	int nfds = rights_of(hdr, fds);
	if (nfds < 0)
		return EINVAL;
	if (nfds && (!BANANA_HAS(__banana, fd_sendfds) || !__banana->fd_sendfds))
		return EOPNOTSUPP;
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
	if (nfds && hdr->msg_name && hdr->msg_namelen <= sizeof(along.sa)) {
		along.salen = (int)hdr->msg_namelen;
		memcpy(along.sa, hdr->msg_name, hdr->msg_namelen);
		flags |= FDS_NAMED;
	}
	long r = nfds ? BCAN(fd_sendfds)(fd, buf, n, fds, nfds, flags)
	              : BCAN(sock_send)(fd, buf, n, flags, hdr->msg_name, (int)hdr->msg_namelen);
	if (r < 0) {
		banana::ran_dry(fd, POLLOUT, 0, 0, err(r, EPIPE) == EAGAIN);
		return err(r, EPIPE);
	}
	banana::ran_dry(fd, POLLOUT, r, n, false);
	*length = r;
	return 0;
}

int Sysdeps<MsgRecv>::operator()(int fd, struct msghdr *hdr, int flags, ssize_t *length) {
	int salen = (int)hdr->msg_namelen;
	long r;
	// a socket pair's descriptors (SCM_RIGHTS), where the caller has room for some
	struct fds_named along;
	int *fds = along.fds, nfds = 0, room = 0;
	if (hdr->msg_control && hdr->msg_controllen >= CMSG_LEN(sizeof(int)))
		room = (int)((hdr->msg_controllen - CMSG_LEN(0)) / sizeof(int));
	if (room > BANANA_FDS_MAX)
		room = BANANA_FDS_MAX;
	r = -88;
	if (hdr->msg_control && BANANA_HAS(__banana, fd_recvfds) && __banana->fd_recvfds && fd < 256) {
		size_t n = iov_total(hdr);
		frg::vector<char, MemoryAllocator> joined{getAllocator()};
		joined.resize(n ? n : 1);
		nfds = room;
		along.salen = sizeof(along.sa);
		r = BCAN(fd_recvfds)(fd, joined.data(), n, fds, &nfds, (flags & ~MSG_CMSG_CLOEXEC) | MSG_TRUNC | FDS_NAMED);
		if (r == -88 || r == -95) {
			nfds = 0;
			r = -88;            // (not a socket pair: as recv)
		} else if (r >= 0) {
			size_t k = 0;
			for (size_t i = 0; i < (size_t)hdr->msg_iovlen && k < (size_t)r; i++) {
				size_t c = hdr->msg_iov[i].iov_len < (size_t)r - k ? hdr->msg_iov[i].iov_len : (size_t)r - k;
				memcpy(hdr->msg_iov[i].iov_base, joined.data() + k, c);
				k += c;
			}
			salen = along.salen < (int)sizeof(along.sa) ? along.salen : 0;
			if (hdr->msg_name && salen)
				memcpy(hdr->msg_name, along.sa, salen < (int)hdr->msg_namelen ? salen : (int)hdr->msg_namelen);
		}
	}
	if (r != -88) {
		// (done above)
	} else if (hdr->msg_iovlen == 1) {
		r = BCAN(sock_recv)(fd, hdr->msg_iov[0].iov_base, hdr->msg_iov[0].iov_len, flags | MSG_TRUNC,
				hdr->msg_name, hdr->msg_name ? &salen : nullptr);
	} else {
		size_t n = iov_total(hdr);
		frg::vector<char, MemoryAllocator> joined{getAllocator()};
		joined.resize(n);
		r = BCAN(sock_recv)(fd, joined.data(), n, flags | MSG_TRUNC, hdr->msg_name, hdr->msg_name ? &salen : nullptr);
		size_t k = 0;
		for (size_t i = 0; r > 0 && i < (size_t)hdr->msg_iovlen && k < (size_t)r; i++) {
			size_t c = hdr->msg_iov[i].iov_len < (size_t)r - k ? hdr->msg_iov[i].iov_len : (size_t)r - k;
			memcpy(hdr->msg_iov[i].iov_base, joined.data() + k, c);
			k += c;
		}
	}
	if (r < 0) {
		banana::ran_dry(fd, POLLIN, 0, 0, err(r, ECONNRESET) == EAGAIN);
		return err(r, ECONNRESET);
	}
	banana::ran_dry(fd, POLLIN, r, iov_total(hdr), false);
	if (hdr->msg_name)
		hdr->msg_namelen = (socklen_t)salen;
	hdr->msg_flags = 0;
	// (MSG_TRUNC: a message's whole length came, and it may be more than there was room for)
	if (size_t room_there = iov_total(hdr); (size_t)r > room_there) {
		hdr->msg_flags |= MSG_TRUNC;
		if (!(flags & MSG_TRUNC))
			r = (long)room_there;
	}
	// an echo reply's TTL or hop limit (ping): the system leaves it in a part
	// of the address that is otherwise 0 (kernel/usock.c)
	int hops = 0, hops_level = 0, hops_type = 0;
	if (hdr->msg_name && salen >= (int)sizeof(struct sockaddr_in) && ((struct sockaddr *)hdr->msg_name)->sa_family == AF_INET) {
		unsigned char *z = (unsigned char *)hdr->msg_name + 8;
		hops = *z, hops_level = IPPROTO_IP, hops_type = IP_TTL;
		*z = 0;
	} else if (hdr->msg_name && salen >= (int)sizeof(struct sockaddr_in6) && ((struct sockaddr *)hdr->msg_name)->sa_family == AF_INET6) {
		unsigned char *z = (unsigned char *)hdr->msg_name + 4;
		hops = *z, hops_level = IPPROTO_IPV6, hops_type = IPV6_HOPLIMIT;
		*z = 0;
	}
	int got = nfds & ~BANANA_FDS_TRUNC;
	if (nfds & BANANA_FDS_TRUNC)
		hdr->msg_flags |= MSG_CTRUNC;
	if (got > 0) {
		struct cmsghdr *c = (struct cmsghdr *)hdr->msg_control;
		c->cmsg_len = CMSG_LEN((size_t)got * sizeof(int));
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		memcpy(CMSG_DATA(c), fds, (size_t)got * sizeof(int));
		size_t space = CMSG_SPACE((size_t)got * sizeof(int));
		if (space < hdr->msg_controllen)
			hdr->msg_controllen = space;
		if (flags & MSG_CMSG_CLOEXEC)
			for (int i = 0; i < got; i++)
				__banana->fd_fcntl(fds[i], F_SETFD, FD_CLOEXEC);
	} else if (hops && hdr->msg_control && hdr->msg_controllen >= CMSG_LEN(sizeof(int))) {
		struct cmsghdr *c = (struct cmsghdr *)hdr->msg_control;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		c->cmsg_level = hops_level;
		c->cmsg_type = hops_type;
		memcpy(CMSG_DATA(c), &hops, sizeof(int));
		hdr->msg_controllen = CMSG_LEN(sizeof(int));
	} else {
		hdr->msg_controllen = 0;
	}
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
	int r = BCAN(poll)(fds, (int)count, timeout);
	if (r < 0)
		return err(r, EINVAL);
	if (__banana_ufd_polled)
		__banana_ufd_polled(fds, count);
	*num_events = r;
	return 0;
}

// (misc.cpp)
int banana_poll_masked(struct pollfd *fds, nfds_t count, int ms, const sigset_t *mask, int *num_events);

// select / pselect over poll (as the SDK's library: sdk/lib/socket.c), the
// signal mask set around the wait
int Sysdeps<Pselect>::operator()(int num_fds, fd_set *read_set, fd_set *write_set, fd_set *except_set,
                                 const struct timespec *timeout, const sigset_t *sigmask, int *num_events) {
	struct pollfd pf[256]; // (kernel/app.c: APP_FD_MAX, and what ufd.cpp makes)
	int map[256], k = 0;
	for (int fd = 0; fd < num_fds && fd < FD_SETSIZE; fd++) {
		short ev = 0;
		if (read_set && FD_ISSET(fd, read_set))
			ev |= POLLIN;
		if (write_set && FD_ISSET(fd, write_set))
			ev |= POLLOUT;
		if (except_set && FD_ISSET(fd, except_set))
			ev |= POLLPRI;
		if (!ev)
			continue;
		if (k == 256)
			return EINVAL;
		pf[k] = {fd, ev, 0};
		map[k++] = fd;
	}
	int ms = -1;
	if (timeout) {
		long long t = (long long)timeout->tv_sec * 1000 + (timeout->tv_nsec + 999999) / 1000000;
		ms = t > 0x7fffffff ? 0x7fffffff : (int)t;
	}
	int r = 0, e = banana_poll_masked(pf, (nfds_t)k, ms, sigmask, &r);
	if (e)
		return e;
	for (int i = 0; i < k; i++)
		if (pf[i].revents & POLLNVAL)
			return EBADF;
	// only the words num_fds needs, as Linux does: Perl's sets are no longer
	// than that, and what lay behind them was cleared too
	int words = num_fds < FD_SETSIZE ? (num_fds + NFDBITS - 1) / NFDBITS : FD_SETSIZE / NFDBITS;
	for (fd_set *s : {read_set, write_set, except_set})
		for (int i = 0; s && i < words; i++)
			s->fds_bits[i] = 0;
	int count = 0;
	for (int i = 0; i < k; i++) {
		short rv = pf[i].revents;
		if (read_set && (rv & (POLLIN | POLLHUP | POLLERR))) {
			FD_SET(map[i], read_set);
			count++;
		}
		if (write_set && (rv & (POLLOUT | POLLERR))) {
			FD_SET(map[i], write_set);
			count++;
		}
		if (except_set && (rv & POLLPRI)) {
			FD_SET(map[i], except_set);
			count++;
		}
	}
	*num_events = count;
	return 0;
}

} // namespace mlibc

// mlibc's getaddrinfo asks this before its own DNS query (mlibc.patch,
// lookup.cpp): the system's resolver (DNS, dotted names, localhost and this
// host's name), IPv4
extern "C" int gethostname(char *name, size_t len);
extern "C" int __banana_resolve4(const char *name, unsigned char *ip) {
	// what /etc/hosts says on Linux: localhost, and this machine's own name
	// (Java's InetAddress.getLocalHost)
	char self[64];
	if (!strcasecmp(name, "localhost") || !strcasecmp(name, "localhost.localdomain") ||
	    (gethostname(self, sizeof(self)) == 0 && !strcasecmp(name, self))) {
		ip[0] = 127;
		ip[1] = ip[2] = 0;
		ip[3] = 1;
		return 0;
	}
	if (!BANANA_HAS(__banana, resolve))
		return -1;
	return __banana->resolve(name, ip) == 0 ? 0 : -1;
}

