// SPDX-License-Identifier: MIT
// Files and folders: Banana OS's file calls (banana_api.h - the older ones
// say -1, the Unix ones of version 25 on say -errno).
#include "common.hpp"
#include "ufd.hpp"
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <fcntl.h>
#include <abi-bits/fcntl.h>
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/lock.hpp>
#include <frg/mutex.hpp>
#include <dirent.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>

namespace banana {

int fd_path(int fd, char *out, size_t cap) {
	if (!BANANA_HAS(__banana, fs_fdpath))
		return EBADF;
	int n = __banana->fs_fdpath(fd, out, (int)cap);
	return n < 0 ? err(n, EBADF) : n == 0 ? EBADF : 0;
}

int at_path(int dirfd, const char *path, char *out, size_t cap) {
	if (!path)
		return EFAULT;
	if (!path[0])
		return ENOENT;
	size_t n = 0, l = strlen(path);
	if (dirfd != AT_FDCWD && path[0] != '/') {
		if (int e = fd_path(dirfd, out, cap); e)
			return e;
		n = strlen(out);
		if (out[n - 1] != '/' && n + 1 < cap)
			out[n++] = '/';
	} else if (path[0] == '~') {
		out[n++] = '.';
		out[n++] = '/';
	}
	if (n + l >= cap)
		return ENAMETOOLONG;
	memcpy(out + n, path, l + 1);
	for (size_t i = 0, c = 0; i < l; i++) {
		c = path[i] == '/' ? 0 : c + 1;
		if (c > 255)
			return ENAMETOOLONG;
	}
	return 0;
}

} // namespace banana

namespace {

using banana::err;

constexpr int TCGETS = 0x5401, TCSETS = 0x5402;

// folders the system does not read as descriptors (/dev/fd; all of them on an
// older one): the descriptor and how far
struct Dir {
	int fd = -1;
	int index = 0;
	int synth = 0;        // /dev/fd: the process's open descriptors, made up here
	int next = 0;         // (the descriptor to try next)
	char path[512];
};

// /dev/fd (and /dev/fd/), which the system has no folder for
bool is_dev_fd(const char *path) {
	if (strncmp(path, "/dev/fd", 7))
		return false;
	for (const char *c = path + 7; *c; c++)
		if (*c != '/')
			return false;
	return true;
}
constexpr int max_dirs = 64;
Dir dirs[max_dirs];

Dir *dir_of(int fd) {
	for (auto &d : dirs)
		if (d.fd == fd)
			return &d;
	return nullptr;
}

// the umask: the system keeps it, for the programs this one starts (an older
// one does not: it is 022 again in each)
int g_umask = -1;

} // namespace

int __banana_sock_chmod(int fd, mode_t mode);   // (sockets.cpp)

mode_t __banana_umask() {
	if (g_umask < 0) {
		unsigned ask = ~0u;
		int r = BANANA_HAS(__banana, proc_cred) ? __banana->proc_cred(7, &ask, sizeof(ask)) : -1;
		g_umask = r < 0 ? 022 : r;
	}
	return (mode_t)g_umask;
}

namespace mlibc {

int Sysdeps<OpenDir>::operator()(const char *path, int *handle) {
	int fd;
	bool devfd = path && is_dev_fd(path);
	// (/dev/fd: a descriptor of / stands for it - ls /dev/fd/, bash's tests)
	if (int e = sysdep<Open>(devfd ? "/" : path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0, &fd); e)
		return e;
	if (devfd) {
		Dir *d = dir_of(-1);
		if (!d) {
			__banana->close(fd);
			return EMFILE;
		}
		d->fd = fd;
		d->index = d->next = 0;
		d->synth = 2;
		strcpy(d->path, "/dev/fd");
	}
	*handle = fd;
	return 0;
}

int Sysdeps<ReadEntries>::operator()(int handle, void *buffer, size_t max_size, size_t *bytes_read) {
	Dir *d = dir_of(handle);
	if (!d && BANANA_HAS(__banana, fs_fdattr)) {
		int r = __banana->fs_fdattr(handle, 6, (long long)(uintptr_t)buffer, (long long)max_size);
		if (r >= 0) {
			*bytes_read = (size_t)r;
			return 0;
		}
		if (r != -9)
			return -r;
	}
	if (!d) {
		// an older system: one entry a call, by the folder's path
		banana_fdinfo_t fi;
		if (!BANANA_HAS(__banana, fd_info) || __banana->fd_info(handle, &fi) != 0)
			return EBADF;
		if (fi.type != BANANA_FD_DIR)
			return ENOTDIR;
		d = dir_of(-1);
		if (!d)
			return EMFILE;
		if (!BANANA_HAS(__banana, fs_fdpath) || __banana->fs_fdpath(handle, d->path, sizeof(d->path)) <= 0)
			return EBADF;
		d->fd = handle;
		d->index = 0;
		d->synth = 0;
	}
	size_t used = 0;
	for (;;) {
		char name[64];
		unsigned char type;
		if (d->index < 2) {
			strcpy(name, d->index ? ".." : ".");
			type = DT_DIR;
		} else if (d->synth == 2) {
			while (d->next < 1024 && (d->next == d->fd || fcntl(d->next, F_GETFD) < 0))
				d->next++;
			if (d->next >= 1024)
				break;
			snprintf(name, sizeof(name), "%d", d->next);
			type = DT_LNK;
		} else {
			banana_dirent_t e;
			if (__banana->readdir(d->path, d->index - 2, &e) != 0)
				break;
			memcpy(name, e.name, sizeof(name));
			name[sizeof(name) - 1] = 0;
			type = e.is_dir ? DT_DIR : DT_UNKNOWN;
		}
		size_t len = (offsetof(struct dirent, d_name) + strlen(name) + 1 + 7) & ~size_t(7);
		if (used + len > max_size)
			break;
		auto ent = reinterpret_cast<struct dirent *>(static_cast<char *>(buffer) + used);
		memset(ent, 0, len);
		ent->d_ino = (ino_t)(d->index + 1);
		ent->d_off = d->index + 1;
		ent->d_reclen = (unsigned short)len;
		ent->d_type = type;
		strcpy(ent->d_name, name);
		used += len;
		d->index++;
		if (d->synth == 2 && d->index > 2)
			d->next++;
	}
	*bytes_read = used;
	return 0;
}

// what file system a path or descriptor is on (df, gnulib's fts)
int Sysdeps<Statfs>::operator()(const char *path, struct statfs *s) {
	banana::Path p{path};
	if (p.e)
		return p.e;
	memset(s, 0, sizeof(*s));
	s->f_bsize = s->f_frsize = 4096;
	s->f_namelen = 255;
	if (!BANANA_HAS(__banana, fs_statfs) || !__banana->fs_statfs) {
		struct stat st;
		if (int e = sysdep<Stat>(fsfd_target::path, AT_FDCWD, path, 0, &st); e)
			return e;
		s->f_type = 0xBA7A;
		s->f_blocks = s->f_bfree = s->f_bavail = 1ul << 20;
		s->f_files = s->f_ffree = 1ul << 20;
		return 0;
	}
	banana_statfs_t b;
	int r = __banana->fs_statfs(p.s, &b);
	if (r < 0)
		return err(r);
	s->f_type = (long)b.type;
	s->f_bsize = s->f_frsize = (long)b.bsize;
	s->f_blocks = (unsigned long)b.blocks;
	s->f_bfree = (unsigned long)b.bfree;
	s->f_bavail = (unsigned long)b.bavail;
	s->f_files = (unsigned long)b.files;
	s->f_ffree = (unsigned long)b.ffree;
	s->f_namelen = (long)b.namelen;
	return 0;
}

int Sysdeps<Fstatfs>::operator()(int fd, struct statfs *s) {
	char p[1024];
	if (BANANA_HAS(__banana, fs_fdpath) && __banana->fs_fdpath(fd, p, sizeof(p)) > 0)
		return sysdep<Statfs>(p, s);
	return sysdep<Statfs>("/", s);
}

// Extended attributes: none here, on any file system. ENOTSUP is what Linux
// says of such a one, and programs go on without (Python's shutil.copy2);
// ENOSYS stops them.
static int noXattr(int e) { return e ? e : ENOTSUP; }
static int noXattr(const char *path, int flags) {
	struct stat st;
	return noXattr(sysdep<Stat>(fsfd_target::path, AT_FDCWD, path, flags, &st));
}
static int noXattr(int fd, const char *) {
	struct stat st;
	return noXattr(sysdep<Stat>(fsfd_target::fd, fd, "", 0, &st));
}
int Sysdeps<Setxattr>::operator()(const char *path, const char *, const void *, size_t, int) { return noXattr(path, 0); }
int Sysdeps<Lsetxattr>::operator()(const char *path, const char *, const void *, size_t, int) { return noXattr(path, AT_SYMLINK_NOFOLLOW); }
int Sysdeps<Fsetxattr>::operator()(int fd, const char *name, const void *, size_t, int) { return noXattr(fd, name); }
int Sysdeps<Getxattr>::operator()(const char *path, const char *, void *, size_t, ssize_t *) { return noXattr(path, 0); }
int Sysdeps<Lgetxattr>::operator()(const char *path, const char *, void *, size_t, ssize_t *) { return noXattr(path, AT_SYMLINK_NOFOLLOW); }
int Sysdeps<Fgetxattr>::operator()(int fd, const char *name, void *, size_t, ssize_t *) { return noXattr(fd, name); }
int Sysdeps<Listxattr>::operator()(const char *path, char *, size_t, ssize_t *) { return noXattr(path, 0); }
int Sysdeps<Llistxattr>::operator()(const char *path, char *, size_t, ssize_t *) { return noXattr(path, AT_SYMLINK_NOFOLLOW); }
int Sysdeps<Flistxattr>::operator()(int fd, char *, size_t, ssize_t *) { return noXattr(fd, nullptr); }
int Sysdeps<Removexattr>::operator()(const char *path, const char *) { return noXattr(path, 0); }
int Sysdeps<Lremovexattr>::operator()(const char *path, const char *) { return noXattr(path, AT_SYMLINK_NOFOLLOW); }
int Sysdeps<Fremovexattr>::operator()(int fd, const char *name) { return noXattr(fd, name); }

// a seek, a read or a write, and a seek back on the descriptor's one position:
// one at a time (two threads would read at each other's offsets - Java's
// class files came back as other ones)
static FutexLock pos_lock;

int Sysdeps<Pread>::operator()(int fd, void *buf, size_t n, off_t off, ssize_t *bytes_read) {
	frg::unique_lock guard{pos_lock};
	long at = __banana->seek(fd, 0, SEEK_CUR);
	if (at < 0)
		return ESPIPE;
	if (__banana->seek(fd, off, SEEK_SET) < 0)
		return EINVAL;
	long r = __banana->read(fd, buf, n);
	__banana->seek(fd, at, SEEK_SET);
	if (r < 0)
		return err(r);
	*bytes_read = r;
	return 0;
}

int Sysdeps<Pwrite>::operator()(int fd, const void *buf, size_t n, off_t off, ssize_t *bytes_written) {
	frg::unique_lock guard{pos_lock};
	long at = __banana->seek(fd, 0, SEEK_CUR);
	if (at < 0)
		return ESPIPE;
	if (__banana->seek(fd, off, SEEK_SET) < 0)
		return EINVAL;
	long r = __banana->write(fd, buf, n);
	__banana->seek(fd, at, SEEK_SET);
	if (r < 0)
		return err(r);
	*bytes_written = r;
	return 0;
}

int Sysdeps<Dup>::operator()(int fd, int flags, int *newfd) {
	if (banana::is_ufd(fd))
		return __banana_ufd_dup(fd, 256, (flags & O_CLOEXEC) != 0, newfd);
	int r = __banana->fd_dup(fd, 0, (flags & O_CLOEXEC) ? BANANA_DUP_CLOEXEC : 0);
	if (r < 0)
		return err(r, EBADF);
	if (__banana_ufd_same)
		__banana_ufd_same(fd, r);
	*newfd = r;
	return 0;
}

int Sysdeps<Fcntl>::operator()(int fd, int request, va_list args, int *result) {
	long arg = 0;
	if (banana::is_ufd(fd)) {
		if (request == F_DUPFD || request == F_DUPFD_CLOEXEC || request == F_SETFL || request == F_SETFD)
			arg = va_arg(args, int);
		return __banana_ufd_fcntl(fd, request, arg, result);
	}
	switch (request) {
	case F_DUPFD:
	case F_DUPFD_CLOEXEC: {
		arg = va_arg(args, int);
		int r = __banana->fd_dup(fd, (int)arg, request == F_DUPFD_CLOEXEC ? BANANA_DUP_CLOEXEC : 0);
		if (r < 0)
			return err(r, EBADF);
		if (__banana_ufd_same)
			__banana_ufd_same(fd, r);
		*result = r;
		return 0;
	}
	case F_GETLK:
	case F_SETLK:
	case F_SETLKW:
	case F_OFD_GETLK:
	case F_OFD_SETLK:
	case F_OFD_SETLKW: {
		auto lk = va_arg(args, struct flock *);
		int r = BCAN(fd_fcntl)(fd, request, (long)lk);
		*result = 0;
		if (r != -EINVAL || __banana->fd_fcntl(fd, banana::fcntl_flock, 0) == 0)
			return r < 0 ? -r : 0;
		// (an older system, without locks between processes: nothing is in the way)
		if (request == F_GETLK || request == F_OFD_GETLK)
			lk->l_type = F_UNLCK;
		return 0;
	}
	case F_GETFD:
	case F_GETFL:
		break;
	default:
		arg = va_arg(args, long);
	}
	int r = __banana->fd_fcntl(fd, request, arg);
	if (r < 0)
		return -r;                  // (-errno: -1 is EPERM, F_ADD_SEALS on a sealed file)
	*result = r;
	return 0;
}

int Sysdeps<Pipe>::operator()(int *fds, int flags) {
	int r = __banana->fd_pipe(fds, flags);
	return r < 0 ? err(r, EMFILE) : 0;
}

int Sysdeps<Ioctl>::operator()(int fd, unsigned long request, void *arg, int *result) {
	if (banana::is_ufd(fd))
		return __banana_ufd_ioctl(fd, request, arg, result);
	// what holds for any descriptor (as the SDK's library: sdk/lib/socket.c)
	if (request == 0x5421 || request == 0x5450 || request == 0x5451) {
		int op = F_SETFD;
		long v = request == 0x5451 ? FD_CLOEXEC : 0;    // FIOCLEX, FIONCLEX
		if (request == 0x5421) {                        // FIONBIO
			int fl = __banana->fd_fcntl(fd, F_GETFL, 0);
			if (fl < 0)
				return -fl;
			op = F_SETFL;
			v = *static_cast<int *>(arg) ? fl | O_NONBLOCK : fl & ~O_NONBLOCK;
		}
		int r = __banana->fd_fcntl(fd, op, v);
		if (r < 0)
			return -r;
		*result = 0;
		return 0;
	}
	int r = __banana->tty_ioctl(fd, request, arg);
	if (r < 0 && err(r, ENOTTY) == ENOTTY && request == 0x541B) {        // FIONREAD
		int s = __banana->sock_ctl(fd, 3, 0);
		if (s < 0)
			return ENOTTY;
		*static_cast<int *>(arg) = s;
		*result = 0;
		return 0;
	}
	if (r < 0)
		return err(r, ENOTTY);
	*result = r;
	return 0;
}

int Sysdeps<Tcgetattr>::operator()(int fd, struct termios *attr) {
	int r = __banana->tty_ioctl(fd, TCGETS, attr);
	return r < 0 ? err(r, ENOTTY) : 0;
}

int Sysdeps<Tcsetattr>::operator()(int fd, int how, const struct termios *attr) {
	if (how < TCSANOW || how > TCSAFLUSH)
		return EINVAL;
	int r = __banana->tty_ioctl(fd, TCSETS + how, const_cast<struct termios *>(attr));
	return r < 0 ? err(r, ENOTTY) : 0;
}

// pseudo-terminals: /dev/ptmx's master, its number by TIOCGPTN
int Sysdeps<Openpt>::operator()(int oflags, int *fd) {
	if (oflags & ~(O_RDWR | O_NOCTTY | O_CLOEXEC))
		return EINVAL;
	return sysdep<Open>("/dev/ptmx", oflags, 0, fd);
}

int Sysdeps<Unlockpt>::operator()(int fd) {
	int zero = 0;
	int r = __banana->tty_ioctl(fd, 0x40045431 /* TIOCSPTLCK */, &zero);
	return r < 0 ? err(r, ENOTTY) : 0;
}

int Sysdeps<Ptsname>::operator()(int fd, char *buffer, size_t length) {
	int n;
	int r = __banana->tty_ioctl(fd, 0x80045430 /* TIOCGPTN */, &n);
	if (r < 0)
		return err(r, ENOTTY);
	return (size_t)snprintf(buffer, length, "/dev/pts/%d", n) >= length ? ERANGE : 0;
}

// a terminal's name, from what the system says the descriptor is
int Sysdeps<Ttyname>::operator()(int fd, char *buf, size_t size) {
	banana_fdinfo_t fi;
	if (__banana->fd_info(fd, &fi) != 0)
		return EBADF;
	char tmp[32];
	int n = (int)fi.size;
	if (fi.type == BANANA_FD_PTS && (n & BANANA_TTY_CONSOLE)) {
		n &= 0xFF;
		if (n == 64)
			strcpy(tmp, "/dev/ttyS0");
		else
			snprintf(tmp, sizeof(tmp), "/dev/tty%d", n);
	} else if (fi.type == BANANA_FD_PTS) {
		snprintf(tmp, sizeof(tmp), "/dev/pts/%d", n);
	} else if (fi.type == BANANA_FD_PTM) {
		strcpy(tmp, "/dev/ptmx");
	} else if (fi.type == BANANA_FD_TERM) {
		strcpy(tmp, "/dev/console");
	} else {
		return ENOTTY;
	}
	if (strlen(tmp) >= size)
		return ERANGE;
	strcpy(buf, tmp);
	return 0;
}

int Sysdeps<GetCwd>::operator()(char *buffer, size_t size) {
	char tmp[1024];
	if (int r = __banana->getcwd(tmp, sizeof(tmp)); r < 0)
		return r == -ENOENT ? ENOENT : EIO;     // (ENOENT: deleted since)
	if (strlen(tmp) + 1 > size)
		return ERANGE;
	strcpy(buffer, tmp);
	return 0;
}

int Sysdeps<Chdir>::operator()(const char *path) {
	banana::Path p{path};
	if (p.e)
		return p.e;
	int r = __banana->chdir(p.s);
	return r == 0 ? 0 : err(r, banana::exists(p.s) ? ENOTDIR : ENOENT);
}

int Sysdeps<Fchdir>::operator()(int fd) {
	char p[banana::path_max];
	if (int e = banana::fd_path(fd, p, sizeof(p)); e)
		return e;
	return sysdep<Chdir>(p);
}

int Sysdeps<Mkdir>::operator()(const char *name, mode_t mode) {
	banana::Path p{name};
	if (p.e)
		return p.e;
	const char *path = p.s;
	if (banana::exists(path))
		return EEXIST;
	if (int r = __banana->mkdir(path); r < -1) {
		return -r;
	} else if (r != 0) {
		// why not: the folder it would go in (as sdk/lib/ufs.c)
		char parent[banana::path_max];
		size_t n = strlen(path);
		memcpy(parent, path, n + 1);
		while (n > 1 && parent[n - 1] == '/')
			parent[--n] = 0;
		char *slash = strrchr(parent, '/');
		if (slash == parent)
			slash[1] = 0;
		else if (slash)
			*slash = 0;
		else
			strcpy(parent, ".");
		struct stat st;
		if (sysdep<Stat>(fsfd_target::path, AT_FDCWD, parent, 0, &st))
			return ENOENT;
		return S_ISDIR(st.st_mode) ? EACCES : ENOTDIR;
	}
	mode_t left = mode & ~__banana_umask() & 01777;
	if (BANANA_HAS(__banana, fs_chmod) && left != 0755)
		__banana->fs_chmod(path, left);
	return 0;
}

int Sysdeps<Truncate>::operator()(const char *path, off_t length) {
	if (length < 0)
		return EINVAL;
	int fd;
	if (int e = sysdep<Open>(path, O_WRONLY, 0, &fd))
		return e;
	int e = sysdep<Ftruncate>(fd, (size_t)length);
	sysdep<Close>(fd);
	return e;
}

int Sysdeps<MemfdCreate>::operator()(const char *name, int flags, int *fd) {
	if (!BANANA_HAS(__banana, memfd_create) || !__banana->memfd_create)
		return ENOSYS;
	int r = __banana->memfd_create(name ? name : "", (unsigned)flags);
	if (r < 0)
		return -r;
	*fd = r;
	return 0;
}

int Sysdeps<Mkdirat>::operator()(int dirfd, const char *path, mode_t mode) {
	banana::Path p{dirfd, path};
	return p.e ? p.e : sysdep<Mkdir>(p.s, mode);
}

// a named pipe: fs_fdattr's 8, of no descriptor (an older system: EBADF)
int Sysdeps<Mkfifoat>::operator()(int dirfd, const char *path, mode_t mode) {
	banana::Path p{dirfd, path};
	if (p.e)
		return p.e;
	int r = __banana->fs_fdattr(-1, 8, (long long)(uintptr_t)p.s, mode & ~__banana_umask() & 07777);
	return r == -EBADF ? ENOSYS : r < 0 ? -r : 0;
}

// mknod: a named pipe, or an empty file; devices are the system's own
int Sysdeps<Mknodat>::operator()(int dirfd, const char *path, int mode, int) {
	switch (mode & S_IFMT) {
	case S_IFIFO:
		return sysdep<Mkfifoat>(dirfd, path, (mode_t)mode);
	case 0:
	case S_IFREG: {
		int fd;
		if (int e = sysdep<Openat>(dirfd, path, O_WRONLY | O_CREAT | O_EXCL, (mode_t)mode & 07777, &fd))
			return e;
		return sysdep<Close>(fd);
	}
	case S_IFCHR:
	case S_IFBLK:
	case S_IFSOCK:
	case S_IFDIR:
		return EPERM;
	}
	return EINVAL;
}

int Sysdeps<Rmdir>::operator()(const char *path) {
	return sysdep<Unlinkat>(AT_FDCWD, path, AT_REMOVEDIR);
}

int Sysdeps<Unlinkat>::operator()(int dirfd, const char *path, int flags) {
	banana::Path p{dirfd, path};
	if (p.e)
		return p.e;
	int r = __banana->fs_unlink(p.s, (flags & AT_REMOVEDIR) ? 1 : 0);
	return r < 0 ? err(r, ENOENT) : 0;
}

int Sysdeps<Rename>::operator()(const char *path, const char *new_path) {
	return sysdep<Renameat>(AT_FDCWD, path, AT_FDCWD, new_path);
}

int Sysdeps<Renameat>::operator()(int olddirfd, const char *old_path, int newdirfd, const char *new_path) {
	banana::Path a{olddirfd, old_path}, b{newdirfd, new_path};
	if (a.e || b.e)
		return a.e ? a.e : b.e;
	int r = __banana->rename(a.s, b.s);
	if (r != -1)
		return r < 0 ? -r : 0;
	banana_ustat_t st;              // (an older system says no more than that)
	return __banana->fs_ustat(a.s, 0, &st) < 0 ? ENOENT : EACCES;
}

int Sysdeps<Readlink>::operator()(const char *path, void *buffer, size_t max_size, ssize_t *length) {
	char tmp[1024];
	banana::Path p{path};
	if (p.e)
		return p.e;
	int r = __banana->fs_readlink(p.s, tmp, sizeof(tmp));
	if (r < 0)
		return err(r, EINVAL);
	size_t n = (size_t)r < max_size ? (size_t)r : max_size;
	memcpy(buffer, tmp, n);
	*length = (ssize_t)n;
	return 0;
}

int Sysdeps<Readlinkat>::operator()(int dirfd, const char *path, void *buffer, size_t max_size, ssize_t *length) {
	banana::Path p{dirfd, path};
	return p.e ? p.e : sysdep<Readlink>(p.s, buffer, max_size, length);
}

int Sysdeps<Symlink>::operator()(const char *target_path, const char *link_path) {
	return sysdep<Symlinkat>(target_path, AT_FDCWD, link_path);
}

int Sysdeps<Symlinkat>::operator()(const char *target_path, int dirfd, const char *link_path) {
	if (!target_path)
		return EFAULT;
	if (!target_path[0])
		return ENOENT;
	banana::Path p{dirfd, link_path};
	if (p.e)
		return p.e;
	int r = __banana->fs_symlink(target_path, p.s);
	return r < 0 ? err(r, EEXIST) : 0;
}

int Sysdeps<Link>::operator()(const char *old_path, const char *new_path) {
	return sysdep<Linkat>(AT_FDCWD, old_path, AT_FDCWD, new_path, 0);
}

int Sysdeps<Linkat>::operator()(int olddirfd, const char *old_path, int newdirfd, const char *new_path, int flags) {
	(void)flags;
	banana::Path a{olddirfd, old_path}, b{newdirfd, new_path};
	if (a.e || b.e)
		return a.e ? a.e : b.e;
	int r = __banana->fs_link(a.s, b.s);
	return r < 0 ? err(r, EPERM) : 0;
}

int Sysdeps<Chmod>::operator()(const char *pathname, mode_t mode) {
	banana::Path p{pathname};
	if (p.e)
		return p.e;
	int r = __banana->fs_chmod(p.s, mode & 07777);
	return r < 0 ? err(r, EPERM) : 0;
}

int Sysdeps<Fchmod>::operator()(int fd, mode_t mode) {
	int r = __banana->fs_fdattr(fd, 1, mode & 07777, 0);
	if (r < 0 && __banana_sock_chmod(fd, mode) == 0)
		return 0;
	return r < 0 ? err(r, EPERM) : 0;     // (EBADF comes as itself)
}

int Sysdeps<Fchmodat>::operator()(int fd, const char *pathname, mode_t mode, int flags) {
	banana::Path p{fd, pathname};
	if (p.e)
		return p.e;
	// (a link has no mode of its own: EOPNOTSUPP is what Linux says, and what tar goes by)
	banana_ustat_t st;
	if ((flags & AT_SYMLINK_NOFOLLOW) && __banana->fs_ustat(p.s, 0, &st) == 0 && S_ISLNK(st.mode))
		return EOPNOTSUPP;
	return sysdep<Chmod>(p.s, mode);
}

int Sysdeps<Fchownat>::operator()(int dirfd, const char *pathname, uid_t owner, gid_t group, int flags) {
	if ((flags & AT_EMPTY_PATH) && (!pathname || !pathname[0])) {
		int r = __banana->fs_fdattr(dirfd, 2, (int)owner, (int)group);
		return r < 0 ? err(r, EPERM) : 0;
	}
	banana::Path p{dirfd, pathname};
	if (p.e)
		return p.e;
	// (a link's own owner: nothing goes by it, and the call would change what
	// it points at - tar and cp -a as root give each link its owner)
	banana_ustat_t st;
	if ((flags & AT_SYMLINK_NOFOLLOW) && __banana->fs_ustat(p.s, 0, &st) == 0 && S_ISLNK(st.mode))
		return 0;
	int r = __banana->fs_chown(p.s, (int)owner, (int)group);
	return r < 0 ? err(r, EPERM) : 0;
}

int Sysdeps<Access>::operator()(const char *path, int mode) {
	return sysdep<Faccessat>(AT_FDCWD, path, mode, 0);
}

int Sysdeps<Faccessat>::operator()(int dirfd, const char *pathname, int mode, int flags) {
	banana::Path p{dirfd, pathname};
	if (p.e)
		return p.e;
	banana_ustat_t st;
	int r = __banana->fs_ustat(p.s, !(flags & AT_SYMLINK_NOFOLLOW), &st);
	struct stat dev;
	if (r < 0 && !strncmp(p.s, "/dev/", 5) && sysdep<Stat>(fsfd_target::path, -1, p.s, 0, &dev) == 0) {
		st.mode = dev.st_mode;          // (/dev/fd/63, /dev/stdin: made by stat)
		st.uid = dev.st_uid;
		st.gid = dev.st_gid;
		r = 0;
	}
	if (r < 0)
		return err(r, ENOENT);
	if (mode == F_OK)
		return 0;
	unsigned int ids[6] = {0, 0, 0, 0, 0, 0};
	if (BANANA_HAS(__banana, proc_cred))
		__banana->proc_cred(BANANA_CRED_GET, ids, sizeof(ids));
	unsigned int uid = (flags & AT_EACCESS) ? ids[1] : ids[0];
	unsigned int gid = (flags & AT_EACCESS) ? ids[4] : ids[3];
	if (uid == 0)                     // root: anything but running what nobody may
		return (mode & X_OK) && !(st.mode & 0111) && !S_ISDIR(st.mode) ? EACCES : 0;
	unsigned int bits = st.uid == uid ? (st.mode >> 6) : st.gid == gid ? (st.mode >> 3) : st.mode;
	if (((mode & R_OK) && !(bits & 4)) || ((mode & W_OK) && !(bits & 2)) || ((mode & X_OK) && !(bits & 1)))
		return EACCES;
	return 0;
}

int Sysdeps<Ftruncate>::operator()(int fd, size_t size) {
	int r = __banana->fs_fdattr(fd, 5, (long long)size, 0);
	return r < 0 ? -r : 0;          // (-errno: -1 is EPERM, a sealed memory file)
}

int Sysdeps<Fsync>::operator()(int fd) {
	if (!BANANA_HAS(__banana, fd_sync) || !__banana->fd_sync)
		return ENOSYS;
	int r = __banana->fd_sync(fd);
	return r < 0 ? -r : 0;
}

// the system's files are one disk: its root, synced, writes it all out
void Sysdeps<Sync>::operator()() {
	int fd;
	if (sysdep<Open>("/", O_RDONLY | O_DIRECTORY, 0, &fd))
		return;
	sysdep<Fsync>(fd);
	sysdep<Close>(fd);
}

int Sysdeps<Utimensat>::operator()(int dirfd, const char *pathname, const struct timespec times[2], int flags) {
	auto t = [&](int i) -> long long {
		if (!times || times[i].tv_nsec == UTIME_NOW)
			return -1;
		if (times[i].tv_nsec == UTIME_OMIT)
			return -2;
		if (times[i].tv_sec < 0)
			return 0;               // (before 1970: as early as it goes)
		return (times[i].tv_sec & 0xFFFFFFFF) | (long long)times[i].tv_nsec << 32;
	};
	if (!pathname || (!pathname[0] && (flags & AT_EMPTY_PATH))) {
		int r = __banana->fs_fdattr(dirfd, 4, t(0), t(1));
		return r < 0 ? err(r, EBADF) : 0;
	}
	banana::Path p{dirfd, pathname};
	if (p.e)
		return p.e;
	int r = __banana->fs_utimes(p.s, !(flags & AT_SYMLINK_NOFOLLOW), t(0), t(1));
	return r < 0 ? err(r, EPERM) : 0;
}

int Sysdeps<Umask>::operator()(mode_t mode, mode_t *old) {
	*old = __banana_umask();
	g_umask = mode & 0777;
	unsigned now = mode & 0777;
	if (BANANA_HAS(__banana, proc_cred))
		__banana->proc_cred(7, &now, sizeof(now));
	return 0;
}

// statvfs: statfs's answer in POSIX's form (df)
namespace {
void vfs_of(const struct statfs &s, struct statvfs *out) {
	memset(out, 0, sizeof(*out));
	out->f_bsize = (unsigned long)s.f_bsize;
	out->f_frsize = (unsigned long)s.f_frsize;
	out->f_blocks = (fsblkcnt_t)s.f_blocks;
	out->f_bfree = (fsblkcnt_t)s.f_bfree;
	out->f_bavail = (fsblkcnt_t)s.f_bavail;
	out->f_files = (fsfilcnt_t)s.f_files;
	out->f_ffree = out->f_favail = (fsfilcnt_t)s.f_ffree;
	out->f_fsid = (unsigned long)s.f_type;
	out->f_namemax = (unsigned long)s.f_namelen;
}
} // namespace

int Sysdeps<Statvfs>::operator()(const char *path, struct statvfs *out) {
	struct statfs s;
	if (int e = sysdep<Statfs>(path, &s); e)
		return e;
	vfs_of(s, out);
	return 0;
}

int Sysdeps<Fstatvfs>::operator()(int fd, struct statvfs *out) {
	struct statfs s;
	if (int e = sysdep<Fstatfs>(fd, &s); e)
		return e;
	vfs_of(s, out);
	return 0;
}

} // namespace mlibc

// a closed descriptor is no folder being read any more (Close, in sysdeps.cpp)
void __banana_dir_closed(int fd) {
	if (Dir *d = dir_of(fd))
		d->fd = -1;
}

// rewinddir: lseek(handle, 0) (Seek, in sysdeps.cpp)
bool __banana_dir_rewind(int fd) {
	Dir *d = dir_of(fd);
	if (!d)
		return false;
	d->index = 0;
	return true;
}
