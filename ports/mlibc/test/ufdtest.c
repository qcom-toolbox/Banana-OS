/* eventfd, timerfd and epoll on mlibc (ports/mlibc, sysdeps/banana's ufd.cpp):
 * the descriptors made by the library, mixed with the system's own (a pipe)
 * in epoll sets and in poll; ends with "mlibc-ufdtest: N passed, M failed" */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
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

	printf("mlibc-ufdtest: %d passed, %d failed\n", passed, failed);
	return failed != 0;
}
