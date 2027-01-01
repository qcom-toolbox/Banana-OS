# The C library: from Banana OS's own to mlibc

**Status: done** in the 64-bit system (see [Where it stands](#where-it-stands)):
the system's programs, the ports, Ladybird and what the SDK builds use mlibc.
32-bit programs, and 64-bit ones built before, keep the older library.

What follows is the plan as it was written. Banana OS's apps used a C library of
its own, `sdk/lib/` (about 20,000 lines). It got bash, coreutils, vim,
OpenSSH, FreeRDP, Mesa, Java's launcher and Ladybird running, but every port
finds something missing or slightly different, and each fix is ours to write
and keep. This was the plan to replace it with
[mlibc](https://github.com/managarm/mlibc), a complete C library made to be
ported to new kernels.

## What there was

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

## Where it stands

**`ports/mlibc`** - `ports/mlibc/build.sh` fetches mlibc 7.0.0 (a pinned
commit), applies `mlibc.patch` and adds `sysdeps/banana`, then builds it with
meson and the build machine's gcc into `ports/mlibc/build/sysroot` (headers,
`lib/libc.a`, `lib/crt1.o`), and links the tests (`test/*.c`) against it the
way the SDK links an app.

- **The startup** (`sysdeps/banana/generic/crt1.S`, `entry.cpp`): the kernel
  calls `_banana_start(api, argc, argv)` as for any app; the table's pointer
  is kept in `__banana`, and the System V stack mlibc's start wants (argc,
  argv, envp, an empty auxiliary vector) is made from the arguments - the
  environment follows argv's NULL. `crt1.S` carries the abi note
  (`docs/ABI.md`, steps 1 and 2, ABI 2): a kernel that reads it passes no
  table - the program's own (`abi_table.c`, generated from
  `abi/syscalls.list`: a stub per call that makes it by number) is used
  instead - and starts the program at `_start` with the System V stack and
  a full auxiliary vector, which mlibc's start takes as it is.
- **The system's part** (`sysdeps/banana/generic/`), each over the call of
  `banana_api.h` that does it:
  - `sysdeps.cpp`: write, read, open (Linux's flags turned into Banana OS's,
    errno found out as `sdk/lib` does), close, seek, stat, dup2, isatty,
    memory mappings, the thread pointer (`tls_set`), futexes (`wait` /
    `wake`), the clocks, sleep, getpid, uname ("Banana OS"), exit;
  - `thread.cpp`: threads - mlibc's stack prepared with what the thread
    starts from on its top, started with `thread_start` on it and detached
    (mlibc joins through the thread's own memory); thread ids past every
    process id (the main thread is 0 to the system);
  - `files.cpp`: folders read (`readdir`, `.` and `..` added), pread /
    pwrite, dup, fcntl (`F_DUPFD`, flags, and file locks: `kernel/filelock.c`, with `flock`), pipes,
    terminal ioctls and termios, the working folder, mkdir, rmdir, unlink,
    rename, symbolic and hard links, named pipes, chmod, chown, access, ftruncate,
    utimensat, umask - the `*at` forms through the folder descriptor's path;
  - `process.cpp`: fork, execve, waitpid, kill, the process ids and groups,
    the user and group ids (`proc_cred`), the host name (`/etc/hostname`),
    random bytes, sysconf's processors and memory;
  - `signals.cpp`: sigaction, the masks, sigpending, sigsuspend, the
    alternate stack - as `sdk/lib/signal.c`: one entry function the system
    starts for every handled signal, which calls the handler. The library
    says which handlers have `SA_RESTART`; the system then ends a waiting
    `read`, `accept`, `waitpid`... with `EINTR` or makes the call again, as
    Linux does;
  - `sockets.cpp`: sockets (TCP, UDP, Unix sockets: pairs, streams and messages, with a name), their options and
    names, sendmsg / recvmsg (several buffers joined; no control messages
    yet), poll.

  Anything else fails with `ENOSYS`.
- **Files' dates**: UTC, with nanoseconds. `stat` asks for them with a mark in
  `banana_ustat_t.atime`; they then come, and are always set (`fs_utimes`,
  `fs_fdattr` 4), as `seconds | nanoseconds << 32` (`USTAT_NS` in `kernel/app.c`).
  A system without them answers whole seconds.
- **Time zones**: mlibc reads `TZ=Europe/Zurich` from `/usr/share/zoneinfo`,
  which `ports/tzdata` fills (`zdump` comes with it).
- **Two changes to mlibc** (`mlibc.patch`): its `meson.build` knows
  `banana`, without ifuncs (an ifunc leaves a static PIE an
  `R_X86_64_IRELATIVE`, which the kernel's loader does not run program code
  to apply); and a static program's base is found from the segment holding
  its ELF header when there is no `PT_PHDR` (the SDK links with
  `--no-dynamic-linker`, which leaves it out).
- **Tested** in QEMU (TCG, 1 GB, 2 processors), in the live system:
  `test/hello.c` (arguments, malloc, getenv, stdio on a file, uname, the
  time) and `test/systest.c`, 35 checks - 4 threads with a mutex and
  `__thread`; folders, files, links and their errors; a pipe between fork's
  two processes, poll, waitpid's status, `/bin/sh` run by execve; a signal
  handled, blocked, pending and let in; a socket pair and TCP over
  127.0.0.1; host name, nanosleep, sysconf - all passed.

- **The SDK's own API** (`banana.h`: windows, drawing, sound, the web
  view...) is `sdk/lib/banana.c` built against mlibc as `libbanana.a`, with
  `banana-glue.c` for the three things it took from the old library
  (flushing stdio, `banana_thread` / `banana_join` over pthreads,
  `__malloc_heap`). The `banana_api.h` installed with mlibc renames the
  fields of its signal structs that clash with mlibc's `<signal.h>`.
- **The SDK's examples** (step 2): `build.sh` builds 12 of them against
  mlibc into `build/examples` - hello, guess, threads, languages, clock,
  mandel, mousetest, paint, tones, webview, systest, shelltest (posixtest
  came later: below).
- **A third change to mlibc** (`mlibc.patch`): its allocator panicked when
  the system refused a mapping; it now returns 0, so `malloc` and `realloc`
  of an impossible size return NULL as C requires (systest checks that).
- **`tools/test_mlibc_vm.py`** boots a live system (`--iso`), serves it the
  programs over HTTP and runs 19 commands: mlibc's two tests; the SDK's
  hello, languages, threads; systest's memory, threads, files, pipe(s),
  descriptor calls, every core and TLB modes; shelltest's scripts,
  interactive bash (`forkpty`) and editors. All passed in QEMU (TCG) on
  build 533. **CI** (`.github/workflows/mlibc.yml`) builds mlibc and the
  examples and runs that test on the newest release's image when
  `ports/mlibc`, the SDK's `banana.h` / `banana.c` / `banana_api.h` or its
  examples change.

- **An app built with mlibc** (step 3, started): `sdk/mlibc.mk` takes an
  app Makefile written for `banana.mk` (the same variables) and builds the
  app with mlibc instead - 64-bit only, one program in the `.bpk`, which
  `pkg install` takes as any app. It needs mlibc built
  (`ports/mlibc/build.sh`; `MLIBC=` names another sysroot). `build.sh`
  now builds the 12 examples through it (their own Makefiles, with
  `mlibc.mk` in `banana.mk`'s place), and `ports/mlibc/test/Makefile`
  makes `test/hello.c` the package `mlibc-hello`. The VM test installs
  that package with `pkg install`, finds it in `pkg list` and runs it by
  name (22 commands, all passed on build 534). `USE_GL` / `USE_GL3` /
  `USE_EGL` / `USE_CL` came later (`sdk/graphics.mk`).

  `banana.mk` and `banana-cc` themselves came last, when the ports they built
  had moved ("Where it stands", below).

- **Ports' compilers** (step 3): `ports/mlibc/tools/banana-mlibc-cc` is
  `banana-cc` with mlibc - gcc's options, mlibc's headers, crt1.o +
  objects + `libbanana.a` + `libc.a` + libgcc into a static PIE - and
  `banana-mlibc-configure` runs an autoconf script with it. **GNU sed,
  grep, diffutils and gawk** build with it unchanged (`ports/mlibc/ports.sh`:
  the same sources and options as their `ports/<name>`), and run. Since
  then their own ports in the image are built with mlibc too
  (`PORT_LIBC=mlibc` in `ports/<name>/build.sh`, `docs/ABI.md` step 4).
  `banana-mlibc-c++` (the same tool) is C++: the build machine's GNU
  libstdc++ over mlibc, with `cxx/cxx.h` (put before everything: what its
  glibc-made headers expect) and `cxx/cxxcompat.o` (its C locale under
  glibc's names, futexes through `syscall()`, gettext without catalogs;
  `ld --wrap` keeps that locale away from mlibc's own `uselocale`...).
  `test/cxxtest.cpp` - strings, containers, streams, exceptions, threads,
  atomics, `thread_local` - passes.
- **mlibc's Linux option is on**: `epoll`, `eventfd`, `timerfd`,
  `signalfd`, `inotify`, `mincore`, `madvise`... exist (built against
  Linux's user-space kernel headers, from the build machine's
  linux-libc-dev, installed with mlibc's). What the system has is filled
  in: `mincore` (every page there), `madvise`; the rest answer ENOSYS
  until done. Also new: `openat`, `fstat` of pipes / terminals / sockets,
  `fdopendir` of a folder opened with `openat`, `statfs` / `fstatfs`,
  `getgroups` - what the GNU programs asked for.
- The VM test now runs 31 commands (the C++ test and the GNU programs
  added): all passed in QEMU on build 534.
- **`eventfd`, `timerfd` and `epoll`** (`sysdeps/banana/generic/ufd.cpp`):
  as the SDK's library does (`sdk/lib/ufd.c`), descriptors the library
  makes itself, numbered from 256 up above the system's; `read`, `write`,
  `close`, `poll`, `fcntl`, `fstat`, `ioctl` and `dup` know them, and an
  epoll set mixes them with the system's (pipes, sockets, files).
  - One wait covers both: `poll_word` is the system's `poll`, over as soon
    as a word in the program's memory changes, and every change to a
    descriptor of the library's changes that word. (On a system without
    the call: 10 ms slices.)
  - `EPOLLONESHOT` is kept. `EPOLLET` reports a descriptor once, and again
    when a read or write of it ran dry since (`EAGAIN`, or less than was
    asked for) or when it was not ready in between - what event loops such
    as Rust's tokio count on.
  - `test/ufdtest.c` checks counters, semaphores, a thread waking an
    `epoll_wait`, a 20 ms periodic timer in an epoll set, `EPOLLET` on
    sockets, and TCP as such programs use it (100 connections at once,
    `connect` without waiting, `shutdown` of one way). Its checks pass on
    Linux too.

- **The SDK's posixtest runs on mlibc** (the 13th example): its 77 checks
  pass, section by section, on build 540 - shared libraries (`dlopen`),
  files, time, memory, processes, memory files and descriptors along
  socket pairs, the C library's corners, terminals and bash. What it took:
  - `iconv` (`extra/iconv.c`, from the SDK's: UTF-8, UTF-16/32, Latin-1,
    ASCII), `<sys/syscall.h>` and `syscall()` for the calls programs make
    directly (`extra/syscall.c`: read, write, mmap, futex, getrandom...;
    the rest ENOSYS), `mbrtoc16` / `c16rtomb` (`extra/uchar16.c`).
  - **`dlopen` of a library that calls back into the app**: `mlibc.mk`
    now exports the app's functions and data and the C library's
    (`--dynamic-list`, made from the objects and
    `build/sysroot/lib/exports.syms`; `-Bsymbolic` keeps the program's own
    calls plain relative relocations, all the system's loader does), and
    mlibc's loader reads a static program's dynamic section. A library
    finds the libraries it needs next to itself (`$ORIGIN`) first.
  - New in `sysdeps/banana`: `memfd_create`, descriptors along socket pairs
    (`SCM_RIGHTS` in `sendmsg` / `recvmsg`, `MSG_CTRUNC`), `truncate`,
    `pselect`, CPU affinity, `pthread_kill` (`Tgkill`), `mremap` (shrinks
    in place; does not grow, as the old library), `SEEK_DATA` /
    `SEEK_HOLE`, `stat` of `/dev` names (as `sdk/lib/tty.c`), `mkdir`'s
    `ENOTDIR` / `EACCES`, `FIONREAD` / `FIONBIO` on sockets, the mode a
    new file gets (the umask, as `sdk/lib/posix.c`), `AT_PAGESZ` in the
    auxiliary vector; `mmap` of a file copies it in when it is private
    (shared: the system maps the file's own pages, `docs/ABI.md`); timed waits and `nanosleep` wait the whole time (the
    kernel's wait can end early on core 0), `nanosleep` ends with `EINTR`
    when a handler ran; `EPOLLET` is edge-triggered now (as `sdk/lib/ufd.c`).
  - In mlibc itself (`mlibc.patch`): text is UTF-8 in the C locale too (as
    musl and the old library), a built-in table for `getprotobyname` (no
    `/etc/protocols`), `getaddrinfo` asks the system's resolver (and knows
    `localhost` and this machine's name), `forkpty`'s child lets go of the
    master (else closing it sends no `SIGHUP`), errorcheck mutexes say
    `EPERM` to an unlock by another thread, `getauxval` sets `ENOENT`,
    `getspnam` says `ENOENT` without a shadow file, `<linux/version.h>` is
    the SDK's.
  - Two checks in posixtest assumed the old library's ways and now take
    any C library's: `initstate` with `srandom`'s own state size, and
    `getspnam` refused (`EACCES`) as well as missing.

  The VM test runs it after the rest (38 commands).

- **The same answers as glibc.** `test/same.c` asks the C library about 1,900
  questions (numbers read and printed, `scanf`, strings, wide characters,
  patterns, dates, `getopt`, letters beyond ASCII, streams, files, tables,
  locales) and prints what it says; the VM test compares that with the
  answers of the glibc of the machine it runs on. What it found, corrected in
  `mlibc.patch`:
  - Floating point numbers were read and printed with a few digits wrong,
    and as `0.0` from about 1e19 on in `%f`: `mlibc/fp-decimal.hpp` does both
    exactly, for `double` and `long double` (checked against glibc on 110
    million random numbers).
  - `scanf` stopped the program at a byte beyond ASCII and did not know
    widths of numbers: `mlibc/scanf.hpp` is a new one. So did `strftime` and
    `strptime` at conversions they had not (`%V`, `%u`, `%c`...): all are
    there now.
  - `towupper`, `iswalpha` and the like knew ASCII only: they have Unicode's
    letters, from tables `tools/unicode-tables.c` makes.
  - `setlocale` refused `C.UTF-8`, the system's `LANG`, for there are no
    locale files: GNU's tools and `vim` took text for ASCII or Latin-1.
    `C.UTF-8` is built in, any other `xx_YY.UTF-8` without files is the same
    under its name, and `nl_langinfo(CODESET)` is `UTF-8`, in the C locale
    too. `setlocale(…, "")` goes by `LC_ALL`, `LC_*`, then `LANG`, and
    changes nothing when it fails.
  - `glob` does `{a,b}`; `inet_aton`, `inet_pton` and `inet_ntop` take and
    write what glibc's do; `strerror` has every error's text; `lrand48`,
    `nrand48`, `lcong48`, `a64l` and `l64a` are there.
- **The same answers as Linux for paths.** `same paths` asks 30 calls about 19
  paths that cannot be used, or only just (`""`, `file/`, `file/x`, a link to
  nothing, links in a circle, `folder/..`), and `same folders` reads a folder
  while it changes. The answers come from the kernel and from here:
  - `common.hpp`'s `banana::Path` makes every path the calls take: `""` is
    ENOENT (the kernel takes it for the current folder), `~` is a name like
    any other (the kernel takes it for the home folder: it goes there as
    `./~`), names over 255 and paths over 511 letters are ENAMETOOLONG.
  - `realpath` follows links itself, 40 at most.
  - A folder is read through its descriptor (`fs_fdattr` 6 and 7): the
    kernel notes its entries once, at the first read, laid out as
    `getdents64`'s; `seekdir` and `rewinddir` go by them.
  - The umask is the kernel's to keep (`proc_cred` 7), so a program started
    has its parent's; `open` and `mkdir` give the mode asked for, less that.
  - What a descriptor may do is settled when it is opened (`fs_write_opened`):
    `open("x", O_CREAT | O_WRONLY, 0400)` can be written to, as `cp` and git do.
  On a system without these (before December 23, 2026) the two parts are
  skipped and the older ways used.
  - Text that ends in the middle of a character: `mbtowc` said 1, as if it
    were one; writing with the state of such a read (`wcrtomb`,
    `wcsrtombs`) and `wcsrtombs` into too small a buffer stopped the
    program.
- **Semaphores and robust mutexes between processes** (`test/same.c shared`):
  `sem_init` with `pshared`, in memory from `memfd_create`, and
  `pthread_mutexattr_setrobust`: who takes the mutex of a thread or a process
  that ended holding it gets `EOWNERDEAD`, also a killed one, within 0.1 s
  (`generic/threads.cpp`: the kernel has no list of them, who waits looks
  whether the owner's process is still there; a program that replaces itself
  with `exec` while it holds one keeps it).
- **Semaphores with a name** (`sem_open`): a small file of shared memory,
  `/dev/shm/sem.NAME`. A thread's id (`gettid`) has its process's in it, so
  that the owner of a mutex that processes share is one thread only.
- **A thread made with the system's own call** (`__banana->thread_create`, as
  apps do) gets mlibc's record of a thread too: without it `errno` in such a
  thread stopped the program.

The image's Unix programs and the system's own (`apps/app.mk`) are on mlibc
since (`docs/ABI.md`, step 4).

LibJS (C++23 and Rust, `ports/libjs`), the classic browser's engine, is on it
too, with GNU libstdc++ over it and no stand-ins of its own. Its worker, a
process that may open no file and handle no signal, is linked statically; it is
2.7 MB smaller than with the SDK's library, takes 2.4 MB less memory and starts
as fast (`ports/libjs/README.md`). It needed two things of mlibc:

- `GetCurrentStackInfo`: `pthread_getattr_np` in the main thread read
  `/proc/self/maps`; it now takes the stack from the auxiliary vector and the
  program's `PT_GNU_STACK`, and only asks the file where those do not say.
- `sigaction` where signals are refused is `ENOSYS`: with `EINVAL`, a program
  with `pthread_create` in it stopped before `main`, as mlibc could not install
  its handler for `pthread_cancel`.

Mesa, OpenJDK and LWJGL are on it as well, as libraries that also load in
programs built with the SDK's library (`docs/ABI.md`, step 4;
`ports/mlibc/either`). Libraries that others compiled for glibc - what a Java
program brings along - find glibc's `_FORTIFY_SOURCE` functions and a few more
of its names in `libc.so` too (`ports/mlibc/extra/glibc.c`).

**Ladybird** is built with mlibc: its 45 libraries, its C++ and its Rust
crates (`ports/ladybird/README.md`). Its ten processes and their threads
found what the smaller programs had not (`same threads` in `test/same.c`
asks for it now, with the answers of glibc):
- the kernel gave the addresses of a range that was being unmapped to
  another thread's `mmap` before the old pages were gone (`vma_close` in
  `kernel/uspace.c`): that thread lost what it had written. mlibc's `malloc`
  maps every block over 32 KB on its own, so the browser crashed at each of
  its first starts; the kernel did so to programs with the SDK's library too;
- a thread that ended kept its stack and its record for good: the next
  `pthread_create` gives them back (`threads.cpp`, the `ThreadGone` call);
  one that cannot be started is EAGAIN, where its joiner waited for ever;
- thread stacks have a guard page, and a mutex nobody waits for is unlocked
  without a system call (locking and unlocking one took 315 ns, 14 now);
- `malloc` had one lock per size of block, and threads that allocate waited
  for each other in the kernel. Each thread now keeps up to 16 KB of free
  blocks of each size (`kept-blocks.hpp`), taken from and given back to the
  shared pool several at a time, all of them when it ends. Slabs that are
  empty go back to the system (8 per size stay), and `fork` takes the
  allocator's locks, so that the child can allocate;
- `fork` itself lost memory writes of the other threads, and a page copied
  after it was still read as it was by threads on other cores (`uvm_fork` and
  `uvm_fault` in `kernel/uspace.c`; `systest forkrace` asks for both);
- the kernel's `wake(address, 1)` could wake a thread of *another* process,
  which waited at the same address, and the thread meant slept its 10 ms out
  (`a_wake` in `kernel/app.c`): two threads handing a turn to and fro, in four
  processes at once, took 11 ms a turn, 0.15 now. Programs with the SDK's
  library waited as long;
- `epoll_wait`, and `poll` with an eventfd or a timerfd, read the clock at
  every look, also without a timeout (`ufd.cpp`): 10 us each in a virtual
  machine, and more than half of the 3,200 clock readings of a start of the
  browser;
- `fchmod()` on a socket was EBADF; it is the mode of the file `bind()` makes
  of it, as on Linux (the browser's socket, for its user alone).

Its programs are linked with the system's `/lib/libc.so`. Against the browser
shipped until then (the SDK's library, and the kernel without the fix of
`wake` above), both images at the same moment in a VM each, KVM, two
processors, 3 GB, medians: a page's text without a window after 1.91 s (1.93;
120 starts each); a window with its page after 2.71 and 2.07 s (2.80 and 2.10;
two rounds of 19 starts each); memory available with one tab 2,507 MB (2,508)
and with two 2,487 MB (2,488). On the same kernel, before these last two
fixes, it had been 6 % slower. The machine was busy: the times say "not
slower", no more. With a libc of its own in each program it was 8 MB more
memory with the browser open and 13 MB more on the disk.

**The SDK** switched last (step 3): `sdk/banana.mk`, `banana-cc`,
`banana-c++`, `banana-configure` and `banana-cargo` build 64-bit programs with
mlibc. The released SDK has it in `mlibc/`; in this tree `ports/mlibc/build.sh`
makes it, at the first build that wants it. 32-bit programs have the SDK's own
library as before, and `BANANA_LIBC=sdk` builds 64-bit ones with it. Rust's
standard library (built for musl) runs over mlibc unchanged.

**Terminals and logins.** `stat` of a terminal, by its name or open, asks the
system whose it is, its mode and when it was last typed on or written to
(`dev_stat`); it used to open it and answer uid 1000, mode 0620, for every one,
so `mesg` said *yes* and `sshd` left another user's terminal to root.
`pututxline` of mlibc added a record each time; it now replaces the one with
the same `ut_id`, as POSIX has it. `/var/run/utmp` is written by `init` (the
start, the text consoles, `:0` for the desktop) and by `sshd`; `newgrp` uses
`proc_cred(BANANA_CRED_NEWGRP)`, which takes a group the user is in and no
other, where other systems have a program that runs as root.

**Next:** `signalfd` and `inotify` when a port needs them.
