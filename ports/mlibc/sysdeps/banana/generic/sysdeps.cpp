// SPDX-License-Identifier: MIT
// mlibc's system dependencies on Banana OS: each one a call through the
// table the system gives the program (__banana, banana_api.h). Banana OS has
// no system calls of Linux's kind; its newer calls take Linux's constants
// and return -errno, its first ones (open, read, write) -1 - their errno is
// found out the way the SDK's own C library does (sdk/lib/posix.c).
// first: its field names (si_addr...) are macros in <signal.h>
#include <banana_api.h>
#include "common.hpp"
#include "ufd.hpp"
#include <abi-bits/errno.h>
#include <abi-bits/fcntl.h>
#include <abi-bits/vm-flags.h>
#include <abi-bits/utsname.h>
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/tcb.hpp>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>

extern "C" const banana_api_t *__banana;

namespace {

int err_of(long r) { return r < -1 ? (int)-r : EIO; }

// a file's date: seconds, and above their 32 bits nanoseconds - if the system
// was asked for them (ustat_ns in atime) and has them
void put_ts(struct timespec *ts, long long t) {
	ts->tv_sec = t & 0xFFFFFFFF;
	ts->tv_nsec = t >> 32;
}
constexpr long long ustat_ns = 0x4E616E6F54696D65;       // (kernel/app.c)
constexpr unsigned long long ustat_born = 0x426F726E54696D65;    // (in dev: when it was made, above its 32 bits)

// a path's kind, for the errno of a call that said only -1
int why_not(const char *path) {
	banana_stat_t st;
	if (__banana->stat(path, &st) != 0)
		return ENOENT;
	return st.is_dir ? EISDIR : EMFILE;
}

unsigned long long uptime_ns() {
	unsigned long long ns = 0;
	if (BANANA_HAS(__banana, uptime_ns) && __banana->uptime_ns(&ns) == 0)
		return ns;
	return (unsigned long long)__banana->ticks_ms() * 1000000ull;
}

// ns since 1970: the system's (proc_alarm with signal -1). Systems before that
// tell whole seconds only: those, kept steady by the uptime between them
long long realtime_ns() {
	static int none;
	long long t[2];
	if (!none && BANANA_HAS(__banana, proc_alarm) && __banana->proc_alarm) {
		if (__banana->proc_alarm(-1, 0, 0, t) == 0)
			return t[0];
		none = 1;
	}
	static long long base;
	static int anchored;
	long long ns = (long long)uptime_ns();
	long long chip = (long long)__banana->time_utc() * 1000000000ll;
	long long now = base + ns;
	if (!anchored || now - chip > 2000000000ll || chip - now > 2000000000ll) {
		base = chip + 500000000ll - ns;
		anchored = 1;
		now = base + ns;
	}
	return now;
}

} // namespace

// (files.cpp: the folders being read)
void __banana_dir_closed(int fd);
bool __banana_dir_rewind(int fd);

mode_t __banana_umask();        // (files.cpp)

namespace banana {

// /proc/PID/cputime: "process N\nchildren N\nthread N\n"; 0, 1 (it could not be opened) or 2
static int read_times(const char *path, CpuTimes *t) {
	unsigned long long *f[3] = {&t->own, &t->kids, &t->thread};
	*t = {};
	int fd = __banana->open(path, BANANA_O_READ);
	if (fd < 0)
		return 1;
	char b[128];
	long n = __banana->read(fd, b, sizeof(b));
	__banana->close(fd);
	int k = 0;
	bool in = false;
	for (long i = 0; i < n && k < 3; i++) {
		if (b[i] >= '0' && b[i] <= '9') {
			*f[k] = *f[k] * 10 + (unsigned)(b[i] - '0');
			in = true;
		} else if (in) {
			in = false;
			k++;
		}
	}
	return k == 3 ? 0 : 2;
}

// another process's (clock_getcpuclockid)
static bool cpu_times_of(int pid, CpuTimes *t) {
	char path[40];
	snprintf(path, sizeof(path), "/proc/%d/cputime", pid);
	return read_times(path, t) == 0;
}

bool cpu_times(CpuTimes *t) {
	static CpuTimes last;                    // (for want of a descriptor: not another clock's time)
	static bool known;
	banana_ipc_t q = {};
	if (ipc(BANANA_IPC_CPUTIME, &q) == 0) {
		*t = {(unsigned long long)q.a[0], (unsigned long long)q.a[1], (unsigned long long)q.a[2]};
		return true;
	}
	// (a system from before that, or a process that may not make the call)
	int r = read_times("/proc/self/cputime", t);
	if (r == 1) {
		*t = last;
		return known;
	}
	if (r)
		return false;
	last = *t;
	return known = true;
}

} // namespace banana

namespace mlibc {

// mlibc's own messages (what it fell back to, what it lacks): on stderr only
// with MLIBC_DEBUG set - otherwise they land in the middle of a program's
// output (bash -c's, a pipe's). The last one is kept: a panic prints it.
static char last_log[256];
static int log_on = -1;

void Sysdeps<LibcLog>::operator()(const char *msg) {
	size_t n = strlen(msg);
	if (n >= sizeof(last_log))
		n = sizeof(last_log) - 1;
	memcpy(last_log, msg, n);
	last_log[n] = 0;
	if (log_on < 0) {
		const char *e = getenv("MLIBC_DEBUG");
		log_on = e && *e && strcmp(e, "0");
	}
	if (!log_on)
		return;
	__banana->write(2, msg, strlen(msg));
	__banana->write(2, "\n", 1);
}

void Sysdeps<LibcPanic>::operator()() {
	if (last_log[0] && log_on != 1) {
		__banana->write(2, last_log, strlen(last_log));
		__banana->write(2, "\n", 1);
	}
	log_on = 1;
	sysdep<LibcLog>("mlibc: panic");
	// Ends as abort() does, so that whoever waits for it knows - but by the
	// system's default, not the program's own handler: its memory may be
	// anybody's by now (__stack_chk_fail)
	if (BANANA_HAS(__banana, sig_action)) {
		unsigned long long set = 1ull << (SIGABRT - 1), old;
		__banana->sig_action(SIGABRT, BANANA_SIG_DEFAULT, 0);
		__banana->sig_mask(SIG_UNBLOCK, &set, &old);
		__banana->proc_kill(__banana->app_id(), SIGABRT);
	}
	__banana->exit(128 + SIGABRT);
	__builtin_trap();
}

void Sysdeps<Exit>::operator()(int status) {
	__banana->exit(status);
	__builtin_trap();
}

int Sysdeps<Isatty>::operator()(int fd) {
	unsigned char termios[256];
	if (!BANANA_HAS(__banana, tty_ioctl))
		return fd <= 2 ? 0 : ENOTTY;
	return __banana->tty_ioctl(fd, 0x5401 /* TCGETS */, termios) == 0 ? 0 : ENOTTY;
}

int Sysdeps<Write>::operator()(int fd, const void *buf, size_t size, ssize_t *ret) {
	if (banana::is_ufd(fd))
		return __banana_ufd_write(fd, buf, size, ret);
	long r = BCAN(write)(fd, buf, size);
	if (r < 0) {
		banana::ran_dry(fd, POLLOUT, 0, 0, err_of(r) == EAGAIN);
		return err_of(r);
	}
	banana::ran_dry(fd, POLLOUT, r, size, false);
	*ret = r;
	return 0;
}

int Sysdeps<Read>::operator()(int fd, void *buf, size_t size, ssize_t *ret) {
	if (banana::is_ufd(fd))
		return __banana_ufd_read(fd, buf, size, ret);
	long r = BCAN(read)(fd, buf, size);
	if (r < 0) {
		banana::ran_dry(fd, POLLIN, 0, 0, err_of(r) == EAGAIN);
		return err_of(r);
	}
	banana::ran_dry(fd, POLLIN, r, size, false);
	*ret = r;
	return 0;
}

int Sysdeps<Open>::operator()(const char *name, int flags, mode_t mode, int *fd) {
	banana::Path p{name};
	if (p.e)
		return p.e;
	const char *path = p.s;
	int f = 0;
	int acc = flags & O_ACCMODE;
	if (acc == O_RDONLY || acc == O_RDWR) f |= BANANA_O_READ;
	if (acc == O_WRONLY || acc == O_RDWR) f |= BANANA_O_WRITE;
	if ((flags & O_CREAT) && !(flags & O_DIRECTORY)) f |= BANANA_O_CREATE;
	if (flags & O_TRUNC) f |= BANANA_O_TRUNC;
	if (flags & O_APPEND) f |= BANANA_O_APPEND;
	if (flags & O_NOCTTY) f |= BANANA_O_NOCTTY;
	if (flags & O_NONBLOCK) f |= O_NONBLOCK;     // (a named pipe: the open itself does not wait)
	if ((flags & O_CREAT) && (flags & O_EXCL)) f |= O_EXCL;     // (asked again below: an older system does not)
	if (flags & O_PATH) f |= O_PATH | BANANA_O_READ;     // (a pipe or a socket: only its name)
	banana_stat_t st;
	int there = __banana->stat(path, &st) == 0;
	if ((flags & O_DIRECTORY) && there && !st.is_dir)
		return ENOTDIR;
	// (a link itself counts: one that points nowhere is there too)
	bool excl = (flags & O_CREAT) && (flags & O_EXCL);
	if ((flags & O_CREAT) && *path && path[strlen(path) - 1] == '/')
		return EISDIR;               // ("x/" is no file's name)
	if (excl && there)
		return EEXIST;
	banana_ustat_t us;
	if ((excl || (flags & O_NOFOLLOW)) && BANANA_HAS(__banana, fs_ustat) && __banana->fs_ustat(path, 0, &us) == 0) {
		if (excl)
			return EEXIST;
		if (S_ISLNK(us.mode))
			return flags & O_DIRECTORY ? ENOTDIR : ELOOP;
	}
	int r = BCAN(open)(path, f);
	if (r < -1)
		return -r;
	if (r < 0)
		return why_not(path);
	// (the system made it 0644; the descriptor writes whatever the mode says)
	if ((flags & O_CREAT) && !there && BANANA_HAS(__banana, fs_fdattr)) {
		mode_t left = mode & ~__banana_umask() & 07777;
		if (left != 0644)
			__banana->fs_fdattr(r, 1, left, 0);
	}
	if ((flags & O_CLOEXEC) && BANANA_HAS(__banana, fd_fcntl))
		__banana->fd_fcntl(r, F_SETFD, FD_CLOEXEC);
	if ((flags & O_NONBLOCK) && BANANA_HAS(__banana, fd_fcntl))
		__banana->fd_fcntl(r, F_SETFL, O_NONBLOCK);
	*fd = r;
	return 0;
}

int Sysdeps<Close>::operator()(int fd) {
	if (banana::is_ufd(fd))
		return __banana_ufd_close(fd);
	__banana_dir_closed(fd);
	if (__banana_ufd_gone)
		__banana_ufd_gone(fd);
	int r = __banana->close(fd);
	return r < 0 ? (r < -1 ? -r : EBADF) : 0;
}

int Sysdeps<Seek>::operator()(int fd, off_t offset, int whence, off_t *new_offset) {
	if (banana::is_ufd(fd))
		return ESPIPE;
	if (offset == 0 && whence == SEEK_SET && __banana_dir_rewind(fd)) {
		*new_offset = 0;
		return 0;
	}
	// SEEK_DATA / SEEK_HOLE: no file here has holes - all of it is data, and
	// the one hole is at its end (as Linux on a file system without them)
	if (whence == SEEK_DATA || whence == SEEK_HOLE) {
		struct stat st;
		if (int e = sysdep<Stat>(fsfd_target::fd, fd, "", 0, &st))
			return e;
		if (offset < 0 || offset >= st.st_size)
			return ENXIO;
		off_t to = whence == SEEK_DATA ? offset : st.st_size;
		if (__banana->seek(fd, to, SEEK_SET) < 0)
			return EINVAL;
		*new_offset = to;
		return 0;
	}
	long r = __banana->seek(fd, offset, whence);
	if (r < 0) {
		banana_ustat_t st;
		if (whence == SEEK_SET && BANANA_HAS(__banana, fs_fdattr) && __banana->fs_fdattr(fd, 7, offset, 0) == 0) {
			*new_offset = offset;    // (a folder: rewinddir, seekdir)
			return 0;
		}
		if (r < -1)
			return (int)-r;
		return __banana->fs_fdstat(fd, &st) == 0 ? EINVAL : ESPIPE;
	}
	*new_offset = r;
	return 0;
}

namespace {
// what fstat says of a descriptor that is no file (as the SDK's own library:
// sdk/lib/ufs.c) - gawk, grep... look at their input that way
int dev_stat(const char *path, struct stat *st);
int fd_stat_other(int fd, struct stat *st) {
	banana_fdinfo_t fi;
	if (!BANANA_HAS(__banana, fd_info) || __banana->fd_info(fd, &fi) != 0)
		return EBADF;
	if (fi.type == BANANA_FD_PTS) {
		char name[32];
		unsigned m = (unsigned)fi.size & 0xFF;
		if (!(fi.size & BANANA_TTY_CONSOLE))
			snprintf(name, sizeof(name), "/dev/pts/%u", (unsigned)fi.size);
		else if (m == 64)
			strcpy(name, "/dev/ttyS0");
		else
			snprintf(name, sizeof(name), "/dev/tty%u", m);
		if (dev_stat(name, st) == 0)
			return 0;
	}
	memset(st, 0, sizeof(*st));
	st->st_blksize = 4096;
	static const unsigned dev_minor[] = {0, 3, 5, 7, 8};   // /dev/null, zero, full, random
	bool chr = fi.type == BANANA_FD_TERM || fi.type == BANANA_FD_PTM || fi.type == BANANA_FD_PTS ||
	           fi.type == BANANA_FD_DEV;
	st->st_mode = fi.type == BANANA_FD_DIR ? S_IFDIR | 0755
	            : chr ? S_IFCHR | (fi.type == BANANA_FD_DEV ? 0666 : 0620)
	            : fi.is_sock || fi.type == BANANA_FD_SOCK ? S_IFSOCK | 0777 : S_IFIFO | 0600;
	st->st_rdev = fi.type == BANANA_FD_PTS
	                  ? ((fi.size & BANANA_TTY_CONSOLE) ? (4u << 8) | (fi.size & 0xFF) : (136u << 8) | (unsigned)fi.size)
	            : fi.type == BANANA_FD_PTM ? (5u << 8) | 2u
	            : fi.type == BANANA_FD_DEV && fi.size < 5 ? (1u << 8) | dev_minor[fi.size] : 0x8800;
	st->st_nlink = 1;
	st->st_uid = st->st_gid = 1000;
	st->st_ino = (ino_t)(fi.id >> 4);
	st->st_dev = chr ? 0x16 : 0xF;
	if (fi.type == BANANA_FD_DEV || fi.type == BANANA_FD_PTS) {
		st->st_dev = 5;
		st->st_ino = (ino_t)(1000 + st->st_rdev);
	}
	return 0;
}
// a /dev device's stat, as the SDK's own library (sdk/lib/tty.c): 0, or -1
// if path names none (the kernel's file systems do not have /dev)
int dev_stat(const char *path, struct stat *st) {
	static const struct { const char *name; unsigned mode, major, minor; } devs[] = {
		{"null", S_IFCHR | 0666, 1, 3}, {"zero", S_IFCHR | 0666, 1, 5}, {"full", S_IFCHR | 0666, 1, 7},
		{"random", S_IFCHR | 0666, 1, 8}, {"urandom", S_IFCHR | 0666, 1, 9}, {"tty", S_IFCHR | 0666, 5, 0},
		{"console", S_IFCHR | 0600, 5, 1}, {"ptmx", S_IFCHR | 0666, 5, 2}, {"pts", S_IFDIR | 0755, 0, 0},
		{"fd", S_IFDIR | 0755, 0, 0},
	};
	if (strncmp(path, "/dev/", 5))
		return -1;
	char nb[64];
	size_t l = strlen(path + 5);
	if (l >= sizeof(nb))
		return -1;
	memcpy(nb, path + 5, l + 1);
	while (l > 0 && nb[l - 1] == '/')
		nb[--l] = 0;
	const char *n = !strcmp(nb, "fd/.") || !strcmp(nb, "fd/..") ? "fd" : nb;
	// /dev/fd/N, /dev/stdin...: what descriptor N is
	int fdn = !strcmp(n, "stdin") ? 0 : !strcmp(n, "stdout") ? 1 : !strcmp(n, "stderr") ? 2 : -1;
	if (fdn < 0 && !strncmp(n, "fd/", 3) && n[3] >= '0' && n[3] <= '9') {
		fdn = 0;
		for (const char *c = n + 3; *c; c++) {
			if (*c < '0' || *c > '9' || fdn > 100000)
				return -1;
			fdn = fdn * 10 + (*c - '0');
		}
	}
	if (fdn >= 0)
		return sysdep<Stat>(fsfd_target::fd, fdn, "", 0, st) ? -1 : 0;
	memset(st, 0, sizeof(*st));
	st->st_nlink = 1;
	st->st_blksize = 4096;
	for (auto &d : devs) {
		if (strcmp(n, d.name))
			continue;
		st->st_mode = d.mode;
		st->st_rdev = (d.major << 8) | d.minor;
		st->st_ino = 1000 + st->st_rdev;
		st->st_dev = 5;
		return 0;
	}
	// the consoles: tty1..6, ttyS0; the ptys: pts/N (there, and not locked)
	unsigned rdev = 0;
	if (!strncmp(n, "tty", 3) && ((n[3] >= '0' && n[3] <= '6' && !n[4]) || !strcmp(n + 3, "S0")))
		rdev = (4u << 8) | (n[3] == 'S' ? 64u : (unsigned)(n[3] - '0'));
	else if (!strncmp(n, "pts/", 4) && n[4] >= '0' && n[4] <= '9')
		rdev = (136u << 8) | (unsigned)strtol(n + 4, nullptr, 10);
	else
		return -1;
	banana_ustat_t u;
	u.atime = u.ctime = ustat_ns;
	u.dev = 0;
	if (__banana->fs_ustat(path, 1, &u) == 0) {
		st->st_mode = u.mode;
		st->st_uid = u.uid;
		st->st_gid = u.gid;
		put_ts(&st->st_atim, u.atime);
		put_ts(&st->st_mtim, u.mtime);
		put_ts(&st->st_ctim, u.ctime);
		st->st_rdev = rdev;
		st->st_ino = 1000 + rdev;
		st->st_dev = 5;
		return 0;
	}
	// (a system from before terminals had an owner)
	int fd = __banana->open(path, BANANA_O_READ | BANANA_O_WRITE | BANANA_O_NOCTTY);
	if (fd < 0)
		return -1;
	__banana->close(fd);
	st->st_mode = S_IFCHR | 0620;
	st->st_rdev = rdev;
	st->st_ino = 1000 + rdev;
	st->st_dev = 5;
	st->st_uid = st->st_gid = 1000;
	return 0;
}
} // namespace

namespace {
// *born: when it was made, 0 not known
int stat_of(fsfd_target fsfdt, int fd, const char *path, int flags, struct stat *out, uint32_t *born) {
	if (!BANANA_HAS(__banana, fs_ustat))
		return ENOSYS;
	banana_ustat_t st;
	st.atime = st.ctime = ustat_ns;
	st.dev = born ? ustat_born : 0;
	if (born)
		*born = 0;
	int r;
	if (fsfdt == fsfd_target::fd || (fsfdt == fsfd_target::fd_path && (!path || !path[0]) && (flags & AT_EMPTY_PATH))) {
		if (banana::is_ufd(fd))
			return __banana_ufd_stat(fd, out);
		if (fd == AT_FDCWD && fsfdt != fsfd_target::fd)
			return sysdep<Stat>(fsfd_target::path, AT_FDCWD, ".", 0, out);
		r = __banana->fs_fdstat(fd, &st);
		if (r < 0)
			return fd_stat_other(fd, out);  // a pipe, a terminal, a socket...
	} else {
		banana::Path full{fsfdt == fsfd_target::path ? AT_FDCWD : fd, path};
		if (full.e)
			return full.e;
		const char *p = full.s;
		if (!strncmp(p, "/dev/", 5) && dev_stat(p, out) == 0)
			return 0;
		r = __banana->fs_ustat(p, !(flags & AT_SYMLINK_NOFOLLOW), &st);
	}
	if (r < 0)
		return -r;
	memset(out, 0, sizeof(*out));
	if (born)
		*born = (uint32_t)(st.dev >> 32);
	out->st_dev = st.dev & 0xFFFFFFFF;
	out->st_ino = st.ino;
	out->st_nlink = st.nlink;
	out->st_mode = st.mode;
	out->st_uid = st.uid;
	out->st_gid = st.gid;
	out->st_size = (off_t)st.size;
	out->st_blksize = 4096;
	out->st_blocks = (blkcnt_t)((st.size + 511) / 512);
	put_ts(&out->st_atim, st.atime);
	put_ts(&out->st_mtim, st.mtime);
	put_ts(&out->st_ctim, st.ctime);
	return 0;
}
} // namespace

int Sysdeps<Stat>::operator()(fsfd_target fsfdt, int fd, const char *path, int flags, struct stat *out) {
	return stat_of(fsfdt, fd, path, flags, out, nullptr);
}

int Sysdeps<Statx>::operator()(int dirfd, const char *path, int flags, unsigned int, struct statx *out) {
	struct stat st;
	uint32_t born;
	if (int e = stat_of(fsfd_target::fd_path, dirfd, path, flags & (AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH), &st, &born))
		return e;
	auto when = [](struct statx_timestamp *t, const struct timespec &ts) {
		t->tv_sec = ts.tv_sec;
		t->tv_nsec = (uint32_t)ts.tv_nsec;
	};
	memset(out, 0, sizeof(*out));
	out->stx_mask = STATX_BASIC_STATS | (born ? STATX_BTIME : 0);
	out->stx_blksize = (uint32_t)st.st_blksize;
	out->stx_nlink = (uint32_t)st.st_nlink;
	out->stx_uid = st.st_uid;
	out->stx_gid = st.st_gid;
	out->stx_mode = (uint16_t)st.st_mode;
	out->stx_ino = st.st_ino;
	out->stx_size = (uint64_t)st.st_size;
	out->stx_blocks = (uint64_t)st.st_blocks;
	when(&out->stx_atime, st.st_atim);
	when(&out->stx_mtime, st.st_mtim);
	when(&out->stx_ctime, st.st_ctim);
	out->stx_btime.tv_sec = born;
	out->stx_rdev_major = major(st.st_rdev);
	out->stx_rdev_minor = minor(st.st_rdev);
	out->stx_dev_major = major(st.st_dev);
	out->stx_dev_minor = minor(st.st_dev);
	return 0;
}

int Sysdeps<Openat>::operator()(int dirfd, const char *path, int flags, mode_t mode, int *fd) {
	banana::Path full{dirfd, path};
	return full.e ? full.e : sysdep<Open>(full.s, flags, mode, fd);
}

int Sysdeps<TcbSet>::operator()(void *pointer) {
	return __banana->tls_set(pointer) == 0 ? 0 : EINVAL;
}

namespace {
int prot_of(int prot) {
	return (prot & PROT_READ ? BANANA_PROT_READ : 0) | (prot & PROT_WRITE ? BANANA_PROT_WRITE : 0) |
	       (prot & PROT_EXEC ? BANANA_PROT_EXEC : 0);
}
} // namespace

int Sysdeps<AnonAllocate>::operator()(size_t size, void **pointer) {
	void *p = __banana->vm_map(nullptr, size, BANANA_PROT_READ | BANANA_PROT_WRITE, 0);
	if (!p)
		return ENOMEM;
	*pointer = p;
	return 0;
}

int Sysdeps<AnonFree>::operator()(void *pointer, size_t size) {
	return __banana->vm_unmap(pointer, size) == 0 ? 0 : EINVAL;
}

// mremap: a mapping shrinks where it is; it does not grow (ENOMEM), as the
// system's own C library (the kernel moves no mappings)
int Sysdeps<VmRemap>::operator()(void *pointer, size_t size, size_t new_size, void **window) {
	uintptr_t a = (uintptr_t)pointer;
	if ((a & 4095) || !new_size)
		return EINVAL;
	size_t o = (size + 4095) & ~(size_t)4095, n = (new_size + 4095) & ~(size_t)4095;
	if (n < o) {
		if (int e = sysdep<VmUnmap>((char *)pointer + n, o - n))
			return e;
	} else if (n > o) {
		return ENOMEM;
	}
	*window = pointer;
	return 0;
}

int Sysdeps<VmMap>::operator()(void *hint, size_t size, int prot, int flags, int fd, off_t offset, void **window) {
	if (locks_new && lock_over(size))     // (after mlockall(MCL_FUTURE))
		return EAGAIN;
	int bf = (flags & MAP_FIXED) ? BANANA_MAP_FIXED : 0;
	if (!(flags & MAP_ANONYMOUS)) {
		if (fd < 0)
			return EBADF;
		// shared, a file or a memory file (memfd_create): the same pages as
		// every other mapping of it, and what is written there is the
		// file's (the 2: MAP_FD_SHARED, kernel/app.c; an older system
		// maps memory files only: -19 for a file to be written)
		if ((flags & MAP_SHARED) && BANANA_HAS(__banana, vm_map_fd)) {
			long r = __banana->vm_map_fd(hint, size, prot_of(prot), bf | 2, fd, (unsigned long long)offset);
			if (r > 0) {
				*window = (void *)r;
				return 0;
			}
			if (r != -19)
				return r < 0 && r > -4096 ? (int)-r : ENOMEM;
		}
		// a file mapped read-only and private: its pages shared with every
		// program that maps them (a kernel that cannot: -19, read in below)
		if (!(flags & MAP_SHARED) && !(prot & PROT_WRITE) && BANANA_HAS(__banana, vm_map_fd)) {
			long r = __banana->vm_map_fd(hint, size, prot_of(prot), bf, fd, (unsigned long long)offset);
			if (r > 0) {
				*window = (void *)r;
				return 0;
			}
			if (r != -19)
				return r < 0 && r > -4096 ? (int)-r : ENOMEM;
		}
		struct stat st;
		if (!stat_of(fsfd_target::fd, fd, nullptr, 0, &st, nullptr) && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode) || S_ISDIR(st.st_mode)))
			return ENODEV;
		// any other file is read in (as the SDK's library does, sdk/lib/mman.c):
		// writable until then, zeros past its end
		int want = prot_of(prot), first = want | BANANA_PROT_READ | BANANA_PROT_WRITE;
		void *p = __banana->vm_map(hint, size, first, bf);
		if (!p && (flags & MAP_FIXED)) {
			__banana->vm_unmap(hint, size);
			p = __banana->vm_map(hint, size, first, bf);
		}
		if (!p)
			return ENOMEM;
		size_t got = 0;
		while (got < size) {
			ssize_t n = 0;
			size_t part = size - got > (1u << 20) ? (1u << 20) : size - got;
			if (Sysdeps<Pread>{}(fd, (char *)p + got, part, offset + (off_t)got, &n) || n <= 0)
				break;
			got += (size_t)n;
		}
		if (first != want)
			__banana->vm_protect(p, size, want);
		*window = p;
		return 0;
	}
	// memory to share with the processes forked from here on: a memory file
	// nobody else can name (where there is no room for one: this process's)
	if ((flags & MAP_SHARED) && size && size <= (512u << 20) && !(prot & PROT_EXEC) && BANANA_HAS(__banana, vm_map_fd)) {
		int sfd;
		if (!sysdep<MemfdCreate>("shared", 0, &sfd)) {
			long r = -1;
			if (!sysdep<Ftruncate>(sfd, size))
				r = __banana->vm_map_fd(hint, size, prot_of(prot), bf | 2, sfd, 0);
			__banana->close(sfd);
			if (r > 0) {
				*window = (void *)r;
				return 0;
			}
		}
	}
	void *p = __banana->vm_map(hint, size, prot_of(prot), bf);
	if (!p && (flags & MAP_FIXED)) {
		// over what is mapped there (a reservation dlopen made, as Linux
		// allows): taken away first
		__banana->vm_unmap(hint, size);
		p = __banana->vm_map(hint, size, prot_of(prot), bf);
	}
	if (!p)
		return ENOMEM;
	*window = p;
	return 0;
}

int Sysdeps<VmUnmap>::operator()(void *pointer, size_t size) {
	return __banana->vm_unmap(pointer, size) == 0 ? 0 : EINVAL;
}

int Sysdeps<VmProtect>::operator()(void *pointer, size_t size, int prot) {
	int r = __banana->vm_protect(pointer, size, prot_of(prot));
	return r == 0 ? 0 : r == -13 ? EACCES : ENOMEM;     // (a file mapped shared that may not be written)
}

// the system does not say which pages are in memory: every one counts as
// there (as the SDK's own library answers; gnulib's stack checks use it)
int Sysdeps<Mincore>::operator()(void *addr, size_t length, unsigned char *vec) {
	(void)addr;
	memset(vec, 1, (length + 4095) / 4096);
	return 0;
}

// advice only: nothing to do with it
int Sysdeps<Madvise>::operator()(void *, size_t, int) {
	return 0;
}

int Sysdeps<PosixMadvise>::operator()(void *, size_t, int) {
	return 0;
}

// (a timed wait ends at its deadline on the clock, never before: the
// system's whole-millisecond wait can end up to a tick early on some cores)
int Sysdeps<FutexWait>::operator()(int *pointer, int expected, const struct timespec *time) {
	if (!time) {
		if (__atomic_load_n(pointer, __ATOMIC_SEQ_CST) != expected)
			return EAGAIN;
		BCAN(wait)(pointer, expected, -1);
		return 0;
	}
	long long end = (long long)uptime_ns() + (long long)time->tv_sec * 1000000000ll + time->tv_nsec;
	for (;;) {
		long long left = end - (long long)uptime_ns();
		if (left <= 0)
			return ETIMEDOUT;
		long long t = (left + 999999) / 1000000;
		int ms = t > 0x7fffffff ? 0x7fffffff : (int)t;
		if (__atomic_load_n(pointer, __ATOMIC_SEQ_CST) != expected)
			return EAGAIN;
		if (BCAN(wait)(pointer, expected, ms) != 1)
			return 0;
	}
}

int Sysdeps<FutexWake>::operator()(int *pointer, bool all) {
	__banana->wake(pointer, all ? 0 : 1);
	return 0;
}

int Sysdeps<ClockGet>::operator()(int clock, time_t *secs, long *nanos) {
	if (clock < 0) {                         // another process's processor time, by Linux's number for it
		banana::CpuTimes t;
		if ((clock & 7) != 2 || !banana::cpu_times_of(~(clock >> 3), &t))
			return EINVAL;
		*secs = t.own / 1000000;
		*nanos = t.own % 1000000 * 1000;
		return 0;
	}
	if (clock > CLOCK_TAI)
		return EINVAL;
	if (clock == CLOCK_PROCESS_CPUTIME_ID || clock == CLOCK_THREAD_CPUTIME_ID) {
		banana::CpuTimes t;
		if (banana::cpu_times(&t)) {
			unsigned long long us = clock == CLOCK_THREAD_CPUTIME_ID ? t.thread : t.own;
			*secs = us / 1000000;
			*nanos = us % 1000000 * 1000;
			return 0;
		}
	}
	long long ns = clock == CLOCK_REALTIME || clock == CLOCK_REALTIME_COARSE ? realtime_ns() : (long long)uptime_ns();
	*secs = ns / 1000000000ll;
	*nanos = ns % 1000000000ll;
	return 0;
}

int Sysdeps<Sleep>::operator()(time_t *secs, long *nanos) {
	long long end = (long long)uptime_ns() + (long long)*secs * 1000000000ll + *nanos;
	for (;;) {
		long long left = end - (long long)uptime_ns();
		if (left <= 0)
			break;
		long long ms = (left + 999999) / 1000000;
		unsigned long h = __banana_sig_handled;
		BCAN(sleep_ms)(ms > 0x7fffffff ? 0x7fffffffu : (unsigned int)ms);
		if (__banana_sig_handled != h || __banana_cancelled()) {     // a signal handler ran: EINTR, what is left
			left = end - (long long)uptime_ns();
			if (left <= 0)
				break;
			*secs = left / 1000000000ll;
			*nanos = left % 1000000000ll;
			return EINTR;
		}
	}
	*secs = 0;
	*nanos = 0;
	return 0;
}

int Sysdeps<Dup2>::operator()(int fd, int flags, int newfd) {
	// (ours live above the system's numbers: one may not be moved onto the other)
	if (banana::is_ufd(fd) || banana::is_ufd(newfd))
		return fd == newfd ? 0 : EINVAL;
	if (!BANANA_HAS(__banana, fd_dup))
		return ENOSYS;
	if (fd != newfd && __banana_ufd_gone)
		__banana_ufd_gone(newfd);
	int r = __banana->fd_dup(fd, newfd, BANANA_DUP_TO | ((flags & O_CLOEXEC) ? BANANA_DUP_CLOEXEC : 0));
	if (r >= 0 && __banana_ufd_same)
		__banana_ufd_same(fd, newfd);
	return r < 0 ? -r : 0;
}

pid_t Sysdeps<GetPid>::operator()() {
	return __banana->app_id();
}

int Sysdeps<Uname>::operator()(struct utsname *buf) {
	memset(buf, 0, sizeof(*buf));
	strcpy(buf->sysname, "Banana OS");
	sysdep<GetHostname>(buf->nodename, sizeof(buf->nodename));
	strncpy(buf->release, __banana->os_version ? __banana->os_version : "0.6", sizeof(buf->release) - 1);
	strcpy(buf->version, "Banana Kernel");
	strncpy(buf->machine, __banana->arch ? __banana->arch : "x86_64", sizeof(buf->machine) - 1);
	return 0;
}

} // namespace mlibc

// memory the system itself allocated for the program (a picture it decoded, a
// page it fetched: "free() it" in banana_api.h) is below all that vm_map hands
// out, where mlibc's own allocator has its blocks: free() and realloc() in
// options/ansi/generic/stdlib.cpp ask here first
extern "C" [[gnu::visibility("hidden")]] bool __mlibc_system_block(void *ptr) {
	return (uintptr_t)ptr < BANANA_VM_BASE;
}

extern "C" [[gnu::visibility("hidden")]] void *__mlibc_system_realloc(void *ptr, size_t size) {
	if (size)
		return __banana->realloc(ptr, size);
	__banana->free(ptr);
	return nullptr;
}
