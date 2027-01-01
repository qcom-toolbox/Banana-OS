/* eventfd, timerfd and epoll on mlibc (ports/mlibc, sysdeps/banana's ufd.cpp):
 * the descriptors made by the library, mixed with the system's own (a pipe)
 * in epoll sets and in poll; ends with "mlibc-ufdtest: N passed, M failed" */
#define _GNU_SOURCE
#if __has_include(<banana/syscall.h>)          /* (it is compiled for Linux too) */
#include <banana/syscall.h>
#endif
#include <signal.h>
#include <errno.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static int passed, failed;
static void check(const char *what, int ok) {
	printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
	if (ok) passed++; else failed++;
}

static long ms_since(const struct timespec *t0) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (t.tv_sec - t0->tv_sec) * 1000 + (t.tv_nsec - t0->tv_nsec) / 1000000;
}

static int g_efd;
static void *poke(void *arg) {
	(void)arg;
	usleep(100 * 1000);
	uint64_t one = 1;
	write(g_efd, &one, 8);
	return NULL;
}

/* opens the FIFO again after 100 ms, writes, and stays until it was read */
static void *next_writer(void *arg) {
	usleep(100 * 1000);
	int w = open(arg, O_WRONLY);
	write(w, "x", 1);
	usleep(300 * 1000);
	close(w);
	return NULL;
}

/* a non-blocking connect to at: what SO_ERROR says once poll() has something */
static int nb_connect(int fd, const struct sockaddr_in *at, int *revents) {
	struct pollfd p = { fd, POLLOUT, 0 };
	int e = -1;
	socklen_t len = sizeof(e);
	if (connect(fd, (const struct sockaddr *)at, sizeof(*at)) < 0 && errno != EINPROGRESS) return errno;
	if (poll(&p, 1, 3000) != 1) return -1;
	*revents = p.revents;
	getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &len);
	return e;
}

static int now(int fd) {
	struct pollfd p = { fd, POLLIN | POLLOUT | POLLRDHUP, 0 };
	poll(&p, 1, 0);
	return p.revents;
}

/* Four threads that make a pipe, watch it, write and close it, while another is
 * always in epoll_wait: each number is used again at once, and what a wait
 * says of the closed pipe must not be taken for the new one's (its event was
 * never seen then: "go vet" hung so, once in some thousands). */
static int r_ep;
static volatile unsigned r_seen[4];
static volatile int r_stop, r_lost;
static void *reuse_waits(void *arg) {
	struct epoll_event e[8];
	while (!r_stop) {
		int n = epoll_wait(r_ep, e, 8, 100);
		for (int i = 0; i < n; i++) r_seen[e[i].data.u64 >> 32] = (unsigned)e[i].data.u64;
	}
	return arg;
}
static void *reuse_makes(void *arg) {
	unsigned me = (unsigned)(uintptr_t)arg;
	struct timespec t0;
	for (unsigned i = 1; i <= 3000 && !r_lost; i++) {
		int p[2];
		if (pipe(p)) { r_lost = 1; break; }
		struct epoll_event e = { .events = EPOLLIN | EPOLLET, .data.u64 = (uint64_t)me << 32 | i };
		epoll_ctl(r_ep, EPOLL_CTL_ADD, p[0], &e);
		write(p[1], "x", 1);
		close(p[1]);
		clock_gettime(CLOCK_MONOTONIC, &t0);
		while (r_seen[me] != i && !r_lost) {
			if (ms_since(&t0) > 5000) r_lost = 1;
			usleep(0);
		}
		epoll_ctl(r_ep, EPOLL_CTL_DEL, p[0], NULL);
		close(p[0]);
	}
	return arg;
}
static void reuse(void) {
	pthread_t w, m[4];
	r_ep = epoll_create1(0);
	pthread_create(&w, NULL, reuse_waits, NULL);
	for (uintptr_t i = 0; i < 4; i++) pthread_create(&m[i], NULL, reuse_makes, (void *)i);
	for (int i = 0; i < 4; i++) pthread_join(m[i], NULL);
	r_stop = 1;
	pthread_join(w, NULL);
	close(r_ep);
	check("epoll: numbers used again at once, no event lost", !r_lost);
}

/* TCP as programs with an event loop use it */
static void tcp(void) {
	enum { MANY = 100 };
	struct sockaddr_in at = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) }, who;
	socklen_t len = sizeof(at);
	static int c[MANY], s[MANY];
	char b[16];
	int l = socket(AF_INET, SOCK_STREAM, 0), rev = 0, ok = 1;
	bind(l, (struct sockaddr *)&at, sizeof(at));
	listen(l, 128);
	getsockname(l, (struct sockaddr *)&at, &len);
	/* nobody accepts yet */
	for (int i = 0; i < MANY; i++) {
		c[i] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
		ok = ok && c[i] >= 0 && nb_connect(c[i], &at, &rev) == 0 && (rev & (POLLOUT | POLLERR | POLLHUP)) == POLLOUT;
	}
	check("connect without waiting: 100 at once", ok);
	ok = 1;
	for (int i = 0; i < MANY; i++) {
		struct sockaddr_in me = { 0 };
		len = sizeof(who);
		s[i] = accept(l, (struct sockaddr *)&who, &len);
		len = sizeof(me);
		getsockname(c[i], (struct sockaddr *)&me, &len);
		ok = ok && s[i] >= 0 && who.sin_port == me.sin_port;
	}
	check("accept: in the order they came", ok);
	ok = 1;
	for (int i = 0; i < MANY; i++) ok = ok && write(s[i], &i, sizeof(i)) == sizeof(i);
	for (int i = 0; i < MANY; i++) {
		struct pollfd p = { c[i], POLLIN, 0 };
		int v = -1;
		ok = ok && poll(&p, 1, 2000) == 1 && read(c[i], &v, sizeof(v)) == sizeof(v) && v == i;
	}
	check("... and each has its own bytes", ok);
	errno = 0;
	check("connect again: EISCONN", connect(c[0], (struct sockaddr *)&at, sizeof(at)) == 0 || errno == EISCONN);
	/* done one way: the other still goes */
	struct pollfd p = { s[0], POLLIN | POLLRDHUP, 0 };
	ok = shutdown(c[0], SHUT_WR) == 0 && poll(&p, 1, 2000) == 1 && (p.revents & POLLRDHUP) && !(p.revents & POLLHUP);
	ok = ok && read(s[0], b, sizeof(b)) == 0 && write(s[0], "late", 4) == 4;
	p = (struct pollfd){ c[0], POLLIN, 0 };
	check("shutdown: the end there, an answer still comes back", ok && poll(&p, 1, 2000) == 1 && read(c[0], b, sizeof(b)) == 4 && write(c[0], "x", 1) < 0 && errno == EPIPE);
	close(s[0]);
	p = (struct pollfd){ c[0], POLLIN, 0 };
	ok = poll(&p, 1, 2000) == 1 && read(c[0], b, sizeof(b)) == 0;
	check("both done: POLLHUP", ok && (now(c[0]) & POLLHUP));
	for (int i = 0; i < MANY; i++) {
		close(c[i]);
		if (i) close(s[i]);
	}
	close(l);
	/* nobody listens there now */
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
	check("a new socket: POLLOUT and POLLHUP", (now(fd) & (POLLOUT | POLLHUP)) == (POLLOUT | POLLHUP));
	check("connect without waiting: refused, said by SO_ERROR", nb_connect(fd, &at, &rev) == ECONNREFUSED);
	close(fd);
	int sp[2];
	socketpair(AF_UNIX, SOCK_STREAM, 0, sp);
	shutdown(sp[0], SHUT_WR);
	ok = (now(sp[1]) & (POLLIN | POLLRDHUP | POLLHUP | POLLOUT)) == (POLLIN | POLLRDHUP | POLLOUT);
	close(sp[0]);
	check("a socket pair: POLLRDHUP, then POLLHUP", ok && (now(sp[1]) & POLLHUP));
	close(sp[1]);
}

/* EPOLLET as servers use it (Go, Rust's tokio): told once, then again for what
 * came after a call that found nothing, or less than it asked for - also when
 * it came before the next epoll_wait. Passes on Linux too. */
static void edges(void) {
	struct epoll_event e = { .events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET }, out[8];
	struct sockaddr_in at = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t len = sizeof(at);
	int ep = epoll_create1(0), l = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0), c[2], s[2], n, ok;
	bind(l, (struct sockaddr *)&at, sizeof(at));
	listen(l, 8);
	getsockname(l, (struct sockaddr *)&at, &len);
	e.data.fd = l;
	epoll_ctl(ep, EPOLL_CTL_ADD, l, &e);
	for (int i = 0; i < 2; i++) {
		c[i] = socket(AF_INET, SOCK_STREAM, 0);
		connect(c[i], (struct sockaddr *)&at, sizeof(at));
		n = epoll_wait(ep, out, 8, 2000);
		ok = n == 1 && out[0].data.fd == l;
		s[i] = accept4(l, NULL, NULL, SOCK_NONBLOCK);
		check(i ? "EPOLLET: a connection right after accept found none" : "EPOLLET: a connection", ok && s[i] >= 0 && accept(l, NULL, NULL) < 0 && errno == EAGAIN);
	}
	e.data.fd = s[0];
	epoll_ctl(ep, EPOLL_CTL_ADD, s[0], &e);
	n = epoll_wait(ep, out, 8, 2000);
	check("EPOLLET: a socket may be written, told once", n == 1 && out[0].data.fd == s[0] && out[0].events == EPOLLOUT && epoll_wait(ep, out, 8, 50) == 0);
	char b[16];
	ok = 1;
	for (int i = 0; i < 20; i++) {
		write(c[0], "hello", 5);
		n = epoll_wait(ep, out, 8, 2000);
		ok = ok && n == 1 && (out[0].events & EPOLLIN) && read(s[0], b, sizeof(b)) == 5;
	}
	check("EPOLLET: 20 times five bytes, a short read each", ok);
	ok = 1;
	for (int i = 0; i < 20; i++) {
		write(c[0], "hello", 5);
		n = epoll_wait(ep, out, 8, 2000);
		ok = ok && n == 1 && (out[0].events & EPOLLIN) && recv(s[0], b, 5, 0) == 5 && recv(s[0], b, 5, 0) < 0 && errno == EAGAIN;
	}
	check("EPOLLET: 20 times, until there is no more", ok);
	/* the set has a dup() of what is read, as Ladybird's has of curl's socket:
	 * its downloads stood still when more came between the look and the wait */
	int ep2 = epoll_create1(0), d = dup(s[0]);
	struct pollfd look = { .fd = d, .events = POLLIN };
	struct pollfd came = { .fd = s[0], .events = POLLIN };     /* (it is there before the wait begins) */
	e.data.fd = d;
	epoll_ctl(ep2, EPOLL_CTL_ADD, d, &e);
	epoll_wait(ep2, out, 8, 200);
	ok = 1;
	for (int i = 0; i < 20; i++) {
		write(c[0], "hello", 5);
		poll(&came, 1, 2000);
		n = epoll_wait(ep2, out, 8, 500);
		ok = ok && n == 1 && (out[0].events & EPOLLIN) && recv(s[0], b, 5, 0) == 5 && recv(s[0], b, 5, 0) < 0 && errno == EAGAIN;
	}
	check("EPOLLET: a dup() of the socket that is read", ok);
	ok = 1;
	for (int i = 0; i < 20; i++) {
		write(c[0], "hello", 5);
		poll(&came, 1, 2000);
		n = epoll_wait(ep2, out, 8, 500);
		ok = ok && n == 1 && (out[0].events & EPOLLIN) && recv(s[0], b, 5, 0) == 5 && poll(&look, 1, 0) == 0;
	}
	check("EPOLLET: poll() says there is no more", ok);
	close(d);
	close(ep2);
	epoll_wait(ep, out, 8, 50);
	shutdown(c[0], SHUT_WR);
	n = epoll_wait(ep, out, 8, 2000);
	check("EPOLLET: the other side is done, told once", n == 1 && (out[0].events & EPOLLRDHUP) && read(s[0], b, sizeof(b)) == 0 && epoll_wait(ep, out, 8, 50) == 0);
	/* a full socket, then room again */
	static char big[65536];
	long full = 0, r;
	do                                       /* (full for good: what was sent is still on its way at first) */
		while ((r = write(s[0], big, sizeof(big))) > 0) full += r;
	while ((ok = errno == EAGAIN) && epoll_wait(ep, out, 8, 50) > 0);
	while (full > 0 && (r = read(c[0], big, sizeof(big))) > 0) full -= r;
	n = epoll_wait(ep, out, 8, 2000);
	check("EPOLLET: a full socket has room again", ok && n >= 1 && (out[0].events & EPOLLOUT));
	/* closed without EPOLL_CTL_DEL: its number is free for another */
	int old = s[0];
	close(s[0]);
	int p[2], q[2];
	pipe(p);
	pipe(q);
	int again = p[0] == old || p[1] == old || q[0] == old || q[1] == old;
	write(p[1], "x", 1);
	write(q[1], "x", 1);
	check("epoll: a closed descriptor is out of the set", again && epoll_wait(ep, out, 8, 50) == 0);
	e.events = EPOLLIN;
	e.data.fd = 1000;
	ok = 1;
	int fds[] = { p[0], q[0] };
	for (int i = 0; i < 2; i++) ok = ok && !epoll_ctl(ep, EPOLL_CTL_ADD, fds[i], &e);
	n = epoll_wait(ep, out, 8, 2000);
	check("epoll: and its number can be put in again", ok && n == 2 && out[0].data.fd == 1000 && out[1].data.fd == 1000);
	int more[] = { ep, l, c[0], c[1], s[1], p[0], p[1], q[0], q[1] };
	for (unsigned i = 0; i < sizeof(more) / sizeof(*more); i++) close(more[i]);
}

int main(void) {
	uint64_t v = 0;

	/* eventfd: counts, semaphore, non-blocking */
	int efd = eventfd(3, 0);
	check("eventfd", efd >= 0);
	v = 4;
	check("eventfd: write adds", write(efd, &v, 8) == 8);
	check("eventfd: read takes the count (7)", read(efd, &v, 8) == 8 && v == 7);
	int sfd = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
	check("EFD_SEMAPHORE: 1 at a time", read(sfd, &v, 8) == 8 && v == 1 && read(sfd, &v, 8) == 8 && v == 1);
	errno = 0;
	check("EFD_NONBLOCK: empty is EAGAIN", read(sfd, &v, 8) < 0 && errno == EAGAIN);
	struct stat st;
	check("fstat of an eventfd", fstat(efd, &st) == 0);
	int fl = fcntl(sfd, F_GETFL);
	check("fcntl F_GETFL: O_NONBLOCK", fl >= 0 && (fl & O_NONBLOCK));
	int d = dup(efd);
	v = 5;
	write(d, &v, 8);
	check("dup: the same counter", d >= 0 && read(efd, &v, 8) == 8 && v == 5);
	close(d);

	/* poll mixes ours and the system's */
	int p[2];
	pipe(p);
	struct pollfd pf[2] = {{efd, POLLIN, 0}, {p[0], POLLIN, 0}};
	check("poll: nothing ready (timeout)", poll(pf, 2, 30) == 0);
	write(p[1], "x", 1);
	check("poll: the pipe ready", poll(pf, 2, 1000) == 1 && (pf[1].revents & POLLIN) && !pf[0].revents);
	char c;
	read(p[0], &c, 1);

	/* epoll: an eventfd, a pipe, a timer */
	int ep = epoll_create1(EPOLL_CLOEXEC);
	check("epoll_create1", ep >= 0);
	struct epoll_event e = {0};
	e.events = EPOLLIN;
	e.data.u64 = 111;
	check("epoll_ctl ADD eventfd", epoll_ctl(ep, EPOLL_CTL_ADD, efd, &e) == 0);
	e.data.u64 = 222;
	check("epoll_ctl ADD pipe", epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &e) == 0);
	errno = 0;
	check("epoll_ctl ADD twice: EEXIST", epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &e) < 0 && errno == EEXIST);
	struct epoll_event out[4];
	check("epoll_wait: nothing (timeout 30 ms)", epoll_wait(ep, out, 4, 30) == 0);
	write(p[1], "y", 1);
	int n = epoll_wait(ep, out, 4, 1000);
	check("epoll_wait: the pipe", n == 1 && out[0].data.u64 == 222 && (out[0].events & EPOLLIN));
	read(p[0], &c, 1);

	/* another thread wakes a blocked epoll_wait through the eventfd */
	g_efd = efd;
	pthread_t t;
	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	pthread_create(&t, NULL, poke, NULL);
	n = epoll_wait(ep, out, 4, 5000);
	long took = ms_since(&t0);
	pthread_join(t, NULL);
	check("epoll_wait woken by another thread's eventfd write", n == 1 && out[0].data.u64 == 111 && took >= 80 && took < 2000);
	read(efd, &v, 8);

	/* EPOLLONESHOT: once, then quiet until EPOLL_CTL_MOD */
	e.events = EPOLLIN | EPOLLONESHOT;
	e.data.u64 = 333;
	epoll_ctl(ep, EPOLL_CTL_MOD, efd, &e);
	v = 1;
	write(efd, &v, 8);
	n = epoll_wait(ep, out, 4, 1000);
	int n2 = epoll_wait(ep, out, 4, 30);
	check("EPOLLONESHOT: reported once", n == 1 && n2 == 0);
	epoll_ctl(ep, EPOLL_CTL_MOD, efd, &e);
	check("EPOLL_CTL_MOD re-arms it", epoll_wait(ep, out, 4, 1000) == 1 && out[0].data.u64 == 333);
	read(efd, &v, 8);
	check("EPOLL_CTL_DEL", epoll_ctl(ep, EPOLL_CTL_DEL, efd, &e) == 0);

	/* timerfd: one shot, then periodic in an epoll set */
	int tf = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	check("timerfd_create", tf >= 0);
	struct itimerspec its = {{0, 0}, {0, 50 * 1000000}};
	clock_gettime(CLOCK_MONOTONIC, &t0);
	check("timerfd_settime 50 ms", timerfd_settime(tf, 0, &its, NULL) == 0);
	errno = 0;
	check("not yet: EAGAIN", read(tf, &v, 8) < 0 && errno == EAGAIN);
	struct pollfd tp = {tf, POLLIN, 0};
	n = poll(&tp, 1, 2000);
	took = ms_since(&t0);
	check("poll: the timer fires after ~50 ms", n == 1 && took >= 40 && took < 1000);
	check("read: 1 expiration", read(tf, &v, 8) == 8 && v == 1);
	struct itimerspec per = {{0, 20 * 1000000}, {0, 20 * 1000000}};
	timerfd_settime(tf, 0, &per, NULL);
	e.events = EPOLLIN;
	e.data.u64 = 444;
	epoll_ctl(ep, EPOLL_CTL_ADD, tf, &e);
	int ticks = 0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	while (ms_since(&t0) < 300) {
		if (epoll_wait(ep, out, 4, 500) == 1 && out[0].data.u64 == 444 && read(tf, &v, 8) == 8)
			ticks += (int)v;
	}
	check("periodic 20 ms timer in epoll: ~15 expirations in 300 ms", ticks >= 8 && ticks <= 20);
	struct itimerspec cur;
	check("timerfd_gettime: running", timerfd_gettime(tf, &cur) == 0 && cur.it_interval.tv_nsec == 20 * 1000000);
	struct itimerspec off = {{0, 0}, {0, 0}};
	timerfd_settime(tf, 0, &off, NULL);
	read(tf, &v, 8);
	check("disarmed: nothing in 60 ms", epoll_wait(ep, out, 4, 60) == 0);

	/* a set with nothing of the system's in it: the timeout ends the wait */
	int ep2 = epoll_create1(EPOLL_CLOEXEC), efd2 = eventfd(0, EFD_NONBLOCK);
	e.events = EPOLLIN;
	e.data.u64 = 555;
	epoll_ctl(ep2, EPOLL_CTL_ADD, efd2, &e);
	alarm(20);                              /* (a wait without an end: killed, no "passed" line) */
	clock_gettime(CLOCK_MONOTONIC, &t0);
	n = epoll_wait(ep2, out, 4, 200);
	took = ms_since(&t0);
	check("epoll_wait, only an eventfd: 200 ms, then nothing", n == 0 && took >= 190 && took < 2000);
	epoll_ctl(ep2, EPOLL_CTL_DEL, efd2, &e);

	/* EPOLLET: a hang-up that was reported and is over (a FIFO's next writer) */
	const char *ff = "/tmp/ufdtest.fifo";
	unlink(ff);
	if (mkfifo(ff, 0600) == 0) {
		int r = open(ff, O_RDONLY | O_NONBLOCK), w = open(ff, O_WRONLY);
		e.events = EPOLLIN | EPOLLET;
		e.data.u64 = 666;
		epoll_ctl(ep2, EPOLL_CTL_ADD, r, &e);
		close(w);
		n = epoll_wait(ep2, out, 4, 1000);
		check("EPOLLET: a FIFO's writer gone", n == 1 && (out[0].events & EPOLLHUP));
		pthread_t t2;
		pthread_create(&t2, NULL, next_writer, (void *)ff);
		n = epoll_wait(ep2, out, 4, 5000);
		check("EPOLLET: its next writer's bytes", n == 1 && out[0].data.u64 == 666 && (out[0].events & EPOLLIN));
		pthread_join(t2, NULL);
		close(r);
		unlink(ff);
	} else {
		printf("  skip  EPOLLET on a FIFO: none here\n");
	}
	alarm(0);
	close(ep2);
	close(efd2);

	check("close: eventfd, timerfd, epoll", close(efd) == 0 && close(sfd) == 0 && close(tf) == 0 && close(ep) == 0);
	errno = 0;
	check("closed: EBADF", read(efd, &v, 8) < 0 && errno == EBADF);

	alarm(180);
	signal(SIGPIPE, SIG_IGN);
#ifdef SYS_banana_poll_word
	if (__banana_syscall6(SYS_banana_poll_word, 0, 0, 0, 0, 0, 0) == -ENOSYS) {
		puts("(a system from before poll_word: its sockets are not Linux's in all, left out)");
	} else
#endif
	{
		edges();
		tcp();
		reuse();
	}
	alarm(0);

	printf("mlibc-ufdtest: %d passed, %d failed\n", passed, failed);
	return failed != 0;
}
