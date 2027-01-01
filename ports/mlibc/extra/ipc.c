/* SPDX-License-Identifier: BSD-2-Clause */
/* Message queues by name (<mqueue.h>), and System V's message queues,
 * semaphores and shared memory by key (<sys/msg.h>, <sys/sem.h>,
 * <sys/shm.h>): Banana OS has one call for all of it, `ipc` (banana_api.h). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <banana_api.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mqueue.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <time.h>
#include <unistd.h>

extern const banana_api_t *__banana;

static long call(int op, banana_ipc_t *q) {
	long r = BANANA_HAS(__banana, ipc) ? __banana->ipc(op, q) : -ENOSYS;
	if (r < 0 && r > -4096) {
		errno = (int)-r;
		return -1;
	}
	return r;
}

/* one that may wait: a thread can be cancelled in it */
extern long __banana_ipc_wait(int op, banana_ipc_t *q);        /* (sysdeps/banana/generic/cancel.cpp) */
static long call_wait(int op, banana_ipc_t *q) {
	long r = __banana_ipc_wait(op, q);
	if (r < 0 && r > -4096) {
		errno = (int)-r;
		return -1;
	}
	return r;
}

#define Q(...) (banana_ipc_t){ .a = { __VA_ARGS__ } }

/* ── <mqueue.h> ── */

/* (as Linux has it: the names start with a slash, which is not a part of them) */
static const char *queue_name(const char *name) { return *name == '/' ? name + 1 : name; }

mqd_t mq_open(const char *name, int flags, ...) {
	mode_t mode = 0;
	const struct mq_attr *attr = NULL;
	if (flags & O_CREAT) {
		va_list ap;
		va_start(ap, flags);
		mode = va_arg(ap, mode_t);
		attr = va_arg(ap, const struct mq_attr *);
		va_end(ap);
	}
	banana_ipc_t q = Q(flags, mode, attr ? attr->mq_maxmsg : 0, attr ? attr->mq_msgsize : 0);
	if (attr && (attr->mq_maxmsg <= 0 || attr->mq_msgsize <= 0))
		q.a[2] = q.a[3] = -1;           /* (0 is "the usual" to the system; to POSIX it is a mistake) */
	q.p = (void *)queue_name(name);
	return (mqd_t)call(BANANA_IPC_MQ_OPEN, &q);
}

int mq_unlink(const char *name) {
	banana_ipc_t q = { .p = (void *)queue_name(name) };
	return (int)call(BANANA_IPC_MQ_UNLINK, &q);
}

int mq_getattr(mqd_t d, struct mq_attr *attr) { return mq_setattr(d, NULL, attr); }

int mq_setattr(mqd_t d, const struct mq_attr *restrict now, struct mq_attr *restrict was) {
	if (now && (now->mq_flags & ~(long)O_NONBLOCK)) {
		errno = EINVAL;
		return -1;
	}
	banana_ipc_t q = Q(d, now != NULL, now ? now->mq_flags : 0);
	if (call(BANANA_IPC_MQ_ATTR, &q) < 0)
		return -1;
	if (was) {
		memset(was, 0, sizeof(*was));
		was->mq_flags = q.a[2];
		was->mq_maxmsg = q.a[3];
		was->mq_msgsize = q.a[4];
		was->mq_curmsgs = q.a[5];
	}
	return 0;
}

int mq_close(mqd_t d) {
	struct mq_attr a;
	return mq_getattr(d, &a) < 0 ? -1 : close(d);
}

/* until when: the time of day in nanoseconds, -1 for ever, -2 for what is no time */
static long long until(const struct timespec *t) {
	if (!t)
		return -1;
	if (t->tv_nsec < 0 || t->tv_nsec >= 1000000000)
		return -2;
	return t->tv_sec < 0 ? 0 : t->tv_sec > LLONG_MAX / 1000000000 - 1 ? LLONG_MAX : t->tv_sec * 1000000000ll + t->tv_nsec;
}

int mq_timedsend(mqd_t d, const char *msg, size_t len, unsigned prio, const struct timespec *t) {
	if (prio >= MQ_PRIO_MAX) {
		errno = EINVAL;
		return -1;
	}
	banana_ipc_t q = Q(d, prio, until(t));
	q.p = (void *)msg;
	q.n = len;
	return call_wait(BANANA_IPC_MQ_SEND, &q) < 0 ? -1 : 0;
}
int mq_send(mqd_t d, const char *msg, size_t len, unsigned prio) { return mq_timedsend(d, msg, len, prio, NULL); }

ssize_t mq_timedreceive(mqd_t d, char *restrict msg, size_t len, unsigned *restrict prio, const struct timespec *restrict t) {
	banana_ipc_t q = Q(d, 0, until(t));
	q.p = msg;
	q.n = len;
	long r = call_wait(BANANA_IPC_MQ_RECV, &q);
	if (r >= 0 && prio)
		*prio = (unsigned)q.a[1];
	return r;
}
ssize_t mq_receive(mqd_t d, char *msg, size_t len, unsigned *prio) { return mq_timedreceive(d, msg, len, prio, NULL); }

/* SIGEV_THREAD: a thread that waits for the message, and then is the function's */
struct told { int d; long number; void (*fn)(union sigval); union sigval value; sigset_t mask; };

static void *told_main(void *arg) {
	struct told t = *(struct told *)arg;
	free(arg);
	long r;
	do {
		banana_ipc_t q = Q(t.d, t.number);
		r = call(BANANA_IPC_MQ_NOTED, &q);
	} while (r < 0 && errno == EINTR);
	pthread_sigmask(SIG_SETMASK, &t.mask, NULL);
	if (r == 1)
		t.fn(t.value);
	return NULL;
}

int mq_notify(mqd_t d, const struct sigevent *ev) {
	banana_ipc_t q = Q(d, 0);
	if (!ev)
		return call(BANANA_IPC_MQ_NOTIFY, &q) < 0 ? -1 : 0;
	q.a[1] = ev->sigev_notify == SIGEV_SIGNAL ? 1 : ev->sigev_notify == SIGEV_NONE ? 2 : ev->sigev_notify == SIGEV_THREAD ? 3 : -1;
	if (q.a[1] < 0 || (q.a[1] == 1 && (ev->sigev_signo < 0 || ev->sigev_signo > 64))) {
		errno = EINVAL;
		return -1;
	}
	q.a[2] = ev->sigev_signo;
	q.a[3] = (long long)(uintptr_t)ev->sigev_value.sival_ptr;
	if (q.a[1] != 3)
		return call(BANANA_IPC_MQ_NOTIFY, &q) < 0 ? -1 : 0;
	struct told *t = malloc(sizeof(*t));
	if (!t)
		return -1;
	long number = call(BANANA_IPC_MQ_NOTIFY, &q);
	if (number < 0) {
		free(t);
		return -1;
	}
	*t = (struct told){ .d = d, .number = number, .fn = ev->sigev_notify_function, .value = ev->sigev_value };
	sigset_t all;
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &t->mask);
	pthread_t th;
	int e = pthread_create(&th, ev->sigev_notify_attributes, told_main, t);
	pthread_sigmask(SIG_SETMASK, &t->mask, NULL);
	if (e) {
		free(t);
		q = Q(d, 0);
		call(BANANA_IPC_MQ_NOTIFY, &q);
		errno = e;
		return -1;
	}
	int state = PTHREAD_CREATE_JOINABLE;
	if (ev->sigev_notify_attributes)
		pthread_attr_getdetachstate(ev->sigev_notify_attributes, &state);
	if (state == PTHREAD_CREATE_JOINABLE)
		pthread_detach(th);
	return 0;
}

/* ── System V ── */

enum { MSG, SEM, SHM };                     /* the system's kinds, and what it says of one (kernel/ipc.h) */
enum { KEY, UID, GID, CUID, CGID, MODE, SEQ, OWN };

static int sv_get(int kind, key_t key, unsigned long size, int flags) {
	banana_ipc_t q = Q(kind, key, (long long)size, flags);
	return (int)call(BANANA_IPC_SV_GET, &q);
}

static int sv_stat(int kind, int id, long long *st, struct ipc_perm *p) {
	banana_ipc_t q = Q(kind, id);
	q.p = st;
	if (call(BANANA_IPC_SV_STAT, &q) < 0)
		return -1;
	memset(p, 0, sizeof(*p));
	p->__ipc_perm_key = (key_t)st[KEY];
	p->uid = (uid_t)st[UID];
	p->gid = (gid_t)st[GID];
	p->cuid = (uid_t)st[CUID];
	p->cgid = (gid_t)st[CGID];
	p->mode = (mode_t)st[MODE];
	p->__ipc_perm_seq = (int)st[SEQ];
	return 0;
}

static int sv_set(int kind, int id, const struct ipc_perm *p, long long most) {
	banana_ipc_t q = Q(kind, id, p->uid, p->gid, p->mode & 0777, most);
	return (int)call(BANANA_IPC_SV_SET, &q);
}

static int sv_rm(int kind, int id) {
	banana_ipc_t q = Q(kind, id);
	return (int)call(BANANA_IPC_SV_RM, &q);
}

static int fail(int e) { errno = e; return -1; }

/* Linux's ways to go through all of them, and their limits (kernel/ipc.c has
 * the same numbers): what there is, /proc/sysvipc lists */
#define SV_IDS 128
struct all { int n, last, id; unsigned long long a, b; };       /* id: the one at place at. a, b: the kind's sums */

static int sv_all(int kind, int at, struct all *r) {
	static const char *const names[] = { "/proc/sysvipc/msg", "/proc/sysvipc/sem", "/proc/sysvipc/shm" };
	char l[256];
	*r = (struct all){ .last = 0, .id = -1 };
	FILE *f = fopen(names[kind], "re");
	if (!f)
		return -1;
	while (fgets(l, sizeof(l), f)) {
		int key, id;
		unsigned mode;
		unsigned long long a = 0, b = 0;
		if (sscanf(l, "%d %d %o %llu %llu", &key, &id, &mode, &a, &b) < 4)
			continue;                       /* (the heading) */
		r->n++;
		r->a += a;
		r->b += b;
		if (id % SV_IDS > r->last)
			r->last = id % SV_IDS;
		if (id % SV_IDS == at)
			r->id = id;
	}
	fclose(f);
	return 0;
}
static int sv_at(int kind, int at) {
	struct all r;
	if (at < 0 || at >= SV_IDS || sv_all(kind, at, &r) < 0 || r.id < 0)
		return fail(EINVAL);
	return r.id;
}

int msgget(key_t key, int flags) { return sv_get(MSG, key, 0, flags); }

int msgctl(int id, int cmd, struct msqid_ds *b) {
	long long st[16];
	struct ipc_perm p;
	if (cmd == IPC_RMID)
		return sv_rm(MSG, id);
	if ((cmd == IPC_STAT || cmd == IPC_SET) && !b)
		return fail(EFAULT);
	if (cmd == IPC_SET)
		return sv_set(MSG, id, &b->msg_perm, (long long)b->msg_qbytes);
	if (cmd == IPC_INFO || cmd == MSG_INFO) {
		struct all r;
		if (!b)
			return fail(EFAULT);
		sv_all(MSG, -1, &r);
		*(struct msginfo *)(void *)b = (struct msginfo){ .msgpool = cmd == MSG_INFO ? r.n : SV_IDS * 64,
			.msgmap = cmd == MSG_INFO ? (int)r.b : 65536, .msgmax = 65536, .msgmnb = 65536, .msgmni = SV_IDS, .msgssz = 16,
			.msgtql = cmd == MSG_INFO ? (int)r.a : 65536, .msgseg = 0xffff };
		return r.last;
	}
	if (cmd == MSG_STAT || cmd == MSG_STAT_ANY)
		return (id = sv_at(MSG, id)) < 0 || msgctl(id, IPC_STAT, b) < 0 ? -1 : id;
	if (cmd != IPC_STAT)
		return fail(EINVAL);
	if (sv_stat(MSG, id, st, &p) < 0)
		return -1;
	memset(b, 0, sizeof(*b));
	b->msg_perm = p;
	b->msg_stime = st[OWN];
	b->msg_rtime = st[OWN + 1];
	b->msg_ctime = st[OWN + 2];
	b->msg_cbytes = (unsigned long)st[OWN + 3];
	b->msg_qnum = (msgqnum_t)st[OWN + 4];
	b->msg_qbytes = (msglen_t)st[OWN + 5];
	b->msg_lspid = (pid_t)st[OWN + 6];
	b->msg_lrpid = (pid_t)st[OWN + 7];
	return 0;
}

int msgsnd(int id, const void *msg, size_t n, int flags) {
	banana_ipc_t q = Q(id, *(const long *)msg, flags);
	q.p = (char *)msg + sizeof(long);
	q.n = n;
	return call_wait(BANANA_IPC_MSGSND, &q) < 0 ? -1 : 0;
}

ssize_t msgrcv(int id, void *msg, size_t n, long type, int flags) {
	banana_ipc_t q = Q(id, type, flags);
	q.p = (char *)msg + sizeof(long);
	q.n = n;
	long r = call_wait(BANANA_IPC_MSGRCV, &q);
	if (r >= 0)
		*(long *)msg = (long)q.a[1];
	return r;
}

int semget(key_t key, int n, int flags) { return n < 0 ? fail(EINVAL) : sv_get(SEM, key, (unsigned long)n, flags); }

int semtimedop(int id, struct sembuf *ops, size_t n, const struct timespec *t) {
	if (t && (t->tv_sec < 0 || t->tv_nsec < 0 || t->tv_nsec >= 1000000000))
		return fail(EINVAL);
	banana_ipc_t q = Q(id, !t ? -1 : t->tv_sec > LLONG_MAX / 1000000000 - 1 ? LLONG_MAX : t->tv_sec * 1000000000ll + t->tv_nsec);
	q.p = ops;
	q.n = n;
	return (int)call(BANANA_IPC_SEMOP, &q);
}
int semop(int id, struct sembuf *ops, size_t n) { return semtimedop(id, ops, n, NULL); }

int semctl(int id, int num, int cmd, ...) {
	union { int val; struct semid_ds *buf; unsigned short *array; } u = { 0 };
	long long st[16];
	struct ipc_perm p;
	if (cmd == SETVAL || cmd == GETALL || cmd == SETALL || cmd == IPC_STAT || cmd == IPC_SET || cmd == IPC_INFO ||
	    cmd == SEM_INFO || cmd == SEM_STAT || cmd == SEM_STAT_ANY) {
		va_list ap;
		va_start(ap, cmd);
		if (cmd == SETVAL)
			u.val = va_arg(ap, int);
		else
			u.buf = va_arg(ap, struct semid_ds *);
		va_end(ap);
		if (cmd != SETVAL && !u.buf)
			return fail(EFAULT);
	}
	if (cmd == IPC_RMID)
		return sv_rm(SEM, id);
	if (cmd == IPC_SET)
		return sv_set(SEM, id, &u.buf->sem_perm, 0);
	if (cmd == IPC_INFO || cmd == SEM_INFO) {
		struct all r;
		sv_all(SEM, -1, &r);
		*(struct seminfo *)(void *)u.buf = (struct seminfo){ .semmap = 32000, .semmni = SV_IDS, .semmns = 32000, .semmnu = 32000,
			.semmsl = 1024, .semopm = 500, .semume = 500, .semusz = cmd == SEM_INFO ? r.n : 20, .semvmx = 32767,
			.semaem = cmd == SEM_INFO ? (int)r.a : 32767 };
		return r.last;
	}
	if (cmd == SEM_STAT || cmd == SEM_STAT_ANY)
		return (id = sv_at(SEM, id)) < 0 || semctl(id, 0, IPC_STAT, u.buf) < 0 ? -1 : id;
	if (cmd != IPC_STAT) {
		banana_ipc_t q = Q(id, num, cmd, cmd == SETVAL ? u.val : 0);
		q.p = cmd == GETALL || cmd == SETALL ? u.array : NULL;
		return (int)call(BANANA_IPC_SEMCTL, &q);
	}
	if (sv_stat(SEM, id, st, &p) < 0)
		return -1;
	memset(u.buf, 0, sizeof(*u.buf));
	u.buf->sem_perm = p;
	u.buf->sem_otime = st[OWN];
	u.buf->sem_ctime = st[OWN + 1];
	u.buf->sem_nsems = (unsigned long)st[OWN + 2];
	return 0;
}

int shmget(key_t key, size_t size, int flags) { return sv_get(SHM, key, size, flags); }

void *shmat(int id, const void *at, int flags) {
	banana_ipc_t q = Q(id, (long long)(uintptr_t)at, flags);
	return (void *)call(BANANA_IPC_SHMAT, &q);
}

int shmdt(const void *at) {
	banana_ipc_t q = Q((long long)(uintptr_t)at);
	return (int)call(BANANA_IPC_SHMDT, &q);
}

int shmctl(int id, int cmd, struct shmid_ds *b) {
	long long st[16];
	struct ipc_perm p;
	if (cmd == IPC_RMID)
		return sv_rm(SHM, id);
	if ((cmd == IPC_STAT || cmd == IPC_SET) && !b)
		return fail(EFAULT);
	if (cmd == IPC_SET)
		return sv_set(SHM, id, &b->shm_perm, 0);
	if (cmd == IPC_INFO || cmd == SHM_INFO) {
		struct all r;
		unsigned long page = (unsigned long)getpagesize();
		if (!b)
			return fail(EFAULT);
		sv_all(SHM, -1, &r);
		if (cmd == IPC_INFO)
			*(struct shminfo *)(void *)b = (struct shminfo){ .shmmax = 512ul << 20, .shmmin = 1,
				.shmmni = SV_IDS, .shmseg = SV_IDS, .shmall = (unsigned long)sysconf(_SC_PHYS_PAGES) };
		else
			*(struct shm_info *)(void *)b = (struct shm_info){ .used_ids = r.n, .shm_tot = (r.a + page - 1) / page, .shm_rss = (r.a + page - 1) / page };
		return r.last;
	}
	if (cmd == SHM_STAT || cmd == SHM_STAT_ANY)
		return (id = sv_at(SHM, id)) < 0 || shmctl(id, IPC_STAT, b) < 0 ? -1 : id;
	if (cmd != IPC_STAT && cmd != SHM_LOCK && cmd != SHM_UNLOCK)
		return fail(EINVAL);
	if (sv_stat(SHM, id, st, &p) < 0)
		return -1;
	if (cmd != IPC_STAT)                    /* (it is never written to the disk) */
		return geteuid() == 0 || geteuid() == p.uid || geteuid() == p.cuid ? 0 : fail(EPERM);
	memset(b, 0, sizeof(*b));
	b->shm_perm = p;
	b->shm_segsz = (size_t)st[OWN];
	b->shm_atime = st[OWN + 1];
	b->shm_dtime = st[OWN + 2];
	b->shm_ctime = st[OWN + 3];
	b->shm_cpid = (pid_t)st[OWN + 4];
	b->shm_lpid = (pid_t)st[OWN + 5];
	b->shm_nattch = (shmatt_t)st[OWN + 6];
	return 0;
}
