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
- Only the processes (`LADYBIRD_SERVICES_ONLY`): no Qt or AppKit window
  (the Banana one is `ui/`, below).
- No packed relocations (Banana's loader applies RELA ones).

## Step 3: the browser in a Banana window (done)

`ui/` is Ladybird's browser process for Banana OS, `ladybird` (built with
the rest: `LADYBIRD_BANANA_UI`). It starts `ladybird-render`, `ladybird-net`
and `ladybird-image` and shows the pages in Banana OS windows
(`BananaWebView.cpp`: `BrowserWindow`, `Tab`). A window has tabs above its
toolbar, each tab a page with a render process of its own; a tab not shown
is hidden to its page (its timers and painting slow down). New tab:
Ctrl+Shift+T or the + (Ctrl+T is the desktop's Start menu); Ctrl+W closes
one (the middle button or its x too), Ctrl+Tab / Ctrl+Shift+Tab and
Ctrl+PgDn / PgUp go to the next / previous, Ctrl+1..8 to one, Ctrl+9 to
the last; a link that opens a new window (target=_blank, window.open) opens
a tab; Ctrl+N opens a window. The toolbar: back, forward, reload and an
address bar (Ctrl+L, Enter; words that are no address go to the search
engine); the mouse, the wheel and the keys go to the page. A character typed
with AltGr (@ on a French or German keyboard) is text, not a shortcut, and a
letter beyond ASCII (é, €), which the keyboard sends as UTF-8 bytes, is one
character. The menu (the = button) has a new tab, a new window, the last tab
closed again,
Ladybird's own pages - history, bookmarks, downloads, settings, about - find
in page (Ctrl+F), zoom (Ctrl + / - / 0) and the page's source (Ctrl+U).
`<audio>` and `<video>` play (`ladybird-media` decodes them with FFmpeg,
`ladybird-video` the pictures, `ladybird-audio` mixes the tabs' sound into
Banana's sound queue: `audio/PlaybackStreamBanana.cpp`, copied into the tree
by patch_source.py). Without a window it runs Ladybird's own
`--headless=text|screenshot|layout-tree` modes.

    ladybird --disable-sandbox https://example.org

- Fonts: DejaVu Sans and Sans Mono come with it (`share/Lagom/fonts`, found
  through `fonts.conf`: Ladybird stops without a default font).
- Its profile, cache and sockets are under `$XDG_RUNTIME_DIR`
  (`/tmp/ladybird-UID` when unset).
- One browser process per `ladybird` (and `browser`): a second does not hand its URLs to the
  first (that takes a named local socket, which Banana OS has not yet).
- The programs are linked with 8 MiB stacks (`-z stack-size`), as a Linux
  thread gets: pages recurse deep.
- **An x86-64-v2 processor** (SSE4.2, SSSE3, POPCNT: every x86-64 since
  2009): LibJS's Rust lexer uses SSE4.1 unconditionally. `ladybird` says so
  and stops on an older one; in QEMU use `-cpu Nehalem` or newer (the
  default `qemu64` is not).

`tools/test_ladybird_vm.py` runs it in QEMU: the text and a screenshot of a
page (headless), then the window: the page, Ctrl+L and an address to a
second page, Page Down, about:history, a second tab and closing it, @ typed
with AltGr (French keyboard), and a video with sound (a sound card in QEMU).

## Step 4: in the image, the system's browser (done)

`stage.sh DIR` makes the image's folder from the build: `bin/` (the ten
programs, stripped: 523 MB) and `share/` (Lagom's fonts, themes and pages;
`licenses/`, Ladybird's and its libraries'). `make LADYBIRD_DIR=DIR` puts it
on the 64-bit image as an app, `/system/apps/ladybird` (tools/mkiso.sh,
tools/mk_treeapp.py: with `manifest` - this folder's - `.files` and
`.builtin`), taken where it is and stored uncompressed.

It is an app like the others, `ladybird` in `pkg list`, installed in
`/apps/ladybird`: the live system mounts the image's folder there
read-only (nothing is copied into RAM: a program is read from the CD when
it runs); an installed one copies it onto its disk in the background after
the first start of a new image, running it from the image meanwhile
(kernel/imageapps.c). Its manifest's `shared-code=1` has its programs'
code shared by all its processes (kernel/app.c).

`browser [ADDRESS]` (the desktop's, the start menu's) opens Ladybird where
it can run: `/apps/ladybird` there, an x86-64-v2 processor and 2 GB of
memory (its processes take ~600 MB). Elsewhere, and with `browser
--classic` (or `BANANA_CLASSIC_BROWSER` set), the kernel's browser as before.

The CI (`.github/workflows/ladybird.yml`, called by build-iso.yml) builds
it and keeps it: the staged folder while nothing it is made from changes
(`ports/ladybird`, the SDK, Ladybird's pinned source), else vcpkg's packages
and ccache's objects - saved even when the build runs out of time, so the
next run goes on. A run that does not finish makes the image without it.

## Next

5. The kernel's browser goes (web/browser.c, remote_page.c), then its
   HTTP/TLS code - once Ladybird is fast enough everywhere it is needed.
6. Starting a big program without holding a core while it is read in.
7. Audio and camera for pages (Banana backends).
