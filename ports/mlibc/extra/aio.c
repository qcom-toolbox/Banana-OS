/* SPDX-License-Identifier: BSD-2-Clause */
/* <aio.h>: reads and writes that go on while the program does something else.
 * Threads of the library's own do them, one for each that is under way (WORKERS
 * at most), and go again when there is nothing to do for a while. What is asked
 * of one descriptor is done one after the other, in the order it was asked (as
 * glibc does it); what is wrong with one is its own result. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <aio.h>
#include <banana_api.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern const banana_api_t *__banana;

#define WORKERS 16
#define IDLE_S  2

enum { READ, WRITE, FSYNC };
enum { IDLE, WAITS, RUNS, DONE };           /* aiocb.__state */

/* lio_listio's: what is told when the last of a list is done */
struct list { int left, waited; struct sigevent ev; };

struct job {
	struct job *next;
	struct aiocb *cb;
	struct list *list;
	int op, append, running;            /* append: a write that goes to the end, wherever that is by then */
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_work = PTHREAD_COND_INITIALIZER, g_done = PTHREAD_COND_INITIALIZER;
static struct job *g_jobs;                  /* the oldest first: those that wait and those under way */
static int g_workers, g_idle;

static void after_fork(void) {              /* (a child has none of the threads, and nothing under way) */
	pthread_mutex_init(&g_lock, NULL);
	pthread_cond_init(&g_work, NULL);
	pthread_cond_init(&g_done, NULL);
	g_jobs = NULL;
	g_workers = g_idle = 0;
}
static void set_up(void) { pthread_atfork(NULL, NULL, after_fork); }

/* the program is told: a signal, or a function in a thread of its own */
struct told { void (*fn)(union sigval); union sigval value; };
static void *told_main(void *arg) {
	struct told t = *(struct told *)arg;
	free(arg);
	sigset_t none;
	sigemptyset(&none);
	pthread_sigmask(SIG_SETMASK, &none, NULL);
	t.fn(t.value);
	return NULL;
}
static void tell(const struct sigevent *ev) {
	if (ev->sigev_notify == SIGEV_SIGNAL && ev->sigev_signo) {
		banana_ipc_t q = { .a = { getpid(), ev->sigev_signo, (long long)(uintptr_t)ev->sigev_value.sival_ptr, SI_ASYNCIO, -1 } };
		if (!BANANA_HAS(__banana, ipc) || __banana->ipc(BANANA_IPC_SIGSEND, &q) == -ENOSYS)
			kill(getpid(), ev->sigev_signo);
	} else if (ev->sigev_notify == SIGEV_THREAD) {
		struct told *t = malloc(sizeof(*t));
		pthread_t th;
		if (!t)
			return;
		*t = (struct told){ ev->sigev_notify_function, ev->sigev_value };
		if (pthread_create(&th, NULL, told_main, t))
			free(t);
		else
			pthread_detach(th);
	}
}

/* (the lock is held) job j is over: whoever waits for it knows; ev, last: who is told, once it is let go */
static void over(struct job *j, ssize_t r, int e, struct sigevent *ev, struct sigevent *last) {
	struct job **at = &g_jobs;
	while (*at != j)
		at = &(*at)->next;
	*at = j->next;
	*ev = j->cb->aio_sigevent;
	last->sigev_notify = SIGEV_NONE;
	j->cb->__res = r;
	__atomic_store_n(&j->cb->__err, e, __ATOMIC_RELEASE);
	__atomic_store_n(&j->cb->__state, DONE, __ATOMIC_RELEASE);
	if (j->list && !--j->list->left && !j->list->waited) {
		*last = j->list->ev;
		free(j->list);
	}
	free(j);
	pthread_cond_broadcast(&g_done);
	pthread_cond_broadcast(&g_work);        /* (one that waited for this one) */
}

/* the first that may begin: nothing it has to wait for is before it */
static struct job *pick(void) {
	for (struct job *j = g_jobs; j; j = j->next) {
		int held = j->running;
		for (struct job *b = g_jobs; b != j && !held; b = b->next)
			held = b->cb->aio_fildes == j->cb->aio_fildes;
		if (!held)
			return j;
	}
	return NULL;
}

static void *worker(void *arg) {
	(void)arg;
	pthread_mutex_lock(&g_lock);
	for (;;) {
		struct job *j = pick();
		if (!j) {
			struct timespec t;
			clock_gettime(CLOCK_REALTIME, &t);
			t.tv_sec += IDLE_S;
			g_idle++;
			int e = pthread_cond_timedwait(&g_work, &g_lock, &t);
			g_idle--;
			if (e == ETIMEDOUT && !pick())
				break;
			continue;
		}
		j->running = 1;
		j->cb->__state = RUNS;
		struct aiocb *cb = j->cb;
		pthread_mutex_unlock(&g_lock);
		ssize_t r;
		do {
			if (j->op == FSYNC)
				r = fsync(cb->aio_fildes);
			else if (j->op == READ)
				r = pread(cb->aio_fildes, (void *)cb->aio_buf, cb->aio_nbytes, cb->aio_offset);
			else
				r = j->append ? write(cb->aio_fildes, (void *)cb->aio_buf, cb->aio_nbytes)
				             : pwrite(cb->aio_fildes, (void *)cb->aio_buf, cb->aio_nbytes, cb->aio_offset);
			if (r < 0 && errno == ESPIPE)   /* (a pipe, a socket: it has no places) */
				r = j->op == READ ? read(cb->aio_fildes, (void *)cb->aio_buf, cb->aio_nbytes)
				                  : write(cb->aio_fildes, (void *)cb->aio_buf, cb->aio_nbytes);
		} while (r < 0 && errno == EINTR);
		int e = r < 0 ? errno : 0;
		struct sigevent ev, last;
		pthread_mutex_lock(&g_lock);
		over(j, r, e, &ev, &last);
		pthread_mutex_unlock(&g_lock);
		tell(&ev);
		tell(&last);
		pthread_mutex_lock(&g_lock);
	}
	g_workers--;
	pthread_mutex_unlock(&g_lock);
	return NULL;
}

/* 0, or an errno */
static int begin(struct aiocb *cb, int op, struct list *list) {
	int fl = fcntl(cb->aio_fildes, F_GETFL), how = fl & O_ACCMODE;
	if (op == FSYNC && (fl < 0 || how == O_RDONLY))
		return EBADF;
	if (op != FSYNC && (cb->aio_offset < 0 || cb->aio_nbytes > SSIZE_MAX || cb->aio_reqprio < 0
			|| cb->aio_reqprio > sysconf(_SC_AIO_PRIO_DELTA_MAX)))
		return EINVAL;
	const struct sigevent *ev = &cb->aio_sigevent;
	if (ev->sigev_notify == SIGEV_SIGNAL && (ev->sigev_signo < 0 || ev->sigev_signo > SIGRTMAX))
		return EINVAL;
	struct job *j = calloc(1, sizeof(*j));
	if (!j)
		return EAGAIN;
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	pthread_once(&once, set_up);
	*j = (struct job){ .cb = cb, .list = list, .op = op, .append = op == WRITE && fl >= 0 && (fl & O_APPEND) };
	pthread_mutex_lock(&g_lock);
	cb->__res = -1;
	cb->__err = EINPROGRESS;
	cb->__state = WAITS;
	struct job **at = &g_jobs;
	while (*at)
		at = &(*at)->next;
	*at = j;
	int e = 0;
	if (!g_idle && g_workers < WORKERS) {
		pthread_attr_t a;
		sigset_t all, was;
		pthread_t th;
		pthread_attr_init(&a);
		pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
		pthread_attr_setstacksize(&a, 64 << 10);
		sigfillset(&all);
		pthread_sigmask(SIG_SETMASK, &all, &was);       /* (the program's signals are its own threads') */
		if (pthread_create(&th, &a, worker, NULL) == 0)
			g_workers++;
		else if (!g_workers)
			e = EAGAIN;
		pthread_sigmask(SIG_SETMASK, &was, NULL);
		pthread_attr_destroy(&a);
	}
	if (e) {
		*at = NULL;
		cb->__state = IDLE;
		cb->__err = e;
		free(j);
	} else {
		pthread_cond_signal(&g_work);
	}
	pthread_mutex_unlock(&g_lock);
	return e;
}

static int result(int e) {
	if (!e)
		return 0;
	errno = e;
	return -1;
}

int aio_read(struct aiocb *cb) { return result(begin(cb, READ, NULL)); }
int aio_write(struct aiocb *cb) { return result(begin(cb, WRITE, NULL)); }
int aio_fsync(int op, struct aiocb *cb) { return result(op != O_SYNC && op != O_DSYNC ? EINVAL : begin(cb, FSYNC, NULL)); }

int aio_error(const struct aiocb *cb) {
	if (__atomic_load_n(&cb->__state, __ATOMIC_ACQUIRE) == IDLE)
		return EINVAL;
	return __atomic_load_n(&cb->__err, __ATOMIC_ACQUIRE);
}

ssize_t aio_return(struct aiocb *cb) {
	if (__atomic_load_n(&cb->__state, __ATOMIC_ACQUIRE) != DONE)
		return result(EINVAL);
	ssize_t r = cb->__res;
	cb->__state = IDLE;                     /* (once) */
	if (r < 0)
		errno = cb->__err;
	return r;
}

static void let_go(void *lock) { pthread_mutex_unlock(lock); }

int aio_suspend(const struct aiocb *const list[], int n, const struct timespec *t) {
	if (n < 0 || (t && (t->tv_nsec < 0 || t->tv_nsec >= 1000000000)))
		return result(EINVAL);
	extern volatile unsigned long __banana_sig_handled;
	struct timespec end;
	int e = 0, any = 0;
	if (t) {
		clock_gettime(CLOCK_REALTIME, &end);
		end.tv_sec += t->tv_sec;
		end.tv_nsec += t->tv_nsec;
		if (end.tv_nsec >= 1000000000) { end.tv_sec++; end.tv_nsec -= 1000000000; }
	}
	unsigned long signals = __banana_sig_handled;
	pthread_mutex_lock(&g_lock);
	pthread_cleanup_push(let_go, &g_lock);
	for (;;) {
		int there = 0;
		for (int i = 0; i < n; i++) {
			if (!list[i])
				continue;
			there = 1;
			if (list[i]->__state != WAITS && list[i]->__state != RUNS)
				any = 1;
		}
		if (any || !there || e)
			break;
		/* (a signal's handler ends the wait: looked at every so often) */
		struct timespec look;
		clock_gettime(CLOCK_REALTIME, &look);
		look.tv_nsec += 20000000;
		if (look.tv_nsec >= 1000000000) { look.tv_sec++; look.tv_nsec -= 1000000000; }
		int last = t && (end.tv_sec < look.tv_sec || (end.tv_sec == look.tv_sec && end.tv_nsec <= look.tv_nsec));
		int r = pthread_cond_timedwait(&g_done, &g_lock, last ? &end : &look);
		if (r == ETIMEDOUT && last)
			e = EAGAIN;
		else if (__banana_sig_handled != signals)
			e = EINTR;
	}
	pthread_cleanup_pop(1);
	return any ? 0 : result(e);
}

int aio_cancel(int fd, struct aiocb *cb) {
	if (fcntl(fd, F_GETFL) < 0 || (cb && cb->aio_fildes != fd))
		return result(fcntl(fd, F_GETFL) < 0 ? EBADF : EINVAL);
	int gone = 0, stay = 0;
	pthread_mutex_lock(&g_lock);
	for (struct job *j = g_jobs, *next; j; j = next) {
		next = j->next;
		if (j->cb->aio_fildes != fd || (cb && j->cb != cb))
			continue;
		if (j->running) {
			stay++;
			continue;
		}
		struct sigevent ev, last;
		over(j, -1, ECANCELED, &ev, &last);
		pthread_mutex_unlock(&g_lock);
		tell(&ev);
		tell(&last);
		pthread_mutex_lock(&g_lock);
		gone++;
		next = g_jobs;                  /* (the list may have changed meanwhile) */
		stay = 0;
	}
	pthread_mutex_unlock(&g_lock);
	return stay ? AIO_NOTCANCELED : gone ? AIO_CANCELED : AIO_ALLDONE;
}

int lio_listio(int mode, struct aiocb *const list[restrict], int n, struct sigevent *restrict ev) {
	if ((mode != LIO_WAIT && mode != LIO_NOWAIT) || n < 0 || n > sysconf(_SC_AIO_LISTIO_MAX))
		return result(EINVAL);
	if (mode == LIO_NOWAIT && ev && ev->sigev_notify == SIGEV_SIGNAL && (ev->sigev_signo < 0 || ev->sigev_signo > SIGRTMAX))
		return result(EINVAL);
	struct list *l = calloc(1, sizeof(*l));
	if (!l)
		return result(EAGAIN);
	*l = (struct list){ .left = 1, .waited = mode == LIO_WAIT };    /* (this call's own: not over before all are begun) */
	l->ev.sigev_notify = SIGEV_NONE;
	if (mode == LIO_NOWAIT && ev)
		l->ev = *ev;
	int bad = 0;
	for (int i = 0; i < n; i++) {
		struct aiocb *cb = list[i];
		if (!cb || cb->aio_lio_opcode == LIO_NOP)
			continue;
		int read = cb->aio_lio_opcode == LIO_READ;
		pthread_mutex_lock(&g_lock);
		l->left++;
		pthread_mutex_unlock(&g_lock);
		int e = !read && cb->aio_lio_opcode != LIO_WRITE ? EINVAL : begin(cb, read ? READ : WRITE, l);
		if (e) {
			cb->__res = -1;
			cb->__err = e;
			cb->__state = DONE;
			bad = e == EAGAIN ? EAGAIN : EIO;
			pthread_mutex_lock(&g_lock);
			l->left--;
			pthread_mutex_unlock(&g_lock);
		}
	}
	struct sigevent last = { .sigev_notify = SIGEV_NONE };
	pthread_mutex_lock(&g_lock);
	int left = --l->left;
	if (mode == LIO_NOWAIT) {
		if (!left) {
			last = l->ev;
			free(l);
		}
		pthread_mutex_unlock(&g_lock);
		tell(&last);
		return result(bad);
	}
	extern volatile unsigned long __banana_sig_handled;
	unsigned long signals = __banana_sig_handled;
	while (l->left && __banana_sig_handled == signals) {
		struct timespec look;
		clock_gettime(CLOCK_REALTIME, &look);
		look.tv_nsec += 20000000;
		if (look.tv_nsec >= 1000000000) { look.tv_sec++; look.tv_nsec -= 1000000000; }
		pthread_cond_timedwait(&g_done, &g_lock, &look);
	}
	int cut = l->left != 0;
	if (cut)
		l->waited = 0;                  /* (the last of them frees it) */
	else
		free(l);
	pthread_mutex_unlock(&g_lock);
	if (cut)
		return result(EINTR);
	for (int i = 0; i < n && !bad; i++)
		if (list[i] && list[i]->aio_lio_opcode != LIO_NOP && list[i]->__err)
			bad = EIO;
	return result(bad);
}
