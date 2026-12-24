# Libraries for either C library

A shared library here runs in a program built with mlibc and in one built with
the SDK's own C library - the same file. Mesa (`/lib/libOSMesa.so`,
[ports/mesa](../../mesa)) is one: installed packages built with an older SDK
load it, and so do the system's programs, which are built with mlibc.

A process has one C library: the program's. A library that a program opens with
`dlopen` takes `malloc`, `pthread_mutex_lock`... from it. So a library for
either one

- is compiled with **mlibc's headers, `include/` before them**. The two C
  libraries agree on nearly everything a program sees (both follow Linux's
  x86-64 numbers and structs). Where they do not, `include/` has a type with
  room for both, or a way that both have:

  | | the SDK's | mlibc's | here |
  |---|---|---|---|
  | `pthread_mutex_t`, `_cond_t`, `_rwlock_t`, `_barrier_t` | 24, 8, 48, 48 bytes | 64 | mlibc's (all zero: a new one, in both) |
  | `pthread_attr_t`, `pthread_mutexattr_t`, `sem_t` | 48, 16, 8 | 8, 8, 4 | the SDK's size |
  | `jmp_buf` | 64 | 200 | mlibc's |
  | `sigsetjmp`, `siglongjmp` | a macro, 80 bytes | functions, 200 | `setjmp` and the signal mask |
  | `errno` | `__errno_location()` | a thread variable | `__errno_location()` |
  | `isnan`, `fpclassify`..., `CPU_SET`... | macros | functions of its own | the compiler's; macros |
  | `strerror_r` (GNU) | POSIX's | GNU's | GNU's, in `compat.c` |
- **has its own C++ runtime** (libstdc++.a, hidden) and `compat.c`: what one of
  the two has not;
- names no C library (no `DT_NEEDED`): its functions come from the program.

`flags.sh` has the compiler's and the linker's flags for a shell script;
`ports/mesa/rebuild.py` uses the same from Python.

`check.py types` compares the sizes, fields and numbers of all three sets of
headers; `check.py imports LIB...` looks at what a finished library takes from
the program: each name must be in mlibc's `libc.so` or `ld-banana.so` and in
`sdk.syms`, the names that programs built with older SDKs export (it is frozen:
those programs do not change). Both run in the builds.

Not the same in both, and without an answer here - do not use them in such a
library: `CLOCKS_PER_SEC` (1000 / 1000000), `SIGRTMIN` (34 / 35), `PATH_MAX`
(512 / 4096) and `BUFSIZ` as the size of a buffer the C library fills,
`struct lconv` and `dl_phdr_info` beyond their first fields, `getnameinfo`'s
`NI_` flags (the SDK's library ignores them), `LC_ALL_MASK`; and nothing of
these types goes from the program to the library or back: a mutex belongs to
the side that made it.

`test/` is the proof: `libeithertest.so` uses threads, every kind of lock,
`setjmp`, `sigsetjmp` out of a signal handler, thread variables, C++ statics
and streams, with guards around each object that the C library fills;
`eithertest-sdk` and `eithertest-mlibc` load that one file and run its 32
checks (`tools/test_mlibc_vm.py`).
