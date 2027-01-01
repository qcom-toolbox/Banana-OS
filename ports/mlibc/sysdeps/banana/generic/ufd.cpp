// SPDX-License-Identifier: MIT
// The descriptors this library makes itself, where the system has none of
// its own (as the SDK's library does: sdk/lib/ufd.c): eventfd counters,
// timerfd timers and epoll sets over the system's poll (poll_word, which a
// change to one of ours ends at once; every 10 ms on a system without it). They are numbered
// from UFD_BASE up, above the system's (3..255); read, write, close, poll,
// fcntl, fstat, ioctl and dup know them (the hooks in sysdeps.cpp, files.cpp
// and sockets.cpp call in through ufd.hpp). EPOLLONESHOT and EPOLLET as
// Linux; EPOLLET over poll(), as sdk/lib/ufd.c: what was reported is left
// out of the wait while it stays ready, and reported again once it went
// away, once one of ours changed, or once a read, write or accept on a system
// descriptor found nothing to do, or less than it asked for (as programs that
// use EPOLLET take that for "wait now"; __banana_ufd_rearm) - on that one or a
// dup() of it - or once a poll() said so.
#include <banana_api.h>
#include "common.hpp"
#include "ufd.hpp"
#include <abi-bits/fcntl.h>
#include <bits/ensure.h>
#include <frg/vector.hpp>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/allocator.hpp>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>

namespace {

constexpr int UFD_BASE = 256, UFD_MAX = 128;
constexpr int SLICE_MS = 10;            // how often a wait on system fds looks at ours too, on a system without poll_word
constexpr int LOOK_MS = 50;             // EPOLLET: how often what was reported is looked at while it may end unseen
constexpr uint64_t EV_MAX = 0xfffffffffffffffeull;

enum { U_EVENT = 1, U_TIMER, U_EPOLL };

struct Ent {
	int fd;
	uint32_t events;
	uint64_t data;
	bool off;                            // an EPOLLONESHOT that fired: quiet until EPOLL_CTL_MOD
	uint32_t seen;                       // EPOLLET: what was reported and has stayed ready since
	int seq;                             // (stamp() then: one of ours changed since - reported again)
	unsigned arm[2];                     // (g_arm[..][fd] then: a system fd ran dry since - again)
	unsigned gen;                        // (g_gen[fd] as it was put in: closed since - not this one)
};

struct Obj {
	int type, refs;
	bool nonblock;
	int chg;                             // how often it was written, read or set
	uint64_t count;                      // U_EVENT
	bool semaphore;
	int clock;                           // U_TIMER: the clock, the next expiry (0: off), the period
	int64_t next, period;
	Ent *ents;                           // U_EPOLL
	int nents, cap;
};

Obj *g_fd[UFD_MAX];
bool g_cloexec[UFD_MAX];
volatile int g_lk;                       // 0 free, 1 taken, 2 taken and waited for
volatile int g_seq;                      // bumped on every change
volatile int g_kick;                     // bumped then too, and when an epoll_wait must look at its set again: what all sleep on
volatile int g_sleepers;                 // threads asleep on it, or about to
volatile unsigned g_arm[2][UFD_BASE];    // a system fd's read [0] or write [1] found nothing to do (by id_of)
volatile unsigned short g_same[UFD_BASE]; // what this number is a dup() of, plus one (0: of none)
volatile bool g_epoll;                   // the program has made an epoll set
volatile unsigned char g_left[2][UFD_BASE]; // an epoll_wait leaves reading [0] or writing [1] of it out: kick it if it runs dry
volatile unsigned g_gen[UFD_BASE];       // how often this number was closed (no lock: a fork's child closes too)
constexpr uint32_t ARM_BITS[2] = {EPOLLIN | EPOLLPRI | EPOLLRDHUP | EPOLLERR | EPOLLHUP, EPOLLOUT | EPOLLERR | EPOLLHUP};

// the same for every dup() of a descriptor: curl reads from one while
// Ladybird's epoll set has another, and what one finds holds for both. (A
// number that is used again may share one with what it was: told once more
// than needed, never less)
int id_of(int fd) { return g_same[fd] ? g_same[fd] - 1 : fd; }

void lock() {
	int c = __sync_val_compare_and_swap(&g_lk, 0, 1);
	if (!c)
		return;
	if (c != 2)
		c = __sync_lock_test_and_set(&g_lk, 2);
	while (c) {
		__banana->wait(&g_lk, 2, -1);
		c = __sync_lock_test_and_set(&g_lk, 2);
	}
}

void unlock() {
	if (__sync_fetch_and_sub(&g_lk, 1) != 1) {
		g_lk = 0;
		__banana->wake(&g_lk, 1);
	}
}

void kick() {
	__sync_fetch_and_add(&g_kick, 1);
	if (g_sleepers)
		__banana->wake(&g_kick, 0);
}

void changed() {
	__sync_fetch_and_add(&g_seq, 1);
	kick();
}

// until a kick after kick0 was read, or ms passed
void sleep_on(int kick0, int ms) {
	__sync_fetch_and_add(&g_sleepers, 1);
	if (g_kick == kick0)
		BCAN(wait)(&g_kick, kick0, ms);
	__sync_fetch_and_sub(&g_sleepers, 1);
}

Obj *get(int fd) {
	return fd >= UFD_BASE && fd < UFD_BASE + UFD_MAX ? g_fd[fd - UFD_BASE] : nullptr;
}

// (the lock held) takes out the entries of descriptors that were closed
void drop_closed(Obj *e) {
	for (int i = 0; i < e->nents; i++)
		if (int fd = e->ents[i].fd; fd >= 0 && fd < UFD_BASE && e->ents[i].gen != g_gen[fd])
			e->ents[i--] = e->ents[--e->nents];
}

int64_t now_ns(int clock) {
	time_t s;
	long ns;
	mlibc::sysdep<ClockGet>(clock, &s, &ns);
	return (int64_t)s * 1000000000ll + ns;
}

// ms left of a wait of timeout ms (-1: no end) begun at start, which the first
// call sets. (The clock is read only for a wait that has an end, and not
// before its first look: in a virtual machine each read takes 10 us, and
// Ladybird's threads look a thousand times while the browser starts.)
int ms_left(int timeout, int64_t &start) {
	if (timeout <= 0)
		return timeout < 0 ? -1 : 0;
	int64_t now = now_ns(CLOCK_MONOTONIC);
	if (!start)
		start = now;
	int64_t took = (now - start) / 1000000;
	return took >= timeout ? 0 : timeout - (int)took;
}

void *zalloc(size_t n) {
	void *p = getAllocator().allocate(n);
	if (p)
		memset(p, 0, n);
	return p;
}

// (the lock held) a new descriptor for o, the lowest free one >= from
int place(Obj *o, int from, bool cloexec) {
	for (int i = from < UFD_BASE ? 0 : from - UFD_BASE; i < UFD_MAX; i++)
		if (!g_fd[i]) {
			g_fd[i] = o;
			g_cloexec[i] = cloexec;
			o->refs++;
			return UFD_BASE + i;
		}
	return -1;
}

int make(int type, bool nonblock, bool cloexec, Obj **out, int *fd) {
	Obj *o = static_cast<Obj *>(zalloc(sizeof(Obj)));
	if (!o)
		return ENOMEM;
	o->type = type;
	o->nonblock = nonblock;
	lock();
	int n = place(o, UFD_BASE, cloexec);
	unlock();
	if (n < 0) {
		getAllocator().free(o);
		return EMFILE;
	}
	*out = o;
	*fd = n;
	return 0;
}

// (the lock held) a timer's expirations so far, the next one moved on
uint64_t timer_fired(Obj *o) {
	if (!o->next)
		return 0;
	int64_t t = now_ns(o->clock);
	if (t < o->next)
		return 0;
	if (!o->period) {
		o->next = 0;
		return 1;
	}
	uint64_t n = 1 + (uint64_t)((t - o->next) / o->period);
	o->next += (int64_t)n * o->period;
	return n;
}

int epoll_ready(Obj *e, int depth);

// (the lock held) what one of ours is ready for, as poll's revents
int ready(Obj *o, int events, int depth) {
	int r = 0;
	if (o->type == U_EVENT) {
		if (o->count)
			r |= POLLIN;
		if (o->count < EV_MAX)
			r |= POLLOUT;
	} else if (o->type == U_TIMER) {
		if (o->count || (o->next && now_ns(o->clock) >= o->next))
			r |= POLLIN;
	} else if (o->type == U_EPOLL) {
		if (depth < 4 && epoll_ready(o, depth + 1))
			r |= POLLIN;
	}
	return r & (events | POLLERR | POLLHUP);
}

// (the lock held) is one of an epoll set's descriptors ready now
int epoll_ready(Obj *e, int depth) {
	for (int i = 0; i < e->nents; i++) {
		Ent &x = e->ents[i];
		if (x.off)
			continue;
		if (Obj *o = get(x.fd)) {
			if (ready(o, (int)x.events, depth))
				return 1;
		} else {
			struct pollfd p = {x.fd, (short)x.events, 0};
			if (__banana->poll(&p, 1, 0) > 0 && !(p.revents & POLLNVAL))
				return 1;
		}
	}
	return 0;
}

int stamp(const Obj *o) { return o->type == U_EPOLL ? g_seq : o->chg; }

// (the lock held) ms until one of ours may be ready by itself (-1: never): a
// timer; an epoll set with system descriptors in it is looked at often
int alone(Obj *o, int depth) {
	if (o->type == U_TIMER) {
		if (!o->next)
			return -1;
		int64_t d = (o->next - now_ns(o->clock) + 999999) / 1000000;
		return d < 0 ? 0 : d > 0x7fffffff ? 0x7fffffff : (int)d;
	}
	int ms = -1;
	if (o->type == U_EPOLL && depth < 4)
		for (int i = 0; i < o->nents; i++) {
			Obj *p = get(o->ents[i].fd);
			int k = p ? alone(p, depth + 1) : SLICE_MS;
			if (k >= 0 && (ms < 0 || k < ms))
				ms = k;
		}
	return ms;
}

inline int sooner(int a, int b) { return a < 0 ? b : b < 0 || a < b ? a : b; }

bool g_no_word;                          // the system has no poll_word (it said ENOSYS)

// poll() over ours and the system's. once (epoll_wait): over after one sleep
// too, at most cap ms, or once kicked since *once was read - its set may be
// another one then
int upoll(struct pollfd *fds, nfds_t n, int timeout, int *count, const int *once = nullptr, int cap = -1) {
	nfds_t nk = 0;
	for (nfds_t i = 0; i < n; i++)
		if (fds[i].fd >= 0 && !get(fds[i].fd))
			nk++;
	struct pollfd *kf = nullptr;
	if (nk) {
		kf = static_cast<struct pollfd *>(zalloc(n * sizeof(struct pollfd)));
		if (!kf)
			return ENOMEM;
	}
	int64_t start = 0;
	int e = 0;
	for (;;) {
		int nu = 0, self = -1, kick0 = once ? *once : g_kick;
		lock();
		for (nfds_t i = 0; i < n; i++) {
			Obj *o = fds[i].fd >= 0 ? get(fds[i].fd) : nullptr;
			if (kf) {
				kf[i] = fds[i];
				if (o)
					kf[i].fd = -1;
			}
			if (o) {
				fds[i].revents = (short)ready(o, fds[i].events, 0);
				if (fds[i].revents)
					nu++;
				else
					self = sooner(self, alone(o, 0));
			} else if (fds[i].fd < 0) {
				fds[i].revents = 0;
			}
		}
		unlock();
		int left = ms_left(timeout, start), nkr = 0;
		int ms = nu ? 0 : sooner(left, sooner(self, cap));
		if (nk) {
			nkr = -ENOSYS;
			if (!g_no_word && BANANA_HAS(__banana, poll_word)) {
				__sync_fetch_and_add(&g_sleepers, 1);
				nkr = BCAN(poll_word)(kf, (int)n, ms, &g_kick, kick0);
				__sync_fetch_and_sub(&g_sleepers, 1);
				g_no_word = nkr == -ENOSYS;
			}
			if (nkr == -ENOSYS)
				nkr = BCAN(poll)(kf, (int)n, sooner(ms, SLICE_MS));
			if (nkr < 0) {
				e = banana::err(nkr, EINVAL);
				break;
			}
			for (nfds_t i = 0; i < n; i++)
				if (kf[i].fd >= 0)
					fds[i].revents = kf[i].revents;
		} else if (ms) {
			sleep_on(kick0, ms);
			if (__banana_cancelled()) {
				e = EINTR;
				break;
			}
		}
		if (nu + nkr || !left || once) {
			*count = nu + nkr;
			break;
		}
	}
	if (kf)
		getAllocator().free(kf);
	return e;
}

void unref(Obj *o) {
	if (--o->refs > 0)
		return;
	if (o->ents)
		getAllocator().free(o->ents);
	getAllocator().free(o);
}

} // namespace

extern "C" {

int __banana_ufd_is(int fd) {
	return get(fd) != nullptr;
}

int __banana_ufd_read(int fd, void *buf, size_t size, ssize_t *ret) {
	for (;;) {
		lock();
		Obj *o = get(fd);
		if (!o) {
			unlock();
			return EBADF;
		}
		if (o->type == U_EPOLL) {
			unlock();
			return EINVAL;
		}
		if (size < 8) {
			unlock();
			return EINVAL;
		}
		uint64_t v = 0;
		if (o->type == U_EVENT && o->count) {
			v = o->semaphore ? 1 : o->count;
			o->count -= v;
		} else if (o->type == U_TIMER) {
			v = o->count + timer_fired(o);
			o->count = 0;
		}
		if (v)
			o->chg++;
		int kick0 = g_kick;
		bool nb = o->nonblock;
		int64_t next = o->type == U_TIMER ? o->next : 0;
		int clock = o->clock;
		unlock();
		if (v) {
			memcpy(buf, &v, 8);
			*ret = 8;
			changed();
			return 0;
		}
		if (nb)
			return EAGAIN;
		int ms = -1;
		if (next) {
			int64_t d = (next - now_ns(clock) + 999999) / 1000000;
			ms = d < 1 ? 1 : d > 0x7fffffff ? 0x7fffffff : (int)d;
		}
		sleep_on(kick0, ms);
		if (__banana_cancelled())
			return EINTR;
	}
}

int __banana_ufd_write(int fd, const void *buf, size_t size, ssize_t *ret) {
	uint64_t v;
	if (size < 8)
		return EINVAL;
	memcpy(&v, buf, 8);
	if (v == ~0ull)
		return EINVAL;
	for (;;) {
		lock();
		Obj *o = get(fd);
		if (!o) {
			unlock();
			return EBADF;
		}
		if (o->type != U_EVENT) {
			unlock();
			return EINVAL;
		}
		if (EV_MAX - o->count >= v) {
			o->count += v;
			o->chg++;
			unlock();
			changed();
			*ret = 8;
			return 0;
		}
		int kick0 = g_kick;
		bool nb = o->nonblock;
		unlock();
		if (nb)
			return EAGAIN;
		sleep_on(kick0, -1);
		if (__banana_cancelled())
			return EINTR;
	}
}

int __banana_ufd_close(int fd) {
	lock();
	Obj *o = get(fd);
	if (!o) {
		unlock();
		return EBADF;
	}
	g_fd[fd - UFD_BASE] = nullptr;
	// (gone from every epoll set too)
	for (int i = 0; i < UFD_MAX; i++)
		if (Obj *e = g_fd[i]; e && e->type == U_EPOLL)
			for (int j = 0; j < e->nents; j++)
				if (e->ents[j].fd == fd && o->refs == 1)
					e->ents[j--] = e->ents[--e->nents];
	unref(o);
	unlock();
	changed();
	return 0;
}

int __banana_ufd_dup(int fd, int from, int cloexec, int *newfd) {
	lock();
	Obj *o = get(fd);
	int n = o ? place(o, from, cloexec) : -1;
	unlock();
	if (!o)
		return EBADF;
	if (n < 0)
		return EMFILE;
	*newfd = n;
	return 0;
}

int __banana_ufd_poll(struct pollfd *fds, nfds_t n, int timeout, int *count) {
	int e = upoll(fds, n, timeout, count);
	if (!e)
		__banana_ufd_polled(fds, n);
	return e;
}

// a poll() that said "not ready" counts as a read that found nothing: the
// program takes it for that, and waits for what comes after it
void __banana_ufd_polled(const struct pollfd *fds, nfds_t n) {
	if (!g_epoll)
		return;
	for (nfds_t i = 0; i < n; i++)
		for (int ev : {POLLIN, POLLOUT})
			if ((fds[i].events & ev) && !(fds[i].revents & (ev | POLLERR | POLLHUP | POLLNVAL)))
				__banana_ufd_rearm(fds[i].fd, ev);
}

void __banana_ufd_same(int fd, int newfd) {
	if (fd >= 0 && fd < UFD_BASE && newfd >= 0 && newfd < UFD_BASE && fd != newfd)
		g_same[newfd] = (unsigned short)(id_of(fd) + 1);
}

void __banana_ufd_rearm(int fd, int dir) {
	if (fd >= 0 && fd < UFD_BASE) {
		int d = dir == POLLOUT, id = id_of(fd);
		__sync_fetch_and_add(&g_arm[d][id], 1);
		if (g_left[d][id]) {
			g_left[d][id] = 0;
			kick();
		}
	}
}

void __banana_ufd_gone(int fd) {
	if (fd >= 0 && fd < UFD_BASE) {
		__atomic_fetch_add(&g_gen[fd], 1, __ATOMIC_RELAXED);
		g_same[fd] = 0;
	}
}

int __banana_ufd_any(const struct pollfd *fds, nfds_t n) {
	for (nfds_t i = 0; i < n; i++)
		if (get(fds[i].fd))
			return 1;
	return 0;
}

int __banana_ufd_fcntl(int fd, int cmd, long arg, int *result) {
	lock();
	Obj *o = get(fd);
	int e = 0;
	if (!o) {
		e = EBADF;
	} else if (cmd == F_GETFL) {
		*result = O_RDWR | (o->nonblock ? O_NONBLOCK : 0);
	} else if (cmd == F_SETFL) {
		o->nonblock = (arg & O_NONBLOCK) != 0;
		*result = 0;
	} else if (cmd == F_GETFD) {
		*result = g_cloexec[fd - UFD_BASE] ? FD_CLOEXEC : 0;
	} else if (cmd == F_SETFD) {
		g_cloexec[fd - UFD_BASE] = (arg & FD_CLOEXEC) != 0;
		*result = 0;
	} else if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC) {
		int n = place(o, (int)arg, cmd == F_DUPFD_CLOEXEC);
		if (n < 0)
			e = EMFILE;
		else
			*result = n;
	} else {
		e = EINVAL;
	}
	unlock();
	return e;
}

int __banana_ufd_ioctl(int fd, unsigned long req, void *arg, int *result) {
	lock();
	Obj *o = get(fd);
	int e = 0;
	if (!o)
		e = EBADF;
	else if (req == 0x5421)                  // FIONBIO
		o->nonblock = *static_cast<int *>(arg) != 0;
	else if (req == 0x541B)                  // FIONREAD
		*static_cast<int *>(arg) = o->type != U_EPOLL && ready(o, POLLIN, 0) ? 8 : 0;
	else
		e = ENOTTY;
	unlock();
	if (!e)
		*result = 0;
	return e;
}

int __banana_ufd_stat(int fd, struct stat *st) {
	if (!get(fd))
		return EBADF;
	memset(st, 0, sizeof(*st));
	st->st_mode = 0600;                      // (anonymous: no file type, as Linux's anon inodes)
	st->st_nlink = 1;
	st->st_ino = (ino_t)fd;
	st->st_blksize = 4096;
	return 0;
}

// the fork child: the parent's objects are its own copies (memory copied);
// nothing to do. exec: the close-on-exec ones are gone with the memory.

} // extern "C"

namespace mlibc {

int Sysdeps<EventfdCreate>::operator()(unsigned int initval, int flags, int *fd) {
	if (flags & ~(EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK))
		return EINVAL;
	Obj *o;
	if (int e = make(U_EVENT, flags & EFD_NONBLOCK, flags & EFD_CLOEXEC, &o, fd); e)
		return e;
	o->count = initval;
	o->semaphore = flags & EFD_SEMAPHORE;
	return 0;
}

int Sysdeps<TimerfdCreate>::operator()(int clockid, int flags, int *fd) {
	if (clockid != CLOCK_MONOTONIC && clockid != CLOCK_REALTIME && clockid != CLOCK_BOOTTIME)
		return EINVAL;
	if (flags & ~(TFD_CLOEXEC | TFD_NONBLOCK))
		return EINVAL;
	Obj *o;
	if (int e = make(U_TIMER, flags & TFD_NONBLOCK, flags & TFD_CLOEXEC, &o, fd); e)
		return e;
	o->clock = clockid == CLOCK_REALTIME ? CLOCK_REALTIME : CLOCK_MONOTONIC;
	return 0;
}

namespace {
int64_t ns_of(const struct timespec &t) { return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec; }
void ts_of(int64_t ns, struct timespec *t) {
	t->tv_sec = ns / 1000000000ll;
	t->tv_nsec = ns % 1000000000ll;
}
void get_time(Obj *o, struct itimerspec *its) {
	int64_t left = o->next ? o->next - now_ns(o->clock) : 0;
	if (o->next && left < 1)
		left = 1;
	ts_of(left, &its->it_value);
	ts_of(o->period, &its->it_interval);
}
} // namespace

int Sysdeps<TimerfdSettime>::operator()(int fd, int flags, const struct itimerspec *value,
                                        struct itimerspec *oldvalue) {
	if (!value || value->it_value.tv_nsec < 0 || value->it_value.tv_nsec >= 1000000000 ||
	    value->it_interval.tv_nsec < 0 || value->it_interval.tv_nsec >= 1000000000)
		return EINVAL;
	lock();
	Obj *o = get(fd);
	if (!o || o->type != U_TIMER) {
		unlock();
		return o ? EINVAL : EBADF;
	}
	if (oldvalue)
		get_time(o, oldvalue);
	int64_t v = ns_of(value->it_value);
	o->period = ns_of(value->it_interval);
	o->count = 0;
	if (!v)
		o->next = 0;
	else if (flags & TFD_TIMER_ABSTIME)
		o->next = v;
	else
		o->next = now_ns(o->clock) + v;
	unlock();
	changed();
	return 0;
}

int Sysdeps<TimerfdGettime>::operator()(int fd, struct itimerspec *its) {
	lock();
	Obj *o = get(fd);
	if (!o || o->type != U_TIMER) {
		unlock();
		return o ? EINVAL : EBADF;
	}
	get_time(o, its);
	unlock();
	return 0;
}

int Sysdeps<EpollCreate>::operator()(int flags, int *fd) {
	if (flags & ~EPOLL_CLOEXEC)
		return EINVAL;
	Obj *o;
	g_epoll = true;
	return make(U_EPOLL, false, flags & EPOLL_CLOEXEC, &o, fd);
}

int Sysdeps<EpollCtl>::operator()(int epfd, int mode, int fd, struct epoll_event *ev) {
	if (fd == epfd)
		return EINVAL;
	if (!get(fd)) {                      // a system descriptor: must be one
		banana_fdinfo_t fi;
		if (fd < 0 || (BANANA_HAS(__banana, fd_info) && __banana->fd_info(fd, &fi) != 0))
			return EBADF;
	}
	lock();
	Obj *e = get(epfd);
	if (!e || e->type != U_EPOLL) {
		unlock();
		return e ? EINVAL : EBADF;
	}
	drop_closed(e);
	unsigned gen = fd < UFD_BASE ? g_gen[fd] : 0;
	int i = 0;
	while (i < e->nents && e->ents[i].fd != fd)
		i++;
	int r = 0;
	if (mode == EPOLL_CTL_ADD) {
		if (i < e->nents) {
			r = EEXIST;
		} else {
			if (e->nents == e->cap) {
				int cap = e->cap ? e->cap * 2 : 8;
				Ent *n = static_cast<Ent *>(zalloc(cap * sizeof(Ent)));
				if (!n) {
					unlock();
					return ENOMEM;
				}
				if (e->ents) {
					memcpy(n, e->ents, e->nents * sizeof(Ent));
					getAllocator().free(e->ents);
				}
				e->ents = n;
				e->cap = cap;
			}
			e->ents[e->nents++] = Ent{fd, ev->events | EPOLLERR | EPOLLHUP, ev->data.u64, false, 0, 0, {0, 0}, gen};
		}
	} else if (mode == EPOLL_CTL_MOD) {
		if (i == e->nents)
			r = ENOENT;
		else
			e->ents[i] = Ent{fd, ev->events | EPOLLERR | EPOLLHUP, ev->data.u64, false, 0, 0, {0, 0}, gen};
	} else if (mode == EPOLL_CTL_DEL) {
		if (i == e->nents)
			r = ENOENT;
		else
			e->ents[i] = e->ents[--e->nents];
	} else {
		r = EINVAL;
	}
	unlock();
	changed();
	return r;
}

int Sysdeps<EpollPwait>::operator()(int epfd, struct epoll_event *ev, int n, int timeout,
                                    const sigset_t *sigmask, int *raised) {
	if (n <= 0)
		return EINVAL;
	sigset_t old;
	if (sigmask)
		sysdep<Sigprocmask>(SIG_SETMASK, sigmask, &old);
	int64_t start = 0;
	int e = 0;
	unsigned rot = 0;
	for (;;) {
		int kick0 = g_kick;                  // (what changes from here on ends the sleep below)
		lock();
		Obj *s = get(epfd);
		if (!s || s->type != U_EPOLL) {
			unlock();
			e = s ? EINVAL : EBADF;
			break;
		}
		drop_closed(s);
		int m = s->nents;
		struct pollfd *pf = m ? static_cast<struct pollfd *>(zalloc(m * sizeof(struct pollfd))) : nullptr;
		Ent *copy = m ? static_cast<Ent *>(zalloc(m * sizeof(Ent))) : nullptr;
		if (m && (!pf || !copy)) {
			unlock();
			if (pf)
				getAllocator().free(pf);
			e = ENOMEM;
			break;
		}
		// EPOLLET: what was reported is left out of the wait while it stays
		// ready. Room to write ends by a write alone (it runs dry then); the
		// rest may end otherwise: a look, no wait
		int k = 0;
		for (int i = 0; i < m; i++) {
			Ent &x = s->ents[i];
			if (Obj *o = get(x.fd)) {
				if (x.seen && x.seq != stamp(o))
					x.seen = 0;
				x.seen &= (uint32_t)ready(o, (int)x.events, 0);
				x.seq = stamp(o);
				continue;
			}
			if (x.fd < 0 || x.fd >= UFD_BASE)
				continue;
			for (int d = 0, id = id_of(x.fd); d < 2; d++) {
				if (x.seen & ARM_BITS[d])
					g_left[d][id] = 1;
				__sync_synchronize();        // (then the count: a read that runs dry now is seen here, or kicks)
				unsigned arm = g_arm[d][id];
				if (arm != x.arm[d])
					x.seen &= ~ARM_BITS[d];
				x.arm[d] = arm;
			}
			if (x.seen & ~(uint32_t)EPOLLOUT) {
				pf[k].fd = x.fd;
				pf[k].events = (short)(x.events & (EPOLLIN | EPOLLPRI | EPOLLOUT | EPOLLRDHUP));
				copy[k++].fd = i;
			}
		}
		if (k && __banana->poll(pf, k, 0) >= 0)
			for (int j = 0; j < k; j++)
				if (!(pf[j].revents & POLLNVAL))
					s->ents[copy[j].fd].seen &= (uint32_t)pf[j].revents;
		int cap = -1;
		for (int i = 0; i < m; i++) {
			Ent &x = s->ents[i];
			copy[i] = x;
			pf[i].fd = x.off ? -1 : x.fd;
			pf[i].events = (short)(x.events & (EPOLLIN | EPOLLPRI | EPOLLOUT | EPOLLRDHUP));
			pf[i].revents = 0;
			if (x.events & EPOLLET) {
				pf[i].events &= (short)~x.seen;
				if (x.seen & (EPOLLERR | EPOLLHUP))
					pf[i].fd = -1;           // (poll reports those always)
				if (x.seen & ~(uint32_t)EPOLLOUT)
					cap = LOOK_MS;
			}
		}
		unlock();
		int left = ms_left(timeout, start);
		int got = 0, count = 0;
		if (m)
			e = upoll(pf, m, left, &count, &kick0, cap);
		else if (left) {
			sleep_on(kick0, left);
			if (__banana_cancelled())
				e = EINTR;
		}
		if (!e && count) {
			lock();
			if (Obj *s2 = get(epfd); s2 && s2->type == U_EPOLL) {
				for (int k = 0; k < m && got < n; k++) {
					int i = (int)((rot + k) % m);
					int rev = pf[i].revents;
					if (pf[i].fd < 0 || !rev)
						continue;
					int at = i < s2->nents && s2->ents[i].fd == copy[i].fd ? i : 0;
					while (at < s2->nents && s2->ents[at].fd != copy[i].fd)
						at++;
					if (at == s2->nents || s2->ents[at].off || s2->ents[at].gen != copy[i].gen)
						continue;           // (taken out meanwhile)
					if (rev & POLLNVAL) {   // closed: no longer watched
						s2->ents[at] = s2->ents[--s2->nents];
						continue;
					}
					Ent &x = s2->ents[at];
					uint32_t bits = (uint32_t)rev & (x.events | EPOLLERR | EPOLLHUP);
					if (x.events & EPOLLET) {   // (only what is new)
						bits &= ~x.seen;
						x.seen |= (uint32_t)rev;
						if (x.fd >= UFD_BASE)
							x.seq = copy[i].seq;
					}
					if (!bits)
						continue;
					if (x.events & EPOLLONESHOT)
						x.off = true;
					ev[got].events = bits;
					ev[got].data.u64 = x.data;
					got++;
				}
			}
			rot++;
			unlock();
		}
		if (pf)
			getAllocator().free(pf);
		if (copy)
			getAllocator().free(copy);
		if (e || got || !left) {
			*raised = got;
			break;
		}
	}
	if (sigmask)
		sysdep<Sigprocmask>(SIG_SETMASK, &old, nullptr);
	return e;
}

} // namespace mlibc
