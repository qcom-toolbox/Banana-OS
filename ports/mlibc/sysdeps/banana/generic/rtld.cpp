// SPDX-License-Identifier: MIT
// The system dependencies of mlibc's dynamic linker (ld.so) on Banana OS -
// only what it uses: open, read, seek and close a library, map memory and
// read a file into it, the thread pointer, a log line and a panic. ld.so is
// on its own (no C library yet when it runs): it makes each call through
// its own table of stubs, by number (abi_table.c, docs/ABI.md), and finds
// nothing of libc's (the rest of sysdeps/banana is libc.so's).
#include <banana_api.h>
#include <abi-bits/errno.h>
#include <abi-bits/fcntl.h>
#include <abi-bits/vm-flags.h>
#include <abi-bits/seek-whence.h>
#include <mlibc/all-sysdeps.hpp>
#include <string.h>
#include <sys/stat.h>

extern "C" {
[[gnu::visibility("hidden")]] extern banana_api_t __banana_own;      // abi_table.c (rtld_table.c)
[[gnu::visibility("hidden")]] const banana_api_t *__banana = &__banana_own;
}

namespace {

int err_of(long r, int dflt) { return r < -1 && r > -4096 ? (int)-r : dflt; }

int prot_of(int prot) {
	return (prot & PROT_READ ? BANANA_PROT_READ : 0) | (prot & PROT_WRITE ? BANANA_PROT_WRITE : 0) |
	       (prot & PROT_EXEC ? BANANA_PROT_EXEC : 0);
}

} // namespace

namespace mlibc {

void Sysdeps<LibcLog>::operator()(const char *msg) {
	__banana->write(2, msg, strlen(msg));
	__banana->write(2, "\n", 1);
}

void Sysdeps<LibcPanic>::operator()() {
	sysdep<LibcLog>("ld.so: panic");
	__banana->exit(127);
	__builtin_trap();
}

// (the main thread is all there is: thread.cpp's GetTid)
pid_t Sysdeps<FutexTid>::operator()() {              // (as thread.cpp, for the main thread)
	int pid = __banana->app_id();
	return pid < 1 ? 1 : pid;
}

int Sysdeps<Open>::operator()(const char *path, int flags, mode_t, int *fd) {
	if ((flags & O_ACCMODE) != O_RDONLY)
		return EROFS;
	int r = __banana->open(path, BANANA_O_READ);
	if (r < 0)
		return err_of(r, ENOENT);
	*fd = r;
	return 0;
}

int Sysdeps<Read>::operator()(int fd, void *buf, size_t size, ssize_t *ret) {
	long r = __banana->read(fd, buf, size);
	if (r < 0)
		return err_of(r, EIO);
	*ret = r;
	return 0;
}

int Sysdeps<Seek>::operator()(int fd, off_t offset, int whence, off_t *new_offset) {
	long r = __banana->seek(fd, offset, whence);
	if (r < 0)
		return err_of(r, ESPIPE);
	*new_offset = r;
	return 0;
}

int Sysdeps<Close>::operator()(int fd) {
	int r = __banana->close(fd);
	return r < 0 ? err_of(r, EBADF) : 0;
}

int Sysdeps<TcbSet>::operator()(void *pointer) {
	return __banana->tls_set(pointer) == 0 ? 0 : EINVAL;
}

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

// a library's file is read into the memory (the system maps no files yet)
int Sysdeps<VmMap>::operator()(void *hint, size_t size, int prot, int flags, int fd, off_t offset, void **window) {
	int bf = (flags & MAP_FIXED) ? BANANA_MAP_FIXED : 0;
	bool file = !(flags & MAP_ANONYMOUS);
	if (file && !(prot & PROT_WRITE) && BANANA_HAS(__banana, vm_map_fd)) {
		// read-only: the file's pages, shared with every program that maps
		// them (a kernel that cannot: -19, read in below)
		long r = __banana->vm_map_fd(hint, size, prot_of(prot), bf, fd, (unsigned long long)offset);
		if (r > 0) {
			*window = (void *)r;
			return 0;
		}
		if (r != -19)
			return r < 0 && r > -4096 ? (int)-r : ENOMEM;
	}
	int want = prot_of(prot), first = file ? (want | BANANA_PROT_READ | BANANA_PROT_WRITE) : want;
	void *p = __banana->vm_map(hint, size, first, bf);
	if (!p && (flags & MAP_FIXED)) {
		__banana->vm_unmap(hint, size);         // (over a reservation, as Linux allows)
		p = __banana->vm_map(hint, size, first, bf);
	}
	if (!p)
		return ENOMEM;
	if (file) {
		if (fd < 0 || __banana->seek(fd, offset, SEEK_SET) < 0) {
			__banana->vm_unmap(p, size);
			return EBADF;
		}
		size_t got = 0;
		while (got < size) {
			long n = __banana->read(fd, (char *)p + got, size - got > (1u << 20) ? (1u << 20) : size - got);
			if (n <= 0)
				break;
			got += (size_t)n;
		}
		if (first != want)
			__banana->vm_protect(p, size, want);
	}
	*window = p;
	return 0;
}

int Sysdeps<VmUnmap>::operator()(void *pointer, size_t size) {
	return __banana->vm_unmap(pointer, size) == 0 ? 0 : EINVAL;
}


int Sysdeps<VmProtect>::operator()(void *pointer, size_t size, int prot) {
	return __banana->vm_protect(pointer, size, prot_of(prot)) == 0 ? 0 : ENOMEM;
}

// (ld.so waits only on its own locks: no deadline)
int Sysdeps<FutexWait>::operator()(int *pointer, int expected, const struct timespec *) {
	if (__atomic_load_n(pointer, __ATOMIC_SEQ_CST) != expected)
		return EAGAIN;
	__banana->wait(pointer, expected, -1);
	return 0;
}

int Sysdeps<FutexWake>::operator()(int *pointer, bool all) {
	__banana->wake(pointer, all ? 0 : 1);
	return 0;
}

// what ld.so asks of a library's file: which one it is, and its size
int Sysdeps<Stat>::operator()(fsfd_target fsfdt, int fd, const char *path, int flags, struct stat *out) {
	banana_ustat_t st;
	int r;
	if (fsfdt == fsfd_target::fd || (fsfdt == fsfd_target::fd_path && (!path || !path[0])))
		r = __banana->fs_fdstat(fd, &st);
	else if (path && path[0] == '/')
		r = __banana->fs_ustat(path, !(flags & AT_SYMLINK_NOFOLLOW), &st);
	else
		return ENOSYS;
	if (r < 0)
		return err_of(r, ENOENT);
	memset(out, 0, sizeof(*out));
	out->st_dev = st.dev;
	out->st_ino = st.ino;
	out->st_nlink = st.nlink;
	out->st_mode = st.mode;
	out->st_uid = st.uid;
	out->st_gid = st.gid;
	out->st_size = (off_t)st.size;
	out->st_blksize = 4096;
	return 0;
}

} // namespace mlibc
