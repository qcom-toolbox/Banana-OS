#define _GNU_SOURCE 1
#include <banana_api.h>     /* (first: its field names are macros in <signal.h>) */
/* mlibc on Banana OS (ports/mlibc/build.sh): one check per part of
 * sysdeps/banana - threads, folders, files, pipes, processes, signals,
 * sockets. Ends with "mlibc-systest: N passed, 0 failed". */
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <wchar.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <netdb.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <grp.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

static int passed, failed;
#define CHECK(name, cond) do { if (cond) { passed++; printf("ok   %s\n", name); } \
	else { failed++; printf("FAIL %s (errno %d: %s)\n", name, errno, strerror(errno)); } fflush(stdout); } while (0)

static __thread int tls_value;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static long counter;

static void *worker(void *arg) {
	tls_value = (int)(long)arg;
	for (int i = 0; i < 20000; i++) {
		pthread_mutex_lock(&lock);
		counter++;
		pthread_mutex_unlock(&lock);
	}
	return (void *)(long)(tls_value * 2);
}

static volatile sig_atomic_t got_sig;
static void on_usr1(int sig) { got_sig = sig; }

static void *tcp_server(void *arg) {
	int ls = *(int *)arg;
	int c = accept(ls, NULL, NULL);
	if (c < 0) return (void *)1;
	char buf[16] = "";
	ssize_t n = recv(c, buf, sizeof(buf) - 1, 0);
	if (n > 0) send(c, "pong", 4, 0);
	close(c);
	return (void *)(long)(n == 4 && !strcmp(buf, "ping") ? 0 : 2);
}

extern const banana_api_t *__banana;

static long resident_kb(void) {
	char line[128];
	long kb = -1;
	FILE *f = fopen("/proc/self/status", "r");
	while (f && fgets(line, sizeof line, f)) if (sscanf(line, "VmRSS: %ld", &kb) == 1) break;
	if (f) fclose(f);
	return kb;
}

static void memory(void) {
	/* one block of each size: a page or two each, not the 256 KiB each size's blocks come from */
	void *one[13];
	long before = resident_kb();
	for (int i = 0; i < 13; i++) one[i] = malloc((size_t)8 << i);
	long after = resident_kb();
	printf("  %ld KiB resident, %ld after a block of each size\n", before, after);
	CHECK("malloc: only what was asked for is touched", before > 0 && after - before < 512);
	for (int i = 0; i < 13; i++) free(one[i]);

	/* many: every block its own, from fresh pages and freed ones alike */
	enum { N = 20000 };
	static unsigned *b[N];
	int good = 1;
	for (int round = 0; round < 3; round++) {
		for (unsigned i = 0; i < N; i++) if (!b[i]) {
			size_t n = 8 + i * 37 % 300;
			if (!(b[i] = malloc(n))) { good = 0; break; }
			memset(b[i], (int)(i & 255), n);
			b[i][0] = i;
		}
		for (unsigned i = 0; i < N; i++) if (b[i]) {
			size_t n = 8 + i * 37 % 300;
			good &= b[i][0] == i && ((unsigned char *)b[i])[n - 1] == (unsigned char)(i & 255);
			if (i % 3 == (unsigned)round) { free(b[i]); b[i] = NULL; }
		}
	}
	for (unsigned i = 0; i < N; i++) free(b[i]);
	CHECK("malloc: 20000 blocks, a third freed and taken again, three times", good);

	/* many small blocks freed: their memory goes back to the system */
	enum { M = 200000 };
	static void *s200[M];
	before = resident_kb();
	for (int i = 0; i < M; i++) if ((s200[i] = malloc(200))) memset(s200[i], 1, 200);
	long full = resident_kb();
	for (int i = 0; i < M; i++) free(s200[i]);
	after = resident_kb();
	printf("  %ld KiB resident, %ld with 40 MB in small blocks, %ld without\n", before, full, after);
	CHECK("free: the memory of 200000 small blocks goes back", full - before > 40000 && after - before < 8192);
	char *shrunk = malloc(20 << 20);
	if (shrunk) memset(shrunk, 7, 20 << 20);
	shrunk = realloc(shrunk, 1000);
	CHECK("realloc: a block made much smaller gives the rest back", shrunk && shrunk[999] == 7 && resident_kb() - before < 8192);
	free(shrunk);

	good = 1;
	for (size_t align = 16; align <= (4u << 20); align <<= 1)
		for (size_t n = 1; n <= 300000; n = n * 7 + 1) {
			void *p = NULL;
			if (posix_memalign(&p, align, n) || (uintptr_t)p % align) { good = 0; printf("  %zu bytes at %zu: %p\n", n, align, p); break; }
			memset(p, 0x5A, n);
			if (n > 1000 && !(p = realloc(p, n * 2))) { good = 0; break; }
			if (n > 1000) good &= ((unsigned char *)p)[n - 1] == 0x5A;
			free(p);
		}
	CHECK("posix_memalign: up to 4 MiB, grown, freed", good);

	/* what the system allocated (a picture, a page: banana_api.h's "free() it") */
	char *s = __banana->malloc(100);
	if (s) strcpy(s, "the system's");
	s = realloc(s, 200000);
	CHECK("realloc and free of a block of the system's", s && !strcmp(s, "the system's"));
	free(s);
}

/* FIONBIO, FIOCLEX: any descriptor's, not a socket's only (Neovim's terminal: a pty's master) */
static void test_fionbio(void) {
	int fd[2], one = 1, zero = 0, pt = open("/dev/ptmx", O_RDWR | O_NOCTTY);
	CHECK("pipe, ptmx", pipe(fd) == 0 && pt >= 0);
	int both[2] = { fd[0], pt };
	for (int i = 0; i < 2; i++) {
		int on = ioctl(both[i], FIONBIO, &one) == 0 && (fcntl(both[i], F_GETFL) & O_NONBLOCK);
		int off = ioctl(both[i], FIONBIO, &zero) == 0 && !(fcntl(both[i], F_GETFL) & O_NONBLOCK);
		CHECK(i ? "FIONBIO: a pty" : "FIONBIO: a pipe", on && off);
	}
	CHECK("FIOCLEX", ioctl(pt, FIOCLEX) == 0 && fcntl(pt, F_GETFD) == FD_CLOEXEC && ioctl(pt, FIONCLEX) == 0 && fcntl(pt, F_GETFD) == 0);
	close(fd[0]);
	close(fd[1]);
	close(pt);
}

/* threads made with the system's own call (apps do): errno, malloc, printf's
 * buffers and __thread variables are theirs all the same */
static _Atomic int raw_ready;
static int raw_worker(void *p) {
	int n = (int)(long)p;
	char *b = malloc(100);
	tls_value = n;
	int bad = !b || open("/none/here", O_RDONLY) >= 0 || errno != ENOENT;
	raw_ready++;
	for (int i = 0; raw_ready < 4 && i < 5000; i++) usleep(1000);
	errno = n;
	usleep(1000);
	if (!b || snprintf(b, 100, "%d %.2f", n, n / 4.0) < 6 || strtod(b + 2, NULL) != n / 4.0) bad = 1;
	free(b);
	return bad || tls_value != n || errno != n ? -1 : n * 10;
}

/* AF_UNIX sockets with a name: a file, or an abstract one */
static void test_unix(void) {
	struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "/tmp/systest.sock" }, b;
	socklen_t n = sizeof(b);
	struct stat st;
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0), c, r;
	if (s < 0 && errno == EAFNOSUPPORT) {
		printf("named sockets: not on this system\n");
		return;
	}
	unlink(a.sun_path);
	c = socket(AF_UNIX, SOCK_STREAM, 0);
	CHECK("unix: nothing there", connect(c, (void *)&a, sizeof(a)) == -1 && errno == ENOENT);
	mode_t old = umask(077);
	CHECK("unix: bind, listen", bind(s, (void *)&a, sizeof(a)) == 0 && listen(s, 2) == 0);
	umask(old);
	CHECK("unix: its file", lstat(a.sun_path, &st) == 0 && S_ISSOCK(st.st_mode) && (st.st_mode & 0777) == 0700);
	CHECK("unix: the name is taken", bind(c, (void *)&a, sizeof(a)) == -1 && errno == EADDRINUSE);
	CHECK("unix: its file is not opened", open(a.sun_path, O_RDWR) == -1 && errno == ENXIO);
	struct pollfd p = { s, POLLIN, 0 };
	CHECK("unix: poll, nobody yet", poll(&p, 1, 0) == 0);
	pid_t kid = fork();
	if (!kid) {
		char t[16] = "";
		usleep(100000);                  /* (accept waits by then) */
		int k = connect(c, (void *)&a, sizeof(a)) == 0 && write(c, "hello", 5) == 5 && read(c, t, sizeof(t)) == 2;
		int fd = -1;
		struct iovec v = { t, 1 };
		union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr h; } u;
		struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof(u.b) };
		k = k && recvmsg(c, &m, 0) == 1 && CMSG_FIRSTHDR(&m);
		if (k) memcpy(&fd, CMSG_DATA(CMSG_FIRSTHDR(&m)), sizeof(int));
		k = k && write(fd, "by the pipe", 11) == 11;
		_exit(k ? 0 : 1);
	}
	r = accept4(s, (void *)&b, &n, SOCK_CLOEXEC);
	char t[16] = "";
	CHECK("unix: accept, read", r >= 0 && read(r, t, sizeof(t)) == 5 && !memcmp(t, "hello", 5));
	struct ucred who = { 0 };
	socklen_t wl = sizeof(who);
	CHECK("unix: SO_PEERCRED", getsockopt(r, SOL_SOCKET, SO_PEERCRED, &who, &wl) == 0 && who.pid == kid && who.uid == getuid());
	n = sizeof(b);
	CHECK("unix: getsockname", getsockname(r, (void *)&b, &n) == 0 && !strcmp(b.sun_path, a.sun_path));
	int fd[2], one = 1;
	CHECK("unix: a descriptor sent", pipe(fd) == 0 && write(r, "ok", 2) == 2);
	struct iovec v = { &one, 1 };
	union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr h; } u = { { 0 } };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof(u.b) };
	struct cmsghdr *h = CMSG_FIRSTHDR(&m);
	h->cmsg_len = CMSG_LEN(sizeof(int)), h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS;
	memcpy(CMSG_DATA(h), &fd[1], sizeof(int));
	usleep(20000);                           /* (its read of "ok" is its own) */
	CHECK("unix: ... and used there", sendmsg(r, &m, 0) == 1 && read(fd[0], t, sizeof(t)) == 11);
	int ws = -1;
	CHECK("unix: the other process", waitpid(kid, &ws, 0) == kid && ws == 0);
	close(c);                                /* (the end the child connected is this one too) */
	CHECK("unix: the end", read(r, t, sizeof(t)) == 0);
	close(r);
	close(s);
	c = socket(AF_UNIX, SOCK_STREAM, 0);
	CHECK("unix: nobody listens now", connect(c, (void *)&a, sizeof(a)) == -1 && errno == ECONNREFUSED && unlink(a.sun_path) == 0);
	/* an abstract name, no file; as many wait as listen said, and one more */
	struct sockaddr_un x = { .sun_family = AF_UNIX, .sun_path = "\0systest" };
	socklen_t xl = offsetof(struct sockaddr_un, sun_path) + 8;
	s = socket(AF_UNIX, SOCK_STREAM, 0);
	int c2 = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
	CHECK("unix: an abstract name", bind(s, (void *)&x, xl) == 0 && listen(s, 0) == 0 && connect(c, (void *)&x, xl) == 0);
	CHECK("unix: the queue is full", connect(c2, (void *)&x, xl) == -1 && errno == EAGAIN);
	CHECK("unix: poll, one waits", poll(&(struct pollfd){ s, POLLIN, 0 }, 1, 0) == 1 && (r = accept(s, NULL, NULL)) >= 0 && connect(c2, (void *)&x, xl) == 0);
	close(c2), close(c), close(r), close(s), close(fd[0]), close(fd[1]);
}

/* AF_UNIX sockets of messages: SOCK_DGRAM, SOCK_SEQPACKET */
// SO_RCVTIMEO, SO_SNDTIMEO on Unix sockets: a call that waits gives up
static long long ns_of(clockid_t c) { struct timespec t; clock_gettime(c, &t); return t.tv_sec * 1000000000ll + t.tv_nsec; }
static void test_unix_timeouts(void) {
	struct timeval tv = { 0, 60000 }, got = { 9, 9 };
	socklen_t n = sizeof(got);
	int s[2], d[2];
	char c, big[4096] = { 0 };
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, s)) { CHECK("timeouts: a pair", 0); return; }
	if (setsockopt(s[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
		printf("(SO_RCVTIMEO on Unix sockets: not on this system)\n");
		close(s[0]); close(s[1]);
		return;
	}
	CHECK("timeouts: kept", getsockopt(s[0], SOL_SOCKET, SO_RCVTIMEO, &got, &n) == 0 && got.tv_sec == 0 && got.tv_usec == 60000 && n == sizeof(got));
	long long t = ns_of(CLOCK_MONOTONIC);
	int r = read(s[0], &c, 1), e = errno;
	t = (ns_of(CLOCK_MONOTONIC) - t) / 1000000;
	errno = e;
	CHECK("timeouts: a read gives up", r < 0 && e == EAGAIN && t >= 59 && t < 2000);
	CHECK("timeouts: a read that has something", write(s[1], "x", 1) == 1 && read(s[0], &c, 1) == 1 && c == 'x');
	CHECK("timeouts: a send gives up", setsockopt(s[0], SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0);
	for (r = 0; r < 4096 && (e = send(s[0], big, sizeof(big), 0)) == sizeof(big); r++) { }
	CHECK("timeouts: the full one", r > 0 && r < 4096 && (e >= 0 || errno == EAGAIN));
	close(s[0]); close(s[1]);
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, d) == 0) {
		struct msghdr m = { .msg_iov = &(struct iovec){ big, sizeof(big) }, .msg_iovlen = 1 };
		CHECK("timeouts: messages", setsockopt(d[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0 &&
				recv(d[0], big, sizeof(big), 0) < 0 && errno == EAGAIN && recvmsg(d[0], &m, 0) < 0 && errno == EAGAIN);
		close(d[0]); close(d[1]);
	}
	int l = socket(AF_UNIX, SOCK_STREAM, 0);
	struct sockaddr_un un = { .sun_family = AF_UNIX, .sun_path = "\0mlibc-timeouts" };
	CHECK("timeouts: accept", bind(l, (struct sockaddr *)&un, offsetof(struct sockaddr_un, sun_path) + 15) == 0 && listen(l, 1) == 0 &&
			setsockopt(l, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0 && accept(l, NULL, NULL) < 0 && errno == EAGAIN);
	close(l);
}

static void test_unix_messages(void) {
	int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0), c = socket(AF_UNIX, SOCK_DGRAM, 0), sv[2], fd[2];
	if (s < 0) { puts("     (no AF_UNIX messages on this system: not tried)"); return; }
	struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "/tmp/systest.dg" }, b = { .sun_family = AF_UNIX, .sun_path = "/tmp/systest.dc" }, f;
	socklen_t n = sizeof(f);
	char t[64] = "";
	unlink(a.sun_path), unlink(b.sun_path);
	CHECK("messages: bind", !bind(s, (void *)&a, sizeof(a)) && !bind(c, (void *)&b, sizeof(b)));
	CHECK("messages: sendto, one empty", sendto(c, "first", 5, 0, (void *)&a, sizeof(a)) == 5 && sendto(c, "", 0, 0, (void *)&a, sizeof(a)) == 0
	      && sendto(c, "the third", 9, 0, (void *)&a, sizeof(a)) == 9);
	CHECK("messages: looked at", recv(s, t, sizeof(t), MSG_PEEK) == 5 && recv(s, t, 2, MSG_PEEK | MSG_TRUNC) == 5);
	CHECK("messages: recvfrom, who sent it", recvfrom(s, t, sizeof(t), 0, (void *)&f, &n) == 5 && !memcmp(t, "first", 5) && !strcmp(f.sun_path, b.sun_path));
	CHECK("messages: the empty one", recv(s, t, sizeof(t), 0) == 0);
	struct iovec v[2] = { { t, 3 }, { t + 10, 2 } };
	struct msghdr m = { .msg_iov = v, .msg_iovlen = 2 };
	CHECK("messages: cut to the room there is", recvmsg(s, &m, 0) == 5 && (m.msg_flags & MSG_TRUNC) && !memcmp(t, "the", 3) && !memcmp(t + 10, " t", 2));
	CHECK("messages: none left", recv(s, t, sizeof(t), MSG_DONTWAIT) == -1 && errno == EAGAIN && poll(&(struct pollfd){ s, POLLIN, 0 }, 1, 0) == 0);
	/* a descriptor along, to an address, and an answer to who asked */
	int one = 1;
	union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr h; } u = { { 0 } };
	v[0] = (struct iovec){ "fd", 2 };
	m = (struct msghdr){ .msg_name = &a, .msg_namelen = sizeof(a), .msg_iov = v, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof(u.b) };
	struct cmsghdr *h = CMSG_FIRSTHDR(&m);
	h->cmsg_len = CMSG_LEN(sizeof(int)), h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS;
	CHECK("messages: a descriptor sent", !pipe(fd) && (memcpy(CMSG_DATA(h), &fd[1], sizeof(int)), sendmsg(c, &m, 0) == 2));
	memset(&f, 0, sizeof(f)), memset(&u, 0, sizeof(u));
	v[0] = (struct iovec){ t, sizeof(t) };
	m = (struct msghdr){ .msg_name = &f, .msg_namelen = sizeof(f), .msg_iov = v, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof(u.b) };
	int got = recvmsg(s, &m, 0) == 2 && CMSG_FIRSTHDR(&m) && !strcmp(f.sun_path, b.sun_path) ? (memcpy(&one, CMSG_DATA(CMSG_FIRSTHDR(&m)), sizeof(int)), one) : -1;
	CHECK("messages: ... taken and used", got > 2 && write(got, "x", 1) == 1 && read(fd[0], t, 1) == 1);
	close(got), close(fd[0]), close(fd[1]);
	CHECK("messages: connected, answered", !connect(c, (void *)&a, sizeof(a)) && send(c, "q", 1, 0) == 1 && recvfrom(s, t, 9, 0, (void *)&f, (n = sizeof(f), &n)) == 1
	      && sendto(s, "answer", 6, 0, (void *)&f, n) == 6 && read(c, t, sizeof(t)) == 6);
	int who = -1;
	n = sizeof(who);
	CHECK("messages: SO_TYPE", !getsockopt(s, SOL_SOCKET, SO_TYPE, &who, &n) && who == SOCK_DGRAM);
	/* full: a sender waits for the reader */
	fcntl(c, F_SETFL, O_NONBLOCK);
	int k = 0;
	while (k < 100000 && send(c, "fill", 4, 0) == 4) k++;
	CHECK("messages: no more room", k > 0 && k < 100000 && errno == EAGAIN && poll(&(struct pollfd){ c, POLLOUT, 0 }, 1, 0) == 0);
	pid_t kid = fork();
	if (!kid) {
		for (usleep(50000); k; k--) if (read(s, t, sizeof(t)) != 4) _exit(1);
		_exit(read(s, t, sizeof(t)) == 5 ? 0 : 2);
	}
	fcntl(c, F_SETFL, 0);
	int st = -1;
	CHECK("messages: ... until some are read", send(c, "after", 5, 0) == 5 && waitpid(kid, &st, 0) == kid && st == 0);
	close(s);
	CHECK("messages: nobody there now", send(c, "x", 1, 0) == -1 && errno == ECONNREFUSED);
	close(c), unlink(a.sun_path), unlink(b.sun_path);
	/* pairs */
	CHECK("messages: a pair", !socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) && write(sv[0], "a", 1) == 1 && write(sv[0], "bc", 2) == 2 && read(sv[1], t, 9) == 1 && read(sv[1], t, 9) == 2);
	close(sv[0]), close(sv[1]);
	CHECK("SEQPACKET: a pair", !socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) && write(sv[0], "abc", 3) == 3 && write(sv[0], "de", 2) == 2 && read(sv[1], t, 2) == 2 && read(sv[1], t, 9) == 2 && t[0] == 'd');
	close(sv[0]);
	signal(SIGPIPE, SIG_IGN);
	CHECK("SEQPACKET: the end", read(sv[1], t, 9) == 0 && write(sv[1], "x", 1) == -1 && errno == EPIPE);
	signal(SIGPIPE, SIG_DFL);
	close(sv[1]);
	s = socket(AF_UNIX, SOCK_SEQPACKET, 0), c = socket(AF_UNIX, SOCK_SEQPACKET, 0);
	CHECK("SEQPACKET: listen, connect", !bind(s, (void *)&a, sizeof(a)) && !listen(s, 4) && !connect(c, (void *)&a, sizeof(a)) && send(c, "one", 3, 0) == 3 && send(c, "two", 3, 0) == 3);
	int r = accept(s, NULL, NULL);
	CHECK("SEQPACKET: accept, one by one", r >= 0 && read(r, t, sizeof(t)) == 3 && read(r, t, sizeof(t)) == 3 && !memcmp(t, "two", 3));
	int o = socket(AF_UNIX, SOCK_STREAM, 0);
	CHECK("SEQPACKET: not for a stream", connect(o, (void *)&a, sizeof(a)) == -1 && errno == EPROTOTYPE);
	close(o), close(r), close(c), close(s), unlink(a.sun_path);
	/* a stream's MSG_PEEK and MSG_WAITALL */
	CHECK("stream: MSG_PEEK", !socketpair(AF_UNIX, SOCK_STREAM, 0, sv) && write(sv[0], "peek", 4) == 4 && recv(sv[1], t, 2, MSG_PEEK) == 2 && read(sv[1], t, 9) == 4);
	kid = fork();
	if (!kid) { write(sv[0], "ab", 2); usleep(50000); write(sv[0], "cd", 2); _exit(0); }
	CHECK("stream: MSG_WAITALL", recv(sv[1], t, 4, MSG_WAITALL) == 4 && !memcmp(t, "abcd", 4) && waitpid(kid, &st, 0) == kid);
	close(sv[0]), close(sv[1]);
	/* a cut UDP message says so */
	struct sockaddr_in in = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	s = socket(AF_INET, SOCK_DGRAM, 0), c = socket(AF_INET, SOCK_DGRAM, 0), n = sizeof(in);
	v[0] = (struct iovec){ t, 3 };
	m = (struct msghdr){ .msg_iov = v, .msg_iovlen = 1 };
	CHECK("udp: MSG_TRUNC", !bind(s, (void *)&in, sizeof(in)) && !getsockname(s, (void *)&in, &n) && sendto(c, "too long", 8, 0, (void *)&in, n) == 8
	      && recv(s, t, 1, MSG_PEEK | MSG_TRUNC) == 8 && recvmsg(s, &m, 0) == 3 && (m.msg_flags & MSG_TRUNC));
	close(s), close(c);
}

/* one clock for all: what `date` says lies between two readings here. (A
 * system without it, version 1 of proc_alarm: whole seconds, each program
 * guesses the rest) */
static long long real_ns(void) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return t.tv_sec * 1000000000ll + t.tv_nsec; }
/* what one thread has read, no other reads less of afterwards */
static long long clk_seen[2];
static int clk_back;
static void *clk_reader(void *arg) {
	for (int i = 0; i < 50000; i++) {
		int real = i & 1;
		long long seen = __atomic_load_n(&clk_seen[real], __ATOMIC_SEQ_CST);
		struct timespec s;
		clock_gettime(real ? CLOCK_REALTIME : CLOCK_MONOTONIC, &s);
		long long n = (long long)s.tv_sec * 1000000000 + s.tv_nsec;
		if (n < seen) __atomic_fetch_add(&clk_back, 1, __ATOMIC_SEQ_CST);
		while (n > seen && !__atomic_compare_exchange_n(&clk_seen[real], &seen, n, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) ;
	}
	return arg;
}

static void test_clock(void) {
	long long t[2], a = real_ns(), b, d = 0;
	if (__banana->proc_alarm(-1, 0, 0, t) != 0) {
		printf("the clock in nanoseconds: not on this system\n");
		return;
	}
	int back = 0, same = 0, in = 0;
	b = a;
	for (int i = 0; i < 100000; i++) {
		long long n = real_ns();
		back += n < b;
		same += n == b;
		b = n;
	}
	CHECK("clock: never back, seldom the same", !back && same < 50000);
	pthread_t th[4];
	for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, clk_reader, NULL);
	for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
	CHECK("clock: never back from one thread to another", clk_back == 0);
	for (int i = 0; i < 5; i++) {
		char s[64] = "";
		a = real_ns();
		FILE *f = popen("date +%s%N", "r");
		if (f) { fgets(s, sizeof(s), f); pclose(f); }
		b = real_ns();
		d = atoll(s);
		in += a < d && d < b;
	}
	CHECK("clock: the same in every program", in == 5);
	if (in != 5) printf("%lld %lld %lld\n", a, d, b);
}

/* a file's dates: UTC, whatever the system's time zone, to the nanosecond */
static void test_times(void) {
	const char *p = "/tmp/mlibc-times";
	struct stat a, b;
	struct timespec ts[2] = { { 1700000001, 987654321 }, { 1700000002, 123456789 } }, c[2];
	int fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0600);
	int ok = write(fd, "1", 1) == 1 && fstat(fd, &a) == 0 && write(fd, "2", 1) == 1 && stat(p, &b) == 0;
	if (futimens(fd, ts) == 0 && fstat(fd, &a) == 0 && !a.st_mtim.tv_nsec) {
		printf("dates of files in nanoseconds: not on this system\n");
		close(fd);
		unlink(p);
		return;
	}
	CHECK("files' dates: what is set is read back", a.st_atim.tv_sec == 1700000001 && a.st_atim.tv_nsec == 987654321 &&
	      a.st_mtim.tv_sec == 1700000002 && a.st_mtim.tv_nsec == 123456789);
	clock_gettime(CLOCK_REALTIME, &c[0]);
	ok = ok && write(fd, "3", 1) == 1 && fstat(fd, &a) == 0 && write(fd, "4", 1) == 1 && fstat(fd, &b) == 0;
	clock_gettime(CLOCK_REALTIME, &c[1]);
#define NSOF(t) ((t).tv_sec * 1000000000LL + (t).tv_nsec)
	CHECK("files' dates: the clock's time, each write's its own", ok && NSOF(c[0]) <= NSOF(a.st_mtim) &&
	      NSOF(a.st_mtim) < NSOF(b.st_mtim) && NSOF(b.st_mtim) <= NSOF(c[1]));
	ts[0].tv_nsec = UTIME_OMIT;
	ts[1].tv_nsec = UTIME_NOW;
	CHECK("files' dates: one kept, one now", utimensat(AT_FDCWD, p, ts, 0) == 0 && stat(p, &a) == 0 &&
	      a.st_atim.tv_sec == 1700000001 && a.st_atim.tv_nsec == 987654321 && NSOF(a.st_mtim) > NSOF(b.st_mtim));
	close(fd);
	unlink(p);
}

/* what stopped the program, or failed for no reason */
static void test_small(void) {
	/* a stream whose descriptor becomes a pipe: a shell's child, `echo | cat` */
	int p[2];
	char b[16] = "";
	FILE *f = fopen("/tmp/mlibc-small", "w");
	int ok = f && fputs("file", f) >= 0 && fflush(f) == 0 && pipe(p) == 0;
	ok = ok && dup2(p[1], fileno(f)) >= 0 && fputs("pipe", f) >= 0 && fflush(f) == 0 && !ferror(f);
	CHECK("stdio: a stream goes on when its file became a pipe", ok && read(p[0], b, sizeof b) == 4 && !memcmp(b, "pipe", 4));
	if (f) fclose(f);
	close(p[0]);
	close(p[1]);
	unlink("/tmp/mlibc-small");

	char mb[MB_LEN_MAX];
	CHECK("wcrtomb without a state", wcrtomb(mb, L'a', NULL) == 1 && mb[0] == 'a');
	pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
	pthread_mutex_lock(&m);
	int busy = pthread_mutex_destroy(&m);
	pthread_mutex_unlock(&m);
	CHECK("pthread_mutex_destroy: EBUSY while it is locked", busy == EBUSY && pthread_mutex_destroy(&m) == 0);
	CHECK("sysconf(_SC_THREAD_PROCESS_SHARED)", sysconf(_SC_THREAD_PROCESS_SHARED) > 0);
	DIR *d = opendir("/");
	if (d) close(dirfd(d));
	errno = 0;
	CHECK("readdir says why it failed", d && !readdir(d) && errno == EBADF);
}

/* processor time is not the time of day */
static long cpu_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void test_cpu(void) {
	if (access("/proc/self/cputime", R_OK)) return;         /* (an older system: its clock() is the uptime) */
	long a = cpu_ms();
	usleep(400000);
	a = cpu_ms() - a;
	CHECK("processor time: a program that sleeps has none", a >= 0 && a < 200);
	pid_t kid = fork();
	if (!kid) {
		while (cpu_ms() < 400) ;
		_exit(7);
	}
	int st = 0;
	struct rusage w, r;
	pid_t got = wait4(kid, &st, 0, &w);
	getrusage(RUSAGE_CHILDREN, &r);
	long wms = w.ru_utime.tv_sec * 1000 + w.ru_utime.tv_usec / 1000, rms = r.ru_utime.tv_sec * 1000 + r.ru_utime.tv_usec / 1000;
	CHECK("processor time: a child's, from wait4 and getrusage", got == kid && WEXITSTATUS(st) == 7 && wms >= 400 && wms < 5000 && rms >= wms);
	if (wms < 400 || rms < wms) printf("%ld %ld\n", wms, rms);
	double l[3] = {-1, -1, -1};
	CHECK("getloadavg", getloadavg(l, 3) == 3 && l[0] >= 0 && l[0] < 1000 && l[2] >= 0);
}

/* flock and fcntl locks, between processes */
static int lock_op(int fd, int cmd, int type, long from, long len) {
	struct flock l = {.l_type = (short)type, .l_whence = SEEK_SET, .l_start = from, .l_len = len};
	return fcntl(fd, cmd, &l) ? -errno : cmd == F_GETLK ? l.l_type * 1000 + (int)l.l_start + (l.l_pid == getppid() ? 500 : 0) : 0;
}

static int in_child(const char *path, int what) {
	pid_t kid = fork();
	if (!kid) {
		for (int i = 3; i < 32; i++) close(i);          // (its copies of the parent's descriptors hold flock's locks too)
		int fd = open(path, O_RDWR), rc = 99;
		alarm(20);
		if (what == 0) rc = flock(fd, LOCK_EX | LOCK_NB) ? errno : 0;
		if (what == 1) rc = -lock_op(fd, F_SETLK, F_WRLCK, 15, 1);
		if (what == 2) rc = lock_op(fd, F_GETLK, F_RDLCK, 0, 0) == F_WRLCK * 1000 + 500 + 10 ? 1 : 0;
		if (what == 3) rc = -lock_op(fd, F_SETLK, F_WRLCK, 30, 1);
		if (what == 4) rc = flock(fd, LOCK_EX) ? errno : 0;         /* (waits) */
		if (what == 5) rc = lock_op(fd, F_SETLKW, F_WRLCK, 0, 0) ? errno : 0;
		_exit(rc);
	}
	if (what == 4 || what == 5) return kid;
	int st;
	return waitpid(kid, &st, 0) == kid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void test_locks(void) {
	const char *path = "/tmp/mlibc-lock";
	int fd = open(path, O_CREAT | O_RDWR, 0600), fd2 = open(path, O_RDWR), st;
	if (flock(fd, LOCK_EX) || !flock(fd2, LOCK_EX | LOCK_NB)) {     /* (an older system says yes to all) */
		close(fd); close(fd2); unlink(path);
		return;
	}
	CHECK("flock: one at a time, in a process and out of it", errno == EWOULDBLOCK && in_child(path, 0) == EWOULDBLOCK);
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	pid_t kid = in_child(path, 4);
	usleep(200000);
	int d = dup(fd);
	close(fd);
	CHECK("flock: a descriptor closed, another still has it", waitpid(kid, &st, WNOHANG) == 0);
	close(d);
	CHECK("flock: who waits gets it with the last close", waitpid(kid, &st, 0) == kid && st == 0);
	clock_gettime(CLOCK_MONOTONIC, &b);
	CHECK("flock: ... at once", (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 < 5000);
	CHECK("flock: shared by two, then not one's alone", !flock(fd2, LOCK_SH) && (fd = open(path, O_RDWR)) >= 0 && !flock(fd, LOCK_SH) && flock(fd, LOCK_EX | LOCK_NB) == -1);
	flock(fd2, LOCK_UN);
	CHECK("fcntl: a range is another's, the rest is not", lock_op(fd, F_SETLK, F_WRLCK, 10, 10) == 0 && in_child(path, 1) == EAGAIN && in_child(path, 3) == 0);
	CHECK("fcntl: F_GETLK says whose and where", in_child(path, 2) == 1);
	CHECK("fcntl: a process's own are not in its way", lock_op(fd2, F_SETLK, F_WRLCK, 0, 0) == 0 && lock_op(fd2, F_SETLK, F_UNLCK, 0, 10) == 0);
	kid = in_child(path, 5);
	usleep(100000);
	CHECK("fcntl: F_SETLKW waits", waitpid(kid, &st, WNOHANG) == 0);
	close(fd2);                                             /* (any descriptor of the file) */
	CHECK("fcntl: closing the file lets go", waitpid(kid, &st, 0) == kid && st == 0);
	struct flock o = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 0};
	fd2 = open(path, O_RDWR);
	CHECK("fcntl: a description's own locks", !fcntl(fd, F_OFD_SETLK, &o) && fcntl(fd2, F_OFD_SETLK, &o) == -1 && errno == EAGAIN);
	close(fd);
	close(fd2);
	unlink(path);
}

static void *small_stack(void *arg) {
	char b[64];
	snprintf(b, sizeof(b), "%d", 42);
	return arg;
}

static void test_types(void) {
	/* the thread types: no more is written than the C libraries of Linux have
	 * room for (Rust's libc crate brings musl's sizes) */
	union { pthread_mutexattr_t m; pthread_condattr_t c; pthread_barrierattr_t b; unsigned char w[64]; } at;
	union { pthread_mutex_t m; pthread_cond_t c; pthread_rwlock_t r; pthread_barrier_t b; unsigned char w[64]; } ty;
	int past = 0;
#define PAST(u, n) do { for (int i_ = (n); i_ < 64; i_++) past |= (u).w[i_] ^ 0x5a; memset(&(u), 0x5a, sizeof(u)); } while (0)
	memset(&at, 0x5a, sizeof(at)), memset(&ty, 0x5a, sizeof(ty));
	pthread_mutexattr_init(&at.m), pthread_mutexattr_settype(&at.m, PTHREAD_MUTEX_RECURSIVE), pthread_mutexattr_setpshared(&at.m, PTHREAD_PROCESS_SHARED);
	int mt = 0, mp = 0;
	pthread_mutexattr_gettype(&at.m, &mt), pthread_mutexattr_getpshared(&at.m, &mp);
	pthread_mutex_init(&ty.m, &at.m), pthread_mutexattr_destroy(&at.m);
	int twice = !pthread_mutex_lock(&ty.m) && !pthread_mutex_lock(&ty.m) && !pthread_mutex_unlock(&ty.m) && !pthread_mutex_unlock(&ty.m);
	CHECK("a mutex with attributes", mt == PTHREAD_MUTEX_RECURSIVE && mp == PTHREAD_PROCESS_SHARED && twice);
	PAST(at, 4);
	PAST(ty, 40);
	clockid_t ck = CLOCK_REALTIME;
	pthread_condattr_init(&at.c), pthread_condattr_setclock(&at.c, CLOCK_MONOTONIC), pthread_condattr_getclock(&at.c, &ck);
	pthread_cond_init(&ty.c, &at.c), pthread_cond_signal(&ty.c), pthread_condattr_destroy(&at.c);
	PAST(at, 4);
	PAST(ty, 48);
	pthread_rwlock_init(&ty.r, NULL), pthread_rwlock_rdlock(&ty.r), pthread_rwlock_unlock(&ty.r);
	PAST(ty, 56);
	pthread_barrierattr_init(&at.b), pthread_barrierattr_setpshared(&at.b, PTHREAD_PROCESS_SHARED);
	pthread_barrier_init(&ty.b, &at.b, 1), pthread_barrier_wait(&ty.b), pthread_barrierattr_destroy(&at.b);
	PAST(at, 4);
	PAST(ty, 32);
	CHECK("a condition variable's clock", ck == CLOCK_MONOTONIC);
	CHECK("thread types: nothing is written past musl's", !past);
	pthread_attr_t sa;
	pthread_t small;
	pthread_attr_init(&sa);
	CHECK("a thread with the least stack", !pthread_attr_setstacksize(&sa, 2048) && !pthread_create(&small, &sa, small_stack, NULL) && !pthread_join(small, NULL));
	pthread_attr_destroy(&sa);
	/* syscall(): Linux's calls by number, as languages' libraries make them */
	struct statx sx;
	memset(&sx, 0, sizeof(sx));
	int by = (int)syscall(SYS_openat, AT_FDCWD, "/proc/version", O_RDONLY | O_CLOEXEC, 0);
	CHECK("syscall: openat", by >= 0 && syscall(SYS_read, by, &sx, (size_t)4) == 4 && !close(by));
	CHECK("syscall: statx", !syscall(SYS_statx, AT_FDCWD, "/bin", 0, STATX_BASIC_STATS, &sx) && S_ISDIR(sx.stx_mode));
	CHECK("syscall: an error is in errno", syscall(SYS_openat, AT_FDCWD, "/no/such", O_RDONLY, 0) == -1 && errno == ENOENT);
	CHECK("syscall: one there is not", syscall(9999) == -1 && errno == ENOSYS);
	CHECK("syscall: gettid", syscall(SYS_gettid) == gettid());
}

/* condition variables: every signal arrives, a condition freed as soon as its
 * waiters are out of it, and a signal nobody waits for costs next to nothing */
static pthread_mutex_t pp_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pp_cond[2] = { PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER };
static int pp_turn;
#define PP_ROUNDS 5000
static void *pingpong(void *arg) {
	int me = (int)(long)arg;
	for (int i = 0; i < PP_ROUNDS; i++) {
		pthread_mutex_lock(&pp_lock);
		while (pp_turn != me) pthread_cond_wait(&pp_cond[me], &pp_lock);
		pp_turn = !me;
		pthread_mutex_unlock(&pp_lock);
		pthread_cond_signal(&pp_cond[!me]);
	}
	return NULL;
}
struct gate { pthread_mutex_t lock; pthread_cond_t cond; int open, in; };
static void *through(void *arg) {
	struct gate *g = arg;
	pthread_mutex_lock(&g->lock);
	g->in++;
	while (!g->open) pthread_cond_wait(&g->cond, &g->lock);
	g->in--;
	pthread_mutex_unlock(&g->lock);
	return NULL;
}
/* the system's count of wake calls so far (all programs'), -1: it has none */
static long wakes(void) {
	FILE *f = fopen("/proc/syscalls", "r");
	char line[256], name[64];
	long n = -1, a, b, c;
	while (f && fgets(line, sizeof line, f))
		if (sscanf(line, "%63s %ld %ld %ld", name, &a, &b, &c) == 4 && !strcmp(name, "wake")) n = a + b + c;
	if (f) fclose(f);
	return n;
}
/* a mutex and a key of their own for each thread, all at once */
static pthread_key_t kt_key;
static pthread_mutex_t kt_lock = PTHREAD_MUTEX_INITIALIZER;
static long kt_sum, kt_bad, kt_freed;
static void kt_free(void *v) { __atomic_fetch_add(&kt_freed, (long)v, __ATOMIC_SEQ_CST); }
static void *kt_worker(void *arg) {
	pthread_setspecific(kt_key, arg);
	for (int i = 0; i < 20000; i++) {
		if (pthread_getspecific(kt_key) != arg) __atomic_fetch_add(&kt_bad, 1, __ATOMIC_SEQ_CST);
		pthread_mutex_lock(&kt_lock);
		kt_sum++;
		if (i % 1000 == 0) sched_yield();
		pthread_mutex_unlock(&kt_lock);
	}
	return NULL;
}
/* blocks of their own mapping are kept for the next ones: calloc's are zero all the same */
static void test_blocks(void) {
	int zero = 1, same = 1;
	for (int i = 0; i < 200; i++) {
		size_t n = 40000 + (size_t)i * 1777 % 300000;
		unsigned char *p = malloc(n), *c;
		memset(p, 0xAA, n);
		free(p);
		c = calloc(1, n);
		for (size_t k = 0; k < n; k++) zero &= !c[k];
		memset(c, i, n);
		c = realloc(c, n * 3);
		for (size_t k = 0; k < n; k++) same &= c[k] == (unsigned char)i;
		free(c);
	}
	CHECK("calloc: zero, also where a block was before", zero);
	CHECK("realloc keeps what a big block holds", same);
}
/* memory that processes share: forked, by name, a file's */
static long long now_ns(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000000ll + ts.tv_nsec;
}
/* (CI runs this on the newest release's image: a system before /dev/shm has none of it) */
static int shares_memory(void) {
	struct stat sb;
	if (!stat("/dev/shm", &sb) && S_ISDIR(sb.st_mode)) return 1;
	puts("     (no /dev/shm on this system: not tried)");
	return 0;
}
struct shared { sem_t ping, pong; pthread_mutex_t lock; int count, ready; };
static void test_shared(void) {
	if (!shares_memory()) return;
	struct shared *s = mmap(NULL, sizeof(*s), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	int *own = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (s == MAP_FAILED || own == MAP_FAILED) { CHECK("mmap: shared, anonymous", 0); return; }
	*own = 1;
	pthread_mutexattr_t ma;
	pthread_mutexattr_init(&ma);
	pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
	pthread_mutex_init(&s->lock, &ma);
	sem_init(&s->ping, 1, 0);
	sem_init(&s->pong, 1, 0);
	pid_t kid = fork();
	if (!kid) {
		*own = 2;
		s->ready = 1;
		for (int i = 0; i < 300; i++) { sem_wait(&s->ping); sem_post(&s->pong); }
		for (int i = 0; i < 20000; i++) { pthread_mutex_lock(&s->lock); s->count++; pthread_mutex_unlock(&s->lock); }
		_exit(0);
	}
	long long t0 = now_ns();
	int st = -1;
	for (int i = 0; i < 300; i++) { sem_post(&s->ping); sem_wait(&s->pong); }
	long long each = (now_ns() - t0) / 300;
	for (int i = 0; i < 20000; i++) { pthread_mutex_lock(&s->lock); s->count++; pthread_mutex_unlock(&s->lock); }
	waitpid(kid, &st, 0);
	CHECK("fork: shared memory stays shared, private does not", st == 0 && s->ready == 1 && *own == 1);
	/* waitid: WNOWAIT leaves the child to be waited for again */
	siginfo_t si;
	kid = fork();
	if (!kid)
		_exit(7);
	memset(&si, 0, sizeof(si));
	int w = waitid(P_PID, kid, &si, WEXITED | WNOWAIT);
	if (w < 0 && errno == ENOSYS) {
		printf("     (waitid: this kernel has no WNOWAIT)\n");
		waitpid(kid, &st, 0);
	} else {
		CHECK("waitid: WNOWAIT tells", !w && si.si_pid == kid && si.si_code == CLD_EXITED && si.si_status == 7);
		CHECK("waitid: ... and leaves the child", waitpid(kid, &st, 0) == kid && WEXITSTATUS(st) == 7);
		CHECK("waitid: ... once waited for, it is gone", waitid(P_PID, kid, &si, WEXITED | WNOWAIT) < 0 && errno == ECHILD);
	}
	CHECK("a mutex between processes", s->count == 40000);
	/* (a wake that did not reach the other process: 5 ms and more each) */
	printf("     semaphores between processes: %lld us there and back\n", each / 1000);
	CHECK("semaphores between processes: woken, not found by looking again", each < 2000000);
	munmap(s, sizeof(*s));

	/* by name */
	char name[40];
	snprintf(name, sizeof(name), "/systest-%d", (int)getpid());
	sem_t *a = sem_open(name, O_CREAT | O_EXCL, 0600, 1), *b = sem_open(name, 0);
	int v = -1;
	CHECK("sem_open: one semaphore, one address", a != SEM_FAILED && a == b && sem_getvalue(a, &v) == 0 && v == 1);
	CHECK("sem_open: O_EXCL on one that is there", sem_open(name, O_CREAT | O_EXCL, 0600, 1) == SEM_FAILED && errno == EEXIST);
	if (a != SEM_FAILED) {
		kid = fork();
		if (!kid) {
			sem_t *c = sem_open(name, 0);
			_exit(c == SEM_FAILED || sem_post(c) || sem_post(c));
		}
		waitpid(kid, &st, 0);
		CHECK("sem_open: another process posts to it", st == 0 && sem_getvalue(a, &v) == 0 && v == 3);
		sem_close(a);
		sem_close(b);
	}
	CHECK("sem_unlink", sem_unlink(name) == 0 && sem_open(name, 0) == SEM_FAILED && errno == ENOENT);
	int fd = shm_open(name, O_RDWR | O_CREAT, 0600);
	char *m = fd >= 0 && !ftruncate(fd, 10000) ? mmap(NULL, 10000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
	int fd2 = shm_open(name, O_RDONLY, 0);
	char *r = fd2 >= 0 ? mmap(NULL, 10000, PROT_READ, MAP_SHARED, fd2, 0) : MAP_FAILED;
	if (m != MAP_FAILED) strcpy(m + 5000, "named");
	struct statvfs vfs;
	CHECK("statvfs: /dev/shm", statvfs("/dev/shm", &vfs) == 0 && vfs.f_bavail > 0 && vfs.f_frsize > 0 && statvfs("/dev/shm/none", &vfs) < 0 && errno == ENOENT);
	CHECK("shm_open: two mappings of one name", m != MAP_FAILED && r != MAP_FAILED && !strcmp(r + 5000, "named"));
	CHECK("mprotect: a read-only descriptor's is never written", r != MAP_FAILED && mprotect(r, 10000, PROT_READ | PROT_WRITE) == -1 && errno == EACCES);
	CHECK("mprotect: shared memory read-only and back", m != MAP_FAILED && !mprotect(m, 4096, PROT_READ) && !mprotect(m, 4096, PROT_READ | PROT_WRITE) && (m[0] = 'x'));
	CHECK("munmap: a piece in the middle, the rest stays", m != MAP_FAILED && !munmap(m + 4096, 4096) && (m[1] = 'y') && (m[8192] = 'z') && r[8192] == 'z');
	if (m != MAP_FAILED) munmap(m, 10000);
	if (r != MAP_FAILED) munmap(r, 10000);
	close(fd);
	close(fd2);
	CHECK("shm_unlink", shm_unlink(name) == 0 && shm_unlink(name) == -1 && errno == ENOENT);
}
/* a file mapped shared: what is written there is the file's, and the other way round */
static void test_mapped_file(void) {
	if (!shares_memory()) return;
	const char *f = "/tmp/systest-map";
	char buf[32] = "";
	int fd = open(f, O_RDWR | O_CREAT | O_TRUNC, 0644);
	char block[1000];
	memset(block, 'a', sizeof(block));
	for (int i = 0; i < 100; i++) if (write(fd, block, sizeof(block)) != 1000) break;
	char *m = mmap(NULL, 100000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) { CHECK("mmap: a file, shared", 0); close(fd); return; }
	memcpy(m + 4090, "across a page", 13);
	CHECK("mmap: what is written there, read() sees", pread(fd, buf, 13, 4090) == 13 && !memcmp(buf, "across a page", 13));
	CHECK("mmap: what write() writes shows there", pwrite(fd, "from write", 10, 50000) == 10 && !memcmp(m + 50000, "from write", 10));
	pid_t kid = fork();
	int st = -1;
	if (!kid) {
		int k = open(f, O_RDWR);
		char *c = mmap(NULL, 100000, PROT_READ | PROT_WRITE, MAP_SHARED, k, 0);
		if (c == MAP_FAILED) _exit(1);
		memcpy(c + 90000, "the child", 9);              /* its own mapping */
		memcpy(m + 80000, "inherited", 9);              /* and the parent's */
		_exit(0);
	}
	waitpid(kid, &st, 0);
	CHECK("mmap: two processes, one file", st == 0 && !memcmp(m + 90000, "the child", 9) && !memcmp(m + 80000, "inherited", 9));
	m[99999] = 'Z';
	CHECK("msync", msync(m, 100000, MS_SYNC) == 0 && msync(m, 100000, MS_ASYNC) == 0 && msync(m + 1, 10, MS_SYNC) == -1 && errno == EINVAL);
	CHECK("ftruncate: shorter, then longer: zeros, also in the mapping", !ftruncate(fd, 60000) && !ftruncate(fd, 100000) && !m[70000] && !m[99999] && m[59999] == 'a');
	close(fd);
	m[10] = '!';
	munmap(m, 100000);
	fd = open(f, O_RDONLY);
	struct stat sb;
	CHECK("munmap after close: the file has it", pread(fd, buf, 20, 0) == 20 && !memcmp(buf, "aaaaaaaaaa!aaaaaaaaa", 20) && !fstat(fd, &sb) && sb.st_size == 100000);
	CHECK("mmap: not to be written through a read-only descriptor", mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EACCES);
	m = mmap(NULL, 100000, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
	if (m != MAP_FAILED) { m[0] = 'P'; munmap(m, 100000); }
	CHECK("mmap: private, the file is left alone", m != MAP_FAILED && pread(fd, buf, 1, 0) == 1 && buf[0] == 'a');
	close(fd);
	unlink(f);
	/* one file, made by several processes at once: only one makes it */
	int won = 0;
	for (int round = 0; round < 20; round++) {
		pid_t k[4];
		for (int i = 0; i < 4; i++)
			if (!(k[i] = fork())) _exit(open(f, O_WRONLY | O_CREAT | O_EXCL, 0600) >= 0 ? 7 : errno == EEXIST ? 0 : 1);
		int n = 0;
		for (int i = 0; i < 4; i++) { waitpid(k[i], &st, 0); n += st == 7 << 8; if (st == 1 << 8) n = 100; }
		won += n == 1;
		unlink(f);
	}
	CHECK("open: O_EXCL, four at once: one makes the file", won == 20);
}
/* limits: the system holds to them, not only remembers them */
static int limit(int what, rlim_t now, rlim_t most) {
	struct rlimit r = { now, most };
	return setrlimit(what, &r);
}
static int xcpu_fd;
static void on_xcpu(int sig) { (void)sig; write(xcpu_fd, "x", 1); }
// another process's processors (sched_setaffinity): its owner's to change
static void test_affinity(void) {
	pid_t child = fork();
	if (!child) {
		pause();
		_exit(0);
	}
	cpu_set_t all, one, got;
	CPU_ZERO(&one);
	CPU_SET(0, &one);
	if (sched_getaffinity(child, sizeof(all), &all) < 0 && errno == ESRCH) {
		printf("(affinity of other processes: not on this system)\n");
	} else {
		cpu_set_t mine;
		CHECK("affinity: a child has its parent's processors", sched_getaffinity(0, sizeof(mine), &mine) == 0 && CPU_EQUAL(&all, &mine));
		CHECK("affinity: set for the child", sched_setaffinity(child, sizeof(one), &one) == 0 && sched_getaffinity(child, sizeof(got), &got) == 0 &&
				CPU_EQUAL(&got, &one));
		CHECK("affinity: not for the parent", sched_getaffinity(0, sizeof(got), &got) == 0 && CPU_EQUAL(&got, &mine));
		CPU_ZERO(&one);
		CHECK("affinity: no processor is EINVAL", sched_setaffinity(child, sizeof(one), &one) < 0 && errno == EINVAL);
		if (geteuid()) {
			CPU_SET(0, &one);
			CHECK("affinity: init's is not ours to set", sched_setaffinity(1, sizeof(one), &one) < 0 && errno == EPERM);
		}
	}
	CHECK("affinity: no such process", sched_getaffinity(99999999, sizeof(got), &got) < 0 && errno == ESRCH);
	kill(child, SIGKILL);
	waitpid(child, NULL, 0);
}

static void test_limits(void) {
	if (access("/proc/self/limits", F_OK)) { puts("     (no limits on this system: not tried)"); return; }
	struct rlimit r, was;
	int st = -1;
	CHECK("getrlimit: open files", !getrlimit(RLIMIT_NOFILE, &r) && r.rlim_cur == 256 && r.rlim_max == 256);
	CHECK("setrlimit: more now than at most", limit(RLIMIT_NOFILE, 200, 100) == -1 && errno == EINVAL);
	pid_t kid = fork();
	if (!kid) {
		if (limit(RLIMIT_NOFILE, 20, 100)) _exit(1);
		int fd, last = 0;
		while ((fd = dup(0)) >= 0) last = fd;
		if (errno != EMFILE || last != 19) _exit(2);
		if (dup2(0, 20) != -1 || errno != EBADF) _exit(3);
		if (limit(RLIMIT_NOFILE, 30, 100) || dup(0) != 20) _exit(4);
		if (geteuid() && (limit(RLIMIT_NOFILE, 30, 200) != -1 || errno != EPERM)) _exit(5);
		_exit(0);
	}
	waitpid(kid, &st, 0);
	CHECK("RLIMIT_NOFILE: EMFILE there, not before", st == 0);
	if (st) printf("     status %#x\n", st);

	const char *f = "/tmp/systest-limit";
	for (int k = 0; k < 2; k++) {
		if (!(kid = fork())) {
			char b[4000];
			memset(b, 'l', sizeof(b));
			if (k) signal(SIGXFSZ, SIG_IGN);
			int fd = open(f, O_RDWR | O_CREAT | O_TRUNC, 0600);
			if (limit(RLIMIT_FSIZE, 1000, 1000) || write(fd, b, sizeof(b)) != 1000) _exit(1);
			if (write(fd, b, 1) != -1 || errno != EFBIG) _exit(2);
			if (ftruncate(fd, 1001) != -1 || errno != EFBIG || ftruncate(fd, 10)) _exit(3);
			_exit(pwrite(fd, b, 10, 0) != 10);
		}
		waitpid(kid, &st, 0);
		if (!k) CHECK("RLIMIT_FSIZE: SIGXFSZ ends a program", WIFSIGNALED(st) && WTERMSIG(st) == SIGXFSZ);
		else CHECK("RLIMIT_FSIZE: up to the limit, then EFBIG", st == 0);
	}
	unlink(f);

	int p[2];
	if (pipe(p)) return;
	if (!(kid = fork())) {
		close(p[0]);
		xcpu_fd = p[1];
		signal(SIGXCPU, on_xcpu);
		if (limit(RLIMIT_CPU, 1, 2)) _exit(1);
		for (volatile long i = 0;; i++) { }
	}
	close(p[1]);
	waitpid(kid, &st, 0);
	char x[4];
	CHECK("RLIMIT_CPU: SIGXCPU after a second, killed after two", WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL && read(p[0], x, 4) == 1);
	close(p[0]);

	if (!(kid = fork())) {
		void *m;
		if (limit(RLIMIT_AS, 512l << 20, RLIM_INFINITY)) _exit(1);
		if ((m = malloc(1l << 30)) || errno != ENOMEM) _exit(2);
		if (!(m = malloc(1l << 20))) _exit(3);
		free(m);
		pid_t k = fork();                               /* (its children have it too) */
		if (!k) _exit(malloc(1l << 30) != NULL);
		waitpid(k, &st, 0);
		if (st) _exit(4);
		if (limit(RLIMIT_AS, RLIM_INFINITY, RLIM_INFINITY) || !malloc(1l << 30)) _exit(5);
		_exit(0);
	}
	waitpid(kid, &st, 0);
	CHECK("RLIMIT_AS: no more memory than that", st == 0);
	if (st) printf("     status %#x\n", st);
	if (geteuid()) {
		if (!(kid = fork())) _exit(limit(RLIMIT_NPROC, 1, 1) || fork() != -1 || errno != EAGAIN);
		waitpid(kid, &st, 0);
		CHECK("RLIMIT_NPROC: fork says EAGAIN", st == 0);
	}
	if (!(kid = fork())) { pause(); _exit(0); }
	r.rlim_cur = 40; r.rlim_max = 50;
	CHECK("prlimit: another process's", !prlimit(kid, RLIMIT_NOFILE, &r, &was) && was.rlim_cur == 256 && !prlimit(kid, RLIMIT_NOFILE, NULL, &was) && was.rlim_cur == 40 && was.rlim_max == 50);
	kill(kid, SIGKILL);
	waitpid(kid, &st, 0);
	errno = 0;
	CHECK("malloc: errno when there is none", !malloc((size_t)1 << 46) && errno == ENOMEM);
	CHECK("prlimit: nobody's", prlimit(kid, RLIMIT_NOFILE, NULL, &was) == -1 && errno == ESRCH);
}
static void test_cond(void) {
	pthread_t kt[8];
	pthread_key_create(&kt_key, kt_free);
	CHECK("a new key is empty", pthread_getspecific(kt_key) == NULL);
	for (long i = 0; i < 8; i++) pthread_create(&kt[i], NULL, kt_worker, (void *)(i + 1));
	for (int i = 0; i < 8; i++) pthread_join(kt[i], NULL);
	CHECK("eight threads, one mutex: 160000 turns", kt_sum == 160000);
	CHECK("eight threads, one key: each its own value, given to its destructor", !kt_bad && kt_freed == 36);
	pthread_key_delete(kt_key);
	CHECK("a deleted key", pthread_setspecific(kt_key, &kt_bad) == EINVAL && pthread_getspecific(kt_key) == NULL);
	pthread_t t[4];
	for (long i = 0; i < 2; i++) pthread_create(&t[i], NULL, pingpong, (void *)i);
	for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
	CHECK("two threads take turns 5000 times", pp_turn == 0);

	int left = 0;
	for (int n = 0; n < 50; n++) {
		struct gate *g = calloc(1, sizeof *g);
		pthread_mutex_init(&g->lock, NULL);
		pthread_cond_init(&g->cond, NULL);
		for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, through, g);
		for (int in = 0; in < 4; sched_yield()) { pthread_mutex_lock(&g->lock); in = g->in; pthread_mutex_unlock(&g->lock); }
		pthread_mutex_lock(&g->lock);
		g->open = 1;
		pthread_cond_broadcast(&g->cond);
		pthread_mutex_unlock(&g->lock);
		pthread_cond_destroy(&g->cond);
		memset(&g->cond, 0x5A, sizeof g->cond);
		for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
		left += g->in;
		for (size_t i = 0; i < sizeof g->cond; i++) left += ((unsigned char *)&g->cond)[i] != 0x5A;
		free(g);
	}
	CHECK("a broadcast wakes all four, and the condition is theirs no more", left == 0);

	pthread_cond_t c = PTHREAD_COND_INITIALIZER;
	struct timespec end;
	clock_gettime(CLOCK_REALTIME, &end);
	end.tv_nsec += 20000000;
	if (end.tv_nsec >= 1000000000) { end.tv_sec++; end.tv_nsec -= 1000000000; }
	pthread_mutex_lock(&pp_lock);
	int r;
	while ((r = pthread_cond_timedwait(&c, &pp_lock, &end)) == 0) ;
	pthread_mutex_unlock(&pp_lock);
	CHECK("a timed wait nobody ends", r == ETIMEDOUT);

	long before = wakes();
	for (int i = 0; i < 100000; i++) pthread_cond_signal(&c);
	if (before < 0) printf("a signal nobody waits for: not counted on this system\n");
	else CHECK("a signal nobody waits for is no system call", wakes() - before < 50000);
	before = wakes();
	pthread_mutex_t recursive;
	pthread_mutexattr_t ra;
	pthread_mutexattr_init(&ra);
	pthread_mutexattr_settype(&ra, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&recursive, &ra);
	for (int i = 0; i < 100000; i++) {
		pthread_mutex_lock(&pp_lock);
		pthread_mutex_lock(&recursive);
		pthread_mutex_unlock(&recursive);
		pthread_mutex_unlock(&pp_lock);
	}
	if (before >= 0) CHECK("a mutex nobody waits for is no system call", wakes() - before < 50000);
	pthread_mutex_destroy(&recursive);
	pthread_cond_destroy(&c);
}

/* a signal while a call waits: its handler runs then, not once the call is
 * over; with SA_RESTART the call goes on, without it is EINTR - as on Linux */
static volatile int cut_ran, cut_early;
static pthread_t cut_main;
static int cut_pipe[2], cut_pair[2], cut_seq[2], cut_what;
static sem_t cut_sem;
static const char *const cut_name[] = { "read of a pipe", "recv", "recvmsg", "recv (a message)", "waitpid", "a lock", "sem_wait", "sem_timedwait", "open of a FIFO", "accept", "recv with a time limit" };
static void cut_handler(int s) { (void)s; cut_ran++; }
static pid_t cut_kid;
static void *cut_thread(void *p) {
	(void)p;
	usleep(40000);
	pthread_kill(cut_main, SIGUSR1);
	for (int i = 0; i < 300 && !cut_ran; i++) usleep(5000);
	cut_early = cut_ran;
	usleep(20000);
	struct sockaddr_un un = { .sun_family = AF_UNIX, .sun_path = "/tmp/cut.sock" };
	int f;
	switch (cut_what) {
	case 0: (void)!write(cut_pipe[1], "x", 1); break;
	case 1: case 2: case 10: (void)!write(cut_pair[1], "x", 1); break;
	case 3: (void)!write(cut_seq[1], "x", 1); break;
	case 4: case 5: kill(cut_kid, SIGTERM); break;
	case 6: case 7: sem_post(&cut_sem); break;
	case 8: f = open("/tmp/cut.fifo", O_RDWR); usleep(50000); close(f); break;
	case 9: f = socket(AF_UNIX, SOCK_STREAM, 0); connect(f, (struct sockaddr *)&un, sizeof(un)); close(f); break;
	}
	return NULL;
}

static void test_cut(void) {
	if (__banana->poll_word(NULL, 0, 0, NULL, 0) == -ENOSYS) { puts("(a system from before poll_word: signals wait for the data there, left out)"); return; }
	cut_main = pthread_self();
	struct sockaddr_un un = { .sun_family = AF_UNIX, .sun_path = "/tmp/cut.sock" };
	int l = socket(AF_UNIX, SOCK_STREAM, 0), lf = open("/tmp/cut.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	unlink(un.sun_path), unlink("/tmp/cut.fifo");
	bind(l, (struct sockaddr *)&un, sizeof(un)), listen(l, 4), mkfifo("/tmp/cut.fifo", 0600);
	(void)!pipe(cut_pipe), socketpair(AF_UNIX, SOCK_STREAM, 0, cut_pair), socketpair(AF_UNIX, SOCK_SEQPACKET, 0, cut_seq), sem_init(&cut_sem, 0, 0);
	char late[200] = "", wrong[200] = "";
	for (int again = 0; again < 2; again++) {
		struct sigaction sa;
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = cut_handler, sa.sa_flags = again ? SA_RESTART : 0;
		sigaction(SIGUSR1, &sa, NULL);
		for (cut_what = 0; cut_what < 11; cut_what++) {
			int go[2], r = -2, e, st;
			char c = 0;
			struct flock fl = { .l_type = F_WRLCK };
			(void)!pipe(go);
			cut_kid = -1;
			if (cut_what == 4 || cut_what == 5) {       /* (a child: there until it is told, the lock its own) */
				if (!(cut_kid = fork())) { signal(SIGUSR1, SIG_DFL), fcntl(lf, F_SETLK, &fl); (void)!write(go[1], "x", 1); for (;;) pause(); }
				(void)!read(go[0], &c, 1);
			}
			cut_ran = cut_early = 0;
			struct timeval tv = { cut_what == 10 ? 5 : 0, 0 };
			setsockopt(cut_pair[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
			struct timespec ts;
			clock_gettime(CLOCK_REALTIME, &ts), ts.tv_sec += 10;
			struct iovec io = { &c, 1 };
			struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1 };
			pthread_t t;
			pthread_create(&t, NULL, cut_thread, NULL);
			errno = 0;
			switch (cut_what) {
			case 0: r = (int)read(cut_pipe[0], &c, 1); break;
			case 1: case 10: r = (int)recv(cut_pair[0], &c, 1, 0); break;
			case 2: r = (int)recvmsg(cut_pair[0], &m, 0); break;
			case 3: r = (int)recv(cut_seq[0], &c, 1, 0); break;
			case 4: r = waitpid(cut_kid, &st, 0); break;
			case 5: r = fcntl(lf, F_SETLKW, &fl); break;
			case 6: r = sem_wait(&cut_sem); break;
			case 7: r = sem_timedwait(&cut_sem, &ts); break;
			case 8: r = open("/tmp/cut.fifo", O_RDONLY); break;
			case 9: r = accept(l, NULL, NULL); break;
			}
			e = errno;
			int goes_on = again && cut_what != 7 && cut_what != 10;
			if (goes_on ? r < 0 : r != -1 || e != EINTR) snprintf(wrong + strlen(wrong), sizeof(wrong) - strlen(wrong), " %s%s (%d, %s)", cut_name[cut_what], again ? ", SA_RESTART" : "", r, strerror(e));
			/* (what was sent all the same: taken) */
			if (r < 0 && cut_what == 8) close(open("/tmp/cut.fifo", O_RDONLY | O_NONBLOCK));
			pthread_join(t, NULL);
			if (!cut_early) snprintf(late + strlen(late), sizeof(late) - strlen(late), " %s", cut_name[cut_what]);
			if (r >= 0 && cut_what >= 8 && cut_what < 10) close(r);
			if (r >= 0 && cut_what == 5) fl.l_type = F_UNLCK, fcntl(lf, F_SETLK, &fl);
			if (cut_kid > 0 && (cut_what != 4 || r < 0)) waitpid(cut_kid, &st, 0);
			if (r < 0 && cut_what == 9) close(accept(l, NULL, NULL));
			while (recv(cut_pair[0], &c, 1, MSG_DONTWAIT) > 0) { }
			while (recv(cut_seq[0], &c, 1, MSG_DONTWAIT) > 0) { }
			struct pollfd q = { cut_pipe[0], POLLIN, 0 };
			while (poll(&q, 1, 0) > 0) (void)!read(cut_pipe[0], &c, 1);
			while (!sem_trywait(&cut_sem)) { }
			close(go[0]), close(go[1]);
		}
	}
	/* (on any core: a thread that has worked for a while is not on the first) */
	char c;
	int now = 1, plain = 1;
	for (int i = 0; i < 2000; i++) now &= recv(cut_pair[0], &c, 1, MSG_DONTWAIT) == -1 && errno == EAGAIN, plain &= recv(cut_pipe[0], &c, 1, MSG_DONTWAIT) == -1 && errno == ENOTSOCK;
	CHECK("recv with MSG_DONTWAIT does not wait, and a pipe is no socket", now && plain);
	signal(SIGUSR1, SIG_DFL);
	close(l), close(lf), close(cut_pipe[0]), close(cut_pipe[1]), close(cut_pair[0]), close(cut_pair[1]), close(cut_seq[0]), close(cut_seq[1]);
	unlink(un.sun_path), unlink("/tmp/cut.fifo"), unlink("/tmp/cut.lock");
	CHECK("a signal's handler runs while a call waits", !late[0]);
	if (late[0]) printf("  only after it:%s\n", late);
	CHECK("... and the call goes on with SA_RESTART, or is EINTR", !wrong[0]);
	if (wrong[0]) printf("  not so:%s\n", wrong);
}

/* what a call is given, where it is easy to copy too much or too little of
 * it: a path whose end is the last byte of the memory there is, a path and a
 * structure across two pages, one in memory that may only be read */
static void test_edges(void) {
	enum { P = 4096 };
	static const char NAME[] = "/etc/hostname";
	static const int LONG[] = { 13, 14, 63, 64, 126, 127, 128, 129, 255, 256, 257, 500 };
	char *m = mmap(NULL, 5 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), *end = m + 4 * P;
	munmap(end, P);
	int last = 1, across = 1;
	for (size_t i = 0; i < sizeof LONG / sizeof *LONG; i++) {        /* ("////etc/hostname") */
		int n = LONG[i];
		char *s = end - n - 1;
		memset(s, '/', n);
		memcpy(s + n - 13, NAME, sizeof NAME);
		int fd = open(s, O_RDONLY);
		last = last && fd >= 0;
		if (fd >= 0) close(fd);
		for (int off = -3; off <= 3; off++) {
			s = m + P - n / 2 + off;
			memset(s, '/', n);
			memcpy(s + n - 13, NAME, sizeof NAME);
			struct stat *st = (struct stat *)(m + 2 * P - 40 + off * 8);
			memset(st, 0, sizeof *st);
			across = across && stat(s, st) == 0 && S_ISREG(st->st_mode);
		}
	}
	CHECK("a path that ends where the memory does", last);
	CHECK("a path and a structure across two pages", across);
	char was[PATH_MAX];
	int cwd = getcwd(was, sizeof was) && chdir("/usr/share") == 0;
	memset(m, 'x', 3 * P);
	cwd = cwd && getcwd(end - 11, 11) && !strcmp(end - 11, "/usr/share");
	cwd = cwd && getcwd(m + P - 6, P) && !strcmp(m + P - 6, "/usr/share") && m[P - 7] == 'x' && m[P + 5] == 'x';
	CHECK("getcwd: no byte more than its own", cwd && chdir(was) == 0);
	memcpy(m, NAME, sizeof NAME);
	mprotect(m, P, PROT_READ);
	CHECK("a path in memory that may only be read", access(m, R_OK) == 0);
	struct pollfd pf[70];
	for (int i = 0; i < 70; i++) pf[i] = (struct pollfd){ 1, POLLOUT, 0 };
	int all = poll(pf, 70, 0) == 70;
	for (int i = 0; i < 70; i++) all = all && pf[i].revents == POLLOUT && pf[i].fd == 1;
	CHECK("poll: 70 at once", all);
	munmap(m, 4 * P);
}

int main(void) {
	test_small();
	test_times();
	test_locks();
	test_cpu();
	test_fionbio();
	test_clock();
	test_cut();
	test_unix();
	test_unix_messages();
	test_unix_timeouts();
	test_blocks();
	test_shared();
	test_types();
	test_mapped_file();
	test_limits();
	test_affinity();
	test_cond();
	memory();

	/* threads */
	pthread_t t[4];
	int made = 0;
	for (long i = 0; i < 4; i++) made += pthread_create(&t[i], NULL, worker, (void *)(i + 1)) == 0;
	long sum = 0;
	for (int i = 0; i < made; i++) { void *r; pthread_join(t[i], &r); sum += (long)r; }
	CHECK("threads: 4 created and joined, results back", made == 4 && sum == 2 * (1 + 2 + 3 + 4));
	CHECK("threads: a mutex kept 80000 increments", counter == 80000);
	CHECK("threads: __thread is per thread", tls_value == 0);
	int raw[4], rsum = 0;
	for (long i = 0; i < 4; i++) raw[i] = __banana->thread_create(raw_worker, (void *)(i + 1));
	for (int i = 0; i < 4; i++) rsum += __banana->thread_join(raw[i]);
	CHECK("threads: the system's own call: errno, malloc, __thread", rsum == 100 && tls_value == 0);

	/* folders and files */
	const char *d = "/tmp/mlibc-test";
	mkdir(d, 0755);
	CHECK("mkdir", access(d, F_OK) == 0);
	CHECK("chdir, getcwd", chdir(d) == 0 && getcwd((char[256]){0}, 256) != NULL);
	char cwd[256];
	getcwd(cwd, sizeof cwd);
	CHECK("getcwd is the folder", !strcmp(cwd, d));
	int fd = open("a.txt", O_CREAT | O_WRONLY | O_TRUNC, 0644);
	CHECK("open O_CREAT (relative)", fd >= 0);
	CHECK("write", write(fd, "hello\n", 6) == 6);
	close(fd);
	struct stat st;
	CHECK("stat: size and regular file", stat("a.txt", &st) == 0 && st.st_size == 6 && S_ISREG(st.st_mode));
	CHECK("rename", rename("a.txt", "b.txt") == 0 && access("b.txt", F_OK) == 0 && access("a.txt", F_OK) != 0);
	CHECK("open O_EXCL on an existing file: EEXIST", open("b.txt", O_CREAT | O_EXCL | O_WRONLY, 0644) < 0 && errno == EEXIST);
	CHECK("open a missing file: ENOENT", open("nope", O_RDONLY) < 0 && errno == ENOENT);
	fd = open("b.txt", O_RDONLY);
	char buf[32] = "";
	CHECK("pread", fd >= 0 && pread(fd, buf, 4, 1) == 4 && !memcmp(buf, "ello", 4));
	int fd2 = dup(fd), fd3 = fcntl(fd, F_DUPFD_CLOEXEC, 20);
	CHECK("dup, fcntl F_DUPFD_CLOEXEC", fd2 >= 0 && fd3 >= 20 && (fcntl(fd3, F_GETFD) & FD_CLOEXEC));
	close(fd); close(fd2); close(fd3);
	mkdir("sub", 0755);
	DIR *dir = opendir(".");
	int seen_b = 0, seen_sub = 0, seen_dot = 0;
	struct dirent *e;
	while (dir && (e = readdir(dir))) {
		if (!strcmp(e->d_name, "b.txt")) seen_b = 1;
		if (!strcmp(e->d_name, "sub")) seen_sub = e->d_type == DT_DIR;
		if (!strcmp(e->d_name, ".")) seen_dot = 1;
	}
	CHECK("opendir, readdir: the file, the folder, .", seen_b && seen_sub && seen_dot);
	if (dir) { rewinddir(dir); CHECK("rewinddir", readdir(dir) != NULL); closedir(dir); }
	CHECK("symlink, readlink", symlink("b.txt", "l") == 0 && readlink("l", buf, sizeof buf) == 5 && !memcmp(buf, "b.txt", 5));
	CHECK("unlink, rmdir", unlink("l") == 0 && unlink("b.txt") == 0 && rmdir("sub") == 0 && access("b.txt", F_OK) != 0);
	chdir("/");
	CHECK("rmdir the test folder", rmdir(d) == 0);

	/* pipes, fork, exec, wait */
	int p[2];
	CHECK("pipe", pipe(p) == 0);
	pid_t pid = fork();
	if (pid == 0) { close(p[0]); write(p[1], "from child", 10); _exit(5); }
	close(p[1]);
	memset(buf, 0, sizeof buf);
	struct pollfd pf = { p[0], POLLIN, 0 };
	CHECK("poll on the pipe", poll(&pf, 1, 5000) == 1 && (pf.revents & POLLIN));
	CHECK("fork: the child wrote to the pipe", read(p[0], buf, sizeof buf) == 10 && !strcmp(buf, "from child"));
	int status = 0;
	CHECK("waitpid: the child's exit status", waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 5);
	close(p[0]);
	pid = fork();
	if (pid == 0) { execl("/bin/sh", "sh", "-c", "exit 7", (char *)0); _exit(99); }
	CHECK("execve: /bin/sh ran, exit 7", waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 7);
	CHECK("getpid, getppid", getpid() > 0 && getppid() >= 0);

	/* signals */
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_usr1;
	sigaction(SIGUSR1, &sa, NULL);
	kill(getpid(), SIGUSR1);
	for (int i = 0; i < 100 && !got_sig; i++) usleep(1000);
	CHECK("sigaction, kill: the handler ran", got_sig == SIGUSR1);
	errno = 0;
	CHECK("kill: another user's process is EPERM", kill(1, 0) == 0 ? getuid() == 0 : errno == EPERM);
	errno = 0;
	CHECK("kill: no such process", kill(999999, 0) == -1 && errno == ESRCH);
	sigset_t m, old;
	sigemptyset(&m);
	sigaddset(&m, SIGUSR1);
	got_sig = 0;
	sigprocmask(SIG_BLOCK, &m, &old);
	kill(getpid(), SIGUSR1);
	usleep(20000);
	sigset_t pend;
	sigpending(&pend);
	CHECK("sigprocmask: blocked, pending", got_sig == 0 && sigismember(&pend, SIGUSR1));
	sigprocmask(SIG_SETMASK, &old, NULL);
	for (int i = 0; i < 100 && !got_sig; i++) usleep(1000);
	CHECK("sigprocmask: unblocked, delivered", got_sig == SIGUSR1);

	/* sockets */
	int sv[2];
	CHECK("socketpair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 && write(sv[0], "xy", 2) == 2 && read(sv[1], buf, 2) == 2);
	close(sv[0]); close(sv[1]);
	int ls = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in a = { 0 };
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int one = 1;
	setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	int ok = ls >= 0 && bind(ls, (struct sockaddr *)&a, sizeof a) == 0 && listen(ls, 1) == 0;
	socklen_t al = sizeof a;
	ok = ok && getsockname(ls, (struct sockaddr *)&a, &al) == 0 && a.sin_port != 0;
	CHECK("socket, bind, listen, getsockname", ok);
	/* (the kernel gives back 0.0.0.0 for a socket bound to 127.0.0.1 - the
	 * SDK's library sees the same: the port is what is wanted here) */
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	pthread_t srv;
	pthread_create(&srv, NULL, tcp_server, &ls);
	int c = socket(AF_INET, SOCK_STREAM, 0);
	int conn = connect(c, (struct sockaddr *)&a, sizeof a) == 0;
	memset(buf, 0, sizeof buf);
	CHECK("TCP on 127.0.0.1: connect, send, recv", conn && send(c, "ping", 4, 0) == 4 && recv(c, buf, sizeof buf, 0) == 4 && !strcmp(buf, "pong"));
	close(c);
	if (conn) {
		void *sr;
		pthread_join(srv, &sr);
		CHECK("TCP: the server thread got the message", sr == 0);
	}
	close(ls);

	/* hosts by name and by address (Python asks for its server's own) */
	struct hostent he, *hr;
	struct in_addr lo = { htonl(INADDR_LOOPBACK) };
	char hb[512];
	int herr;
	CHECK("gethostbyaddr_r: 127.0.0.1 is localhost", !gethostbyaddr_r(&lo, 4, AF_INET, &he, hb, sizeof hb, &hr, &herr) && hr == &he && !strcmp(he.h_name, "localhost") &&
	      he.h_addrtype == AF_INET && !memcmp(he.h_addr_list[0], &lo, 4) && !he.h_addr_list[1] && !he.h_aliases[0]);
	CHECK("gethostbyname_r: localhost is 127.0.0.1", !gethostbyname_r("localhost", &he, hb, sizeof hb, &hr, &herr) && hr == &he && he.h_length == 4 && !memcmp(he.h_addr_list[0], &lo, 4));
	CHECK("gethostbyname_r: a short buffer, ERANGE", gethostbyname_r("localhost", &he, hb, 8, &hr, &herr) == ERANGE && !hr);
	CHECK("gethostbyaddr", (hr = gethostbyaddr(&lo, 4, AF_INET)) && !strcmp(hr->h_name, "localhost") && !gethostbyaddr(&lo, 3, AF_INET));

	/* who the process runs as (sshd, httpd give root up with these) */
	uid_t ru, eu, su;
	gid_t gl[64];
	CHECK("getresuid", getresuid(&ru, &eu, &su) == 0 && ru == getuid() && eu == geteuid());
	CHECK("getgroups", getgroups(0, NULL) >= 0 && getgroups(64, gl) == getgroups(0, NULL));
	pid_t idp = fork();
	if (idp == 0) {
		if (getuid() == 0 && (setgroups(0, NULL) || setresgid(1000, 1000, 1000) || setresuid(1000, 1000, 1000))) _exit(1);
		if (setuid(getuid())) _exit(2);
		errno = 0;
		if (setuid(0) != -1 || errno != EPERM) _exit(3);
		if (seteuid(0) != -1 || setreuid(-1, 0) != -1) _exit(4);
		_exit(getuid() == 1000 && geteuid() == 1000 ? 0 : 5);
	}
	int ist = 0;
	waitpid(idp, &ist, 0);
	CHECK("setuid: kept for good, root not to be had back", WIFEXITED(ist) && WEXITSTATUS(ist) == 0);
	int pv[2];
	char v1[3] = "", v2[8] = "";
	struct iovec iv[2] = { { v1, 2 }, { v2, 7 } };
	int sfd = open("/tmp/mlibc-sync", O_RDWR | O_CREAT | O_TRUNC, 0600), sd = open("/tmp", O_RDONLY | O_DIRECTORY);
	CHECK("fsync, fdatasync, syncfs", write(sfd, "x", 1) == 1 && fsync(sfd) == 0 && fdatasync(sfd) == 0 && fsync(sd) == 0 && syncfs(sd) == 0);
	close(sfd);
	close(sd);
	unlink("/tmp/mlibc-sync");
	CHECK("fsync of a closed descriptor", fsync(sfd) == -1 && errno == EBADF);
	sync();
	CHECK("readv", pipe(pv) == 0 && write(pv[1], "abcde", 5) == 5 && readv(pv[0], iv, 2) == 5 && !strcmp(v1, "ab") && !strcmp(v2, "cde"));
	/* a signal that is pending ends a wait that lets it in (ppoll) */
	sigset_t usr, none;
	sigemptyset(&usr); sigaddset(&usr, SIGUSR1); sigemptyset(&none);
	sigprocmask(SIG_BLOCK, &usr, NULL);
	got_sig = 0;
	kill(getpid(), SIGUSR1);
	struct pollfd pp = { pv[0], POLLIN, 0 };
	errno = 0;
	int pr = ppoll(&pp, 1, &(struct timespec){ 5, 0 }, &none);
	CHECK("ppoll: a pending signal, EINTR", pr == -1 && errno == EINTR && got_sig == SIGUSR1);
	sigprocmask(SIG_UNBLOCK, &usr, NULL);
	CHECK("flock", flock(pv[0], LOCK_EX) == 0);
	close(pv[0]); close(pv[1]);

	test_edges();

	/* the rest */
	char host[64];
	CHECK("gethostname", gethostname(host, sizeof host) == 0 && host[0]);
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	nanosleep(&(struct timespec){ 0, 50 * 1000000 }, NULL);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
	CHECK("nanosleep 50 ms", ms >= 45 && ms < 1000);
	CHECK("sysconf: processors", sysconf(_SC_NPROCESSORS_ONLN) >= 1);
	pthread_attr_t own;
	void *low = NULL;
	size_t size = 0;
	int known = !pthread_getattr_np(pthread_self(), &own) && !pthread_attr_getstack(&own, &low, &size);
	CHECK("pthread_getattr_np: the main thread's stack", known && (char *)&own > (char *)low && (char *)&own < (char *)low + size);
	if (known)               /* (all of it is there: a wrong size would crash here) */
		CHECK("main thread's stack, end to end", *(volatile char *)low + ((volatile char *)low)[size - 1] < 256);
	printf("uid %d, %ld processors, host %s\n", (int)getuid(), sysconf(_SC_NPROCESSORS_ONLN), host);

	/* local time (the numbers: what glibc says) */
	static const struct { const char* tz; long long at; const char* text; } LOCAL[] = {
		{ "CET-1CEST,M3.5.0,M10.5.0/3", 1774745999, "2026-03-29 01:59:59 CET +0100 088 0 Sun" },
		{ "CET-1CEST,M3.5.0,M10.5.0/3", 1774746000, "2026-03-29 03:00:00 CEST +0200 088 1 Sun" },
		{ "CET-1CEST,M3.5.0,M10.5.0/3", 1792889999, "2026-10-25 02:59:59 CEST +0200 298 1 Sun" },
		{ "CET-1CEST,M3.5.0,M10.5.0/3", 1792890000, "2026-10-25 02:00:00 CET +0100 298 0 Sun" },
		{ "EST5EDT", 1772953200, "2026-03-08 03:00:00 EDT -0400 067 1 Sun" },
		{ "AEST-10AEDT,M10.1.0,M4.1.0/3", 1767225600, "2026-01-01 11:00:00 AEDT +1100 001 1 Thu" },
		{ "<+0545>-5:45", -1, "1970-01-01 05:44:59 +0545 +0545 001 0 Thu" },
		{ "UTC0", 1804136767, "2027-03-04 05:06:07 UTC +0000 063 0 Thu" },
		{ "UTC0", -86401, "1969-12-30 23:59:59 UTC +0000 364 0 Tue" },
		{ "UTC0", 4102444800, "2100-01-01 00:00:00 UTC +0000 001 0 Fri" },
	};
	for (size_t i = 0; i < sizeof LOCAL / sizeof *LOCAL; i++) {
		char text[80], date[64], all[128];
		time_t at = LOCAL[i].at;
		setenv("TZ", LOCAL[i].tz, 1);
		struct tm lt = *localtime(&at);
		strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S %Z %z %j", &lt);
		strftime(text, sizeof text, "%a", &lt);
		snprintf(all, sizeof all, "%s %d %s", date, lt.tm_isdst, text);
		if (strcmp(all, LOCAL[i].text)) printf("  %s, not %s\n", all, LOCAL[i].text);
		CHECK("localtime", !strcmp(all, LOCAL[i].text));
		CHECK("mktime: back again", mktime(&lt) == at);
	}
	setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
	struct tm gap = { .tm_year = 126, .tm_mon = 2, .tm_mday = 29, .tm_hour = 2, .tm_min = 30, .tm_isdst = -1 };
	CHECK("mktime: an hour that does not exist", mktime(&gap) == 1774747800 && gap.tm_hour == 3 && gap.tm_isdst == 1);
	struct tm past = { .tm_year = 126, .tm_mon = 13, .tm_mday = 0, .tm_isdst = -1 };
	CHECK("mktime: month 13, day 0", mktime(&past) == 1801350000 && past.tm_year == 127 && past.tm_mon == 0 && past.tm_mday == 31);
	unsetenv("TZ");

	/* extended attributes: none, said the way programs understand */
	char attr[8];
	CHECK("listxattr: ENOTSUP", listxattr("/", attr, sizeof attr) == -1 && errno == ENOTSUP);
	CHECK("fgetxattr: ENOTSUP", fgetxattr(0, "user.x", attr, sizeof attr) == -1 && errno == ENOTSUP);
	CHECK("setxattr: ENOENT", setxattr("/tmp/no-such-file", "user.x", "1", 1, 0) == -1 && errno == ENOENT);

	/* login records: one with the same id takes the other's place */
	struct utmpx rec;
	memset(&rec, 0, sizeof rec);
	close(creat("/tmp/mlibc-utmp", 0600));
	utmpxname("/tmp/mlibc-utmp");
	rec.ut_type = BOOT_TIME;
	CHECK("pututxline: the start", pututxline(&rec) != NULL);
	rec.ut_type = USER_PROCESS;
	strcpy(rec.ut_line, "pts/1");
	memcpy(rec.ut_id, "ts/1", 4);
	strcpy(rec.ut_user, "one");
	CHECK("pututxline: a login", pututxline(&rec) != NULL);
	strcpy(rec.ut_line, "pts/2");
	memcpy(rec.ut_id, "ts/2", 4);
	strcpy(rec.ut_user, "two");
	pututxline(&rec);
	memcpy(rec.ut_id, "ts/1", 4);
	rec.ut_type = DEAD_PROCESS;
	pututxline(&rec);
	struct utmpx *got;
	char kinds[8] = "";
	setutxent();
	for (int i = 0; i < 7 && (got = getutxent()); i++) kinds[i] = (char)('0' + got->ut_type);
	CHECK("getutxent: what is left of them", kinds[0] == '0' + BOOT_TIME && kinds[1] == '0' + DEAD_PROCESS && kinds[2] == '0' + USER_PROCESS && !kinds[3]);
	setutxent();
	strcpy(rec.ut_line, "pts/2");
	CHECK("getutxline", (got = getutxline(&rec)) && !strcmp(got->ut_user, "two"));
	setutxent();
	rec.ut_type = USER_PROCESS;
	CHECK("getutxid", (got = getutxid(&rec)) && got->ut_type == DEAD_PROCESS);
	endutxent();
	unlink("/tmp/mlibc-utmp");

	printf("mlibc-systest: %d passed, %d failed\n", passed, failed);
	return failed != 0;
}
