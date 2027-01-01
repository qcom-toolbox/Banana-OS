// SPDX-License-Identifier: MIT
// Cancelling a thread that waits in the system (mlibc/cancel.hpp): the calls
// that may wait have a second stub (abi_cancel.c, tools/gen_syscalls.py
// --cancel). In a cancellation point it looks for a request first, and where
// one is there already it answers -EINTR without the call; SIGCANCEL's handler
// sends a thread it finds before the call's instruction there too, which is
// where a call that was cut short is about to be made again (SA_RESTART). One
// that is done has its result, and the thread goes on with it.
#include "common.hpp"
#include <mlibc/cancel.hpp>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>

extern "C" {
extern const char __bcan_begin[], __bcan_end[], __bcan_cut[];

// (SIGCANCEL's handler, the thread in a cancellation point) false: this
// program calls through an older system's table, which has no such stubs
[[gnu::visibility("hidden")]] bool __banana_cancel_cut(ucontext_t *uc) {
	if (!__banana_tableless)
		return false;
	auto rip = static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]);
	auto begin = reinterpret_cast<uintptr_t>(__bcan_begin), end = reinterpret_cast<uintptr_t>(__bcan_end);
	if (rip >= begin && rip < end && *reinterpret_cast<const unsigned char *>(rip) != 0xC3)     // (ret: after the call)
		uc->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(reinterpret_cast<uintptr_t>(__bcan_cut));
	return true;
}

// for loops here that wait more than once: end it, the caller ends the thread
[[gnu::visibility("hidden")]] bool __banana_cancelled(void) {
	return mlibc::get_current_tcb()->cancelPoint && mlibc::thread_cancel_wanted();
}

// `ipc` as a cancellation point (extra/ipc.c, signals.cpp)
[[gnu::visibility("hidden")]] long __banana_ipc_wait(int op, banana_ipc_t *q) {
	if (!BANANA_HAS(__banana, ipc))
		return -ENOSYS;
	long r;
	{
		mlibc::CancelPoint point;
		r = BCAN(ipc)(op, q);
	}
	if (r == -EINTR)
		mlibc::thread_testcancel();
	return r;
}
}
