# Ladybird for Banana OS (in progress)

The browser is moving out of the kernel to [Ladybird](https://ladybird.org)'s
processes, each an app in ring 3: a page that crashes takes its process down,
not the system. This folder has what that port needs, step by step.

## Step 1: the libraries (done)

`build-deps.sh` builds the libraries Ladybird's processes use for Banana OS
(64-bit) with vcpkg: Skia (FreeType, fontconfig, HarfBuzz, ICU), curl with
OpenSSL, nghttp2, brotli and zstd, the image codecs (libjpeg-turbo, libpng,
libwebp, libavif with dav1d, giflib, tiff, wuffs), FFmpeg's decoders, SQLite,
simdjson, simdutf, libpsl, abseil and the rest: 43 vcpkg packages, static.

- `vcpkg/vcpkg.json`: which, at the versions Ladybird pins (its baseline and
  overrides). Left out: what is for other platforms or desktops (ANGLE,
  Vulkan, Qt, SDL3, dbus, cpptrace, libdwarf, libedit).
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

## Next

2. Ladybird's own libraries (LibWeb, LibJS, LibGfx...) and its processes
   (`ladybird-render`, `ladybird-net`, `ladybird-image`) for Banana OS,
   against these libraries.
3. A browser window that shows what `ladybird-render` draws.
4. The kernel's browser goes (kernel/browser.c, remote_page.c), then its
   HTTP/TLS code.
