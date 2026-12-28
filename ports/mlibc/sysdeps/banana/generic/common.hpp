// SPDX-License-Identifier: MIT
// what sysdeps/banana's files share
#pragma once
// first: its field names (si_addr...) are macros in <signal.h>
#include <banana_api.h>
#include <abi-bits/errno.h>
#include <string.h>

extern "C" const banana_api_t *__banana;
// signal handlers run so far (signals.cpp): a sleep they cut short is EINTR
extern "C" volatile unsigned long __banana_sig_handled;
// ... those of this thread, and which of them have no SA_RESTART (semaphore.cpp)
extern __thread volatile unsigned int __banana_sig_mine, __banana_sig_cuts;

namespace banana {

// fd_fcntl's own request for flock(2): its operation, or 0 to ask whether
// the system has file locks (kernel/app.c)
constexpr int fcntl_flock = 0x4C4B;

// a newer call's -errno, or an older one's -1 (then: dflt)
inline int err(long r, int dflt = EIO) { return r < -1 && r > -4096 ? (int)-r : dflt; }

// why a path could not be used, for the calls that say only -1
inline int why_not(const char *path) {
	banana_stat_t st;
	if (!path || !*path)
		return ENOENT;
	if (__banana->stat(path, &st) != 0)
		return ENOENT;
	return st.is_dir ? EISDIR : EMFILE;
}

inline bool exists(const char *path) {
	banana_stat_t st;
	return path && __banana->stat(path, &st) == 0;
}

// the longest path the system takes, its end included (FS_PATH_LEN)
constexpr size_t path_max = 512;

// path (relative to dirfd) as the system is to be given it: "" names nothing
// (the system reads it as the current folder), "~" is a name like any other
// (it reads that as the home folder). 0, or an errno
int at_path(int dirfd, const char *path, char *out, size_t cap);
// a descriptor's own path
int fd_path(int fd, char *out, size_t cap);

// processor time in microseconds: this process's, its children's (ended and
// waited for), the calling thread's. false: the system does not say
struct CpuTimes { unsigned long long own, kids, thread; };
bool cpu_times(CpuTimes *t);

struct Path {
	char s[path_max];
	int e;
	explicit Path(const char *path) : e{at_path(-100 /* AT_FDCWD */, path, s, sizeof(s))} { }
	Path(int dirfd, const char *path) : e{at_path(dirfd, path, s, sizeof(s))} { }
};

} // namespace banana
