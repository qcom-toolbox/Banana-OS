# mlibc for Banana OS

[mlibc](https://github.com/managarm/mlibc) 7.0.0 with a `sysdeps/banana`:
the C library Banana OS's apps are to move to - the plan and where it
stands are in [docs/LIBC.md](../../docs/LIBC.md).

    ports/mlibc/build.sh

fetches mlibc (a pinned commit) into `src/`, applies `mlibc.patch`, copies
`sysdeps/banana` into it, builds it with meson (`banana.cross-file`: the
build machine's gcc with the SDK's code generation) and installs it into
`build/sysroot`: `include/`, `lib/libc.a`, `lib/crt1.o`, `lib/cxxcompat.o`. Then it links
the tests (`test/*.c`) into `build/NAME.elf` the way the SDK links an app -
copy them into Banana OS (64-bit) and run them: `hello` ends with
`mlibc-hello: ok`, `systest` with `mlibc-systest: 35 passed, 0 failed`.

Every program it links calls the system by number (`docs/ABI.md`, step 1):
`crt1.S` has the abi note, `tools/gen_syscalls.py` makes the program's own
stubs (`generic/abi_table.c`) and `banana/syscall.h` from
`abi/syscalls.list`, and `hello` says `calls: by number (no table)` on a
kernel that reads the note.

It also builds `libbanana.a` (the SDK's `banana.h` API: `sdk/lib/banana.c`
and `banana-glue.c`), `extra/` into `libc.a` (`iconv`, `syscall()`,
`mbrtoc16`), then 17 of the SDK's examples (posixtest and those for OpenGL among them) as apps with the SDK's
`sdk/mlibc.mk` (`build/examples/NAME.bpk`, and `NAME.elf` the program alone),
and `test/hello.c` as the package `build/mlibc-hello.bpk` (`test/Makefile`). `tools/test_mlibc_vm.py --iso Banana_OS.iso`
runs the tests and the examples on a live system in QEMU (CI:
`.github/workflows/mlibc.yml`).

**Libraries for either C library** (`either/`): what a shared library needs to
load both in programs built with mlibc and in those built with the SDK's own
library, as Mesa, the JDK and LWJGL do ([either/README.md](either/README.md)).
`build.sh` makes its test too.

**Compilers for ports** (`tools/`): `banana-mlibc-cc` takes gcc's options
and builds against mlibc (`sdk/tools/banana-cc`'s counterpart; `MLIBC=`
names another sysroot), `banana-mlibc-c++` is the same for C++ (GNU
libstdc++ over mlibc: `cxx/`), `banana-mlibc-configure` runs an autoconf
script with it. `ports.sh [name...]` builds GNU sed, grep, diffutils and
gawk with them into `build/ports/NAME.elf`; `build.sh` builds
`test/cxxtest.cpp` into `build/cxxtest.elf`. Linux's user-space kernel
headers (linux-libc-dev) are needed: mlibc's Linux option is built.

It needs meson (1.3 or newer), ninja, gcc 14 or newer (mlibc's C++ uses C++23's "deducing this") and git (mlibc's meson
fetches frigg, libsmarter and the freestanding headers it builds with).

## Dynamic linking (docs/ABI.md, step 3)

`build.sh` also makes a shared build (`build/meson-shared`) and puts
the dynamic linker `ld-banana.so`, `libc.so` and `Scrt1.o` (the start of a
dynamically linked program) in `build/sysroot/lib/dynamic`. `ld.so` has
its own small set of system dependencies (`sysdeps/banana/generic/rtld.cpp`)
and its own hidden table of call stubs (`rtld_table.c`). `hello-dyn.elf` is
`test/hello.c` linked against `libc.so`, with `/tmp/mx/ld-banana.so` as its
interpreter: the VM test puts `ld-banana.so` and `libc.so` there and runs it. A
kernel that runs dynamic linkers says `3` in `/proc/sys/kernel/banana_abi`.

`build.sh` packs them as `build/mlibc-x86_64.bpk`; `make MLIBC_BPK=...`
installs it with the system: `/lib/ld-banana.so`, `/lib/libc.so`, the
commands `mlibc` (static), `mlibc-dyn` (linked against `/lib`'s) and
`net6test` (the checks of IPv6 sockets and names, `tools/test_ipv6_vm.py`).
`tools/banana-mlibc-cc -dynamic` (or `BANANA_MLIBC_DYNAMIC=1`) links a C
program against them.
