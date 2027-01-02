# Ladybird LibJS port prototype

This experiment evaluates replacing BananaScript's JavaScript implementation
inside the restricted web worker. LibJS is the default desktop browser engine on
64-bit systems; the legacy renderer remains available with browser --legacy. The 64-bit ISO includes the isolated LibJS DOM worker as an
internal OS component, automatically installed and updated at boot. The standalone
probe stays optional. Bundling the engine does not run it in kernel space.

## Reference milestone

The standalone reference runs 17 semantic probes: arithmetic, Map/Set,
WeakMap identity, closures/default arguments, classes/super, Proxy/Reflect,
BigInt, Unicode regular expressions, JSON, optional chaining, descriptors,
Intl number formatting, Promise jobs, async/await and allocation/collection.
These are focused port regressions, not an ECMAScript conformance score or
proof that Google/CAPTCHA works.

The source is Ladybird master commit
[480fdb1da07946a6230a089aed32876638e657b0](https://github.com/LadybirdBrowser/ladybird/tree/480fdb1da07946a6230a089aed32876638e657b0),
with its Rust runtime: the parser, bytecode compiler and interpreter
(libjs_rust), the garbage collector (libgc_rust), regular expressions
(libregex_rust), Unicode and text codecs. The C++ half (AK, LibJS objects
and built-ins, LibCore, LibUnicode over ICU) links against them. The port
used the pre-Rust C++ snapshot
[e6669482](https://github.com/LadybirdBrowser/ladybird/tree/e6669482e693bda4f75cd8a90b2abd292c0f3774)
(20 February 2026) until this switch.

The Rust crates build as one static library, `banana_libjs`, from
`ports/libjs/rust` (its Cargo.lock is upstream's) with the Rust version in
`rust-toolchain.toml` (for Banana OS: `banana.cmake`). The release profile
uses LTO and one codegen unit; this took the probe from 52.7 to 49.6 MB.
Ladybird's generated interpreter uses SSE4.1/4.2 instructions directly, so
the Rust code targets x86-64-v2 (`-C target-cpu=x86-64-v2`): the kernel offers
LibJS only on a processor with SSE3, SSSE3, SSE4.1, SSE4.2, POPCNT, CX16 and
LAHF/SAHF, and keeps the legacy renderer on others (QEMU's default `qemu64`
model included; the tests use `-cpu Nehalem`). `browser --libjs` says so on
such a processor.

The sources.json manifest pins the source archives (Ladybird, simdutf
9.5.0, fast_float 8.3.3, zmij 1.2, mimalloc 2.2.7 headers, ICU 78.3 and the
llvm-libc subtree Ladybird's math uses) by SHA-256. A patch level in the
Ladybird tree's marker replaces a tree prepared by an older version of the
patches. Preparation verifies downloads before extracting and publishes complete
trees atomically. Existing unverified trees are rejected. Upstream copyright
and license files remain in the source trees.

The native build also runs 36 DOM session regressions: persistent declarations,
realm separation, window identity, forged handles, promises, detached callbacks
VM teardown/recreation, callback arguments collected between conversions,
Base64/UTF-8 codecs and host exception diagnostics. These use the actual adapter
with a minimal host; HTML/layout/event integration is tested separately in QEMU.

Both the reference and the target build the pinned ICU 78.3 (the version
upstream requires) from source, so Debian's libicu is no longer used. The
probe includes Intl formatting; broader locale and Temporal compatibility
remains to test.

Patches applied while preparing the Ladybird tree (prepare_source.py), all
behind `__BANANA_OS__`: the stack bounds are the ones pthread_getattr_np
gives; AK uses the C library's allocator instead of mimalloc;
the mimalloc statistics log is left out; and LibGC's timers (incremental
sweep, idle collection, abandoned-graph collection, moving collection and
allocator memory release) stay off. The sandboxed web worker may not create
the Core event loop's wake pipe, and nothing runs that event loop there, so
the sweep finishes in step with allocation and collections run at their byte
thresholds.

## Build the reference on Debian 13

Install the host prerequisites:

    sudo apt-get install g++ make binutils nasm cmake ninja-build python3 git ca-certificates \
        pkg-config curl cpio

and Rust with rustup (the version comes from `ports/libjs/rust-toolchain.toml`):

    curl -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal --default-toolchain 1.98.0
    rustup target add x86_64-unknown-linux-musl

Then:

    JOBS=2 bash ports/libjs/build.sh

The script builds the pinned simdutf, fast_float, zmij and ICU into
build/prefix (once, stamped), a minimal selection of Ladybird libraries with
their Rust crates, and executes:

    ports/libjs/build/native/bin/libjs-probe
    ports/libjs/build/native/bin/libjs-probe --eval 'new Set([2]).has(2)'

LADYBIRD_SOURCE, LIBJS_PREFIX and LIBJS_NATIVE_BUILD can reuse a reference
source/prefix/build directory. LIBJS_DOWNLOAD_CACHE reuses verified archives.
Build outputs and downloaded sources are ignored by Git.

The prototype uses GCC 14 with C++23, RTTI and no C++ exceptions. Two upstream
enum-switch diagnostics are warnings for this compiler. The stack-bounds
adaptation preserves the actual bounds returned by pthread_getattr_np instead
of applying Linux/musl's stack-growth adjustment.

## Optional Banana OS package

On Debian 13 with GCC 14 and the Rust toolchain above:

    JOBS=2 bash ports/libjs/build.sh target

with `meson patch linux-libc-dev` installed as well, for mlibc (`ports/mlibc`),
which is built first if it is not there. This runs the native reference, then
builds the same libraries for Banana OS and two packages:
apps/libjsprobe/libjsprobe-x86_64.bpk (the standalone probes) and
apps/libjsworker/libjsworker-x86_64.bpk (the experimental DOM renderer).
Both are internal 64-bit workers, hidden from the application catalog. Only
libjsworker is embedded in the ISO. No host shared library or ELF interpreter is allowed in its image.
The source tree, generated files, build output and package are ignored by Git.

### The C and C++ libraries: mlibc and libstdc++

`CMakeLists.txt` is configured twice: for the build machine (the reference)
and, with `ports/mlibc/tools/mlibc-toolchain.cmake`, for Banana OS. The second
build has mlibc as its C library and GNU libstdc++ (the build machine's, GCC
14) on top of it, both linked into the program: a web worker may not open
`/lib/libc.so`. What differs is in three files:

- `third-party/CMakeLists.txt` compiles ICU, simdutf and zmij from the
  reference's sources. ICU's data file, with every locale, is in the program;
  its file access and dynamic loading are compiled out.
- `banana.cmake` builds the Rust crates into one static library, so that they
  share one Rust std and are optimized together. Rust's musl target calls the
  C library by its Linux names and numbers, which mlibc has.
- `libjs.mk` is what the two apps' Makefiles include to link it all.

Until this, the port compiled the reference's sources a second time, from its
compile_commands.json, against the headers of the SDK's own C library, with a
set of stand-ins for what libstdc++, ICU and Rust did not find there. None of
them is needed any more. It never had a libc++ of its own: the `llvm-project`
archive in sources.json is there for LLVM's header-only math functions
(`libc/shared`), which Ladybird's AK includes on every system.

mlibc needed two things for a process that may not open files or handle
signals (`docs/browser-isolation.md`): the main thread's stack comes from the
program's own headers and start (`GetCurrentStackInfo`), not from
`/proc/self/maps`, and a refused signal handler is `ENOSYS`, with which it
starts without `pthread_cancel` instead of stopping.

The package notices list the licenses of the 62 linked crates. The engine
needs more of the OS than the C++ snapshot did, and the kernel now provides
it on 64-bit systems:

- The GC reserves a 4 TiB cage plus a 32 GiB guard, and a 32 GiB heap
  region aligned inside 64 GiB, all PROT_NONE. An app's reservable region
  grew from 2 to 8 TiB, and PROT_NONE reservations no longer count against
  a restricted app's address limit (pages count once made accessible). The
  web worker keeps 1 GiB of accessible addresses and its 512 MiB memory
  quota; its range limit rose from 512 to 4096 for the GC's committed
  islands.
- Compiling a function needs 1 MiB of stack above the VM's limit. A program
  can ask for a bigger main stack with `ld -z stack-size=N` (its
  PT_GNU_STACK size, at most 64 MiB, only touched pages are used), as on
  Linux; both LibJS apps ask for 8 MiB, and pthread_getattr_np reports it.
- The kernel loads a program in 4 MiB windows instead of one temporary
  copy of the whole image, so the 61 MB worker starts in a 512 MiB VM whose
  largest free block is about 47 MB.

Original third-party notices and GCC runtime licensing are included in the
package.

Build the normal ISO locally for validation, then run the disposable-VM checks
(requires QEMU, mtools and OVMF for UEFI):

    python3 ports/libjs/test_vm.py --memory 512M --live
    python3 ports/libjs/test_vm.py --memory 512M --uefi

The helper installs the BPK from a temporary FAT disk, runs 29 prototype checks,
the existing 26 browser isolation checks, offline browser tests and memory
tests. The live option also fetches real GitHub releases. It leaves the serial
log in ports/libjs/build/banana/vm.serial unless --log selects another path.
Inside an existing disposable VM, install the package and run:

    selftest browser libjs

The optional workflow_dispatch SDK input in the LibJS reference workflow also
builds and audits the target package; ordinary pushes run the native reference.

### Measured: mlibc against the SDK's library

The worker with mlibc against the one before it (the same Ladybird commit,
C++ at `-O1` over the SDK's library), in the same image, each installed with
`pkg install`. Time is counted in the guest's instructions, at 1 ns each
(QEMU TCG with `-icount shift=0`, one CPU, `-cpu Nehalem`): the same from run
to run, whatever else the build machine does. Median of 20 starts and page
loads, best of 7 evaluations:

| | SDK's library | mlibc |
|---|---|---|
| libjsworker ELF / BPK | 63,068,512 / 63,831,678 bytes | 60,366,600 / 61,132,037 bytes |
| compressed, in the kernel's image | 26,316,054 bytes | 25,234,395 bytes |
| memory after start / with a small page | 61,752 / 66,288 KiB | 59,252 / 63,780 KiB |
| process start until it takes work | 85.9 ms | 81.7 ms |
| load of a small page | 69.9 ms | 58.2 ms |
| recursive fib(30) | 149.6 ms | 148.9 ms |
| 20M-iteration arithmetic loop | 1,141 ms | 1,140 ms |
| sort 200k numbers with a comparator | 6,179 ms | 6,324 ms |
| regex matchAll over 240 KB | 232 ms | 218 ms |
| 500 elements created and added to the page | 68.6 ms | 64.9 ms |
| Intl.NumberFormat, 3,000 numbers | 39.9 ms | 41.9 ms |

On the processor itself (KVM, four boots of each, a busy machine) a start took
46 ms with either (medians of 80). Four more workloads - 100k
objects, 100k string concatenations, JSON of 20k objects, a Map of 100k keys,
each seven times in one page - only finish with mlibc: the old worker aborted
in each of them, on every boot, once it had about 100 MB.

Upstream's `-O3` is kept: `-O2` made the worker 0.1 MB smaller and changed no
number above by more than 2 %.


### Measured: Rust engine (480fdb1d) against the C++ snapshot (e6669482)

Same machine (Debian 13 build host, QEMU TCG, two virtual CPUs, 512 MiB RAM,
`-cpu Nehalem`); the old numbers are from the previous build's ISO and
packages, run the same way.

| | C++ e6669482 | Rust 480fdb1d |
|---|---|---|
| probe checks (`selftest browser libjs`) | 28/28 | 28/28 |
| DOM checks (`selftest browser libjsdom`) | 30/30 | 30/30 |
| isolation / offline browser / memory | 26 / 76 / 6 | 26 / 76 / 6 |
| live GitHub in the LibJS DOM worker | pass (earlier run) | pass (UEFI) |
| probe peak charged memory (sampled) | 51,200 KiB | 55,072 KiB |
| DOM worker peak during the DOM checks (sampled) | about 59 MiB (earlier run) | 67,756 KiB |
| libjsprobe ELF / BPK | 44,705,584 / 45,047,293 bytes | 49,555,904 / 50,319,071 bytes |
| libjsworker ELF / BPK | 55,980,696 / 56,322,404 bytes | 60,844,576 / 61,607,742 bytes |
| 64-bit ISO | 123,600,896 bytes | 126,304,256 bytes |
| probe suite time in QEMU (2 runs) | 20.1 s, 19.8 s | 20.0 s, 20.1 s, 20.0 s |
| DOM suite time in QEMU (2 runs) | 26.9 s, 26.9 s | 28.2 s, 28.3 s, 27.0 s |

The QEMU suite times are dominated by fixed waits and quota checks (a
10-second CPU-limit test), not by the engine's speed. Engine speed, native
reference probes on the build host, best of three wall times including
start-up (`--eval`), same results from both engines:

| workload | C++ | Rust | |
|---|---|---|---|
| start-up (`0`) | 5 ms | 6 ms | |
| recursive fib(27) | 51 ms | 21 ms | 2.4x |
| 20M-iteration arithmetic loop | 813 ms | 356 ms | 2.3x |
| 300k objects created and read | 249 ms | 75 ms | 3.3x |
| sort 200k numbers with a comparator | 366 ms | 381 ms | 1.0x |
| string concatenation (200k) | 259 ms | 64 ms | 4.0x |
| regex matchAll over 240 KB | 234 ms | 53 ms | 4.4x |
| JSON stringify + parse (50k objects) | 337 ms | 79 ms | 4.3x |
| Map set/get with string keys (300k) | 945 ms | 413 ms | 2.3x |

These are small microbenchmarks on one host, not a web-page benchmark.
(Both columns are the interpreter; the JIT came next, below.)

### The optimizing JIT

Ladybird's optimizing JIT (the `libjs_jit` crate, `jit` feature of
libjs_rust, `ENABLE_JS_JIT` in CMake) is on in the reference and in both
Banana OS apps. It compiles a function once it is hot (400 invocations by
default, loop iterations counting as a fraction) from the interpreter's
caches and feedback, and leaves back to the interpreter where a guess fails.
Upstream compiles on background threads; the sandboxed web worker may not
start threads, so the Banana OS apps set `LIBJS_JIT=sync` (compile on the
VM's own thread) unless `LIBJS_JIT` is already set (`LIBJS_JIT=off` runs the
interpreter alone). The musl build writes code by switching pages between
read+write and read+execute with mprotect, which the worker may already do.

`selftest browser libjs` has a 29th check: a 20,000,000-iteration loop in
the sandboxed worker. In QEMU it finishes in about 2.0 s; the interpreter
alone needs about 11 s, beyond the worker's 10-second CPU quota.

Same workloads, best of three, same results with and without the JIT:

| workload | Linux host: interpreter | Linux host: JIT | Banana OS in QEMU: interpreter | Banana OS in QEMU: JIT |
|---|---|---|---|---|
| start-up (`0`) | 5 ms | 5 ms | 12 ms | 13 ms |
| recursive fib(27) | 21 ms | 9 ms | 224 ms | 68 ms |
| 20M-iteration arithmetic loop | 356 ms | 204 ms | 11,211 ms | 1,463 ms |
| 300k objects created and read | 75 ms | 42 ms | 1,569 ms | 386 ms |
| sort 200k numbers with a comparator | 271 ms | 298 ms | 4,673 ms | 4,861 ms |
| string concatenation (200k) | 43 ms | 36 ms | 1,193 ms | 642 ms |
| regex matchAll over 240 KB | 34 ms | 36 ms | 710 ms | 688 ms |
| JSON stringify + parse (50k objects) | 56 ms | 67 ms | 897 ms | 696 ms |
| Map set/get with string keys (300k) | 416 ms | 419 ms | 2,598 ms | 1,981 ms |
| n-body, 200k steps | 709 ms | 127 ms | 18,248 ms | 1,678 ms |

The Linux columns are the native reference (`LIBJS_JIT=off` and `sync`;
compile threads measured the same as sync). The QEMU columns are a console
app linked like the probe, in a 1 GiB VM with two TCG CPUs and
`-cpu Nehalem`. Emulation makes the interpreter's dispatch expensive, so the
JIT gains more there than a real processor would show; nothing was measured
on real hardware. Sorting with a comparator, JSON and regular expressions
spend their time in built-ins, which the JIT does not change. The JIT made
the probe 51,765,824 bytes and the worker 63,055,072 bytes (+2.2 MB each);
the probe's sampled peak in its checks was 57,496 KiB (55,072 without).
The legacy BananaScript renderer's live GitHub check (`selftest browser
github`) overflows its 1 MiB stack on the current releases page with both
the old and the new ISO; it does not use LibJS.

### Measured first target milestone (C++ snapshot)

QEMU TCG, two virtual CPUs, 512 MiB RAM, BIOS and UEFI (live GitHub checked on BIOS):

- All 17 semantic probes execute in the restricted user process.
- Bounded evaluation IPC, Set.has, syntax errors and JS exceptions pass.
- Direct file/command/thread syscalls and ungranted broker file/network
  access are denied.
- Endless JavaScript reaches the execution quota while another renderer
  continues to evaluate correctly.
- 28 prototype, 26 isolation, 73 offline browser, six memory and six live
  GitHub checks pass.
- Sampled peak charged memory: 51,172 KiB, including loaded image and committed
  runtime pages. This is a probe workload, not a web-page memory benchmark.
- ELF: 44,683,184 bytes; BPK about 45 MB; compressed package about 17 MB.
  These are prototype measurements with full ICU data, not optimized shipping
  sizes. The normal ISO does not contain this package.

## DOM integration milestone

The integrated libjsworker uses persistent LibJS realms with the existing C DOM,
HTML/CSS layout and image decoder. Native getters, setters and functions cross
a bounded process-local adapter. DOM wrappers and JavaScript callbacks keep
their identity; VM roots retain callbacks across events and timers. Detached
realm callbacks use invalidated guards rather than freed session pointers.
The trusted web API prelude also runs in LibJS, avoiding its duplicate parse
in the legacy DOM adapter. File and network operations still go through the
same authenticated kernel IPC broker and quotas.

On 64-bit Banana OS, select the included renderer directly with:

    browser --libjs https://github.com/qcom-toolbox/Banana-OS/releases

The desktop must be running. LibJS is selected at boot for desktop browsing;
SDK webviews keep their original worker. Switch subsequent browser loads to
the legacy engine with `browser --legacy`, or restore LibJS with
`browser --default` (equivalent to `browser --libjs` on 64-bit systems).
`browser --engine` reports the current selection without opening the desktop.
The selection resets to the platform default at reboot.

Loads, decoding and layout updates now allow 120 seconds of CPU and 300 seconds
of elapsed time. Interactions/evaluation allow 10 seconds of CPU and 30 seconds
elapsed; initialization allows 30/90 seconds. Each worker can commit up to
512 MiB with a 1 GiB shared browser pool, further bounded by half the available
kernel heap. A machine with less RAM cannot consume those maxima. The 500 ms
per-second CPU throttle and IPC/origin restrictions remain active. CPU and
wall-time terminations show distinct errors; crashes are not labelled as proven
quota failures.

Every ISO workflow builds and audits LibJS before embedding the renderer in
both 64-bit ISO variants. No separate LibJS download or BPK installation is
needed, and the ISO prerelease no longer attaches standalone LibJS packages,
notices or checksum files.

Developer builds remain available in the run's `experimental-libjs-packages`
CI artifact:

- `libjsworker-x86_64.bpk`: the isolated browser renderer included in the ISO.
- `libjsprobe-x86_64.bpk`: optional standalone JavaScript/containment probes;
  this diagnostic application is not embedded in the ISO.
- `LIBJS-THIRD-PARTY-NOTICES.txt` and `LIBJS-SHA256SUMS`: licenses and checksums
  for the internal artifact.

To test a separate package build in a disposable VM, download the CI artifact,
unzip it and install its raw BPK explicitly:

    pkg install /home/banana/Downloads/libjsworker-x86_64.bpk
    browser --libjs https://github.com/qcom-toolbox/Banana-OS/releases

The optional probe installs with `pkg install` in the same way. A manual LibJS
workflow builds these artifacts by default; disable its `sdk` input for native
probes only.

The root Makefile builds LibJS locally using the Debian prerequisites above.
CI passes the same commit's audited artifact through `LIBJS_WORKER_BPK=/path/to/libjsworker-x86_64.bpk`.
Only the worker is embedded, compressed; its third-party notices remain inside its BPK.

Test the integrated renderer without installing a package:

    python3 ports/libjs/test_vm.py --bundled --memory 512M --uefi --live

Target checks:

    python3 ports/libjs/test_vm.py --dom --memory 512M --live
    python3 ports/libjs/test_vm.py --dom --memory 512M --uefi --live

The 30 DOM checks exercise DOM updates, node/Window identity, event callbacks and removal,
element creation, dynamically inserted iframe execution/rendering, promise jobs,
timers, attributes, native construction and MutationObserver delivery/disconnection,
binary-safe Base64 and UTF-8 text codecs, denied file fetches, forged
bridge indices, exceptions, pixel IPC and CPU containment alongside an
independent renderer. Classic nomodule fallback scripts run because the module
loader is not yet integrated. The existing 26 isolation, 76 offline framework
and six memory checks pass. Real GitHub releases pass in the integrated
LibJS worker (the legacy worker's check currently overflows its stack, see
above).

With the Rust engine the DOM worker's sampled peak during these checks is
67,756 KiB, including the image. Its static PIE is 60,844,576 bytes and the
compressed BPK about 25 MB, with full ICU data and embedded fonts. These are prototype measurements,
not web-page benchmarks or optimized shipping sizes.
An additional native differential run checked 2,048 UTF-8 decoding/streaming/fatal
vectors and 512 encoding/encodeInto vectors against Python UTF-8/UTF-16 codecs.
The comparison uses complete output because malformed sequences can be emitted
on different incremental chunks by the two decoders.

TextEncoder and TextDecoder now operate on real LibJS BufferSource values.
UTF-8 decoding supports streaming, fatal errors and BOM handling; encodeInto
writes complete characters and reports consumed UTF-16 units. Other decoder
labels currently throw RangeError. Base64 uses Latin-1 binary strings, including
NUL, instead of converting byte data through C UTF-8 strings.

## Remaining compatibility work

This adapter is not Ladybird LibWeb or a complete WebIDL implementation. DOM
reflection/prototype details, typed host values, Dedicated Workers, ES module
loading, cross-frame
messaging and transferable ports require further work. Existing multimedia
restrictions and TLS verification limitations are unchanged. The engine now
follows Ladybird master; it still needs a security audit before a production
switch (now including the JIT, which writes and runs code inside the
sandboxed worker), and the GC timers that are off (idle collection, memory release)
would need an event loop in the worker to come back.

Google reaches consent and a verification page. Native diagnostics now get past
native constructor calls and binary/UTF-8 decoding, then fail on the missing
Dedicated Worker API used by reCAPTCHA. The QEMU live Google check still fails
and may reach the bounded document CPU quota. Search results and manual CAPTCHA
completion have not passed. Reproduce the diagnostic without counting it as a passing regression:

    python3 ports/libjs/test_vm.py --dom --memory 1G --google

The ordinary standalone probe intentionally creates a fresh realm for each eval;
the DOM worker retains its realm and is the path for page integration.
