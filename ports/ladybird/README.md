# Ladybird for Banana OS (in progress)

The browser is moving out of the kernel to [Ladybird](https://ladybird.org)'s
processes, each an app in ring 3: a page that crashes takes its process down,
not the system. This folder has what that port needs, step by step.

## Step 0: the C library

`ports/mlibc/build.sh` builds mlibc (docs/LIBC.md), which everything below
is compiled and linked with: its libraries, its programs and its Rust
crates. It takes a minute or two and comes first; both scripts below stop
without it. (Until December 2026 it was the SDK's own C library.)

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
- `vcpkg/triplets/x64-banana.cmake`: static libraries, compiled with
  `banana-mlibc-cc` / `banana-mlibc-c++` through
  `ports/mlibc/tools/mlibc-toolchain.cmake`; a cross build (configure scripts
  get `--host`, meson `banana-meson-cross.ini`), though the build machine is
  x86_64 Linux too. mlibc's headers count as part of each package's ABI
  there: when they change, vcpkg builds the libraries again.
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
curl), `ladybird-image` (images) and the other helpers - 2729 build steps,
hours on 2 cores. Everything is in the programs but the C library, which is
the system's `/lib/libc.so` (an image made with `MLIBC_BPK=...` has it):
with one of its own in each, an open browser took 8 MB more memory.

`patch_source.py` gives Ladybird's source what Banana OS needs (the script
runs them once; a second run changes nothing):

- Banana OS is Linux-like to it (`AK_OS_LINUX`), but the Linux-only parts are
  left out: seccomp and Landlock, `clone`, pidfds, `/proc`, the desktop
  portals, PipeWire and PulseAudio. Banana takes the code the other systems
  use.
- The sandbox is Banana's own: each helper process (pages, pictures, network,
  sound, video...) calls `confine()` once it has opened what it needs, and
  keeps only what Ladybird's policy for it names (`sandbox/SandboxBanana.cpp`,
  docs/SECURITY.md). A page's process reads the browser's own fonts and pages
  and nothing else: no file of yours, no network but through `ladybird-net`,
  no other program. `--disable-sandbox` turns it off, to look for a fault.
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
a tab; Ctrl+N opens a window, Ctrl+Shift+N (or `--new-window --private`) a
private one: its tabs are in Ladybird's private session, which the last
private window ends as it closes. The toolbar: back, forward, reload and an
address bar (Ctrl+L, Enter; words that are no address go to the search
engine); the mouse, the wheel and the keys go to the page. A character typed
with AltGr (@ on a French or German keyboard) is text, not a shortcut, and a
letter beyond ASCII (é, €), which the keyboard sends as UTF-8 bytes, is one
character. The menu (the = button) has a new tab, a new window, a new private
window, the last tab closed again,
Ladybird's own pages - history, bookmarks, downloads, settings, about - find
in page (Ctrl+F), zoom (Ctrl + / - / 0) and the page's source (Ctrl+U).
What a page asks the person for opens over it (`PagePopup.cpp`), and the tab
waits for the answer: files to send (`<input type="file">`, a
chooser with the places on the left, several at once where the page takes
them, only the kinds it asks for unless "All files" is chosen; the page gets
the files chosen and no path), `alert`, `confirm` and `prompt`, a
`<select>`'s list, a colour.
`<audio>` and `<video>` play (`ladybird-media` decodes them with FFmpeg,
`ladybird-video` the pictures, `ladybird-audio` mixes the tabs' sound into
Banana's sound queue: `audio/PlaybackStreamBanana.cpp`, copied into the tree
by patch_source.py). Without a window it runs Ladybird's own
`--headless=text|screenshot|layout-tree` modes.

    ladybird https://example.org

- Fonts: DejaVu Sans and Sans Mono come with it (`share/Lagom/fonts`, found
  through `fonts.conf`: Ladybird stops without a default font).
- Its profile, cache and sockets are under `$XDG_RUNTIME_DIR`
  (`/tmp/ladybird-UID` when unset).
- One browser for each user: a second `ladybird URL` (or `browser URL`) hands
  its addresses to the one that runs, which opens them as tabs and comes to
  the front, and ends (code 0). It finds it by `Ladybird.pid` and
  `Ladybird.socket` in the profile's folder there (`Ladybird/Profiles/...`).
  An installed system keeps `/tmp`, so after a crash or a reboot they are
  still there, and the number in the one can be any program's: one that does
  not run this very `ladybird` (`/proc/PID/exe`) is no browser, and is never
  waited for or killed (`patch_source.py`). And when a browser that runs does
  not answer (5 seconds; 30 while it may still be starting), or anything else
  goes wrong there, the new one starts on its own, with a window and
  processes of its own, as every one did before (`ui/main.cpp`,
  `start_on_its_own`). Without a window (`--headless`) each is on its own.
- The programs are linked with 8 MiB stacks (`-z stack-size`), as a Linux
  thread gets: pages recurse deep.
- **An x86-64-v2 processor** (SSE4.2, SSSE3, POPCNT: every x86-64 since
  2009): LibJS's Rust lexer uses SSE4.1 unconditionally. `ladybird` says so
  and stops on an older one; in QEMU use `-cpu Nehalem` or newer (the
  default `qemu64` is not).

`tools/test_ladybird_forms_vm.py` sends files to a server on the build machine
and compares them, and answers the other questions of a page.
`tools/test_ladybird_vm.py` runs it in QEMU: the text and a screenshot of a
page (headless), then the window: the page, Ctrl+L and an address to a
second page, Page Down, about:history, a second tab and closing it, @ typed
with AltGr (French keyboard), a video with sound (a sound card in QEMU), a
second start, a private window, and the end on a signal.

## Step 4: in the image, the system's browser (done)

`stage.sh DIR` makes the image's folder from the build: `bin/` (the ten
programs, stripped: 624 MB) and `share/` (Lagom's fonts, themes and pages;
`licenses/`, Ladybird's and its libraries'). `make LADYBIRD_DIR=DIR` puts it
on the 64-bit image as an app, `/system/apps/ladybird` (tools/mkiso.sh,
tools/mk_treeapp.py: with `manifest` - this folder's - `.files` and
`.builtin`), taken where it is and stored uncompressed.

It is an app like the others, `ladybird` in `pkg list`, installed in
`/apps/ladybird`: a link to the image's folder (nothing is copied into RAM:
a program is read from the CD when it runs); an installed system copies it
onto its disk in the background after the first start of a new image,
running it from the image meanwhile (apps/init/image.c,
apps/repod/image.c). The kernel keeps one copy of a program's code for all
the processes that run it (kernel/app.c), as with every program.

`browser [ADDRESS]` (the desktop's, the start menu's) opens Ladybird where
it can run: `/apps/ladybird` there, an x86-64-v2 processor and 1 GB of
memory (its processes take ~600 MB). Elsewhere, and with `browser
--classic` (or `BANANA_CLASSIC_BROWSER` set), the kernel's browser as before.

The CI (`.github/workflows/ladybird.yml`, called by build-iso.yml) builds
it and keeps it: the staged folder while nothing it is made from changes
(`ports/ladybird`, mlibc, Ladybird's pinned source), else vcpkg's packages
and ccache's objects - saved even when the build runs out of time, so the
next run goes on. A run that does not finish makes the image without it.

## Next

5. The kernel's browser goes (web/browser.c, remote_page.c), then its
   HTTP/TLS code - once Ladybird is fast enough everywhere it is needed.
6. Starting a big program without holding a core while it is read in.
7. Audio and camera for pages (Banana backends).
