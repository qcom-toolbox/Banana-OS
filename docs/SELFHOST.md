# Building Banana OS on Banana OS

The 64-bit system has a compiler of its own, and builds itself with it. Back to the [README](../README.md).
Other languages (Python, Java, Go, Rust, C#): [Programming on Banana OS](LANGUAGES.md).

## The compiler

```sh
doas apt install gcc        # GCC 14.3 (C and C++), with binutils and the C library's headers
gcc -O2 -o hello hello.c && ./hello
g++ -std=c++20 -o app app.cpp
```

GCC and what goes with it are optional packages of the image (the Makefile's `TOOLPORTS64`): nothing of
them is installed, read or loaded until they are asked for.

| Package | What it has |
|---|---|
| `gcc` | `gcc`, `cc`, `g++`, `c++`, `cpp`, `gcov`: GCC 14.3 with libgcc and libstdc++ (`/usr/lib/gcc`) |
| `binutils` | `as`, `ld`, `ar`, `nm`, `objcopy`, `objdump`, `readelf`, `strip`...: GNU Binutils 2.44 |
| `libc-dev` | mlibc's headers and Linux's user-space ones (`/usr/include`), the static library and the start files (`/lib`); `c99` and `c17`, GCC by its names in POSIX |
| `nasm` | the assembler of the kernel's `.asm` files, and `ndisasm` |
| `ninja`, `meson` | the build system of mlibc (`meson` needs `python`) |
| `mtools`, `xorriso` | what makes the image: FAT file systems, ISO 9660 |
| `perl` | Perl 5.42 with its modules, `prove`, `perldoc`, `cpan`: many programs' build scripts are written in it |
| `cmake` | CMake 3.31 and `ctest` (makefiles, or `-G Ninja`) |
| `bison`, `flex` | `yacc` and `lex`: parsers and scanners from their descriptions |
| `autoconf`, `automake`, `libtool` | the GNU Autotools: what makes a `configure` |
| `pkgconf` | `pkg-config`: how to compile with a library that is installed |

`make`, `bash`, `sed`, `tar`, `patch`, `curl`... come with the system; `git`, `python` and `m4` are optional packages too.

**The target is `x86_64-pc-banana`**, a system of its own to GCC and binutils (`ports/gcc/gcc.patch`,
`ports/binutils/binutils.patch`), not Linux:

- `__banana__` and `__BANANA_OS__` are defined, `__linux__` is not.
- A program is position-independent and linked with `/lib/libc.so` (mlibc) through `/lib/ld-banana.so`.
  With `-static` it has its own copy of the C library. `-no-pie`, `-fno-pie` and `-fno-pic` are taken and ignored
  (not with `-ffreestanding` or `-nostdlib`): the system runs no program with a fixed address.
- `-lm`, `-lpthread`, `-ldl`, `-lrt` are all in the C library: they may be given, and add nothing.
- `libstdc++` and `libgcc` are static: a C++ program carries what it uses of them.
- `-m32` compiles and links code that needs no C library (the 32-bit kernel). There is no 32-bit mlibc.

## Compiling other software

What is written for Linux and distributed as sources usually builds the way its README says:

```sh
doas apt install gcc        # and cmake, ninja, meson, perl, python, m4... when it asks for them
./configure && make -j4 && doas make install
```

Sources from a repository often have no `configure` yet: `doas apt install libtool pkgconf` (Autoconf and
Automake come with it), then `autoreconf -i`.

- **`configure` scripts** do not know this system by name. They read `/apps/libc-dev/config.site`
  (the environment's `CONFIG_SITE`), which says what to take it for, `x86_64-pc-linux-mlibc`, and gives the
  answers they cannot find by themselves.
- **CMake** calls the system `Banana` (`CMAKE_SYSTEM_NAME`), with `UNIX` set.
- **`/usr/local`** is where `make install` puts things by default: `/usr/local/bin` comes first in `PATH`, and
  libraries in `/usr/local/lib` are found when linking and when a program starts.
- A source that has `#ifdef __linux__` around what it needs can be compiled with `-D__linux__`: mlibc has most of
  Linux's calls (`epoll`, `eventfd`, `splice`..., not `inotify`).
- **A Makefile that asks `uname`** gets `Banana OS`, and some leave something out on a system they do not know.
  It can be told another answer: lz4 installs with `doas make install UNAME="echo Linux"`, and Python's own
  sources want `export _PYTHON_HOST_PLATFORM=banana` before `make` (the space in the name).

The ports of the image (`ports/*/build.sh`) are built the same way on the system: `ports/sed/build.sh sed.bpk`.
Some use more tools: `doas apt install perl m4 ninja meson cmake bison flex autoconf automake` has them all.
Every port can be built there, and GCC itself (`ports/gcc/build.sh gcc.bpk`: half an hour with 4 processors and 3 GB of
memory).

## Building the system

```sh
doas apt install gcc nasm python git
git clone https://github.com/qcom-toolbox/Banana-OS && cd Banana-OS
make -j4 kernel64.bin
```

The whole image needs more tools:

```sh
doas apt install ninja meson mtools xorriso m4
make -j4 ISO_KERNELS=64 SYSTEM_PORTS=1 LADYBIRD_DIR=/system/apps/ladybird Banana_OS.iso
```

The kernel, mlibc, the apps, FFmpeg, TinyCC and the loaders are compiled from their sources (those that are
not in the tree are downloaded). `SYSTEM_PORTS=1` takes the ports (`bash`, `coreutils`, `python`, GCC
itself...) and the LibJS renderer from the running system instead of building each from its source:
`tools/repack_app.py` makes an installed app the package it came in again. `SYSTEM_ROOT=/mnt/disk` takes them
from another system's root. `LADYBIRD_DIR` is the running system's Ladybird; without it the image has the
system's own browser alone.

It takes 27 minutes on CI's machine: a virtual one with 4 processors and 8 GB of memory.

**The system replaces itself with what it made**, and keeps the files, settings and passwords:

```sh
doas update ~/Banana-OS/Banana_OS.iso
reboot
```

## How the compiler is made

`ports/gcc/build.sh` is a Canadian cross, in two steps:

1. `ports/gcc/cross.sh`: binutils and GCC for the build machine that make Banana OS programs, with mlibc's
   sysroot (`ports/mlibc/build.sh`) as their C library; then `libgcc` (64 and 32 bits) and `libstdc++`.
2. GCC again, compiled with the first one: the programs of this one run on Banana OS. Its `libgcc` and
   `libstdc++` are those of the first step, the same sources with the same options.

CI does it in a job of its own (`.github/workflows/toolchain.yml`), kept until one of its sources changes.
`make TOOLCHAIN_DIR=folder` uses packages made before.

## Tests

- `tools/test_toolchain_vm.py`: in QEMU, C and C++ programs compiled and run in the live system: linked
  dynamically and statically, threads, exceptions, shared libraries (C++ ones too) and `dlopen`, `-m32` objects, `make -j`,
  Meson. And binutils, NASM, mtools, xorriso and Ninja by themselves; a Perl module in C, a CMake project,
  what is installed in `/usr/local`; a project whose `configure`, parser and scanner are made there.
- `tools/test_selfhost_vm.py`: Banana OS installed on a disk compiles this tree's kernel. That kernel goes in
  the image in the place of its own, and is started and tested. `--same FILE` also compares it with a kernel
  the cross compiler made: the same compiler and sources give the same file, byte for byte.
  With `--image` it makes the whole image, starts it, and updates the system that made it with it.

CI runs them on every image.
