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
#include <string.h>
#include <sys/stat.h>
#include <time.h>

extern "C" const banana_api_t *__banana;

namespace {

int err_of(long r) { return r < -1 ? (int)-r : EIO; }

void put_ts(struct timespec *ts, long long secs) {
	ts->tv_sec = secs;
	ts->tv_nsec = 0;
}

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

// ns since 1970: the chip's seconds, kept steady by the uptime between them
long long realtime_ns() {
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

namespace mlibc {

void Sysdeps<LibcLog>::operator()(const char *msg) {
	__banana->write(2, msg, strlen(msg));
	__banana->write(2, "\n", 1);
}

void Sysdeps<LibcPanic>::operator()() {
	sysdep<LibcLog>("mlibc: panic");
	__banana->exit(127);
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
	long r = __banana->write(fd, buf, size);
	if (r < 0)
		return err_of(r);
	*ret = r;
	return 0;
}

int Sysdeps<Read>::operator()(int fd, void *buf, size_t size, ssize_t *ret) {
	if (banana::is_ufd(fd))
		return __banana_ufd_read(fd, buf, size, ret);
	long r = __banana->read(fd, buf, size);
	if (r < 0)
		return err_of(r);
	*ret = r;
	return 0;
}

int Sysdeps<Open>::operator()(const char *path, int flags, mode_t mode, int *fd) {
	int f = 0;
	int acc = flags & O_ACCMODE;
	if (acc == O_RDONLY || acc == O_RDWR) f |= BANANA_O_READ;
	if (acc == O_WRONLY || acc == O_RDWR) f |= BANANA_O_WRITE;
	if (flags & O_CREAT) f |= BANANA_O_CREATE;
	if (flags & O_TRUNC) f |= BANANA_O_TRUNC;
	if (flags & O_APPEND) f |= BANANA_O_APPEND;
	if (flags & O_NOCTTY) f |= BANANA_O_NOCTTY;
	banana_stat_t st;
	int there = __banana->stat(path, &st) == 0;
	if (flags & O_DIRECTORY) {
		if (!there) return ENOENT;
		if (!st.is_dir) return ENOTDIR;
	}
	if ((flags & O_CREAT) && (flags & O_EXCL) && there)
		return EEXIST;
	int r = __banana->open(path, f);
	if (r < -1)
		return -r;
	if (r < 0)
		return why_not(path);
	if ((flags & O_CREAT) && !there && (mode & 0777) != 0644 && BANANA_HAS(__banana, fs_fdattr))
		__banana->fs_fdattr(r, 1, mode & 07777, 0);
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
	long r = __banana->seek(fd, offset, whence);
	if (r < 0)
		return r < -1 ? (int)-r : ESPIPE;
	*new_offset = r;
	return 0;
}

namespace {
// what fstat says of a descriptor that is no file (as the SDK's own library:
// sdk/lib/ufs.c) - gawk, grep... look at their input that way
int fd_stat_other(int fd, struct stat *st) {
	banana_fdinfo_t fi;
	if (!BANANA_HAS(__banana, fd_info) || __banana->fd_info(fd, &fi) != 0)
		return EBADF;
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
} // namespace

int Sysdeps<Stat>::operator()(fsfd_target fsfdt, int fd, const char *path, int flags, struct stat *out) {
	if (!BANANA_HAS(__banana, fs_ustat))
		return ENOSYS;
	banana_ustat_t st;
	int r;
	if (fsfdt == fsfd_target::fd || (fsfdt == fsfd_target::fd_path && (!path || !path[0]) && (flags & AT_EMPTY_PATH))) {
		if (banana::is_ufd(fd))
			return __banana_ufd_stat(fd, out);
		r = __banana->fs_fdstat(fd, &st);
		if (r < 0)
			return fd_stat_other(fd, out);  // a pipe, a terminal, a socket...
	} else {
		char full[1024];
		if (fsfdt == fsfd_target::path)
			r = __banana->fs_ustat(path, !(flags & AT_SYMLINK_NOFOLLOW), &st);
		else if (banana::at_path(fd, path, full, sizeof(full)))
			r = __banana->fs_ustat(full, !(flags & AT_SYMLINK_NOFOLLOW), &st);
		else
			return path ? EBADF : EFAULT;
	}
	if (r < 0)
		return -r;
	memset(out, 0, sizeof(*out));
	out->st_dev = st.dev;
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

int Sysdeps<Openat>::operator()(int dirfd, const char *path, int flags, mode_t mode, int *fd) {
	char full[1024];
	if (!banana::at_path(dirfd, path, full, sizeof(full)))
		return path ? EBADF : EFAULT;
	return sysdep<Open>(full, flags, mode, fd);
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

int Sysdeps<VmMap>::operator()(void *hint, size_t size, int prot, int flags, int fd, off_t offset, void **window) {
	int bf = (flags & MAP_FIXED) ? BANANA_MAP_FIXED : 0;
	if (!(flags & MAP_ANONYMOUS)) {
		if (!BANANA_HAS(__banana, vm_map_fd))
			return ENODEV;
		long r = __banana->vm_map_fd(hint, size, prot_of(prot), bf, fd, (unsigned long long)offset);
		if (r < 0 && r > -4096)
			return (int)-r;
		*window = (void *)r;
		return 0;
	}
	void *p = __banana->vm_map(hint, size, prot_of(prot), bf);
	if (!p)
		return ENOMEM;
	*window = p;
	return 0;
}

int Sysdeps<VmUnmap>::operator()(void *pointer, size_t size) {
	return __banana->vm_unmap(pointer, size) == 0 ? 0 : EINVAL;
}

int Sysdeps<VmProtect>::operator()(void *pointer, size_t size, int prot) {
	return __banana->vm_protect(pointer, size, prot_of(prot)) == 0 ? 0 : ENOMEM;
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

int Sysdeps<FutexWait>::operator()(int *pointer, int expected, const struct timespec *time) {
	int ms = -1;
	if (time) {
		long long t = (long long)time->tv_sec * 1000 + (time->tv_nsec + 999999) / 1000000;
		ms = t > 0x7fffffff ? 0x7fffffff : (int)t;
	}
	if (__atomic_load_n(pointer, __ATOMIC_SEQ_CST) != expected)
		return EAGAIN;
	return __banana->wait(pointer, expected, ms) == 1 ? ETIMEDOUT : 0;
}

int Sysdeps<FutexWake>::operator()(int *pointer, bool all) {
	__banana->wake(pointer, all ? 0 : 1);
	return 0;
}

int Sysdeps<ClockGet>::operator()(int clock, time_t *secs, long *nanos) {
	long long ns = clock == CLOCK_REALTIME || clock == CLOCK_REALTIME_COARSE ? realtime_ns() : (long long)uptime_ns();
	*secs = ns / 1000000000ll;
	*nanos = ns % 1000000000ll;
	return 0;
}

int Sysdeps<Sleep>::operator()(time_t *secs, long *nanos) {
	long long ms = (long long)*secs * 1000 + (*nanos + 999999) / 1000000;
	while (ms > 0) {
		unsigned int part = ms > 0x7fffffff ? 0x7fffffffu : (unsigned int)ms;
		__banana->sleep_ms(part);
		ms -= part;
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
	int r = __banana->fd_dup(fd, newfd, BANANA_DUP_TO | ((flags & O_CLOEXEC) ? BANANA_DUP_CLOEXEC : 0));
	return r < 0 ? -r : 0;
}

pid_t Sysdeps<GetPid>::operator()() {
	return __banana->app_id();
}

int Sysdeps<Uname>::operator()(struct utsname *buf) {
	memset(buf, 0, sizeof(*buf));
	strcpy(buf->sysname, "Banana OS");
	strcpy(buf->nodename, "banana-os");
	strncpy(buf->release, __banana->os_version ? __banana->os_version : "0.6", sizeof(buf->release) - 1);
	strcpy(buf->version, "Banana Kernel");
	strncpy(buf->machine, __banana->arch ? __banana->arch : "x86_64", sizeof(buf->machine) - 1);
	return 0;
}

} // namespace mlibc
