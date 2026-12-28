// SPDX-License-Identifier: MIT
// Signals over Banana OS's sig_* calls (API version 19), as the SDK's own
// library does them (sdk/lib/signal.c): the system starts one entry
// function for every signal with a handler, on the thread's stack (or the
// alternate one); it calls the handler; returning goes to the system's
// sigreturn, which puts the registers and the mask back.
#include "common.hpp"
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <signal.h>

extern "C" volatile unsigned long __banana_sig_handled = 0;
__thread volatile unsigned int __banana_sig_mine, __banana_sig_cuts;

namespace {

using banana::err;

struct sigaction g_act[65];
bool g_entry_set;

unsigned long long low(const sigset_t *s) {
	unsigned long long v;
	memcpy(&v, s, sizeof(v));
	return v;
}

void set_low(sigset_t *s, unsigned long long v) {
	memset(s, 0, sizeof(*s));
	memcpy(s, &v, sizeof(v));
}

unsigned long long bit(int sig) { return 1ull << (sig - 1); }

// banana_siginfo_t's fields, read by place: <signal.h> makes their names
// macros of mlibc's own siginfo_t
template<typename T> T at(const void *p, size_t off) {
	T v;
	memcpy(&v, static_cast<const char *>(p) + off, sizeof(v));
	return v;
}

void entry(int sig, void *binfo, void *uc) {
	if (sig < 1 || sig > 64)
		return;
	__atomic_fetch_add(&__banana_sig_handled, 1, __ATOMIC_RELAXED);
	struct sigaction a = g_act[sig];
	__banana_sig_mine = __banana_sig_mine + 1;
	if (!(a.sa_flags & SA_RESTART))
		__banana_sig_cuts = __banana_sig_cuts + 1;
	if (a.sa_handler == SIG_DFL || a.sa_handler == SIG_IGN)
		return;
	unsigned long long add = low(&a.sa_mask);
	if (add)
		__banana->sig_mask(0, &add, nullptr);
	if (a.sa_flags & SA_NODEFER) {
		unsigned long long b = bit(sig);
		__banana->sig_mask(1, &b, nullptr);
	}
	if (a.sa_flags & SA_RESETHAND) {
		g_act[sig].sa_handler = SIG_DFL;
		g_act[sig].sa_flags = 0;
		__banana->sig_action(sig, BANANA_SIG_DEFAULT, 0);
	}
	if (a.sa_flags & SA_SIGINFO) {
		siginfo_t si;
		memset(&si, 0, sizeof(si));
		si.si_signo = sig;
		if (binfo) {
			si.si_errno = at<int>(binfo, 4);
			si.si_code = at<int>(binfo, 8);
			if (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE || sig == SIGTRAP) {
				si.si_addr = at<void *>(binfo, 16);
			} else {
				si.si_pid = at<int>(binfo, 24);
				si.si_uid = at<int>(binfo, 28);
				si.si_value.sival_ptr = reinterpret_cast<void *>(at<long>(binfo, 32));
			}
		}
		// (the ucontext is glibc's layout, as mlibc's on Linux)
		a.sa_sigaction(sig, &si, uc);
	} else {
		a.sa_handler(sig);
	}
}

} // namespace

namespace mlibc {

// whether the system wants to know of SA_RESTART: one with poll_word. An older
// one says ENOSYS, and would take these bits for SA_ONSTACK
static bool asks_restart() {
	static int known;
	if (!known)
		known = BANANA_HAS(__banana, poll_word) && __banana->poll_word(nullptr, 0, 0, nullptr, 0) != -ENOSYS ? 1 : 2;
	return known == 1;
}

int Sysdeps<Sigaction>::operator()(int sig, const struct sigaction *__restrict act, struct sigaction *__restrict old) {
	if (sig < 1 || sig > 64 || (act && (sig == SIGKILL || sig == SIGSTOP)))
		return EINVAL;
	if (old)
		*old = g_act[sig];
	if (!act)
		return 0;
	g_act[sig] = *act;
	if (!g_entry_set) {
		__banana->sig_entry(entry);
		g_entry_set = true;
	}
	int d = act->sa_handler == SIG_IGN ? BANANA_SIG_IGNORE : act->sa_handler == SIG_DFL ? BANANA_SIG_DEFAULT : BANANA_SIG_CATCH;
	// (refused with everything above right: a process that has no signals, one
	// of the browser's workers. ENOSYS: mlibc then goes without its handler
	// for pthread_cancel, where EINVAL stops the program before main)
	int how = (act->sa_flags & SA_ONSTACK) != 0;
	if (asks_restart())                      // (what becomes of a read it cuts short)
		how |= act->sa_flags & SA_RESTART ? 6 : 4;
	return __banana->sig_action(sig, d, how) == 0 ? 0 : ENOSYS;
}

int Sysdeps<Sigprocmask>::operator()(int how, const sigset_t *__restrict set, sigset_t *__restrict retrieve) {
	return sysdep<ThreadSigmask>(how, set, retrieve);
}

int Sysdeps<ThreadSigmask>::operator()(int how, const sigset_t *__restrict set, sigset_t *__restrict retrieve) {
	if (set && how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK)
		return EINVAL;
	unsigned long long n = set ? low(set) : 0, o = 0;
	// (SIG_BLOCK 0, SIG_UNBLOCK 1, SIG_SETMASK 2: the system's own numbers)
	if (__banana->sig_mask(how, set ? &n : nullptr, &o) != 0)
		return EINVAL;
	if (retrieve)
		set_low(retrieve, o);
	return 0;
}

int Sysdeps<Sigpending>::operator()(sigset_t *set) {
	set_low(set, __banana->sig_pending());
	return 0;
}

// (the system's sig_suspend leaves the mask it was given: the one before
//  is set back here, as the SDK's library does - zsh waits with SIGINT
//  blocked, and its next commands began with it blocked too: ^C did nothing)
int Sysdeps<Sigsuspend>::operator()(const sigset_t *set) {
	unsigned long long m = low(set), o = 0;
	__banana->sig_mask(0, nullptr, &o);
	__banana->sig_suspend(&m);
	__banana->sig_mask(2, &o, nullptr);
	return EINTR;
}

int Sysdeps<Sigaltstack>::operator()(const stack_t *ss, stack_t *oss) {
	// (stack_t is {ss_sp, ss_flags, ss_size}, the system's layout)
	return __banana->sig_altstack(ss, oss) == 0 ? 0 : EINVAL;
}

} // namespace mlibc
