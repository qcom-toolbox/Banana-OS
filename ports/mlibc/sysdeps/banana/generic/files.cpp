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
#include <dirent.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>

namespace banana {

bool at_path(int dirfd, const char *path, char *out, size_t cap) {
	if (!path)
		return false;
	if (dirfd == AT_FDCWD || path[0] == '/') {
		if (strlen(path) >= cap)
			return false;
		strcpy(out, path);
		return true;
	}
	if (!BANANA_HAS(__banana, fs_fdpath))
		return false;
	int n = __banana->fs_fdpath(dirfd, out, (int)cap);
	if (n <= 0 || (size_t)n + 1 + strlen(path) >= cap)
		return false;
	if (!path[0])
		return true;
	if (out[n - 1] != '/')
		out[n++] = '/';
	strcpy(out + n, path);
	return true;
}

} // namespace banana

namespace {

using banana::err;

constexpr int TCGETS = 0x5401, TCSETS = 0x5402;

// the folders opened for reading (opendir): the descriptor and how far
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

mode_t g_umask = 022;

} // namespace

mode_t __banana_umask() { return g_umask; }

namespace mlibc {

int Sysdeps<OpenDir>::operator()(const char *path, int *handle) {
	int fd;
	bool devfd = path && is_dev_fd(path);
	// (/dev/fd: a descriptor of / stands for it - ls /dev/fd/, bash's tests)
	if (int e = sysdep<Open>(devfd ? "/" : path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0, &fd); e)
		return e;
	Dir *d = dir_of(-1);
	if (!d) {
		__banana->close(fd);
		return EMFILE;
	}
	d->fd = fd;
	d->index = 0;
	d->synth = devfd ? 2 : 0;
	d->next = 0;
	if (devfd) {
		strcpy(d->path, "/dev/fd");
		*handle = fd;
		return 0;
	}
	if (!banana::at_path(AT_FDCWD, path, d->path, sizeof(d->path))) {
		d->fd = -1;
		__banana->close(fd);
		return ENAMETOOLONG;
	}
	if (path[0] != '/' && BANANA_HAS(__banana, fs_fdpath))
		__banana->fs_fdpath(fd, d->path, sizeof(d->path));
	*handle = fd;
	return 0;
}

int Sysdeps<ReadEntries>::operator()(int handle, void *buffer, size_t max_size, size_t *bytes_read) {
	Dir *d = dir_of(handle);
	if (!d) {
		// a folder opened with open / openat, read through fdopendir (grep -r,
		// find's fts): known from here on by its path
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
	if (!path)
		return EFAULT;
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
	int r = __banana->fs_statfs(path, &b);
	if (r < 0)
		return r == -2 ? ENOENT : r == -14 ? EFAULT : EIO;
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

int Sysdeps<Pread>::operator()(int fd, void *buf, size_t n, off_t off, ssize_t *bytes_read) {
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
		*result = r;
		return 0;
	}
	case F_GETLK: {
		// (no locks between processes here: nothing is in the way)
		auto lk = va_arg(args, struct flock *);
		lk->l_type = F_UNLCK;
		*result = 0;
		return 0;
	}
	case F_SETLK:
	case F_SETLKW:
		*result = 0;
		return 0;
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
	if (__banana->getcwd(tmp, sizeof(tmp)) < 0)
		return EIO;
	if (strlen(tmp) + 1 > size)
		return ERANGE;
	strcpy(buffer, tmp);
	return 0;
}

int Sysdeps<Chdir>::operator()(const char *path) {
	if (__banana->chdir(path) == 0)
		return 0;
	return banana::exists(path) ? ENOTDIR : ENOENT;
}

int Sysdeps<Fchdir>::operator()(int fd) {
	char p[512];
	if (!banana::at_path(fd, "", p, sizeof(p)))
		return EBADF;
	return sysdep<Chdir>(p);
}

int Sysdeps<Mkdir>::operator()(const char *path, mode_t mode) {
	if (banana::exists(path))
		return EEXIST;
	if (__banana->mkdir(path) != 0) {
		// why not: the folder it would go in (as sdk/lib/ufs.c)
		char parent[512];
		size_t n = strlen(path);
		if (!n)
			return ENOENT;
		if (n >= sizeof(parent))
			return ENAMETOOLONG;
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
	if (BANANA_HAS(__banana, fs_chmod) && (mode & ~g_umask & 07777) != 0755)
		__banana->fs_chmod(path, mode & ~g_umask & 07777);
	return 0;
}

int Sysdeps<Truncate>::operator()(const char *path, off_t length) {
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
	char p[512];
	if (!banana::at_path(dirfd, path, p, sizeof(p)))
		return EBADF;
	return sysdep<Mkdir>(p, mode);
}

int Sysdeps<Rmdir>::operator()(const char *path) {
	int r = __banana->fs_unlink(path, 1);
	return r < 0 ? err(r, ENOENT) : 0;
}

int Sysdeps<Unlinkat>::operator()(int dirfd, const char *path, int flags) {
	char p[512];
	if (!banana::at_path(dirfd, path, p, sizeof(p)))
		return EBADF;
	int r = __banana->fs_unlink(p, (flags & AT_REMOVEDIR) ? 1 : 0);
	return r < 0 ? err(r, ENOENT) : 0;
}

int Sysdeps<Rename>::operator()(const char *path, const char *new_path) {
	if (!banana::exists(path))
		return ENOENT;
	return __banana->rename(path, new_path) == 0 ? 0 : EACCES;
}

int Sysdeps<Renameat>::operator()(int olddirfd, const char *old_path, int newdirfd, const char *new_path) {
	char a[512], b[512];
	if (!banana::at_path(olddirfd, old_path, a, sizeof(a)) || !banana::at_path(newdirfd, new_path, b, sizeof(b)))
		return EBADF;
	return sysdep<Rename>(a, b);
}

int Sysdeps<Readlink>::operator()(const char *path, void *buffer, size_t max_size, ssize_t *length) {
	char tmp[1024];
	int r = __banana->fs_readlink(path, tmp, sizeof(tmp));
	if (r < 0)
		return err(r, EINVAL);
	size_t n = (size_t)r < max_size ? (size_t)r : max_size;
	memcpy(buffer, tmp, n);
	*length = (ssize_t)n;
	return 0;
}

int Sysdeps<Readlinkat>::operator()(int dirfd, const char *path, void *buffer, size_t max_size, ssize_t *length) {
	char p[512];
	if (!banana::at_path(dirfd, path, p, sizeof(p)))
		return EBADF;
	return sysdep<Readlink>(p, buffer, max_size, length);
}

int Sysdeps<Symlink>::operator()(const char *target_path, const char *link_path) {
	int r = __banana->fs_symlink(target_path, link_path);
	return r < 0 ? err(r, EEXIST) : 0;
}

int Sysdeps<Symlinkat>::operator()(const char *target_path, int dirfd, const char *link_path) {
	char p[512];
	if (!banana::at_path(dirfd, link_path, p, sizeof(p)))
		return EBADF;
	return sysdep<Symlink>(target_path, p);
}

int Sysdeps<Link>::operator()(const char *old_path, const char *new_path) {
	int r = __banana->fs_link(old_path, new_path);
	return r < 0 ? err(r, EPERM) : 0;
}

int Sysdeps<Linkat>::operator()(int olddirfd, const char *old_path, int newdirfd, const char *new_path, int flags) {
	(void)flags;
	char a[512], b[512];
	if (!banana::at_path(olddirfd, old_path, a, sizeof(a)) || !banana::at_path(newdirfd, new_path, b, sizeof(b)))
		return EBADF;
	return sysdep<Link>(a, b);
}

int Sysdeps<Chmod>::operator()(const char *pathname, mode_t mode) {
	int r = __banana->fs_chmod(pathname, mode & 07777);
	return r < 0 ? err(r, ENOENT) : 0;
}

int Sysdeps<Fchmod>::operator()(int fd, mode_t mode) {
	int r = __banana->fs_fdattr(fd, 1, mode & 07777, 0);
	return r < 0 ? err(r, EBADF) : 0;
}

int Sysdeps<Fchmodat>::operator()(int fd, const char *pathname, mode_t mode, int flags) {
	(void)flags;
	char p[512];
	if (!banana::at_path(fd, pathname, p, sizeof(p)))
		return EBADF;
	return sysdep<Chmod>(p, mode);
}

int Sysdeps<Fchownat>::operator()(int dirfd, const char *pathname, uid_t owner, gid_t group, int flags) {
	char p[512];
	if ((flags & AT_EMPTY_PATH) && (!pathname || !pathname[0])) {
		int r = __banana->fs_fdattr(dirfd, 2, (int)owner, (int)group);
		return r < 0 ? err(r, EBADF) : 0;
	}
	if (!banana::at_path(dirfd, pathname, p, sizeof(p)))
		return EBADF;
	int r = __banana->fs_chown(p, (int)owner, (int)group);
	return r < 0 ? err(r, ENOENT) : 0;
}

int Sysdeps<Access>::operator()(const char *path, int mode) {
	return sysdep<Faccessat>(AT_FDCWD, path, mode, 0);
}

int Sysdeps<Faccessat>::operator()(int dirfd, const char *pathname, int mode, int flags) {
	char p[512];
	if (!banana::at_path(dirfd, pathname, p, sizeof(p)))
		return EBADF;
	banana_ustat_t st;
	int r = __banana->fs_ustat(p, !(flags & AT_SYMLINK_NOFOLLOW), &st);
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
		return times[i].tv_sec;
	};
	if (!pathname || !pathname[0]) {
		int r = __banana->fs_fdattr(dirfd, 4, t(0), t(1));
		return r < 0 ? err(r, EBADF) : 0;
	}
	char p[512];
	if (!banana::at_path(dirfd, pathname, p, sizeof(p)))
		return EBADF;
	int r = __banana->fs_utimes(p, !(flags & AT_SYMLINK_NOFOLLOW), t(0), t(1));
	return r < 0 ? err(r, ENOENT) : 0;
}

int Sysdeps<Umask>::operator()(mode_t mode, mode_t *old) {
	*old = g_umask;
	g_umask = mode & 0777;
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
