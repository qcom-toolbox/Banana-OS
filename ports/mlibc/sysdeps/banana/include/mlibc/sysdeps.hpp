#pragma once

#include <mlibc/sysdep-signatures.hpp>

namespace mlibc {

/* what Banana OS implements (sysdeps/banana/generic/sysdeps.cpp); a sysdep
 * not listed here makes its functions fail with ENOSYS */
struct BananaSysdepTags :
	LibcPanic,
	LibcLog,
	Isatty,
	Write,
	Read,
	Open,
	Close,
	Dup2,
	Seek,
	Stat,
	TcbSet,
	AnonAllocate,
	AnonFree,
	VmMap,
	VmUnmap,
	VmProtect,
	FutexWait,
	FutexWake,
	ClockGet,
	Sleep,
	GetPid,
	Uname,
	Exit
{};

template<typename Tag>
using Sysdeps = SysdepOf<BananaSysdepTags, Tag>;

struct SysdepTraits {
	static constexpr bool usesRtNetlink = false;
};

} // namespace mlibc
