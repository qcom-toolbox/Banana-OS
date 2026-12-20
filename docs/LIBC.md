# The C library: from Banana OS's own to mlibc

**Status: a plan, nothing changed yet.** Banana OS's apps use a C library of
its own, `sdk/lib/` (about 20,000 lines). It got bash, coreutils, vim,
OpenSSH, FreeRDP, Mesa, Java's launcher and Ladybird running, but every port
finds something missing or slightly different, and each fix is ours to write
and keep. This document is the plan to replace it with
[mlibc](https://github.com/managarm/mlibc), a complete C library made to be
ported to new kernels.

## What there is today

- **The kernel's interface.** An app does not make system calls: the kernel
  hands it a table of functions (`sdk/include/banana_api.h`, `__banana`,
  about 180 entries, versioned) - files (`open`, `read`, `write`,
  `readdir`...), memory (`vm_map`, `vm_unmap`, `vm_protect`, `vm_map_fd`),
  threads (`thread_create` on a stack of its own, `thread_join`,
  `thread_exit`, `tls_set` for the thread pointer), futex-like waits
  (`wait`, `wake` on an address), processes (`proc_exec`, `proc_wait`),
  sockets, windows, sound, OpenGL.
- **The library.** `sdk/lib/*.c` implements libc, POSIX, pthreads, signals,
  sockets, regex, `dlopen` (`dl.c`: a library mapped and relocated in the
  app) and a small C++ runtime on top of that table; GNU libstdc++ is linked
  statically for C++. It imitates glibc where ports expect it.
- **The programs.** Static position-independent ELF (`sdk/banana.mk`:
  `-fpie -nostdlib`, `-pie --no-dynamic-linker`), relocated by the kernel's
  loader. Rust code (Ladybird's) is compiled for `x86_64-unknown-linux-musl`
  and linked against this library instead.

## Why mlibc, not glibc

| | mlibc | glibc |
|---|---|---|
| Made for | new and hobby kernels (Managarm, Lemon, Aero, Ironclad, Astral...) | Linux (and Hurd) |
| Porting | a `sysdeps/<os>/` folder: a few dozen `sys_*` functions (open, read, write, seek, close, vm_map, futex_wait/wake, tcb_set, clock_get, exit, ...) | the Linux system call interface, or a port of its own the size of Hurd's |
| Banana OS's table | each `sys_*` is a call through `__banana` | the kernel would have to become Linux-compatible (system call numbers, `clone`, `/proc`, signals as Linux has them) |
| Licence | MIT | LGPL (static linking needs relinkable objects) |
| glibc compatibility | an option of its own (`glibc` headers and functions ports use) | itself |

glibc is the more complete library, but it assumes the Linux kernel; taking
it means making Banana OS's kernel answer Linux system calls - a project of
its own (and a different one: running Linux programs unchanged). mlibc is
written to sit on a kernel like Banana OS's.

## The plan

1. **`sysdeps/banana`** in mlibc (a fork kept in `ports/mlibc`, patches sent
   upstream): the generic and POSIX `sys_*` functions over `__banana`;
   `sys_tcb_set` on `tls_set`, `sys_futex_wait` / `sys_futex_wake` on
   `wait` / `wake`, `sys_vm_map` on `vm_map` / `vm_map_fd`, `sys_clone` on
   `thread_create`; the startup code (`crt0`: the table's pointer, `argv`,
   `envp`). Built with meson and the SDK's compiler, as a static library.
2. **A first program**: `hello`, then the SDK's examples (`sdk/examples`),
   built against mlibc - `tools/test_*_vm.py` run them.
3. **The SDK switches** (`sdk/banana.mk`, `banana-cc`, `banana-c++`): mlibc's
   headers and library instead of `sdk/lib`'s libc part; the Banana-only
   parts (windows, OpenGL, sound: `banana.c`, `gl*.c`) stay as a library of
   their own. libstdc++ is rebuilt against mlibc's headers.
4. **The ports, one at a time**, each with its tests: bash, coreutils, grep,
   sed..., then vim, OpenSSH, FreeRDP, Mesa, Java, Ladybird (its Rust part
   against mlibc's ABI). Both libraries can be used side by side meanwhile:
   an app is linked with one or the other.
5. **`sdk/lib`'s libc goes** when nothing uses it.

What has to be found out first: whether mlibc's `dlopen` works in a static
program (Java's launcher and Mesa load libraries; Banana OS has no dynamic
linker today - it may need mlibc's `ld.so` and dynamically linked programs);
how its signals map onto Banana OS's (`signal.c`); its `locale` support
against what Ladybird and Java expect.

**The 32-bit system** (i686) keeps the current library: mlibc supports
x86-64 first.
