/* What POSIX has between programs, on mlibc (ports/mlibc): message queues,
 * System V's queues, semaphores and shared memory, signals that carry a value,
 * timers, asynchronous I/O, files mapped past their end, a file's dates, what
 * SIGCHLD can leave out, cancellation, threads - and catalogues, <ndbm.h>, crypt() and the other
 * functions of extra/xsi.c. Compiled for Linux too, which must agree. Ends
 * with "ipctest: N passed, M failed" ("old system": one without the `ipc`
 * call - only what does not need it was tried). */
#define _GNU_SOURCE
#if __has_include(<banana_api.h>)
#include <banana_api.h>
extern const banana_api_t *__banana;
#endif
#include <aio.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mqueue.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/msg.h>
#include <sys/resource.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#if __has_include(<ndbm.h>)
#include <ndbm.h>
#define HAS_XSI 1
#include <fmtmsg.h>
#include <nl_types.h>
#include <ulimit.h>
#endif

static int passed, failed;
static void check(const char *what, int ok) {
	if (!ok) printf("  FAIL  %s (errno %d)\n", what, errno);
	if (ok) passed++; else failed++;
	fflush(stdout);
}
static double now(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}
static struct timespec in(double s) {
	struct timespec t;
	clock_gettime(CLOCK_REALTIME, &t);
	long long ns = t.tv_sec * 1000000000ll + t.tv_nsec + (long long)(s * 1e9);
	return (struct timespec){ ns / 1000000000, ns % 1000000000 };
}
static volatile int g_n, g_code, g_value, g_pid, g_thread;
static void on_info(int sig, siginfo_t *si, void *uc) {
	(void)sig; (void)uc;
	g_code = si->si_code; g_value = si->si_value.sival_int; g_pid = si->si_pid;
	g_n++;
}
static void on_thread(union sigval v) { g_value = v.sival_int; __atomic_add_fetch(&g_thread, 1, __ATOMIC_SEQ_CST); }
static void catch(int sig, int flags) {
	struct sigaction a = { .sa_sigaction = on_info, .sa_flags = SA_SIGINFO | flags };
	sigaction(sig, &a, NULL);
	g_n = g_code = g_value = g_pid = 0;
}
static int wait_for(volatile int *v, int n, double s) {
	for (double end = now() + s; *v < n && now() < end;) usleep(2000);
	return *v >= n;
}

static void queues(void) {
	char b[64];
	unsigned prio = 9;
	struct mq_attr a = { .mq_maxmsg = 3, .mq_msgsize = 16 }, is;
	mq_unlink("/ipctest");
	mqd_t q = mq_open("/ipctest", O_RDWR | O_CREAT | O_EXCL, 0600, &a);
	check("mq_open makes one", q != (mqd_t)-1);
	check("O_EXCL: there is one", mq_open("/ipctest", O_RDWR | O_CREAT | O_EXCL, 0600, &a) == (mqd_t)-1 && errno == EEXIST);
	check("mq_getattr", mq_getattr(q, &is) == 0 && is.mq_maxmsg == 3 && is.mq_msgsize == 16 && is.mq_curmsgs == 0 && is.mq_flags == 0);
	check("three messages", !mq_send(q, "low", 3, 1) && !mq_send(q, "high", 4, 7) && !mq_send(q, "low2", 5, 1));
	struct timespec t = in(0.05);
	double t0 = now();
	check("full: mq_timedsend gives up in time", mq_timedsend(q, "x", 1, 0, &t) < 0 && errno == ETIMEDOUT && now() - t0 > 0.03);
	check("too long: EMSGSIZE", mq_send(q, "12345678901234567", 17, 0) < 0 && errno == EMSGSIZE);
	check("the most urgent first", mq_receive(q, b, sizeof(b), &prio) == 4 && prio == 7 && !memcmp(b, "high", 4));
	check("then the oldest", mq_receive(q, b, sizeof(b), &prio) == 3 && prio == 1 && !memcmp(b, "low", 3));
	check("a small buffer: EMSGSIZE", mq_receive(q, b, 15, NULL) < 0 && errno == EMSGSIZE);
	check("the last", mq_receive(q, b, sizeof(b), NULL) == 5);
	struct mq_attr nb = { .mq_flags = O_NONBLOCK };
	check("O_NONBLOCK: EAGAIN", !mq_setattr(q, &nb, NULL) && mq_receive(q, b, sizeof(b), NULL) < 0 && errno == EAGAIN);
	nb.mq_flags = 0;
	mq_setattr(q, &nb, &is);
	check("mq_setattr says what it was", is.mq_flags == O_NONBLOCK);
	/* another process sends */
	pid_t pid = fork();
	if (!pid) {
		usleep(50000);
		mqd_t w = mq_open("/ipctest", O_WRONLY);
		_exit(w == (mqd_t)-1 || mq_send(w, "child", 5, 3) || mq_receive(w, b, sizeof(b), NULL) != -1 || errno != EBADF);
	}
	int st;
	check("a message from another process", mq_receive(q, b, sizeof(b), &prio) == 5 && prio == 3 && !memcmp(b, "child", 5));
	waitpid(pid, &st, 0);
	check("which can only write", st == 0);
	/* told of a message: a signal, then a thread */
	catch(SIGUSR1, 0);
	struct sigevent ev = { .sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGUSR1, .sigev_value.sival_int = 77 };
	check("mq_notify", mq_notify(q, &ev) == 0);
	check("one at a time: EBUSY", mq_notify(q, &ev) < 0 && errno == EBUSY);
	mq_send(q, "n", 1, 0);
	check("a signal says a message is there", wait_for(&g_n, 1, 2) && g_code == SI_MESGQ && g_value == 77 && g_pid == getpid());
	mq_receive(q, b, sizeof(b), NULL);
	g_thread = 0;
	struct sigevent et = { .sigev_notify = SIGEV_THREAD, .sigev_value.sival_int = 88 };
	et.sigev_notify_function = on_thread;
	check("mq_notify with a thread", mq_notify(q, &et) == 0);
	mq_send(q, "n", 1, 0);
	check("its function is called", wait_for(&g_thread, 1, 2) && g_value == 88);
	check("taken back", mq_notify(q, &ev) == 0 && mq_notify(q, NULL) == 0);
	struct pollfd p = { q, POLLIN, 0 };
	check("poll knows it can be read", poll(&p, 1, 0) == 1 && p.revents == POLLIN);
	check("mq_unlink", !mq_unlink("/ipctest") && mq_unlink("/ipctest") < 0 && errno == ENOENT);
	check("still usable, until it is closed", mq_receive(q, b, sizeof(b), NULL) == 1 && !mq_close(q) && mq_close(q) < 0 && errno == EBADF);
	int fd = open("/dev/null", O_RDWR);
	check("mq_close of a file: EBADF", mq_close(fd) < 0 && errno == EBADF && close(fd) == 0);
}

union semun { int val; struct semid_ds *buf; unsigned short *array; };
static void sysv(void) {
	int st;
	struct { long type; char t[32]; } m = { 5, "five" };
	int q = msgget(IPC_PRIVATE, 0600 | IPC_CREAT);
	check("msgget", q >= 0);
	check("msgsnd", !msgsnd(q, &m, 5, 0) && (m.type = 2, strcpy(m.t, "two"), !msgsnd(q, &m, 4, 0)));
	struct msqid_ds md;
	check("msgctl IPC_STAT", !msgctl(q, IPC_STAT, &md) && md.msg_qnum == 2 && md.msg_cbytes == 9 && md.msg_lspid == getpid() && (md.msg_perm.mode & 0777) == 0600 && md.msg_perm.uid == geteuid());
	check("msgrcv of a type", msgrcv(q, &m, sizeof(m.t), 2, 0) == 4 && m.type == 2 && !strcmp(m.t, "two"));
	check("none of that type: ENOMSG", msgrcv(q, &m, sizeof(m.t), 2, IPC_NOWAIT) < 0 && errno == ENOMSG);
	check("too long: E2BIG", msgrcv(q, &m, 2, 0, 0) < 0 && errno == E2BIG);
	check("MSG_NOERROR cuts it", msgrcv(q, &m, 2, 0, MSG_NOERROR) == 2 && m.type == 5);
	pid_t pid = fork();
	if (!pid) _exit(!(msgrcv(q, &m, sizeof(m.t), 0, 0) < 0 && errno == EIDRM));
	usleep(80000);
	check("IPC_RMID", !msgctl(q, IPC_RMID, NULL));
	waitpid(pid, &st, 0);
	check("who waits for it: EIDRM", st == 0);
	check("gone: EINVAL", msgsnd(q, &m, 1, 0) < 0 && errno == EINVAL);

	key_t key = ftok("/", 'i');
	int s = semget(key, 3, 0600 | IPC_CREAT);
	unsigned short v[3] = { 1, 0, 4 };
	union semun u = { .array = v };
	check("semget, SETALL", s >= 0 && !semctl(s, 0, SETALL, u));
	check("the same key, the same set", semget(key, 0, 0) == s && semget(key, 3, IPC_CREAT | IPC_EXCL) < 0 && errno == EEXIST);
	struct sembuf two[2] = { { 0, -1, 0 }, { 1, -1, IPC_NOWAIT } };
	check("all or nothing", semop(s, two, 2) < 0 && errno == EAGAIN && semctl(s, 0, GETVAL) == 1);
	struct timespec sh = { 0, 40000000 };
	struct sembuf dn = { 1, -1, 0 }, up = { 1, 1, 0 };
	double t0 = now();
	check("semtimedop gives up in time", semtimedop(s, &dn, 1, &sh) < 0 && errno == EAGAIN && now() - t0 > 0.03);
	if (!(pid = fork())) _exit(semop(s, &dn, 1) != 0);
	for (t0 = now(); semctl(s, 1, GETNCNT) != 1 && now() - t0 < 2;) usleep(2000);
	check("GETNCNT counts who waits", semctl(s, 1, GETNCNT) == 1);
	semop(s, &up, 1);
	waitpid(pid, &st, 0);
	check("semop wakes it", st == 0 && semctl(s, 1, GETVAL) == 0 && semctl(s, 1, GETPID) == pid);
	struct sembuf un = { 2, -3, SEM_UNDO };
	if (!(pid = fork())) _exit(semop(s, &un, 1) != 0);
	waitpid(pid, &st, 0);
	check("SEM_UNDO gives back what a process that ends had", st == 0 && semctl(s, 2, GETVAL) == 4);
	struct semid_ds sd;
	u.buf = &sd;
	check("semctl IPC_STAT", !semctl(s, 0, IPC_STAT, u) && sd.sem_nsems == 3 && sd.sem_otime && sd.sem_perm.cuid == geteuid());
	check("a set removed", !semctl(s, 0, IPC_RMID) && semctl(s, 0, GETVAL) < 0 && errno == EINVAL);

	int h = shmget(IPC_PRIVATE, 10000, 0600 | IPC_CREAT);
	int *p = shmat(h, NULL, 0);
	check("shmget, shmat", h >= 0 && p != (void *)-1 && p[0] == 0 && p[2499] == 0);
	if (p == (void *)-1) return;
	if (!(pid = fork())) {
		int *o = shmat(h, NULL, SHM_RDONLY);
		p[1] = 42;
		_exit(o == (void *)-1 || o == p || o[1] != 42 || shmdt(o) || shmdt(o) != -1);
	}
	waitpid(pid, &st, 0);
	check("shared with another process", st == 0 && p[1] == 42);
	struct shmid_ds hd;
	check("shmctl IPC_STAT", !shmctl(h, IPC_STAT, &hd) && hd.shm_segsz == 10000 && hd.shm_nattch == 1 && hd.shm_cpid == getpid());
	check("removed, it stays while it is mapped", !shmctl(h, IPC_RMID, NULL) && (p[2] = 7, p[2] == 7) && !shmdt(p) && shmat(h, NULL, 0) == (void *)-1);
}

static void signals(void) {
	sigset_t set, old;
	siginfo_t si;
	sigemptyset(&set);
	sigaddset(&set, SIGRTMIN);
	sigaddset(&set, SIGRTMIN + 1);
	sigprocmask(SIG_BLOCK, &set, &old);
	for (int i = 0; i < 3; i++) sigqueue(getpid(), SIGRTMIN + 1, (union sigval){ .sival_int = 10 + i });
	sigqueue(getpid(), SIGRTMIN, (union sigval){ .sival_int = 5 });
	int ok = sigwaitinfo(&set, &si) == SIGRTMIN && si.si_value.sival_int == 5 && si.si_code == SI_QUEUE && si.si_pid == getpid() && si.si_uid == getuid();
	check("sigqueue: the lowest signal first, with who sent it", ok);
	for (int i = 0; i < 3; i++) ok = ok && sigwaitinfo(&set, &si) == SIGRTMIN + 1 && si.si_value.sival_int == 10 + i;
	check("real-time signals are kept, in order", ok);
	struct timespec t = { 0, 40000000 };
	double t0 = now();
	check("sigtimedwait gives up in time", sigtimedwait(&set, &si, &t) < 0 && errno == EAGAIN && now() - t0 > 0.03);
	pid_t pid = fork();
	if (!pid) { usleep(30000); _exit(sigqueue(getppid(), SIGRTMIN, (union sigval){ .sival_int = 6 }) != 0); }
	int st;
	check("sigwaitinfo waits for another process", sigwaitinfo(&set, &si) == SIGRTMIN && si.si_pid == pid && si.si_value.sival_int == 6);
	waitpid(pid, &st, 0);
	int sig = 0;
	kill(getpid(), SIGRTMIN);
	check("sigwait", sigwait(&set, &sig) == 0 && sig == SIGRTMIN);
	sigprocmask(SIG_SETMASK, &old, NULL);
	catch(SIGCHLD, 0);
	if (!(pid = fork())) _exit(3);
	check("SIGCHLD says who ended", wait_for(&g_n, 1, 2) && g_code == CLD_EXITED && g_pid == pid && waitpid(pid, &st, 0) == pid);
	signal(SIGCHLD, SIG_DFL);
	catch(SIGUSR2, 0);
	check("kill is SI_USER", !kill(getpid(), SIGUSR2) && g_n == 1 && g_code == SI_USER && g_pid == getpid());
	check("no such signal, no such process", sigqueue(getpid(), 200, (union sigval){ 0 }) < 0 && errno == EINVAL && sigqueue(0x3FFFFFF0, 0, (union sigval){ 0 }) < 0 && errno == ESRCH);
}

static void timers(void) {
	timer_t a, b, c;
	struct itimerspec t = { .it_value = { 0, 30000000 } }, is;
	struct sigevent ev = { .sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGRTMIN + 2, .sigev_value.sival_int = 31 };
	catch(SIGRTMIN + 2, 0);
	check("timer_create, twice", !timer_create(CLOCK_MONOTONIC, &ev, &a) && (ev.sigev_value.sival_int = 32, ev.sigev_signo = SIGRTMIN + 3, !timer_create(CLOCK_REALTIME, &ev, &b)));
	check("not set: 0", !timer_gettime(a, &is) && !is.it_value.tv_sec && !is.it_value.tv_nsec);
	double t0 = now();
	timer_settime(a, 0, &t, NULL);
	check("it goes off once, in time", wait_for(&g_n, 1, 2) && now() - t0 > 0.029 && g_code == SI_TIMER && g_value == 31);
	usleep(50000);
	check("and only once", g_n == 1);
	catch(SIGRTMIN + 3, 0);
	t.it_interval.tv_nsec = 20000000;
	timer_settime(b, 0, &t, NULL);
	check("one that repeats", wait_for(&g_n, 4, 3) && g_value == 32);
	check("timer_gettime", !timer_gettime(b, &is) && is.it_interval.tv_nsec == 20000000 && is.it_value.tv_nsec > 0 && is.it_value.tv_nsec <= 20000000);
	/* nobody takes the signal for a while: the others are counted */
	sigset_t set, old;
	siginfo_t si;
	sigemptyset(&set);
	sigaddset(&set, SIGRTMIN + 3);
	sigprocmask(SIG_BLOCK, &set, &old);
	usleep(150000);
	int ok = sigwaitinfo(&set, &si) == SIGRTMIN + 3, over = timer_getoverrun(b);
	check("overruns are counted", ok && over >= 3 && over <= 40);
	t = (struct itimerspec){ 0 };
	check("stopped, it says what was left", !timer_settime(b, 0, &t, &is) && is.it_interval.tv_nsec == 20000000);
	while (sigtimedwait(&set, &si, &(struct timespec){ 0, 0 }) > 0);
	sigprocmask(SIG_SETMASK, &old, NULL);
	check("timer_delete", !timer_delete(a) && !timer_delete(b) && timer_delete(b) < 0 && errno == EINVAL);
	struct sigevent et = { .sigev_notify = SIGEV_THREAD, .sigev_value.sival_int = 55 };
	et.sigev_notify_function = on_thread;
	g_thread = g_value = 0;
	check("a timer that calls a function", !timer_create(CLOCK_MONOTONIC, &et, &c));
	struct timespec at;
	clock_gettime(CLOCK_MONOTONIC, &at);
	at.tv_nsec += 30000000;
	if (at.tv_nsec >= 1000000000) { at.tv_sec++; at.tv_nsec -= 1000000000; }
	t = (struct itimerspec){ .it_value = at, .it_interval = { 0, 10000000 } };
	check("at a time of the clock", !timer_settime(c, TIMER_ABSTIME, &t, NULL) && wait_for(&g_thread, 3, 3) && g_value == 55);
	timer_delete(c);
	usleep(40000);
	int n = g_thread;
	usleep(60000);
	check("deleted, it calls no more", g_thread == n);
	catch(SIGVTALRM, 0);
	struct itimerval v = { .it_value = { 0, 20000 } };
	check("setitimer on processor time", !setitimer(ITIMER_VIRTUAL, &v, NULL));
	usleep(60000);
	int idle = g_n;
	for (double end = now() + 5; !g_n && now() < end;);
	check("goes off as the program works, not as it sleeps", !idle && g_n == 1);
}

static void aio(void) {
	char name[] = "/tmp/ipctest.aioXXXXXX", a[8] = "", b[8] = "";
	int fd = mkstemp(name);
	unlink(name);
	struct aiocb w = { .aio_fildes = fd, .aio_buf = "abcdefgh", .aio_nbytes = 8, .aio_offset = 4 };
	w.aio_sigevent.sigev_notify = SIGEV_SIGNAL;
	w.aio_sigevent.sigev_signo = SIGRTMIN + 4;
	w.aio_sigevent.sigev_value.sival_int = 66;
	catch(SIGRTMIN + 4, 0);
	check("aio_write", aio_write(&w) == 0);
	const struct aiocb *one[1] = { &w };
	while (aio_error(&w) == EINPROGRESS) aio_suspend(one, 1, NULL);
	check("done, and says so", aio_error(&w) == 0 && aio_return(&w) == 8 && wait_for(&g_n, 1, 2) && g_code == SI_ASYNCIO && g_value == 66);
	struct aiocb r1 = { .aio_fildes = fd, .aio_buf = a, .aio_nbytes = 4, .aio_offset = 4, .aio_lio_opcode = LIO_READ };
	struct aiocb r2 = { .aio_fildes = fd, .aio_buf = b, .aio_nbytes = 4, .aio_offset = 8, .aio_lio_opcode = LIO_READ };
	r1.aio_sigevent.sigev_notify = r2.aio_sigevent.sigev_notify = SIGEV_NONE;
	struct aiocb *l[3] = { &r1, NULL, &r2 };
	check("lio_listio", !lio_listio(LIO_WAIT, l, 3, NULL) && !memcmp(a, "abcd", 4) && !memcmp(b, "efgh", 4) && aio_return(&r2) == 4);
	struct aiocb f = { .aio_fildes = fd };
	f.aio_sigevent.sigev_notify = SIGEV_NONE;
	check("aio_fsync", !aio_fsync(O_SYNC, &f));
	while (aio_error(&f) == EINPROGRESS) usleep(1000);
	check("aio_cancel: all done", aio_cancel(fd, NULL) == AIO_ALLDONE && aio_return(&f) == 0);
	int p[2];
	if (pipe(p)) return;
	struct aiocb pr = { .aio_fildes = p[0], .aio_buf = a, .aio_nbytes = 8 };
	pr.aio_sigevent.sigev_notify = SIGEV_NONE;
	const struct aiocb *lp[1] = { &pr };
	struct timespec t = { 0, 40000000 };
	check("a pipe with nothing in it: aio_suspend gives up in time", !aio_read(&pr) && aio_suspend(lp, 1, &t) < 0 && errno == EAGAIN && aio_error(&pr) == EINPROGRESS);
	write(p[1], "xy", 2);
	check("until something is", !aio_suspend(lp, 1, NULL) && aio_return(&pr) == 2 && a[0] == 'x');
	struct aiocb bad = { .aio_fildes = p[1], .aio_buf = a, .aio_nbytes = 8 };
	check("a descriptor that is not for reading", aio_read(&bad) < 0 ? errno == EBADF : (usleep(20000), aio_error(&bad) == EBADF));
	close(p[0]); close(p[1]); close(fd);
}

#if HAS_XSI
static void be(FILE *f, unsigned v) { for (int i = 24; i >= 0; i -= 8) fputc((int)(v >> i & 255), f); }
static void xsi(void) {
	/* a catalogue as gencat writes it: set 1: 1 "one", 5 "five"; set 3: 2 "x" */
	FILE *f = fopen("/tmp/ipctest.cat", "w");
	be(f, 0xff88ff89u); be(f, 2); be(f, 24 + 36 + 11); be(f, 24); be(f, 60);
	be(f, 1); be(f, 2); be(f, 0);  be(f, 3); be(f, 1); be(f, 2);
	be(f, 1); be(f, 4); be(f, 0);  be(f, 5); be(f, 5); be(f, 4);  be(f, 2); be(f, 2); be(f, 9);
	fwrite("one\0five\0x", 1, 11, f);
	fclose(f);
	nl_catd c = catopen("/tmp/ipctest.cat", 0);
	check("catopen, catgets", c != (nl_catd)-1 && !strcmp(catgets(c, 1, 5, "-"), "five") && !strcmp(catgets(c, 3, 2, "-"), "x"));
	errno = 0;
	check("no such message: the other text", !strcmp(catgets(c, 1, 2, "-"), "-") && errno == ENOMSG && !strcmp(catgets(c, 2, 1, "+"), "+"));
	check("catclose", !catclose(c) && catopen("no such catalogue", 0) == (nl_catd)-1);
	setenv("NLSPATH", "/nowhere/%N:/tmp/%N.cat", 1);
	c = catopen("ipctest", NL_CAT_LOCALE);
	check("found by NLSPATH", c != (nl_catd)-1 && !strcmp(catgets(c, 1, 1, "-"), "one"));
	if (c != (nl_catd)-1) catclose(c);
	unlink("/tmp/ipctest.cat");

	const char *k = crypt("Hello world!", "$6$saltstring");
	check("crypt, SHA-512", k && !strcmp(k, "$6$saltstring$svn8UoSVapNtMuq1ukKS4tPQd8iKwSMHWjl/O817G3uBnIFNjnQJuesI68u4OTLiBFdcbYEdFCoEOfaS35inz1"));
	k = crypt("Hello world!", "$5$saltstring");
	check("crypt, SHA-256", k && !strcmp(k, "$5$saltstring$5B8vYYiY.CVt1RlTTf8KbXBH3hsxY/GNooZaBBGWEc5"));

	unlink("/tmp/ipctest.pag"); unlink("/tmp/ipctest.dir");
	DBM *d = dbm_open("/tmp/ipctest", O_RDWR | O_CREAT, 0600);
	int ok = d != NULL, n = 0;
	char kb[16], vb[32];
	for (int i = 0; i < 300 && ok; i++)
		ok = !dbm_store(d, (datum){ kb, (size_t)sprintf(kb, "k%d", i) }, (datum){ vb, (size_t)sprintf(vb, "value %d", i * i) }, DBM_INSERT);
	ok = ok && dbm_store(d, (datum){ "k7", 2 }, (datum){ "no", 2 }, DBM_INSERT) == 1 && !dbm_store(d, (datum){ "k7", 2 }, (datum){ "yes", 3 }, DBM_REPLACE) && !dbm_delete(d, (datum){ "k8", 2 });
	if (d) dbm_close(d);
	d = dbm_open("/tmp/ipctest", O_RDONLY, 0);
	datum r = d ? dbm_fetch(d, (datum){ "k7", 2 }) : (datum){ 0 };
	check("ndbm: a datum for each key", ok && r.dsize == 3 && !memcmp(r.dptr, "yes", 3) && !dbm_fetch(d, (datum){ "k8", 2 }).dptr);
	if (d) for (r = dbm_firstkey(d); r.dptr; r = dbm_nextkey(d)) n++;
	check("ndbm: all of them, one after another", n == 299);
	if (d) dbm_close(d);
	unlink("/tmp/ipctest.pag"); unlink("/tmp/ipctest.dir");

	wchar_t *w = NULL;
	size_t wn = 0;
	f = open_wmemstream(&w, &wn);
	check("open_wmemstream", f && fwprintf(f, L"h\u00e9llo %d", 5) == 7 && !fflush(f) && wn == 7 && !wcscmp(w, L"h\u00e9llo 5") && !fclose(f));
	free(w);
	setenv("MSGVERB", "severity:text", 1);
	int keep = dup(2), p[2];
	char out[100] = "";
	if (!pipe(p)) {
		dup2(p[1], 2);
		int m = fmtmsg(MM_PRINT, "UX:test", MM_WARNING, "careful", "do nothing", "UX:test:1");
		dup2(keep, 2);
		close(p[1]);
		read(p[0], out, sizeof(out) - 1);
		close(p[0]);
		check("fmtmsg", m == MM_OK && !strcmp(out, "WARNING: careful\n"));
	}
	close(keep);
	f = fopen("/tmp/ipctest.date", "w");
	fputs("%Y-%m-%d %H:%M\n%d/%m/%y\n", f);
	fclose(f);
	setenv("DATEMSK", "/tmp/ipctest.date", 1);
	struct tm *t = getdate("2027-02-03 04:05");
	check("getdate", t && t->tm_year == 127 && t->tm_mon == 1 && t->tm_mday == 3 && t->tm_hour == 4 && t->tm_min == 5 && t->tm_wday == 3);
	check("getdate: no such form, no such day", !getdate("tomorrow") && getdate_err == 7 && !getdate("31/02/27"));
	unlink("/tmp/ipctest.date");
	check("ulimit", ulimit(UL_GETFSIZE) > 0);
}
#else
static void xsi(void) { }
#endif

static void old_signals(void) {
	catch(SIGUSR1, 0);
	check("sighold, sigrelse", !sighold(SIGUSR1) && !raise(SIGUSR1) && !g_n && !sigrelse(SIGUSR1) && g_n == 1);
	check("sigset", sigset(SIGUSR1, SIG_HOLD) == (void (*)(int))on_info && sigset(SIGUSR1, SIG_IGN) == SIG_HOLD && !raise(SIGUSR1) && sigset(SIGUSR1, SIG_DFL) == SIG_IGN);
	struct timespec t = { 0, 0 };
	check("sched_rr_get_interval, timespec_getres", !sched_rr_get_interval(0, &t) && t.tv_sec + t.tv_nsec > 0 && timespec_getres(&t, TIME_UTC) == TIME_UTC && t.tv_nsec > 0);
}

/* touches p: 0, or the signal that gave */
static sigjmp_buf g_back;
static volatile int g_sig;
static void on_fault(int sig, siginfo_t *si, void *uc) { (void)uc; g_sig = sig; g_code = si->si_code; siglongjmp(g_back, 1); }
static int touch(volatile char *p, int write) {
	struct sigaction a = { .sa_sigaction = on_fault, .sa_flags = SA_SIGINFO }, bus, segv;
	sigaction(SIGBUS, &a, &bus);
	sigaction(SIGSEGV, &a, &segv);
	g_sig = 0;
	if (!sigsetjmp(g_back, 1)) { if (write) *p = 'w'; else (void)*p; }
	sigaction(SIGBUS, &bus, NULL);
	sigaction(SIGSEGV, &segv, NULL);
	return g_sig;
}
static int after(struct timespec a, struct timespec b) { return a.tv_sec > b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec > b.tv_nsec); }
static void maps(void) {
	enum { PG = 4096 };
	char name[] = "/tmp/ipctest.XXXXXX", b[PG + 100];
	int fd = mkstemp(name);
	memset(b, 'a', sizeof b);
	check("a file of a page and a bit", fd >= 0 && write(fd, b, sizeof b) == sizeof b);
	char *p = mmap(NULL, 5 * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	check("mapped shared, five pages of it", p != MAP_FAILED);
	if (p == MAP_FAILED) return;
	check("its last page: the rest is zeros", p[PG + 99] == 'a' && !p[PG + 100] && !p[2 * PG - 1]);
	check("past it: SIGBUS, BUS_ADRERR", touch(p + 2 * PG, 0) == SIGBUS && g_code == BUS_ADRERR && touch(p + 4 * PG, 1) == SIGBUS);
	char *none = mmap(NULL, 3 * PG, PROT_NONE, MAP_SHARED, fd, 0);
	check("PROT_NONE past it: SIGSEGV all the same", none != MAP_FAILED && touch(none + 2 * PG, 0) == SIGSEGV && touch(none + 2 * PG, 1) == SIGSEGV && touch(none, 0) == SIGSEGV);
	munmap(none, 3 * PG);
	check("ftruncate: longer, and it is there", !ftruncate(fd, 3 * PG + 10) && !touch(p + 3 * PG, 1) && p[3 * PG] == 'w' && touch(p + 4 * PG, 0) == SIGBUS);
	check("and in the file", pread(fd, b, 1, 3 * PG) == 1 && b[0] == 'w');
	pid_t c = fork();
	if (!c) { p[1] = 'c'; _exit(touch(p + 4 * PG, 0) == SIGBUS ? 5 : 6); }
	int st = 0;
	waitpid(c, &st, 0);
	check("a child has it as it was", WIFEXITED(st) && WEXITSTATUS(st) == 5 && p[1] == 'c');
	check("write(2) past the end too", pwrite(fd, "z", 1, 4 * PG) == 1 && !touch(p + 4 * PG, 0) && p[4 * PG] == 'z');
	check("munmap", !munmap(p, 5 * PG) && touch(p, 0) == SIGSEGV);
	p = mmap(NULL, PG, PROT_NONE, MAP_SHARED, fd, 0);
	check("PROT_NONE: SIGSEGV", p != MAP_FAILED && touch(p, 0) == SIGSEGV && g_code == SEGV_ACCERR);
	check("mprotect: readable", !mprotect(p, PG, PROT_READ) && !touch(p, 0) && touch(p, 1) == SIGSEGV);
	munmap(p, PG);
	c = fork();
	if (!c) { char *q = mmap(NULL, PG, PROT_READ, MAP_SHARED, fd, 64 * PG); if (q != MAP_FAILED) (void)*(volatile char *)q; _exit(0); }
	waitpid(c, &st, 0);
	check("without a handler: killed by SIGBUS", WIFSIGNALED(st) && WTERMSIG(st) == SIGBUS);

	struct stat s0, s1, s2, s3;
	fstat(fd, &s0);
	usleep(20000);
	fchmod(fd, 0640);
	fstat(fd, &s1);
	check("chmod: the date of its change, not of its data's", after(s1.st_ctim, s0.st_ctim) && !after(s1.st_mtim, s0.st_mtim));
	usleep(20000);
	p = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	p[0] = 'q';
	msync(p, PG, MS_SYNC);
	fstat(fd, &s2);
	check("written through a mapping: both", after(s2.st_ctim, s1.st_ctim) && after(s2.st_mtim, s1.st_mtim));
	munmap(p, PG);
	usleep(20000);
	(void)!pread(fd, b, 1, 0);
	fstat(fd, &s3);
	check("read: neither", !after(s3.st_ctim, s2.st_ctim) && !after(s3.st_mtim, s2.st_mtim));
#ifdef STATX_BTIME
	struct statx x;
	if (!statx(AT_FDCWD, name, 0, STATX_BASIC_STATS | STATX_BTIME, &x) && (x.stx_mask & STATX_BTIME))
		check("statx: when it was made", x.stx_btime.tv_sec && x.stx_btime.tv_sec <= s0.st_ctim.tv_sec && x.stx_ctime.tv_sec == s3.st_ctim.tv_sec);
#endif
	close(fd);
	unlink(name);

	fd = shm_open("/ipctest-past", O_CREAT | O_RDWR, 0600);
	shm_unlink("/ipctest-past");
	check("shared memory of a page", fd >= 0 && !ftruncate(fd, PG));
	p = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	check("two of it: SIGBUS in the second", p != MAP_FAILED && !touch(p, 1) && touch(p + PG, 1) == SIGBUS);
	check("until it is longer", p != MAP_FAILED && !ftruncate(fd, 2 * PG) && !touch(p + PG, 1) && p[PG] == 'w');
	munmap(p, 2 * PG);
	close(fd);
	int e[2];
	check("a pipe cannot be mapped: ENODEV", !pipe(e) && mmap(NULL, PG, PROT_READ, MAP_SHARED, e[0], 0) == MAP_FAILED && errno == ENODEV &&
	                                         mmap(NULL, PG, PROT_READ, MAP_PRIVATE, e[0], 0) == MAP_FAILED && errno == ENODEV);
	close(e[0]);
	close(e[1]);
}

static void children(void) {
	int st = 0;
	catch(SIGCHLD, SA_NOCLDSTOP);
	pid_t c = fork();
	if (!c) for (;;) pause();
	kill(c, SIGSTOP);
	check("SA_NOCLDSTOP: waitpid says it stopped", waitpid(c, &st, WUNTRACED) == c && WIFSTOPPED(st));
	kill(c, SIGCONT);
	check("... and that it goes on", waitpid(c, &st, WCONTINUED) == c && WIFCONTINUED(st));
	usleep(50000);
	check("... no SIGCHLD for either", !g_n);
	kill(c, SIGKILL);
	check("... but one for its end", waitpid(c, &st, 0) == c && wait_for(&g_n, 1, 2) && g_code == CLD_KILLED);
	catch(SIGCHLD, 0);
	c = fork();
	if (!c) for (;;) pause();
	kill(c, SIGSTOP);
	check("without it: SIGCHLD, CLD_STOPPED", wait_for(&g_n, 1, 2) && g_code == CLD_STOPPED);
	kill(c, SIGKILL);
	while (waitpid(c, &st, 0) < 0 && errno == EINTR);
	catch(SIGCHLD, SA_NOCLDWAIT | SA_RESTART);
	c = fork();
	if (!c) { usleep(30000); _exit(3); }
	errno = 0;
	check("SA_NOCLDWAIT: nothing to wait for", wait(&st) == -1 && errno == ECHILD);
	signal(SIGCHLD, SIG_DFL);
	c = fork();
	if (!c) _exit(4);
	check("SIGCHLD as at first: waited for", waitpid(c, &st, 0) == c && WEXITSTATUS(st) == 4);
}

/* what a thread was cancelled in */
static int g_pipe[2];
static volatile int g_in, g_clean;
static sem_t g_sem;
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_c = PTHREAD_COND_INITIALIZER;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static void cleaned(void *a) { (void)a; g_clean++; }
static void unlocked(void *a) { (void)a; g_clean += pthread_mutex_unlock(&g_m) == 0; }
static void once_slow(void) { g_in = 1; if (!g_clean) pause(); }
static void *stuck(void *how) {
	char ch;
	struct timespec t = in(60);
	pthread_cleanup_push(cleaned, NULL);
	switch ((int)(intptr_t)how) {
	case 0: g_in = 1; (void)!read(g_pipe[0], &ch, 1); break;
	case 1: g_in = 1; pause(); break;
	case 2: g_in = 1; sem_wait(&g_sem); break;
	case 3: g_in = 1; sem_timedwait(&g_sem, &t); break;
	case 4: g_in = 1; sleep(60); break;
	case 5: { struct pollfd f = { g_pipe[0], POLLIN, 0 }; g_in = 1; poll(&f, 1, 60000); break; }
	case 6: g_in = 1; for (;;) pthread_testcancel(); break;
	case 7:
		pthread_mutex_lock(&g_m);
		pthread_cleanup_push(unlocked, NULL);
		g_in = 1;
		for (;;) pthread_cond_wait(&g_c, &g_m);
		pthread_cleanup_pop(0);
		break;
	case 8: pthread_once(&g_once, once_slow); break;
	}
	pthread_cleanup_pop(0);
	return NULL;
}
static void *stays(void *a) {
	int was;
	(void)a;
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &was);
	g_in = 1;
	usleep(150000);
	g_in = 2;
	pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &was);
	pthread_testcancel();
	g_in = 3;
	return NULL;
}
static void cancelling(void) {
	static const char *const WHAT[] = { "cancelled in read", "in pause", "in sem_wait", "in sem_timedwait", "in sleep", "in poll", "by pthread_testcancel",
	                                    "in pthread_cond_wait, the mutex its own again", "in pthread_once" };
	pthread_t t;
	void *r;
	check("a pipe", !pipe(g_pipe) && !sem_init(&g_sem, 0, 0));
	for (int i = 0; i < 9; i++) {
		g_in = g_clean = 0;
		r = NULL;
		pthread_create(&t, NULL, stuck, (void *)(intptr_t)i);
		wait_for(&g_in, 1, 5);
		usleep(20000);
		pthread_cancel(t);
		pthread_join(t, &r);
		check(WHAT[i], r == PTHREAD_CANCELED && g_clean == (i == 7 ? 2 : 1));
	}
	check("... then once again, as if never begun", !pthread_once(&g_once, once_slow) && !pthread_mutex_trylock(&g_m) && !pthread_mutex_unlock(&g_m));
	g_in = 0;
	pthread_create(&t, NULL, stays, NULL);
	wait_for(&g_in, 1, 5);
	pthread_cancel(t);
	pthread_join(t, &r);
	check("PTHREAD_CANCEL_DISABLE: not before it says so", r == PTHREAD_CANCELED && g_in == 2);
	close(g_pipe[0]);
	close(g_pipe[1]);
}

/* registers in use when a signal comes: the handler's own work with them is not seen after it */
static volatile int g_wide;
__attribute__((target("avx"))) static void clobbers(int sig) {
	(void)sig;
	__asm__ volatile("vxorps %%ymm6, %%ymm6, %%ymm6; vcmptrueps %%ymm6, %%ymm6, %%ymm7; vzeroupper" ::: "xmm6", "xmm7");
	g_wide = 1;
}
static void alarm_in(int ms) {
	struct itimerval v = { { 0, 0 }, { 0, ms * 1000 } };
	signal(SIGALRM, clobbers);
	setitimer(ITIMER_REAL, &v, NULL);
}
__attribute__((target("avx"))) static int wide_kept(void) {
	static const unsigned in[8] = { 1, 22, 333, 4444, 55555, 666666, 7777777, 88888888 };
	unsigned a[8], b[8];
	g_wide = 0;
	alarm_in(30);
	__asm__ volatile("vmovups %2, %%ymm6; vmovups %2, %%ymm7; 1: cmpl $0, %3; je 1b; vmovups %%ymm6, %0; vmovups %%ymm7, %1; vzeroupper"
		: "=m"(a), "=m"(b) : "m"(in), "m"(g_wide) : "xmm6", "xmm7", "cc");
	return !memcmp(a, in, sizeof in) && !memcmp(b, in, sizeof in);
}

static void at_the_end(void) { _exit(g_clean == 1 ? 7 : 8); }
static void *last(void *a) { (void)a; usleep(100000); g_clean++; return NULL; }
static void *deep(void *a) { volatile char b[9000]; memset((char *)b, 1, sizeof b); (void)a; return b[8999] ? (void *)1 : NULL; }

static void threads(void) {
	int st = 0;
	signal(SIGCHLD, SIG_DFL);
	g_clean = 0;
	fflush(stdout);
	pid_t c = fork();
	if (!c) {
		pthread_t t;
		atexit(at_the_end);
		if (pthread_create(&t, NULL, last, NULL)) _exit(9);
		pthread_exit(NULL);
	}
	if (__builtin_cpu_supports("avx")) {
		check("a handler that uses AVX: the registers are as before it", wide_kept());
		stack_t alt = { .ss_sp = malloc(MINSIGSTKSZ), .ss_size = MINSIGSTKSZ }, none = { .ss_flags = SS_DISABLE };
		check("... and once more", wide_kept());
		sigaltstack(&alt, NULL);
		check("... an alternate stack does not change it", wide_kept());
		sigaltstack(&none, NULL);
		free(alt.ss_sp);
	}
	check("the last thread ends: atexit()'s functions run", waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 7);

	pthread_attr_t a;
	pthread_t t;
	void *r = NULL;
	size_t n = 0;
	pthread_attr_init(&a);
	check("a thread with PTHREAD_STACK_MIN", !pthread_attr_setstacksize(&a, PTHREAD_STACK_MIN) && !pthread_create(&t, &a, deep, NULL) && !pthread_join(t, &r) && r);
	check("... has just that", !pthread_attr_getstacksize(&a, &n) && n == (size_t)PTHREAD_STACK_MIN);

	pthread_mutexattr_t m;
	int v = 0;
	pthread_mutexattr_init(&m);
	check("a priority ceiling is kept", !pthread_mutexattr_getprioceiling(&m, &v) && v == sched_get_priority_min(SCHED_FIFO) &&
	                                    !pthread_mutexattr_setprioceiling(&m, 17) && !pthread_mutexattr_getprioceiling(&m, &v) && v == 17 &&
	                                    pthread_mutexattr_setprioceiling(&m, 1000) == EINVAL);

	c = fork();
	if (!c) for (;;) ;
	usleep(300000);
	clockid_t id;
	struct timespec used = { 0 }, res;
	check("another process's processor time", !clock_getcpuclockid(c, &id) && !clock_gettime(id, &used) && !clock_getres(id, &res) && (used.tv_sec || used.tv_nsec > 1000000));
	kill(c, SIGKILL);
	waitpid(c, &st, 0);
	check("... which has gone: ESRCH, EINVAL", clock_getcpuclockid(c, &id) == ESRCH && clock_gettime(id, &used) == -1 && errno == EINVAL);
	clock_t t0 = clock(), t1 = t0;
	for (int i = 0; i < 20000; i++) {
		clock_t now = clock();
		if (now < t1) { t1 = -1; break; }
		t1 = now;
	}
	check("clock() 20000 times: never back", t1 > t0);

	check("mlock: only what is a program's", !mlock(&st, sizeof st) && !munlock(&st, sizeof st) && mlock((void *)(LONG_MAX - 4095), 100) == -1 && errno == ENOMEM);
	struct rlimit lim, was;
	getrlimit(RLIMIT_MEMLOCK, &was);
	lim = was;
	lim.rlim_cur = 1 << 19;
	if (geteuid()) {
		check("more than RLIMIT_MEMLOCK, locked: EAGAIN", !mlockall(MCL_FUTURE) && !setrlimit(RLIMIT_MEMLOCK, &lim) &&
		      mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED && errno == EAGAIN);
		munlockall();
		setrlimit(RLIMIT_MEMLOCK, &was);
	}
	siginfo_t si;
	sigset_t s;
	sigemptyset(&s);
	sigaddset(&s, SIGUSR2);
	sigprocmask(SIG_BLOCK, &s, NULL);
	raise(SIGUSR2);
	check("raise(), waited for: SI_USER", sigwaitinfo(&s, &si) == SIGUSR2 && si.si_code == SI_USER && si.si_pid == getpid());
	sigprocmask(SIG_UNBLOCK, &s, NULL);
}

int main(int argc, char **argv) {
	int all = argc < 2, has = 1;
#ifdef BANANA_IPC_NONE
	banana_ipc_t q = { 0 };
	has = BANANA_HAS(__banana, ipc) && __banana->ipc(BANANA_IPC_NONE, &q) == 1;
#endif
	if (!has) puts("old system: it has no ipc call");
	if (has && (all || !strcmp(argv[1], "queues"))) queues();
	if (has && (all || !strcmp(argv[1], "sysv"))) sysv();
	if (has && (all || !strcmp(argv[1], "signals"))) signals();
	if (has && (all || !strcmp(argv[1], "timers"))) timers();
	if (has && (all || !strcmp(argv[1], "aio"))) aio();
	if (has && (all || !strcmp(argv[1], "maps"))) maps();
	if (has && (all || !strcmp(argv[1], "children"))) children();
	if (has && (all || !strcmp(argv[1], "cancel"))) cancelling();
	if (has && (all || !strcmp(argv[1], "threads"))) threads();
	if (all || !strcmp(argv[1], "xsi")) xsi();
	if (all || !strcmp(argv[1], "xsi")) old_signals();
	printf("ipctest: %d passed, %d failed\n", passed, failed);
	return failed != 0;
}
