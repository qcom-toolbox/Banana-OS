// SPDX-License-Identifier: MIT
// Threads: mlibc prepares the new thread's stack (PrepareStack) with what
// the thread starts from on its top, then Clone starts it with the system's
// thread_start on that stack.
#include <banana_api.h>
#include <abi-bits/errno.h>
#include <abi-bits/vm-flags.h>
#include <bits/ensure.h>
#include <elf.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/allocator.hpp>
#include <mlibc/kept-blocks.hpp>
#include <mlibc/tcb.hpp>
#include <mlibc/thread.hpp>
#include <mlibc/threads.hpp>
#include <signal.h>
#include <stdint.h>
#include <sys/auxv.h>
#include <stdio.h>
#include <string.h>

extern "C" const banana_api_t *__banana;
extern "C" Tcb *__rtld_allocateTcb();
extern "C" [[gnu::visibility("hidden")]] int __banana_thread_create_raw(int (*fn)(void *), void *arg);

namespace {

constexpr size_t default_stack = 2 * 1024 * 1024;
constexpr size_t page = 4096;

// what PrepareStack leaves on the new stack's top, in this order upwards
struct StartWords {
	void *entry;
	void *tcb;
	void *arg;
	void *base;
	unsigned long long mask;
};

// A new thread has no Tcb for a moment, and a signal's handler needs one: the
// thread is started with every signal held back (it begins with the mask of
// the one that starts it) and lets them in when it is ready. The mask before
unsigned long long hold_signals() {
	unsigned long long all = ~0ull, old = 0;
	__banana->sig_mask(SIG_BLOCK, &all, &old);
	return old;
}

// (the stack's canary is in the Tcb: no function may use it before TcbSet)
[[gnu::no_stack_protector]] int thread_main(void *p) {
	auto w = static_cast<StartWords *>(p);  // (a copy: Clone)
	auto fn = reinterpret_cast<void *(*)(void *)>(w->entry);
	auto tcb = static_cast<Tcb *>(w->tcb);
	void *arg = w->arg;

	if (mlibc::sysdep<TcbSet>(tcb))
		__ensure(!"mlibc: the new thread's thread pointer was not set");
	// its id is filled in by the thread that made it (after Clone returns)
	while (__atomic_load_n(&tcb->tid, __ATOMIC_RELAXED) == 0)
		mlibc::sysdep<FutexWait>(&tcb->tid, 0, nullptr);
	unsigned long long mask = w->mask;
	getAllocator().free(w);                  // (its lock asks for the thread's id)
	__banana->sig_mask(SIG_SETMASK, &mask, nullptr);
	__atomic_fetch_or(&tcb->cancelBits, tcbCancelEnableBit, __ATOMIC_RELAXED);
	tcb->invokeThreadFunc(reinterpret_cast<void *>(fn), arg);
	mlibc::thread_exit(tcb->returnValue);
}

// __banana->thread_create, called by the program itself: the system's own
// thread, joined and known by the system's number, with a Tcb as every
// other thread has (errno, malloc and __thread variables are in it)
struct RawStart {
	int (*fn)(void *);
	void *arg;
	Tcb *tcb;
	unsigned long long mask;
};

[[gnu::no_stack_protector]] int raw_main(void *p) {
	RawStart r = *static_cast<RawStart *>(p);
	r.tcb->tid = mlibc::sysdep<GetTid>();
	if (mlibc::sysdep<TcbSet>(r.tcb))
		__ensure(!"mlibc: the new thread's thread pointer was not set");
	getAllocator().free(p);                  // (its lock asks for the thread's id)
	__banana->sig_mask(SIG_SETMASK, &r.mask, nullptr);
	int ret = r.fn(r.arg);
	mlibc::run_thread_local_destructors();
	mlibc::thread_leaves();
	mlibc::give_kept_blocks();
	return ret;
}

} // namespace

extern "C" [[gnu::visibility("hidden")]] int __banana_thread_create(int (*fn)(void *), void *arg) {
	if (!fn)
		return __banana_thread_create_raw(nullptr, arg);
	mlibc::free_gone_threads();             // (the system has a place for so many threads)
	auto r = static_cast<RawStart *>(getAllocator().allocate(sizeof(RawStart)));
	if (!r)
		return -1;
	r->fn = fn;
	r->arg = arg;
	r->tcb = __rtld_allocateTcb();
	__atomic_fetch_add(&mlibc::threads_there, 1, __ATOMIC_RELAXED);
	unsigned long long mask = hold_signals();
	r->mask = mask;
	int id = __banana_thread_create_raw(raw_main, r);
	__banana->sig_mask(SIG_SETMASK, &mask, nullptr);
	if (id < 0) {
		__atomic_fetch_sub(&mlibc::threads_there, 1, __ATOMIC_RELAXED);
		getAllocator().free(r);
	}
	return id;
}

namespace mlibc {

int Sysdeps<PrepareStack>::operator()(void **stack, void *entry, void *arg, void *tcb,
		size_t *stack_size, size_t *guard_size, void **stack_base) {
	if (!*stack_size)
		*stack_size = default_stack;
	if (!*stack) {
		*stack_size = (*stack_size + page - 1) & ~(page - 1);
		if (*stack_size < 4 * page)     // (the least the system takes: PTHREAD_STACK_MIN)
			*stack_size = 4 * page;
		*guard_size = (*guard_size + page - 1) & ~(page - 1);
		auto p = static_cast<char *>(__banana->vm_map(nullptr, *guard_size + *stack_size,
				BANANA_PROT_READ | BANANA_PROT_WRITE, 0));
		if (!p)
			return EAGAIN;
		if (*guard_size)
			__banana->vm_protect(p, *guard_size, 0);
		*stack_base = p + *guard_size;
	} else {
		*guard_size = 0;
		*stack_base = *stack;
	}
	uintptr_t top = (reinterpret_cast<uintptr_t>(*stack_base) + *stack_size) & ~uintptr_t(15);
	auto w = reinterpret_cast<StartWords *>(top - sizeof(StartWords));
	w->entry = entry;
	w->tcb = tcb;
	w->arg = arg;
	w->base = *stack_base;
	*stack = w;
	return 0;
}

// The system numbers a process's threads from 0, the main thread. mlibc's
// ids (pthread mutexes keep their owner's, in 30 bits, also in memory that
// processes share): the main thread's is the process id, the others' hold it
// too, over the thread's number - unlike any process id
static pid_t tid_of(int id) {
	int pid = __banana->app_id();
	if (pid < 1)
		pid = 1;                        // (a web page process may not ask, and shares no memory)
	return id ? 0x20000000 | (pid & 0xFFFFF) << 9 | (id & 511) : pid;
}

int Sysdeps<Clone>::operator()(void *tcb, pid_t *pid_out, void *stack) {
	(void)tcb;
	// the whole of the stack is the thread's, also where the words are: a stack
	// the program gives may be as small as the system takes (16 KB)
	auto at = static_cast<StartWords *>(stack);
	auto w = static_cast<StartWords *>(getAllocator().allocate(sizeof(StartWords)));
	if (!w)
		return EAGAIN;
	*w = *at;
	uintptr_t base = reinterpret_cast<uintptr_t>(w->base);
	uintptr_t size = (reinterpret_cast<uintptr_t>(at + 1) - base) & ~uintptr_t(15);
	unsigned long long mask = hold_signals();
	w->mask = mask;
	int id = __banana->thread_start(thread_main, w, w->base, size);
	__banana->sig_mask(SIG_SETMASK, &mask, nullptr);
	if (id < 0) {
		getAllocator().free(w);
		return EAGAIN;
	}
	*pid_out = tid_of(id);
	return 0;
}

// mlibc joins through the thread's own memory (didExit); the system's
// thread_join says when the thread really left its stack
int Sysdeps<ThreadGone>::operator()(pid_t tid, void *stack_base, size_t stack_size, size_t guard_size) {
	if (tid)
		__banana->thread_join(tid & 511);
	if (stack_base)
		__banana->vm_unmap(static_cast<char *>(stack_base) - guard_size, guard_size + stack_size);
	return 0;
}

// (for the system the first thread's end is the program's: it waits for that instead,
// which comes with exit() in the last of the others - thread_leaves(). Signals are
// theirs from now on)
void Sysdeps<ThreadExit>::operator()() {
	if (!__banana->thread_id()) {
		static int never;
		hold_signals();
		for (;;)
			__banana->wait(&never, 0, -1);
	}
	__banana->thread_exit(0);
	__builtin_trap();
}

// a signal to one thread: tid as GetTid gives it
int Sysdeps<Tgkill>::operator()(int tgid, int tid, int sig) {
	if (tgid != __banana->app_id())
		return ESRCH;
	if (sig < 0 || sig > 64)
		return EINVAL;
	int id = tid == tid_of(0) ? 0 : tid & 511;
	if (tid != tid_of(id))
		return ESRCH;
	if (!BANANA_HAS(__banana, sig_send))
		return ENOSYS;
	if (!sig)
		return 0;
	return __banana->sig_send(id, sig) == 0 ? 0 : ESRCH;
}

pid_t Sysdeps<GetTid>::operator()() {
	return tid_of(__banana->thread_id());
}

// who holds a mutex: a number no thread of another process has, as the mutex
// may be in memory they share (without this every main thread is 1)
pid_t Sysdeps<FutexTid>::operator()() {
	return sysdep<GetTid>();
}

// the main thread's stack (pthread_getattr_np), as the kernel laid it out
// (enter_user_sysv and elf_stack, kernel/app.c): AT_RANDOM's 16 bytes are its
// top, and its size is 1 MiB or what the program asked for with ld -z
// stack-size=N (PT_GNU_STACK), 64 MiB at most. Not read from
// /proc/self/maps: the browser's workers may not open a file.
int Sysdeps<GetCurrentStackInfo>::operator()(void **stack_base, size_t *stack_size) {
	auto random = getauxval(AT_RANDOM);
	auto headers = reinterpret_cast<const Elf64_Phdr *>(getauxval(AT_PHDR));
	if (!random || !headers)
		return ENOSYS;           // (a kernel from before ABI 2)
	size_t size = 1u << 20;
	for (unsigned long i = 0; i < getauxval(AT_PHNUM); i++)
		if (headers[i].p_type == PT_GNU_STACK && headers[i].p_memsz > size)
			size = headers[i].p_memsz < (64u << 20) ? headers[i].p_memsz : 64u << 20;
	size = (size + 4095) & ~size_t(4095);
	uintptr_t top = (random + 16 + 4095) & ~uintptr_t(4095);
	auto here = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
	if (here < top - size || here >= top)
		return ENOSYS;           // (a thread made with the system's own call)
	*stack_base = reinterpret_cast<void *>(top - size);
	*stack_size = size;
	return 0;
}

// whether a process has ended, also one its parent has not waited for yet (a
// zombie, which kill() still finds): whose robust mutex this was
// (generic/threads.cpp)
extern "C" int __banana_process_gone(int pid) {
	int ids[4];
	if (!BANANA_HAS(__banana, proc_ids))
		return 0;
	if (__banana->proc_ids(pid, ids) == -3)
		return 1;
	char path[40], s[128];                    // "PID (name) Z ..."
	snprintf(path, sizeof(path), "/proc/%d/stat", pid);
	int fd = __banana->open(path, BANANA_O_READ);
	if (fd < 0)
		return 0;
	long n = __banana->read(fd, s, sizeof(s) - 1);
	__banana->close(fd);
	s[n > 0 ? n : 0] = 0;
	const char *e = strrchr(s, ')');
	return e && e[1] == ' ' && (e[2] == 'Z' || e[2] == 'X');
}

void Sysdeps<Yield>::operator()() {
	__banana->yield();
}

} // namespace mlibc
