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

extern "C" int __banana_tableless;      // (entry.cpp)

// a call that may wait, in a function that may be a cancellation point
// (cancel.cpp). The dynamic linker has a table alone, and no use for them
extern "C" {
#define BCAN_STUB(name) [[gnu::visibility("hidden")]] extern const char __bcan_##name[];
BCAN_STUB(write) BCAN_STUB(open) BCAN_STUB(read) BCAN_STUB(wait) BCAN_STUB(sleep_ms) BCAN_STUB(poll) BCAN_STUB(poll_mask)
BCAN_STUB(poll_word) BCAN_STUB(proc_wait) BCAN_STUB(sig_suspend) BCAN_STUB(fd_fcntl) BCAN_STUB(sock_connect)
BCAN_STUB(sock_accept) BCAN_STUB(sock_send) BCAN_STUB(sock_recv) BCAN_STUB(fd_sendfds) BCAN_STUB(fd_recvfds) BCAN_STUB(ipc)
#undef BCAN_STUB
[[gnu::visibility("hidden")]] bool __banana_cancelled(void);
[[gnu::visibility("hidden")]] long __banana_ipc_wait(int op, banana_ipc_t *q);
}
#define BCAN(name) (__banana_tableless ? reinterpret_cast<decltype(__banana->name)>(const_cast<char *>(__bcan_##name)) : __banana->name)

namespace banana {

// fd_fcntl's own request for flock(2): its operation, or 0 to ask whether
// the system has file locks (kernel/app.c)
constexpr int fcntl_flock = 0x4C4B;

// a newer call's -errno, or an older one's -1 (then: dflt)
inline int err(long r, int dflt = EIO) { return r < -1 && r > -4096 ? (int)-r : dflt; }

// `ipc`, the system's call for queues, timers and signals with a number: 0 or
// more, or -errno (-ENOSYS: a system from before it)
inline long ipc(int op, banana_ipc_t *q) { return BANANA_HAS(__banana, ipc) ? __banana->ipc(op, q) : -ENOSYS; }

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

namespace mlibc {
// whether so much may not be locked in memory (RLIMIT_MEMLOCK; process.cpp), and
// whether what is mapped from now on counts: mlockall(MCL_FUTURE)
bool lock_over(size_t size);
extern int locks_new;
}
