# Ladybird for Banana OS (in progress)

The browser is moving out of the kernel to [Ladybird](https://ladybird.org)'s
processes, each an app in ring 3: a page that crashes takes its process down,
not the system. This folder has what that port needs, step by step.

## Step 1: the libraries (done)

`build-deps.sh` builds the libraries Ladybird's processes use for Banana OS
(64-bit) with vcpkg: Skia (FreeType, fontconfig, HarfBuzz, ICU), curl with
OpenSSL, nghttp2, brotli and zstd, the image codecs (libjpeg-turbo, libpng,
libwebp, libavif with dav1d, giflib, tiff, wuffs), FFmpeg's decoders, SQLite,
simdjson, simdutf, libpsl, abseil, mimalloc, libdbus and the rest: 45 vcpkg
packages, static.

- `vcpkg/vcpkg.json`: which, at the versions Ladybird pins (its baseline and
  overrides). Left out: what is for other platforms or desktops (ANGLE,
  Vulkan, Qt, SDL3, cpptrace, libdwarf, libedit).
- `vcpkg/overlay-ports/dbus`: vcpkg's libdbus, built static (Ladybird's
  browser side links it; Banana OS runs no bus, so it finds none).
- `vcpkg/triplets/x64-banana.cmake`: static libraries, compiled with the
  SDK's `banana-cc` / `banana-c++` through `sdk/tools/banana-toolchain.cmake`;
  a cross build (configure scripts get `--host`, meson
  `banana-meson-cross.ini`), though the build machine is x86_64 Linux too.
- `vcpkg/banana-meson-native.ini`: the build machine's compilers, for the
  tools some libraries build and run while they are built.

Building them takes about 3 hours on 2 cores and 2 GB of disk (the build
trees are removed as each library is done).

Check: `tools/test_ladybird_deps_vm.py` draws with the Skia built here in
Banana OS and compares the pixels with the same program on the build machine.

## Step 2: Ladybird's processes (done)

`build-ladybird.sh` builds Ladybird's own libraries (LibWeb, LibJS, LibGfx,
LibWebView...) and its processes against those libraries: `ladybird-render`
(a page: HTML, CSS, JavaScript, drawn with Skia), `ladybird-net` (HTTP with
curl), `ladybird-image` (images) and the other helpers - static programs,
2729 build steps, hours on 2 cores. They start in Banana OS.

`patch_source.py` gives Ladybird's source what Banana OS needs (the script
runs them once; a second run changes nothing):

- Banana's SDK is Linux-like (`AK_OS_LINUX`), but the Linux-only parts are
  left out: the sandbox (seccomp, Landlock), `clone`, pidfds, `/proc`, the
  desktop portals, PipeWire and PulseAudio. Banana takes the code the other
  systems use.
- No OpenGL (no ANGLE): pages draw on the CPU with Skia; no WebGL yet.
- Only the processes (`LADYBIRD_SERVICES_ONLY`): no Qt or AppKit window.
- No packed relocations (Banana's loader applies RELA ones).

## Next

3. A browser window that shows what `ladybird-render` draws.
4. The kernel's browser goes (kernel/browser.c, remote_page.c), then its
   HTTP/TLS code.
5. Audio and camera for pages (Banana backends).
