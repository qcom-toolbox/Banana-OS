// SPDX-License-Identifier: MIT
// Changing who a process runs as, and the smaller calls servers and
// terminal programs make (sshd, httpd, ping...): as the SDK's library
// answers them (sdk/lib/unix.c, tty.c, socket.c).
#include "common.hpp"
#include "ufd.hpp"
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/allocator.hpp>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <termios.h>
#include <time.h>

namespace {

using banana::err;

constexpr unsigned int KEEP = (unsigned int)-1;

// Unix's rules are the kernel's (proc_cred): what it refuses is EPERM. A
// failure must reach the program - a server that could not drop root stops
int set_cred(int op, unsigned int a, unsigned int b, unsigned int c) {
	if (!BANANA_HAS(__banana, proc_cred))
		return EPERM;
	unsigned int v[3] = {a, b, c};
	return __banana->proc_cred(op, v, sizeof(v)) == 0 ? 0 : EPERM;
}

int get_cred(int first, unsigned int *a, unsigned int *b, unsigned int *c) {
	unsigned int v[6] = {0, 0, 0, 0, 0, 0};
	if (!BANANA_HAS(__banana, proc_cred) || __banana->proc_cred(BANANA_CRED_GET, v, sizeof(v)) < 0)
		return EPERM;
	*a = v[first];
	*b = v[first + 1];
	*c = v[first + 2];
	return 0;
}

int tty(int fd) {
	return mlibc::sysdep<Isatty>(fd);
}

} // namespace

namespace mlibc {

int Sysdeps<SetUid>::operator()(uid_t uid) { return set_cred(BANANA_CRED_SETUID, uid, KEEP, KEEP); }
int Sysdeps<SetGid>::operator()(gid_t gid) { return set_cred(BANANA_CRED_SETGID, gid, KEEP, KEEP); }
int Sysdeps<SetEuid>::operator()(uid_t euid) { return set_cred(BANANA_CRED_SETRESUID, KEEP, euid, KEEP); }
int Sysdeps<SetEgid>::operator()(gid_t egid) { return set_cred(BANANA_CRED_SETRESGID, KEEP, egid, KEEP); }

int Sysdeps<SetResuid>::operator()(uid_t r, uid_t e, uid_t s) { return set_cred(BANANA_CRED_SETRESUID, r, e, s); }
int Sysdeps<SetResgid>::operator()(gid_t r, gid_t e, gid_t s) { return set_cred(BANANA_CRED_SETRESGID, r, e, s); }
int Sysdeps<GetResuid>::operator()(uid_t *r, uid_t *e, uid_t *s) { return get_cred(0, r, e, s); }
int Sysdeps<GetResgid>::operator()(gid_t *r, gid_t *e, gid_t *s) { return get_cred(3, r, e, s); }

// (POSIX: the saved id follows the effective one when the real id is set,
//  or the effective one becomes something other than the real id - else a
//  process that gave its ids up could take them back)
int Sysdeps<SetReuid>::operator()(uid_t r, uid_t e) {
	unsigned int cr, ce, cs;
	if (int x = get_cred(0, &cr, &ce, &cs); x)
		return x;
	unsigned int ne = e == KEEP ? ce : e;
	return set_cred(BANANA_CRED_SETRESUID, r, e, r != KEEP || (e != KEEP && e != cr) ? ne : KEEP);
}
int Sysdeps<SetRegid>::operator()(gid_t r, gid_t e) {
	unsigned int cr, ce, cs;
	if (int x = get_cred(3, &cr, &ce, &cs); x)
		return x;
	unsigned int ne = e == KEEP ? ce : e;
	return set_cred(BANANA_CRED_SETRESGID, r, e, r != KEEP || (e != KEEP && e != cr) ? ne : KEEP);
}

// the supplementary groups (the system keeps 16)
int Sysdeps<SetGroups>::operator()(size_t size, const gid_t *list) {
	if (size > 65536)
		return EINVAL;
	if (!BANANA_HAS(__banana, proc_cred))
		return EPERM;
	unsigned int v[16];
	if (size > 16)
		size = 16;
	for (size_t i = 0; i < size; i++)
		v[i] = list[i];
	return __banana->proc_cred(BANANA_CRED_SETGROUPS, v, size * sizeof(v[0])) == 0 ? 0 : EPERM;
}

int Sysdeps<GetGroups>::operator()(size_t size, gid_t *list, int *ret) {
	unsigned int v[16];
	int k = BANANA_HAS(__banana, proc_cred) ? __banana->proc_cred(BANANA_CRED_GROUPS, v, sizeof(v)) : 0;
	if (k < 0)
		k = 0;
	if (k > 16)
		k = 16;
	if (size) {
		if (size < (size_t)k)
			return EINVAL;
		for (int i = 0; i < k; i++)
			list[i] = v[i];
	}
	*ret = k;
	return 0;
}

int Sysdeps<SetHostname>::operator()(const char *buffer, size_t bufsize) {
	char n[64];
	if (!buffer || !bufsize || bufsize > 63)
		return EINVAL;
	memcpy(n, buffer, bufsize);
	n[bufsize] = 0;
	if (!BANANA_HAS(__banana, sethostname) || !__banana->sethostname)
		return ENOSYS;
	int r = __banana->sethostname(n);
	return r == 0 ? 0 : r == -1 ? EPERM : r == -22 ? EINVAL : EIO;
}

// -- files

// (the system has no advisory locks: every lock is granted)
int Sysdeps<Flock>::operator()(int fd, int op) {
	int how = op & ~LOCK_NB;
	if (how != LOCK_SH && how != LOCK_EX && how != LOCK_UN)
		return EINVAL;
	int r = __banana->fd_fcntl(fd, banana::fcntl_flock, op);
	return r < 0 && r != -EINVAL ? -r : 0;          // (EINVAL: an older system, without locks)
}
int Sysdeps<Fdatasync>::operator()(int fd) { return sysdep<Fsync>(fd); }
int Sysdeps<Syncfs>::operator()(int fd) { return sysdep<Fsync>(fd); }
int Sysdeps<Fadvise>::operator()(int, off_t, off_t, int) { return 0; }

int Sysdeps<Fallocate>::operator()(int fd, off_t offset, size_t size) {
	if (offset < 0 || !size)
		return EINVAL;
	struct stat st;
	if (int e = sysdep<Stat>(fsfd_target::fd, fd, "", 0, &st); e)
		return e;
	off_t end = offset + (off_t)size;
	return end > st.st_size ? sysdep<Ftruncate>(fd, (size_t)end) : 0;
}

int Sysdeps<Readv>::operator()(int fd, const struct iovec *iovs, int iovc, ssize_t *bytes_read) {
	if (iovc < 0 || iovc > 1024)
		return EINVAL;
	ssize_t done = 0;
	for (int i = 0; i < iovc; i++) {
		if (!iovs[i].iov_len)
			continue;
		ssize_t n = 0;
		if (int e = sysdep<Read>(fd, iovs[i].iov_base, iovs[i].iov_len, &n); e) {
			if (done)
				break;
			return e;
		}
		done += n;
		if ((size_t)n < iovs[i].iov_len)
			break;
		// the next part only if it is there now: what was read is not held back
		if (i + 1 < iovc) {
			struct pollfd p = {fd, POLLIN, 0};
			int k = 0;
			if (sysdep<Poll>(&p, 1, 0, &k) || k <= 0)
				break;
		}
	}
	*bytes_read = done;
	return 0;
}

int Sysdeps<Sendfile>::operator()(int outfd, int infd, off_t *offset, size_t count, ssize_t *out) {
	char buf[4096];
	size_t done = 0;
	int e = 0;
	while (done < count) {
		size_t n = count - done < sizeof(buf) ? count - done : sizeof(buf);
		ssize_t r = 0, w = 0;
		e = offset ? sysdep<Pread>(infd, buf, n, *offset + (off_t)done, &r) : sysdep<Read>(infd, buf, n, &r);
		if (e || !r)
			break;
		e = sysdep<Write>(outfd, buf, (size_t)r, &w);
		if (e)
			break;
		done += (size_t)w;
		if (w < r)
			break;
	}
	if (e && !done)
		return e;
	if (offset)
		*offset += (off_t)done;
	*out = (ssize_t)done;
	return 0;
}

// from a pipe or into one, by a copy: at least a byte, what one read gives at
// most (grep, whose output is /dev/null, drains its input with it)
int Sysdeps<Splice>::operator()(int in, off_t *in_off, int outfd, off_t *out_off, size_t size, unsigned int flags, ssize_t *out) {
	struct stat a, b;
	if (int e = sysdep<Stat>(fsfd_target::fd, in, "", 0, &a); e)
		return e;
	if (int e = sysdep<Stat>(fsfd_target::fd, outfd, "", 0, &b); e)
		return e;
	if (!S_ISFIFO(a.st_mode) && !S_ISFIFO(b.st_mode))
		return EINVAL;
	if ((S_ISFIFO(a.st_mode) && in_off) || (S_ISFIFO(b.st_mode) && out_off))
		return ESPIPE;
	*out = 0;
	if (!size)
		return 0;
	auto ready = [&](int fd, short what) {
		struct pollfd p = {fd, what, 0};
		int k = 0;
		return sysdep<Poll>(&p, 1, 0, &k) == 0 && k > 0;
	};
	if ((flags & SPLICE_F_NONBLOCK) && ((S_ISFIFO(a.st_mode) && !ready(in, POLLIN)) || (S_ISFIFO(b.st_mode) && !ready(outfd, POLLOUT))))
		return EAGAIN;
	char buf[16384];
	size_t n = size < sizeof(buf) ? size : sizeof(buf);
	ssize_t r = 0;
	if (int e = in_off ? sysdep<Pread>(in, buf, n, *in_off, &r) : sysdep<Read>(in, buf, n, &r); e)
		return e;
	ssize_t done = 0;
	while (done < r) {
		ssize_t w = 0;
		int e = out_off ? sysdep<Pwrite>(outfd, buf + done, (size_t)(r - done), *out_off + done, &w)
		                : sysdep<Write>(outfd, buf + done, (size_t)(r - done), &w);
		if (e == EINTR || e == EAGAIN) {        // (read already: it cannot be put back)
			struct pollfd p = {outfd, POLLOUT, 0};
			int k = 0;
			sysdep<Poll>(&p, 1, -1, &k);
			continue;
		}
		if (e)
			return e;
		done += w;
	}
	if (in_off)
		*in_off += done;
	if (out_off)
		*out_off += done;
	*out = done;
	return 0;
}

static int lock_range(const void *addr, size_t len) {
	uintptr_t a = (uintptr_t)addr, end = a + len;
	return end < a || end > 0x800000000000ull ? ENOMEM : 0;      // (not a program's memory)
}
int Sysdeps<Mlock>::operator()(const void *addr, size_t len) {
	if (int e = lock_range(addr, len))
		return e;
	return !lock_over(len) ? 0 : lock_over(1) ? EPERM : ENOMEM;
}
int Sysdeps<Munlock>::operator()(const void *addr, size_t len) { return lock_range(addr, len); }
static int all_locked;
int locks_new;
int Sysdeps<Mlockall>::operator()(int flags) {
	if (!flags || (flags & ~(MCL_CURRENT | MCL_FUTURE)))
		return EINVAL;
	if (lock_over(1))
		return EPERM;
	__atomic_store_n(&all_locked, 1, __ATOMIC_RELAXED);
	__atomic_store_n(&locks_new, (flags & MCL_FUTURE) != 0, __ATOMIC_RELAXED);
	return 0;
}
int Sysdeps<Munlockall>::operator()() {
	__atomic_store_n(&all_locked, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&locks_new, 0, __ATOMIC_RELAXED);
	return 0;
}
// what was written to files mapped shared: into them, and onto the disk
int Sysdeps<Msync>::operator()(void *addr, size_t, int flags) {
	if ((uintptr_t)addr & 4095 || (flags & ~(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) || (flags & (MS_ASYNC | MS_SYNC)) == (MS_ASYNC | MS_SYNC))
		return EINVAL;
	if ((flags & MS_INVALIDATE) && __atomic_load_n(&all_locked, __ATOMIC_RELAXED))
		return EBUSY;
	int fd;
	if (!(flags & MS_SYNC) || sysdep<Open>("/", O_RDONLY | O_DIRECTORY, 0, &fd))
		return 0;
	int e = sysdep<Fsync>(fd);
	sysdep<Close>(fd);
	return e == EIO ? EIO : 0;
}

// -- terminals

int Sysdeps<Tcdrain>::operator()(int fd) { return tty(fd); }
int Sysdeps<Tcsendbreak>::operator()(int fd, int) { return tty(fd); }
int Sysdeps<Tcflow>::operator()(int fd, int action) {
	return action < TCOOFF || action > TCION ? EINVAL : tty(fd);
}
int Sysdeps<Tcflush>::operator()(int fd, int queue) {
	if (queue < TCIFLUSH || queue > TCIOFLUSH)
		return EINVAL;
	if (int e = tty(fd); e)
		return e;
	__banana->tty_ioctl(fd, TCFLSH, (void *)(long)queue);     // (the console has no queue: nothing to do)
	return 0;
}
int Sysdeps<Tcgetwinsize>::operator()(int fd, struct winsize *w) {
	int r = 0;
	return sysdep<Ioctl>(fd, TIOCGWINSZ, w, &r);
}
int Sysdeps<Tcsetwinsize>::operator()(int fd, const struct winsize *w) {
	int r = 0;
	return sysdep<Ioctl>(fd, TIOCSWINSZ, const_cast<struct winsize *>(w), &r);
}

// -- signals and waiting

int Sysdeps<Pause>::operator()() {
	sigset_t cur;
	sysdep<Sigprocmask>(SIG_BLOCK, nullptr, &cur);
	return sysdep<Sigsuspend>(&cur);
}

// the mask set in the same call as the wait where the system can: a signal
// let in only for the wait must not come just before it
int banana_poll_masked(struct pollfd *fds, nfds_t count, int ms, const sigset_t *mask, int *num_events) {
	if (!mask)
		return sysdep<Poll>(fds, count, ms, num_events);
	// every signal held back first: one whose handler ran after the caller
	// looked for it and before the wait began would not end the wait (bash:
	// a ^C seen only at the next key)
	sigset_t all, old;
	sigfillset(&all);
	sysdep<Sigprocmask>(SIG_SETMASK, &all, &old);
	int e;
	unsigned long long m;
	memcpy(&m, mask, sizeof(m));
	if (BANANA_HAS(__banana, poll_mask) && !(__banana_ufd_any && __banana_ufd_any(fds, count))) {
		m &= ~(1ull << (SIGCANCEL - 1));
		int r = BCAN(poll_mask)(fds, (int)count, ms, &m);
		e = r < 0 ? err(r, EINVAL) : 0;
		if (!e) {
			*num_events = r;
			if (__banana_ufd_polled)
				__banana_ufd_polled(fds, count);
		}
	} else {
		bool came = BANANA_HAS(__banana, sig_pending) && (__banana->sig_pending() & ~m);
		sysdep<Sigprocmask>(SIG_SETMASK, mask, nullptr);    // (its handler runs here)
		e = came ? EINTR : sysdep<Poll>(fds, count, ms, num_events);
	}
	sysdep<Sigprocmask>(SIG_SETMASK, &old, nullptr);
	return e;
}

int Sysdeps<Ppoll>::operator()(struct pollfd *fds, nfds_t count, const struct timespec *ts, const sigset_t *mask,
                               int *num_events) {
	int ms = -1;
	if (ts) {
		if (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000L)
			return EINVAL;
		long long t = (long long)ts->tv_sec * 1000 + (ts->tv_nsec + 999999) / 1000000;
		ms = ts->tv_sec > 2000000 || t > 0x7fffffff ? 0x7fffffff : (int)t;
	}
	return banana_poll_masked(fds, count, ms, mask, num_events);
}

// is the kernel's /proc/sys/kernel/banana_abi (docs/ABI.md) at least that?
static bool banana_abi_is(int least) {
	static int abi;
	int v = __atomic_load_n(&abi, __ATOMIC_RELAXED);
	if (!v) {
		int fd;
		char b[8] = {};
		ssize_t n;
		v = 1;
		if (!sysdep<Open>("/proc/sys/kernel/banana_abi", O_RDONLY | O_CLOEXEC, 0, &fd)) {
			if (!sysdep<Read>(fd, b, sizeof(b) - 1, &n))
				for (int i = 0; b[i] >= '0' && b[i] <= '9'; i++)
					v = (i ? v * 10 : 0) + b[i] - '0';
			sysdep<Close>(fd);
		}
		__atomic_store_n(&abi, v, __ATOMIC_RELAXED);
	}
	return v >= least;
}

int Sysdeps<Waitid>::operator()(idtype_t type, id_t id, siginfo_t *info, int options) {
	pid_t pid = type == P_ALL ? -1 : type == P_PGID ? -(pid_t)id : (pid_t)id, r = 0;
	int st = 0;
	// (WNOWAIT: an older kernel would not keep the child - said, not ignored)
	if ((options & WNOWAIT) && !banana_abi_is(4))
		return ENOSYS;
	if (int e = sysdep<Waitpid>(pid, &st, options & (WNOHANG | WUNTRACED | WCONTINUED | WNOWAIT), nullptr, &r); e)
		return e;
	if (info) {
		memset(info, 0, sizeof(*info));
		if (r > 0) {
			info->si_signo = SIGCHLD;
			info->si_pid = r;
			info->si_code = WIFSIGNALED(st) ? CLD_KILLED : WIFSTOPPED(st) ? CLD_STOPPED : WIFCONTINUED(st) ? CLD_CONTINUED : CLD_EXITED;
			info->si_status = WIFSIGNALED(st) ? WTERMSIG(st) : WIFSTOPPED(st) ? WSTOPSIG(st) : WIFCONTINUED(st) ? SIGCONT : WEXITSTATUS(st);
		}
	}
	return 0;
}

// -- time and the machine

// (an order to the kernel, root's: kernel/clockctl.h. Whole seconds)
int Sysdeps<ClockSet>::operator()(int clock, time_t secs, long nanos) {
	if (clock != CLOCK_REALTIME || secs < 0 || nanos < 0 || nanos >= 1000000000L)
		return EINVAL;
	int fd, e = sysdep<Open>("/proc/clock", O_WRONLY, 0, &fd);
	if (e)
		return e == EACCES ? EPERM : e == ENOENT ? ENOSYS : e;
	char b[48];
	ssize_t n = snprintf(b, sizeof(b), "utc %lld.%09ld", (long long)secs, nanos), done;
	e = sysdep<Write>(fd, b, (size_t)n, &done);
	if (e == EINVAL) {      // (older systems: whole seconds)
		n = snprintf(b, sizeof(b), "utc %lld", (long long)secs + (nanos >= 500000000L));
		e = sysdep<Write>(fd, b, (size_t)n, &done);
	}
	sysdep<Close>(fd);
	return e == ERANGE ? EINVAL : e;
}

int Sysdeps<ClockGetres>::operator()(int clock, time_t *secs, long *nanos) {
	time_t s;
	long ns;
	if (clock < 0 ? sysdep<ClockGet>(clock, &s, &ns) != 0 : clock > CLOCK_BOOTTIME)
		return EINVAL;
	*secs = 0;
	*nanos = 1000;          // (the system's counter: well under a microsecond)
	return 0;
}

// (in ticks of sysconf(_SC_CLK_TCK) = 100)
int Sysdeps<Times>::operator()(struct tms *t, clock_t *out) {
	if (t) {
		banana::CpuTimes c;
		banana::cpu_times(&c);
		memset(t, 0, sizeof(*t));
		t->tms_utime = c.own / 10000;
		t->tms_cutime = c.kids / 10000;
	}
	*out = (clock_t)(__banana->ticks_ms() / 10);
	return 0;
}

int Sysdeps<GetLoadavg>::operator()(double *samples) {
	samples[0] = samples[1] = samples[2] = 0;
	int fd = __banana->open("/proc/loadavg", BANANA_O_READ);
	if (fd < 0)
		return ENOSYS;
	char b[96];
	long n = __banana->read(fd, b, sizeof(b));
	__banana->close(fd);
	int k = 0;                               // "0.12 0.34 0.56 1/80 1234"
	double unit = 0;
	for (long i = 0; i < n && k < 3; i++) {
		if (b[i] >= '0' && b[i] <= '9') {
			samples[k] = unit ? samples[k] + (b[i] - '0') * unit : samples[k] * 10 + (b[i] - '0');
			unit /= 10;
		} else if (b[i] == '.') {
			unit = 0.1;
		} else {
			unit = 0;
			k++;
		}
	}
	return k == 3 ? 0 : EIO;
}

int Sysdeps<Sysinfo>::operator()(struct sysinfo *i) {
	unsigned long long total = 0, avail = 0;
	memset(i, 0, sizeof(*i));
	__banana->mem_info(&total, &avail);
	i->uptime = (long)(__banana->ticks_ms() / 1000u);
	i->totalram = (unsigned long)(total / 4096);
	i->freeram = (unsigned long)(avail / 4096);
	i->mem_unit = 4096;
	i->procs = 1;
	return 0;
}

// -- the network interfaces by name: lo (1), eth0 (2)

int Sysdeps<IfNametoindex>::operator()(const char *name, unsigned int *ret) {
	*ret = !strcmp(name, "lo") ? 1 : !strcmp(name, "eth0") ? 2 : 0;
	return *ret ? 0 : ENODEV;
}
int Sysdeps<IfIndextoname>::operator()(unsigned int index, char *name) {
	if (index < 1 || index > 2)
		return ENXIO;
	strcpy(name, index == 1 ? "lo" : "eth0");
	return 0;
}

// -- the kernel's log (dmesg)

namespace {
/* the kernel's log as Linux's syslog(2) gives it: "<6>[    1.234000] text"
 * a line (the kernel writes "[    1.234] text"; a line without a time has
 * the one before it's); the newest whole lines that fit in len */
int klog_linux(char* buf, int len, int* out) {
    int cap = len < 65536 ? len : 65536;
    char* raw = (char*)malloc((size_t)cap + 1);
    if (!raw) return ENOMEM;
    int n = __banana->klog_read(raw, cap);
    if (n < 0) { free(raw); return EFAULT; }
    raw[n] = 0;
    char* s = raw;
    if (n == cap) { char* nl = strchr(s, '\n'); s = nl ? nl + 1 : raw + n; }    /* (the oldest line, cut) */
    int lines = 1;
    for (char* c = s; *c; c++) lines += *c == '\n';
    size_t ocap = (size_t)(raw + n - s) + (size_t)lines * 20 + 1;
    char* o = (char*)malloc(ocap);
    if (!o) { free(raw); return ENOMEM; }
    size_t on = 0;
    unsigned long sec = 0, usec = 0;
    while (*s) {
        char* e = strchr(s, '\n');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        char* t = s;
        if (*t == '[') {                                /* "[    1.234] " */
            char* q = t + 1;
            while (*q == ' ') q++;
            unsigned long a = 0, b = 0, digits = 0;
            while (*q >= '0' && *q <= '9') a = a * 10 + (unsigned long)(*q++ - '0');
            if (*q == '.') {
                q++;
                while (*q >= '0' && *q <= '9') { if (digits < 6) { b = b * 10 + (unsigned long)(*q - '0'); digits++; } q++; }
                while (digits < 6) { b *= 10; digits++; }
                if (*q == ']') {
                    sec = a; usec = b;
                    q++;
                    if (*q == ' ') q++;
                    l -= (size_t)(q - t);
                    t = q;
                }
            }
        }
        if (l || e) on += (size_t)snprintf(o + on, ocap - on, "<6>[%5lu.%06lu] %.*s\n", sec, usec, (int)l, t);
        if (!e) break;
        s = e + 1;
    }
    size_t from = 0;                                    /* (too much: the newest lines) */
    if (on > (size_t)len) {
        from = on - (size_t)len;
        while (from < on && o[from - 1] != '\n') from++;
    }
    memcpy(buf, o + from, on - from);
    free(o);
    free(raw);
    *out = (int)(on - from);
    return 0;
}
} // namespace

int Sysdeps<Klogctl>::operator()(int type, char *buf, int len, int *out) {
	*out = 0;
	if (type == 10) {                       // SYSLOG_ACTION_SIZE_BUFFER
		*out = 65536;
		return 0;
	}
	if (type == 3 || type == 4) {           // READ_ALL, READ_CLEAR
		if (!BANANA_HAS(__banana, klog_read) || !__banana->klog_read)
			return ENOSYS;
		if (!buf || len < 0)
			return EINVAL;
		return klog_linux(buf, len, out);
	}
	return type == 0 || type == 1 || type >= 5 ? 0 : EINVAL;  // (open, close, clear, console level)
}

} // namespace mlibc
