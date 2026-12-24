// SPDX-License-Identifier: MIT
// Processes (Banana OS's Unix processes, API version 26) and who runs them.
#include "common.hpp"
#include <sched.h>
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/threads.hpp>
#include <sys/resource.h>
#include <sys/time.h>
#include <unistd.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <linux/prctl.h>
#include <signal.h>
#include <sys/time.h>
#include <time.h>

namespace {

using banana::err;

int ids(pid_t pid, int k, pid_t *out) {
	int v[4];
	int r = __banana->proc_ids(pid, v);
	if (r < 0)
		return err(r, ESRCH);
	*out = v[k];
	return 0;
}

unsigned int cred(int k) {
	unsigned int v[6] = {0, 0, 0, 0, 0, 0};
	if (BANANA_HAS(__banana, proc_cred))
		__banana->proc_cred(BANANA_CRED_GET, v, sizeof(v));
	return v[k];
}

} // namespace

namespace mlibc {

int Sysdeps<Fork>::operator()(pid_t *child) {
	int r = __banana->proc_fork();
	if (r < 0)
		return err(r, EAGAIN);
	*child = r;
	if (!r)
		mlibc::threads_forked();
	return 0;
}

int Sysdeps<Execve>::operator()(const char *path, char *const argv[], char *const envp[]) {
	banana::Path p{path};
	if (p.e)
		return p.e;
	int r = __banana->proc_exec(p.s, argv, envp);
	if (r == -2) {                   // (nothing there: why - ENOTDIR, ELOOP)
		struct stat st;
		if (int e = sysdep<Stat>(fsfd_target::path, AT_FDCWD, path, 0, &st); e)
			return e;
	}
	return err(r, ENOEXEC);
}

int Sysdeps<Waitpid>::operator()(pid_t pid, int *status, int flags, struct rusage *ru, pid_t *ret_pid) {
	int r = __banana->proc_wait(pid, status, flags, ru);
	if (r < 0)
		return err(r, ECHILD);
	*ret_pid = r;
	return 0;
}

int Sysdeps<Kill>::operator()(pid_t pid, int sig) {
	int r = __banana->proc_kill(pid, sig);
	return r < 0 ? -r : 0;              // (-errno: -1 is EPERM, another user's process)
}

pid_t Sysdeps<GetPpid>::operator()() {
	pid_t p = 0;
	ids(0, 1, &p);
	return p;
}

int Sysdeps<GetPgid>::operator()(pid_t pid, pid_t *pgid) {
	return ids(pid, 2, pgid);
}

int Sysdeps<GetSid>::operator()(pid_t pid, pid_t *sid) {
	return ids(pid, 3, sid);
}

int Sysdeps<SetPgid>::operator()(pid_t pid, pid_t pgid) {
	int r = __banana->proc_setpgid(pid, pgid);
	return r < 0 ? err(r, EPERM) : 0;
}

int Sysdeps<SetSid>::operator()(pid_t *sid) {
	int r = __banana->proc_setsid();
	if (r < 0)
		return err(r, EPERM);
	*sid = r;
	return 0;
}

uid_t Sysdeps<GetUid>::operator()() { return cred(0); }
uid_t Sysdeps<GetEuid>::operator()() { return cred(1); }
gid_t Sysdeps<GetGid>::operator()() { return cred(3); }
gid_t Sysdeps<GetEgid>::operator()() { return cred(4); }

int Sysdeps<GetHostname>::operator()(char *buffer, size_t bufsize) {
	char name[65] = "banana-os";
	int fd = __banana->open("/etc/hostname", BANANA_O_READ);
	if (fd >= 0) {
		long n = __banana->read(fd, name, sizeof(name) - 1);
		__banana->close(fd);
		if (n > 0) {
			name[n] = 0;
			for (long i = 0; i < n; i++)
				if (name[i] == '\n' || name[i] == '\r') { name[i] = 0; break; }
		}
		if (!name[0])
			strcpy(name, "banana-os");
	}
	if (strlen(name) + 1 > bufsize)
		return ENAMETOOLONG;
	strcpy(buffer, name);
	return 0;
}

int Sysdeps<GetEntropy>::operator()(void *buffer, size_t length) {
	auto p = static_cast<unsigned char *>(buffer);
	while (length) {
		unsigned int v = __banana->random();
		size_t n = length < sizeof(v) ? length : sizeof(v);
		memcpy(p, &v, n);
		p += n;
		length -= n;
	}
	return 0;
}

int Sysdeps<Sysconf>::operator()(int num, long *ret) {
	unsigned long long total = 0, avail = 0;
	switch (num) {
	case _SC_NPROCESSORS_ONLN:
	case _SC_NPROCESSORS_CONF:
		*ret = __banana->cpu_count();
		return 0;
	case _SC_PHYS_PAGES:
		__banana->mem_info(&total, &avail);
		*ret = (long)(total / 4096);
		return 0;
	case _SC_AVPHYS_PAGES:
		__banana->mem_info(&total, &avail);
		*ret = (long)(avail / 4096);
		return 0;
	case _SC_CHILD_MAX:
		*ret = 96;                       // (the system's processes: kernel/app.c)
		return 0;
	case _SC_OPEN_MAX:
	case _SC_STREAM_MAX:
		*ret = 1024;
		return 0;
	case _SC_MINSIGSTKSZ:
		*ret = MINSIGSTKSZ;
		return 0;
	case _SC_SIGSTKSZ:
		*ret = SIGSTKSZ;
		return 0;
	case _SC_RTSIG_MAX:
		*ret = SIGRTMAX - SIGRTMIN + 1;
		return 0;
	case _SC_SEM_VALUE_MAX:
		*ret = 0x7FFFFFFF;
		return 0;
	case _SC_TTY_NAME_MAX:
		*ret = 32;
		return 0;
	case _SC_PASS_MAX:
		*ret = 127;                      // (getpass)
		return 0;
	case _SC_NZERO:
		*ret = 20;
		return 0;
	case _SC_V6_LP64_OFF64:
		*ret = 1;
		return 0;
	case _SC_CPUTIME:
	case _SC_THREAD_CPUTIME:
	case _SC_MONOTONIC_CLOCK:
		*ret = _POSIX_VERSION;
		return 0;
	// names it knows, and has not or sets no limit to: -1, errno left alone
	case _SC_AIO_LISTIO_MAX:
	case _SC_AIO_MAX:
	case _SC_AIO_PRIO_DELTA_MAX:
	case _SC_ATEXIT_MAX:
	case _SC_MESSAGE_PASSING:
	case _SC_MQ_OPEN_MAX:
	case _SC_MQ_PRIO_MAX:
	case _SC_PRIORITIZED_IO:
	case _SC_PRIORITY_SCHEDULING:
	case _SC_RAW_SOCKETS:
	case _SC_SEM_NSEMS_MAX:
	case _SC_SIGQUEUE_MAX:
	case _SC_SPORADIC_SERVER:
	case _SC_STREAMS:
	case _SC_THREAD_PRIORITY_SCHEDULING:
	case _SC_THREAD_PRIO_INHERIT:
	case _SC_THREAD_PRIO_PROTECT:
	case _SC_THREAD_SPORADIC_SERVER:
	case _SC_TIMER_MAX:
	case _SC_TRACE:
	case _SC_TRACE_EVENT_FILTER:
	case _SC_TRACE_INHERIT:
	case _SC_TRACE_LOG:
	case _SC_TYPED_MEMORY_OBJECTS:
	case _SC_V6_ILP32_OFF32:
	case _SC_V6_ILP32_OFFBIG:
	case _SC_V6_LPBIG_OFFBIG:
		*ret = -1;
		return 0;
	case _SC_SYMLOOP_MAX:
		*ret = 8;
		return 0;
	case _SC_CLK_TCK:
		*ret = 100;                      // (what /proc/PID/stat counts in, as on Linux)
		return 0;
	}
	return EINVAL;                       // (mlibc's own answer)
}

// which cores (the system's sched_affinity): pid 0 the calling thread, this
// process's id its main thread, another process's: from 0x40000000 on (a
// system that does not know it: no such thread, ESRCH)
namespace {
int aff_id(pid_t pid) {
	if (pid < 0 || pid >= 0x40000000)
		return -2;
	return pid == 0 ? -1 : pid == __banana->app_id() ? 0 : 0x40000000 + pid;
}
} // namespace

int Sysdeps<GetAffinity>::operator()(pid_t pid, size_t cpusetsize, cpu_set_t *mask) {
	int id = aff_id(pid);
	if (id < -1)
		return ESRCH;
	unsigned long long m = 0;
	if (BANANA_HAS(__banana, sched_affinity)) {
		int r = __banana->sched_affinity(id, 0, &m);
		if (r < 0)
			return -r;
	} else {
		int n = __banana->cpu_count();
		m = n >= 64 ? ~0ull : (1ull << n) - 1;
	}
	memset(mask, 0, cpusetsize);
	for (int c = 0; c < 64 && (size_t)c < cpusetsize * 8; c++)
		if ((m >> c) & 1)
			reinterpret_cast<unsigned char *>(mask)[c / 8] |= (unsigned char)(1u << (c % 8));
	return 0;
}

int Sysdeps<SetAffinity>::operator()(pid_t pid, size_t cpusetsize, const cpu_set_t *mask) {
	int id = aff_id(pid);
	if (id < -1)
		return ESRCH;
	unsigned long long m = 0;
	for (int c = 0; c < 64 && (size_t)c < cpusetsize * 8; c++)
		if ((reinterpret_cast<const unsigned char *>(mask)[c / 8] >> (c % 8)) & 1)
			m |= 1ull << c;
	if (!BANANA_HAS(__banana, sched_affinity))
		return m ? 0 : EINVAL;
	int r = __banana->sched_affinity(id, 1, &m);
	return r < 0 ? -r : 0;
}



// prctl: a thread's name (PR_SET_NAME / PR_GET_NAME, kept here - the system
// has no thread names yet), what the other options ask the system cannot
// do: EINVAL, as Linux for an option it does not know
static char prctl_thread_name[16];
static int prctl_dumpable = 1;
int Sysdeps<Prctl>::operator()(int option, va_list va, int *out) {
	switch (option) {
	case PR_SET_NAME: {
		const char *n = va_arg(va, const char *);
		if (!n)
			return EFAULT;
		strncpy(prctl_thread_name, n, sizeof(prctl_thread_name) - 1);
		prctl_thread_name[sizeof(prctl_thread_name) - 1] = 0;
		*out = 0;
		return 0;
	}
	case PR_GET_NAME: {
		char *n = va_arg(va, char *);
		if (!n)
			return EFAULT;
		memcpy(n, prctl_thread_name, sizeof(prctl_thread_name));
		*out = 0;
		return 0;
	}
	// (no core dumps, and only root and the same user reach a process at
	//  all: the setting is kept and told back - sftp-server stops without it)
	case PR_SET_DUMPABLE: {
		unsigned long v = va_arg(va, unsigned long);
		if (v > 1)
			return EINVAL;
		prctl_dumpable = (int)v;
		*out = 0;
		return 0;
	}
	case PR_GET_DUMPABLE:
		*out = prctl_dumpable;
		return 0;
	default:
		return EINVAL;
	}
}

// timers (alarm, setitimer, timer_create - Linux's real-time timer): the
// process's one alarm of the system (proc_alarm), as the SDK's library has it
static long long tv_us(const struct timeval &t) { return (long long)t.tv_sec * 1000000 + t.tv_usec; }
static void us_tv(long long us, struct timeval *t) { t->tv_sec = (time_t)(us / 1000000); t->tv_usec = (suseconds_t)(us % 1000000); }
static long long ts_us(const struct timespec &t) { return (long long)t.tv_sec * 1000000 + (t.tv_nsec + 999) / 1000; }
static void us_ts(long long us, struct timespec *t) { t->tv_sec = (time_t)(us / 1000000); t->tv_nsec = (long)(us % 1000000) * 1000; }
static int timer_sig = SIGALRM;
static bool timer_made;

int Sysdeps<GetItimer>::operator()(int which, struct itimerval *cur) {
	memset(cur, 0, sizeof(*cur));
	if (which != ITIMER_REAL || !BANANA_HAS(__banana, proc_alarm))
		return 0;
	long long old[2] = {0, 0};
	__banana->proc_alarm(SIGALRM, -1, 0, old);
	us_tv(old[0], &cur->it_value);
	us_tv(old[1], &cur->it_interval);
	return 0;
}

int Sysdeps<SetItimer>::operator()(int which, const struct itimerval *val, struct itimerval *old) {
	if (old)
		memset(old, 0, sizeof(*old));
	if (which != ITIMER_REAL || !BANANA_HAS(__banana, proc_alarm))
		return val && (val->it_value.tv_sec || val->it_value.tv_usec) ? ENOSYS : 0;
	long long o[2] = {0, 0};
	int r = __banana->proc_alarm(SIGALRM, val ? tv_us(val->it_value) : 0, val ? tv_us(val->it_interval) : 0, o);
	if (r < 0)
		return -r;
	if (old) {
		us_tv(o[0], &old->it_value);
		us_tv(o[1], &old->it_interval);
	}
	return 0;
}

int Sysdeps<TimerCreate>::operator()(clockid_t, struct sigevent *__restrict ev, timer_t *__restrict id) {
	if (!BANANA_HAS(__banana, proc_alarm) || timer_made)
		return EAGAIN;
	if (ev && ev->sigev_notify == SIGEV_THREAD)
		return ENOTSUP;
	timer_sig = ev && ev->sigev_notify == SIGEV_SIGNAL ? ev->sigev_signo : ev ? 0 : SIGALRM;
	timer_made = true;
	*id = (timer_t)(uintptr_t)1;
	return 0;
}

int Sysdeps<TimerSettime>::operator()(timer_t, int flags, const struct itimerspec *__restrict val,
		struct itimerspec *__restrict old) {
	if (!timer_made || !val)
		return EINVAL;
	long long v = ts_us(val->it_value);
	if ((flags & TIMER_ABSTIME) && v) {
		struct timespec now;
		clock_gettime(CLOCK_REALTIME, &now);
		v -= ts_us(now);
		if (v <= 0)
			v = 1;
	}
	long long o[2] = {0, 0};
	int r = __banana->proc_alarm(timer_sig ? timer_sig : SIGALRM, timer_sig ? v : 0, ts_us(val->it_interval), o);
	if (r < 0)
		return -r;
	if (old) {
		us_ts(o[0], &old->it_value);
		us_ts(o[1], &old->it_interval);
	}
	return 0;
}

int Sysdeps<TimerGettime>::operator()(timer_t, struct itimerspec *cur) {
	struct itimerval v;
	sysdep<GetItimer>(ITIMER_REAL, &v);
	us_ts(tv_us(v.it_value), &cur->it_value);
	us_ts(tv_us(v.it_interval), &cur->it_interval);
	return 0;
}

int Sysdeps<TimerDelete>::operator()(timer_t) {
	if (timer_made && BANANA_HAS(__banana, proc_alarm))
		__banana->proc_alarm(SIGALRM, 0, 0, nullptr);
	timer_made = false;
	return 0;
}

int Sysdeps<TimerGetoverrun>::operator()(timer_t, int *out) {
	*out = 0;
	return 0;
}

// resource limits (docs/ABI.md): the kernel's, proc_cred's operation 8. A system
// before them (EINVAL) holds to these and takes no others.
static int limit_of(int pid, int res, const struct rlimit *now, struct rlimit *was) {
	if (res < 0 || res >= 16)
		return EINVAL;
	unsigned int ids[8] = {(unsigned int)pid, (unsigned int)res, now != nullptr, 0, 0, 0, 0, 0};
	if (now) {
		ids[4] = (unsigned int)now->rlim_cur;
		ids[5] = (unsigned int)((unsigned long)now->rlim_cur >> 32);
		ids[6] = (unsigned int)now->rlim_max;
		ids[7] = (unsigned int)((unsigned long)now->rlim_max >> 32);
	}
	int r = BANANA_HAS(__banana, proc_cred) ? __banana->proc_cred(8, ids, sizeof(ids)) : -EINVAL;
	if (r < 0)
		return -r;
	if (was) {
		was->rlim_cur = ids[4] | (unsigned long)ids[5] << 32;
		was->rlim_max = ids[6] | (unsigned long)ids[7] << 32;
	}
	return 0;
}

int Sysdeps<GetRlimit>::operator()(int res, struct rlimit *r) {
	if (res < 0 || res >= 16)
		return EINVAL;
	if (limit_of(0, res, nullptr, r) == 0)
		return 0;
	r->rlim_cur = r->rlim_max = RLIM_INFINITY;
	if (res == RLIMIT_NOFILE)
		r->rlim_cur = r->rlim_max = 256;      // (kernel/app.c's descriptors)
	if (res == RLIMIT_STACK)
		r->rlim_cur = r->rlim_max = 1ul << 20;  // (the main thread's)
	if (res == RLIMIT_CORE)
		r->rlim_cur = r->rlim_max = 0;
	return 0;
}

int Sysdeps<SetRlimit>::operator()(int res, const struct rlimit *r) {
	return limit_of(0, res, r, nullptr);
}

int Sysdeps<Prlimit>::operator()(int pid, int res, const struct rlimit *now, struct rlimit *was) {
	int e = limit_of(pid, res, now, was);
	// (reading a limit there is, refused: a system before them)
	return e == EINVAL && !now && res >= 0 && res < 16 ? ENOSYS : e;
}

// (the time in the system is counted with the program's own)
static constexpr int rusage_thread = 1;      // (RUSAGE_THREAD, which mlibc's header lacks)
int Sysdeps<GetRusage>::operator()(int who, struct rusage *r) {
	if (who != RUSAGE_SELF && who != RUSAGE_CHILDREN && who != rusage_thread)
		return EINVAL;
	memset(r, 0, sizeof(*r));
	banana::CpuTimes t;
	banana::cpu_times(&t);
	unsigned long long us = who == RUSAGE_CHILDREN ? t.kids : who == rusage_thread ? t.thread : t.own;
	r->ru_utime.tv_sec = us / 1000000;
	r->ru_utime.tv_usec = us % 1000000;
	return 0;
}

// nice values: a process's own (PRIO_PROCESS); a group's or a user's are
// not kept apart - who 0 (oneself) answers for them
static int nice_err(int r) { return r == -3 ? ESRCH : r == -13 ? EACCES : EPERM; }

int Sysdeps<GetPriority>::operator()(int which, id_t who, int *value) {
	if (which != PRIO_PROCESS && who != 0)
		return ESRCH;
	*value = 0;
	if (!BANANA_HAS(__banana, proc_nice) || !__banana->proc_nice)
		return 0;
	int r = __banana->proc_nice((int)who, 0, 0, value);
	return r ? nice_err(r) : 0;
}

int Sysdeps<SetPriority>::operator()(int which, id_t who, int prio) {
	if (which != PRIO_PROCESS && who != 0)
		return ESRCH;
	if (!BANANA_HAS(__banana, proc_nice) || !__banana->proc_nice)
		return 0;
	int v = 0, r = __banana->proc_nice((int)who, 1, prio, &v);
	return r ? nice_err(r) : 0;
}

// nice(): the process's own value, changed by inc (zsh: its background jobs)
int Sysdeps<Nice>::operator()(int inc, int *new_nice) {
	if (!BANANA_HAS(__banana, proc_nice) || !__banana->proc_nice) {
		*new_nice = 0;
		return 0;
	}
	int v = 0;
	if (int r = __banana->proc_nice(0, 0, 0, &v); r)
		return nice_err(r);
	int r = __banana->proc_nice(0, 1, v + inc, new_nice);
	return r ? nice_err(r) : 0;
}

} // namespace mlibc
