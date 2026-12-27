# Out of ring 0: built-in apps, Driver Kit drivers, 32-bit apps

Goal: only the kernel runs in ring 0. Everything else runs in ring 3, in an
address space of its own, with only what it was given:

1. **Driver Kit drivers** (`.bpk` of type `driver`): today trusted ring-0
   code that is called straight from the kernel.
2. **Built-in apps** compiled into the kernel: Task Manager, Notepad,
   Device Manager, Disk Manager, Files (Explorer), Settings and the
   browser's window. Terminal, Store, Photos, Code, Media Player and the
   web worker already are ring-3 apps.
3. **Apps on the 32-bit kernel**: it has no paging, so its apps run in
   ring 0 and can write anywhere.

Decisions (2026-12-04): all three, all to ring 3. Rings 1 and 2 are not
used: on x86 the page tables only know supervisor (rings 0-2) and user
(ring 3), so a ring-1 driver could still write over the kernel.

## 1. Driver Kit drivers in ring 3 (done on 64-bit)

Each driver module runs in a driver host: a process of its own
(`apps/drvhost`, built into the image), started by the kernel when the
module loads (at boot or by `pkg install`). The kernel loads the driver's
ELF into the host's address space; the host hands it a
`banana_driver_api_t` whose entries are one system call, `drv_call`
(API version 37), allowed only for driver hosts. The driver's source and
binary are unchanged (`driver-sdk`, frozen ABI v1 included).

What the kernel checks on each call (`drivers/drvhost.c`):
- PCI: the host offers a function before its probe; it must match an ID
  the driver registered. Configuration reads and writes are only for its
  own functions;
- BARs: mapped uncached (PCD|PWT) at their physical address, for its own
  functions only;
- ports: checked `drv_call`s, only inside its device's I/O BARs (a display
  driver also gets the VGA ports 0x3B0-0x3DF and the Bochs ports
  0x1CE-0x1D0). Not a TSS I/O bitmap: that would make every task switch
  longer, and these drivers rarely touch ports;
- DMA: from the host's own memory, identity-mapped, so its pointer is its
  physical address as before;
- firmware reads: only under /apps/, /lib/firmware/ and /usr/lib/firmware/.

Calls into the driver (probe, display `set_mode` / `flush`, network `send`
/ `poll`, USB `attach` / `poll`, power `sample`, ...) are slots in a
shared area (32 slots of 16 KiB) that the host's 4 worker threads take
(`DH_CALL_WAIT`) and answer (`DH_CALL_DONE`). Where the kernel caller may
not sleep (network send / poll, Wi-Fi, USB poll and detach, display flush
and cursor) the call is queued and the kernel does not wait. A poll is not
queued again while the last one is waiting or running, as in ring 0 where
it never overlapped itself. A call the kernel waits for that is not
answered in 3 s ends the host.

Interrupts: the kernel's handler holds the line masked (`irq_hold`) and
wakes the host's interrupt thread; the driver's handler runs in ring 3,
then `DH_IRQ_DONE` unmasks the line.

When a host ends (a fault, `cli` / `hlt`, a time-out): bus mastering is
turned off on its devices, its network, Wi-Fi, USB and power registrations
are dropped, and `drivers` says why it stopped. The kernel goes on. A
display it drove stops changing until a restart: there is no hand-back to
the built-in display driver yet.

Limits: without an IOMMU a device can still DMA anywhere. The 32-bit
kernel still loads drivers in ring 0 (step 3).

Tests: `tools/test_driver_ring3_vm.py` (edu with its interrupt and task,
bochsfb as the display with a mode set, and three drivers that misbehave:
a write over kernel memory, `cli` / `hlt`, the keyboard controller's reset
port plus another device's configuration) and `tools/test_driver_sdk_vm.py`
(ABI v1 probe, sdk-probe, usb-serial-demo).

Benchmark (`test_driver_ring3_vm.py --bench`, QEMU TCG, 2 CPUs, edu):

| | ring 0 | ring 3 |
|---|---|---|
| 20000 `pci_read` calls | 6-7 ms | 169-223 ms |
| 200000 register reads (MMIO) | 45-66 ms | 67-79 ms |
| 500 interrupts (edu, start to handler) | 12-16 ms | 53 ms |

A call into the kernel costs about 10 us instead of 0.3 us: `drv_call` is
a system call, and it runs on the boot core (PCI configuration access,
ports 0xCF8/0xCFC, has no lock between cores yet), so a host thread on
another core is sent there and back. An interrupt round trip costs about
0.1 ms instead of 0.03 ms (a task switch to the host's interrupt thread and
the system call that unmasks the line). Register reads use the same
mapping; the two ranges nearly meet. Drivers that do their work through
their registers and DMA (all four examples) pay this only per call and
per interrupt.

## 2. Built-in apps in ring 3 (64-bit kernel; Task Manager, Notepad, Device Manager, Disk Management, Files, Settings, browser window, Apps launcher, installer, Start menu, network panel, calendar, emoji panel done; top, htop, zip, unzip, df, hostname, cal, dmesg, renice, edit, lscpu, sync, lspci, ping are ports now)

Each one moves to `apps/<name>` as a normal app (as Terminal did in the
terminal remaster), built into the image and started from the same menu
entries, file associations and commands. The kernel copy is deleted.

What they reach into the kernel for becomes system calls, each checked
(the user's rights, or an elevation prompt for system settings) instead of
being trusted because the code is in the kernel:
- Task Manager: the process list, CPU / memory figures, end a process
  (`/proc` already has most of it);
- Notepad: files only - the existing API;
- Device Manager / Disk Manager: PCI and disk lists, partition and format
  operations (elevated);
- Files: files, mounts, trash, thumbnails, open-with;
- Settings: display modes, wallpaper, theme, network / Wi-Fi, users,
  updates, sound, power - one `sysconf` call family with a key and value,
  elevated where it changes the system;
- browser window: the page already renders in the ring-3 web worker; the
  window, tabs, downloads and history move out.

Order: Task Manager, Notepad, Device Manager, Disk Manager, Files,
Settings, browser - smallest kernel coupling first.

Test: each app's selftest group and screenshots against the ring-0 version;
start time and memory measured for both.

### How a built-in app moves out (Task Manager, done)

No change to the app API (`banana_api.h`), so no app has to be rebuilt:

- **What it reads**: `/proc/sysload`, one text file with everything the
  desktop's apps used to read from kernel variables - cores and their load,
  memory, compressed swap, disk and network counters, the GPU, the screen,
  the apps, the desktop's windows, the tasks, the theme's colours, the
  language and the interface font, each with a generation number so a
  change is seen on the next read (`kernel/sysload.c`).
- **What it asks for**: a shell command through the existing `kcmd` call,
  run as the app's user and checked there: `taskctl end APP`,
  `taskctl close WINDOW` (another user's app or window only for root),
  `taskctl activate WINDOW`, `renice`.
- **Its drawing code**: the kernel's own (`gfx.c`, `kbnav.c`, `ctxmenu.c`,
  `i18n.c` and the languages) compiled into the app unchanged, on
  `apps/kport`: the framebuffer calls drawn into the app's window, the
  fonts through the app API, the theme's colours from `/proc/sysload`.
  The look stays the same, translations included; the desktop draws the
  window's frame and title.
- **Starting it**: the menu entry, the `taskmgr [cpu|cores|gpu]` command and
  the desktop's shortcuts start the app (or bring its window forward).

Measured (QEMU, TCG, 2 CPUs, `tools/test_taskmgr_vm.py`): the window is up
170-190 ms after `taskmgr`; the app uses 2.2 MB; while open it takes about
1% of a core; reading `/proc/sysload` costs no more than reading
`/proc/version` (100 reads with `cat`: 4.4 s against 5.0 s). The kernel
loses 1161 lines of code.

### Notepad (done)

The same way, with two more pieces:

- **Files**: `apps/kport/kfs.c` gives the kernel's file calls (files and
  folders by index, a file's content in memory) on the C library's, so
  the editor and the kernel's file chooser (`filechooser.c`, Open / Save
  As) compile unchanged. The files are the app's: it runs as the user who
  is logged in, and the kernel checks each open - as before, when the
  kernel's copy took that user's rights for each action.
- **Keys**: the app gets arrows and the like as `BANANA_KEY_*` and hands
  them to the editor as the ESC sequences the kernel's keyboard gave it.
  `notepad FILE` opens a window of its own per file; `notepad` alone
  brings the open one forward; a file dropped on it is opened.

For the tests the shell has `guikeys TEXT` (the desktop's user or root):
keys typed into the front window, so the apps can be driven from the
serial line. `tools/test_notepad_vm.py`: 7 checks; the window is up
154 ms after `notepad FILE`, the app uses 2.8 MB, 0% of a core while
open. The kernel loses 1080 lines.

### Device Manager (done)

- **What it reads**: `/proc/devscan`, the kernel's device scan
  (`devices_scan()`, the same list `devmgr` prints) as text, a device a
  line; `/proc/devgen`, one line that changes when a USB device or a drive
  comes or goes - read once a second, the whole list only then.
- **What it asks for**: `devmgr rescan`, the new `devmgr eject DRIVE`
  (every volume of the drive), `beep`, and `settings screen | keyboard |
  mouse | network` (new pages for the command).

`tools/test_devmgr_vm.py`: 9 checks with a USB stick; the window is up
137-145 ms after `devmgr gui`, the app uses 2.1 MB, 0-1% of a core while
open. The kernel loses 691 lines.

### Disk Management (done)

- **What it reads**: `/proc/diskscan`, the kernel's disk and partition
  list (`dp_print()` in `fs/diskpart.c`), a disk, a free gap or a
  partition a line; `/proc/devgen` once a second, the whole list only when
  it changes.
- **What it asks for**: `diskmgr init | create | format | delete | mount |
  unmount ... -y`, the commands the shell already had, run as the user who
  is logged in. Changing a disk (init, create, format, delete) now needs an
  administrator, checked in `kernel/elevate.c` - before, the code being in
  the kernel was the check.

`tools/test_diskmgr_vm.py`: 8 checks with a 64 MiB USB stick (delete a
volume with the keys, make it again from the command line, a user who is no
administrator refused); the window is up 131-158 ms after `diskmgr gui`,
the app uses 2.3 MB, 0% of a core while open. The kernel loses 708 lines.

### Files (done)

- **What it reads**: the files themselves, through the C library as the
  user who runs it (`apps/files/fsx.c`: listing, copying, moving, the
  Recycle Bin in `~/.Trash`); `/proc/volumes` (the system disk and mounted
  drives, their size, free space, label), `/proc/fsgen` (changes with the
  files: it reads the folder again when that or the folder's date changes,
  once a second) and `/proc/fileclip` (the clipboard shared with the
  desktop's icons). Thumbnails come from the image API (`image_load`).
- **What it asks for**: `deskctl` for what only the desktop can do - a
  terminal in a folder, a file or shortcut opened, a shortcut on the
  desktop, a font installed, a drag following the mouse, the shared
  clipboard (only the desktop's user or root); `fileop LIST` for what the
  user's rights refused (a folder made, a file deleted or moved in the
  system's folders), done after an administrator allows it
  (`kernel/elevate.c`); `zip` / `unzip`, `umount`, `pkg_install`.
- Each `files DIR` (the desktop's Files, a folder opened anywhere) is a
  window of its own; `files --launch PATH` opens a file as a double click
  would, with no window unless it is a folder.
- Not kept: while a drag passes over Files its target folder is no longer
  highlighted (the app sees the drop, not the drag).

`tools/test_files_vm.py`: 12 checks (new folder, Delete to the Recycle Bin,
a file made from a terminal showing up, Ctrl+C / Ctrl+V through the shared
clipboard, Enter into a folder, Ctrl+W; a user who is no administrator
refused by fileop, deskctl refused to another user); the window is up
276-277 ms after `files DIR`, the app uses 3.4 MB, 0% of a core while open.
The kernel loses 2209 lines.

### Settings (done)

- **What it reads**: `/proc/sysconf` (`kernel/sysconf.c`), a line per
  setting - wallpaper, theme and the themes, taskbar, screen modes, volume
  and the audio devices, mouse, keyboard, language, time zone and the time,
  network and Wi-Fi, users, remote access, power, updates, installed apps,
  fonts - and `req` (a page, a message, an app the desktop asked for);
  `/proc/wpthumbs`, the wallpapers' pictures already made small by the
  kernel (the app decodes no images). It reads them again once a second,
  and draws again only when what it shows changed (`apps/settings/sx.c`
  gives the kernel's own function names over these lines, so `settings.c`
  is the kernel's Settings with its window frame removed).
- **What it asks for**: `sysconf` for the desktop's user's settings (only
  the desktop's user or root), `sysadm` for the system's (hostname, users,
  network, time, remote access, updates: an administrator, asked on the
  desktop when the account has a password). Passwords and Wi-Fi keys go
  through a file of the user's (mode 0600) the kernel reads and wipes, not
  the command line. Volume and mouse-speed sliders send at most every
  100 ms; app updates run in a thread of the app.
- `settings PAGE` (the desktop's menus, `settings about`, a Device
  Manager button) while it is open asks that one through `req` and raises
  it: one Settings window. One started less than 10 s ago and not yet up
  is asked too (the process list cannot tell: `settings` typed in a shell
  is a program of that name, `kcmd`).

`tools/test_settings_vm.py`: 13 checks (its window, an app; `settings
about` asks the open one; keys: Ctrl+K, a search, Enter, End, Enter switch
the desktop buttons; wallpaper, volume, theme and taskbar through sysconf;
the pictures; root adds a user; a user who is no administrator refused by
sysadm, another user by sysconf; Ctrl+W); the window is up 148-151 ms
after `settings`, the app uses 2.9 MB, 0% of a core while open. The
kernel loses 2097 lines.

### Browser window (done)

- **What it is**: `apps/browser` is the window - tabs, the address bar and
  what it suggests (its history, `bhist.c`), the toolbar, menus, the status
  line, the downloads button - drawn with the kernel's own drawing code as
  before. Each tab is a view of the system's web engine (`web/browser.c`,
  now only the engine; since then in `apps/webhost`, see below): the page is
  fetched, run and drawn there, as before in its own restricted process; the
  app shows its picture and passes it the mouse and the keys.
- **What it asks for**: `web_ctl` (API 38), a call per thing a tab can do
  or ask (open, state, shown or not, an alert, a new tab, a file for an
  upload, the selection, the link under the mouse, a key for a game,
  paste, save as, the status line, scrolling). The engine reads and writes
  files as the app's user. `browser ADDRESS` while it is open asks it
  through `/proc/browserreq` (a new tab) and raises it: one window.
- **Downloads** (moved after it): the engine no longer fetches a download
  itself. It hands the window the address and a file name
  (`BANANA_WEBCTL_DLREQ`); the window streams it into ~/Downloads with
  `http_save` on a thread of its own, as the user, two at a time, and keeps
  the list in ~/.config/downloads. `about:downloads` is the window's page:
  the engine passes it the address (`BANANA_WEBCTL_APPNAV`, its buttons
  too) and shows the HTML the window makes (`BANANA_WEBCTL_HTML`). The
  tab's cookies go with a download only to the address that tab handed
  over, and the window never sees them. Downloads still running when the
  window closes finish without it. `kernel/dlmgr.c` (its kernel tasks) is gone.
- **The rest of the engine** (64-bit): `web/browser.c`, `webview.c`,
  `remote_page.c`, `media.c` and `web_policy.c` are in `apps/webhost`, a
  service with a process for each user who has a tab or a web view open. The
  `web_*` calls are the same; `kernel/webdev.c` passes them on, checks whose
  view it is, copies the picture (a memory file of webhost's) into the
  window, and starts and limits the pages' processes. `web_poll()`, which
  apps call 60 times a second, is answered from what the process last said
  of the view. A page's timers run every 10 ms while something comes of it,
  else every 30 ms (a tab not shown: 100 ms). Formats:
  `kernel/webdev.h`; who may do what: `docs/browser-isolation.md`.

`tools/test_browser_window_vm.py`: its window at a page, an app; `browser
B` while open: a new tab in it; keys (Ctrl+L, an address, Enter;
Backspace back); a script makes the title; a binary file saved to
~/Downloads as the user; a file the user may not read not shown; Ctrl+W
closes the tabs and the window; an SDK app's web view (web/webview.c,
as Banana Code's) still opens. The window is up 429-796 ms after
`browser`, the app uses 2.7 MB, 0-1% of a core while open.

### Browser engine: Ladybird (the system's browser; the classic one is still there)

The engine itself leaves the kernel for Ladybird's processes, each an app:
`ladybird-render` (a page: HTML, CSS, JavaScript, drawing),
`ladybird-net` (HTTP, TLS, cookies) and `ladybird-image` (decoding),
talking over socket pairs with descriptors and shared memory files (API
39). A page that crashes then takes its process down, not the system.
Done so far: those IPC calls; the libraries the processes use (45 vcpkg packages), built
for Banana OS with vcpkg (`ports/ladybird`, `tools/test_ladybird_deps_vm.py`:
Skia draws the same pixels in Banana OS as on Linux); `banana-c++`;
Ladybird's own libraries and its processes (`ports/ladybird/build-ladybird.sh`,
`patch_source.py`: Banana takes Ladybird's code for other systems where its
Linux code is the Linux kernel's - the sandbox, `clone`, `/proc` - and pages
draw on the CPU): `ladybird-render`, `ladybird-net` and `ladybird-image` start
in Banana OS; and `ladybird`, the browser in a Banana window on them
(`ports/ladybird/ui`: back, forward, reload, an address bar, the mouse,
wheel and keys to the page; `tools/test_ladybird_vm.py`). It needs an
x86-64-v2 processor. Ladybird is on the 64-bit image and is the system's
browser, the app `/apps/ladybird`: a link to the image's own folder first,
which an installed system copies to its disk in the background
(apps/repod/image.c). `browser` opens it on
an x86-64-v2 machine with
2 GB, else the classic browser (`browser --classic`: `apps/browser`, `webhost`, `webworker`; nothing of it is in the
64-bit kernel). It stays for smaller computers and web views, and Ladybird is slower under QEMU TCG: 49 s to a simple
page against 4.8 s.

### Apps launcher (done)

- **What it reads**: the installed packages (`repo_list`), again every
  1.5 s; it shows the desktop apps that are not parts of the system
  (`banana_components.h`), each a tile.
- **What it asks for**: `app_run` to start one, `repo_remove` to
  uninstall (the kernel checks who may), `settings apps NAME` for its
  details, the App Store (or the extras folder) for more.
- The desktop's Apps button and `apps` start it, or raise the open one.
  Keys: Tab / arrows between the tiles, Enter, Esc or Ctrl+W.

`tools/test_launcher_vm.py`: 5 checks (its window, an app, `apps` while
open: one window, Tab + Enter starts the first tile's app, Esc closes it);
the window is up 148 ms after `apps`, the app uses 1.5 MB, 1% of a core
while open. The kernel (browser window and launcher together) is 862 lines
shorter.

### Installer (done)

- **What it is**: `apps/installer`, the live CD's installer - its pages
  (welcome, disk and settings, apps, confirm, working, done) as they were
  in the kernel, with the keyboard: Tab / arrows, End to the Next or
  Install button, Enter.
- **What it reads**: `/proc/sysinstall` (`kernel/sysinstall.c`): the
  disks it may go on (whether Banana OS is on one, big enough, a warning
  for one with partitions), the one chosen, the keyboard layout, and while
  it works how far it is and the result; once a second, five times a
  second while it works.
- **What it asks for**: `sysinstall scan | install DISK LAYOUT DESKTOP
  LOGIN HTTPD SSHD PROFILE [PASSWORD-FILE] | update DISK | restart`. The
  kernel checks each value (a known layout, a disk on the list and big
  enough, a password for the SSH server, its length) and does the disk work
  in a task of its own, as before; only on the live CD. The password goes
  through a file of the user's (mode 0600) the kernel reads, wipes and
  deletes, as with Settings.

`tools/test_installer_vm.py` (a blank 2 GB disk): 9 checks (its window, an
app, the disk listed and chosen, three refusals, the whole install driven
by keys only, Banana OS on the disk afterwards, Esc); the window is up
124-149 ms after `installer`, the app uses 1.7 MB, 0% of a core while
open; the install took 29.4 s (QEMU, TCG). The kernel is 363 lines
shorter.

### curl and wget (done, 64-bit)

`/bin/curl` and `/bin/wget` are the real ones now (`ports/curl`,
`ports/wget`), with sockets and OpenSSL: the kernel's TLS, which speaks
1.3 only, has no part in them. What follows is the step before.

`apps/netget` gave `/bin/curl` and `/bin/wget` (they were the kernel's
commands through `kcmd`). The request is still the kernel's network
stack's, through the new `http_save` call (API 38): the answer's body goes
straight to a descriptor of the program's (a file, a pipe, the terminal)
as it comes, with the options curl needs (method, body, headers, user
agent, redirects or not, IPv4 / IPv6, TLS ciphers, `-v` trace lines, `-i`
headers in the output, binary refused on a terminal) and curl's exit codes
(6, 7, 22, 23, 28, 35, 42, 56). A thread of the program draws the progress.
The 32-bit kernel keeps its own curl and wget until its apps run in ring 3
(step 3).

`tools/test_curl_vm.py` tests what `/bin/curl` and `/bin/wget` are now.
A 6 MB file: curl -o 416 ms, wget 545 ms (the kernel's own: 824 ms and 656 ms,
one run each, QEMU TCG). The browser's download of the same file: 1223 ms.

### free and uptime (done, 64-bit)

`apps/procps` gives `/bin/free` and `/bin/uptime` too (they were the
kernel's commands through `kcmd`), with the same output and options. They
read `/proc/meminfo`, `/proc/uptime` and `/proc/loadavg`; `/proc/meminfo`
gained Banana OS's own lines for it (Files, Installed, LargestFree, and the
compressed swap: Zswapped, Zswap, SwapDisk, SwapDiskTotal, ZswapOn). The
32-bit kernel keeps its own until step 3.

`tools/test_free_uptime_vm.py`: 5 checks. 20 runs: free 499 ms, uptime
433 ms (the kernel's: 404 ms and 342 ms; one run each, QEMU TCG) - about
5 ms more a call, the cost of starting a program.

### Start menu (done, 64-bit)

The Start menu is now an app of its own (`apps/startmenu`), built from the
kernel's own menu code (`gui/startmenu.c` moved to
`apps/startmenu/menu.c`), so it looks and works as before: pinned and all
apps, search, the right-click menu (Open, Add to desktop, Pin/Unpin), the
power and user buttons, the keys. The desktop starts it with the session
(again if it ends) and keeps only the Start orb.

It is a *popup* window: not on the taskbar, not in the window order, shown
and hidden by the desktop. A popup is drawn above everything with its soft
shadow; `BANANA_CLEAR` pixels are see-through. API 38 gains
`win_popup(w, h)` and `win_popup_done(win)` and the events `BANANA_EV_SHOW`
and `BANANA_EV_HIDE`. Only the installed `startmenu` package, run as root or
the desktop's user, may open one. While hidden it reads the apps and
`deskctl menu` every 3 s and draws the next opening ahead of time.

What only the desktop can do goes through `deskctl`: `action WHAT` (shut down,
restart, sleep, lock, switch user, quit, the installer, or an app), `show PATH`, `pin|unpin app:NAME`
and `menu` (installer / sleep / users lines and the pinned apps). The
program icons the taskbar and the menu share moved from `gui.c` into
`gui/progicons.c`, compiled into both.

`tools/test_startmenu_vm.py`: 10 checks (in ring 3, not on the taskbar,
Ctrl+T shows it and Esc hides it by QEMU screendumps, typing and Enter
opens Notepad and the Task Manager, 0% of a core while hidden, deskctl pin,
started again after it is ended, a copy elsewhere gets no popup). Ctrl+T,
typing and Enter until the app's window is up (QEMU TCG, 3 runs each):

| | Notepad | Task Manager |
|---|---|---|
| kernel's menu | 527-812 ms | 286-506 ms |
| app | 442-474 ms | 322-398 ms |

The app uses 2.7 MB; the kernel is 416 lines shorter.

### Remote Desktop client (done, 64-bit; since replaced by FreeRDP, below)

`rdp` is now a program (`apps/rdp`), so what an RDP server sends (TLS 1.2,
CredSSP/NTLM, the bitmap codecs) is parsed in ring 3 as the user, not in
the kernel. It compiles the kernel's own client (`net/rdpclient.c`,
`rdpclient_rle.c`) and `net/tls12.c`, `credssp.c`, `ntlm.c` and their
crypto as they are; `shim.c` gives them the window, sockets (`sock.c`),
DNS and the log. It asks for the password without showing it, then forks
into the background while its window is open, as the kernel's command did.
On the 64-bit kernel the client and CredSSP are no longer built (TLS and
NTLM stay, for rdpd and the crypto self-test); the 32-bit kernel keeps
its `rdp` until step 3.

The keyboard goes to the server as scancodes. API 38 gains
`win_raw_keys(win, on)` and `BANANA_EV_SCANCODE`: while that window has
the focus, the desktop's task captures the keyboard raw (as it did for the
kernel's client) and hands each press and release to the window.

The client now shows its window only when something was drawn; before, it
pushed a frame every pass (about 6 ms) even with nothing new.

`tools/test_rdp_vm.py`: 9 checks against the system's own rdpd
(loopback, no password) and FreeRDP's shadow server on the host
(`tools/rdpsrv.py`: Xvfb, an xterm, NLA with a SAM user): the password not
shown, the remote screen in the window (QEMU screendumps), keys by QEMU's
`sendkey` reaching the xterm, closing ending the session, no window left
for an address nobody answers on. From `rdp` to the window (QEMU TCG, one
run each):

| | own rdpd | shadow server, NLA |
|---|---|---|
| kernel's client | 5220 ms | 7643 ms |
| app | 5184 ms | 5165 ms |

The app uses 2.4 MB. Neither server lets it be idle: the loopback session
shows its own window, and the shadow server sends about 1 MB/s of bitmaps
to a client without the graphics pipeline even while its screen is still
(FreeRDP's own client gets 695 KiB/s too). Decoding that stream takes 61%
of a core in the app and 48% in the kernel.

### Network panel (done, 64-bit)

The taskbar's network panel (the tray icon's flyout: the adapters, the one
in use, address, gateway, DNS, traffic, Wi-Fi networks and connecting) is
now an app of its own (`apps/nettray`), the second popup window after the
Start menu. Its panel code moved from `gui/nettray.c` to
`apps/nettray/panel.c`; the kernel keeps the tray icon and shows, hides and
feeds the popup. Popups are now of a kind (`APPWIN_POPUP_START`,
`APPWIN_POPUP_NET`): one window of each, one shown at a time, and only the
installed `startmenu` or `nettray` package, as root or the desktop's user,
may open its kind.

The app reads the network from the new `/proc/nettray` (a line per
interface, card, radio and access point, `netshim.c`) and changes it with
`sysconf`: the new `sysconf net use IF` (the adapter in use) and the Wi-Fi
scan, connect and disconnect it had; a Wi-Fi password goes in a private
file, not on a command line. Its Settings buttons run `settings network`
and `settings wifi`. `deskctl action network` opens it, as a click on the
icon does.

While it is open the desktop hands it the pointer only when it moves: each
move is a redraw, and sent on every pass of the desktop it kept the panel
drawing about 35 times a second (21-58% of a core; 1-2% now).

`tools/test_nettray_vm.py`: 10 checks with two cards (e1000 and RTL8139):
in ring 3, not on the taskbar, `deskctl action network` shows it and Esc
hides it (QEMU screendumps), Tab and Enter on "Use this one" puts the other
card in use (189 ms), "Network settings..." opens Settings (217 ms), 0% of a
core while hidden, started again after it is ended, a copy elsewhere gets
no popup. `tools/test_nettray.py` (2406 checks on the host) now runs on the
app's panel code.

The app uses 1.4 MB; the kernel is 175 lines shorter.

### Calendar and emoji panel (done, 64-bit)

The calendar a click on the taskbar's clock opens and the emoji panel
(Win+.) are now apps of their own, popup windows like the network panel:
`apps/calpanel` and `apps/emojipick`, their panel code moved there from
`gui/calpanel.c` and `gui/emojipick.c`. The kernel keeps the
calendar's arithmetic (also the shell's `cal`) and, in
`gui/popuphost.c`, what showing such a panel takes: its app kept running
as the desktop's user, shown anchored by its right edge and bottom, the
pointer, the wheel and the keys handed to it. The popup kinds are now four
(Start menu, network, calendar, emoji), each for its installed package only.

The calendar reads the time with `localtime`. The emoji panel types the
emoji picked into the window in front with `guikeys`, once it has hidden
itself; the emoji used lately are now each user's
(`~/.config/emoji-recent`, read from the old `/etc/emoji-recent` until the
user has one) instead of the system's. `deskctl action calendar` and
`deskctl action emoji` open them, as a click on the clock and Win+. do.
The self-test's check of the emoji search moved to
`app-x86_64 --search WORDS` of the app, run by the test below.

`tools/test_popups_vm.py`: 15 checks: both in ring 3 and not on the
taskbar; the calendar shown, the Right arrow moving the day and Esc hiding
it (QEMU screendumps); the emoji panel shown, "banana" and Enter typing the
emoji into Notepad (saved as UTF-8) and keeping it in the user's recent
list, Esc clearing the search and then hiding the panel; the search by
name; both started again after they are ended, and a copy elsewhere gets no
popup. The calendar uses 1.0 MB and 1-2% of a core while open (its clock
redraws each second), the emoji panel 1.2 MB and 0-14% (the most just after it opens, drawing its emoji); both 0-1% while
hidden. The kernel is 615 lines shorter.

### Web and SSH servers: Apache and OpenSSH (done, 64-bit)

The kernel's own servers (`net/httpd.c` with its PHP interpreter, and
`net/sshd.c`) are gone from the 64-bit kernel. In their place:

- **Apache httpd 2.4.72** (`ports/apache2`, with APR 1.7.6, APR-util
  1.6.6, PCRE2 10.49 and Expat 2.11.0 built in): prefork MPM, modules
  compiled in, no TLS or PHP. It runs as `www-data` (uid 33, new), with
  `/etc/apache2/httpd.conf`, logs in `/var/log/apache2`.
- **OpenSSH 10.6p2** (`ports/openssh`, built without OpenSSL, zlib
  inside): `sshd` (with `sshd-session`, and `sshd-auth` as the new user
  `sshd`, uid 74) and the client programs (`ssh`, `scp`, `sftp`,
  `ssh-keygen`, `ssh-keyscan`, `ssh-agent`, `ssh-add`). Passwords are
  checked by the kernel (`__banana->auth(BANANA_AUTH_CHECK)`), as before;
  the old host key is converted, so the fingerprint stays.

The `httpd` and `sshd` commands, the Settings startup switches and
`httpd expose` work as before: `net/httpd_svc.c` and `net/sshd_svc.c`
keep the old API and start the daemons through `kernel/svc.c`, a small
supervisor (start as a user, ready when the pid file appears, the error
log's last line on failure; stop with SIGTERM, then kill the process
group). The 32-bit kernel keeps the old servers.

What the ports needed from the system, fixed for every app:

- `open(O_CREAT, 0600)` now makes a file the others cannot read
  (ssh-keygen's keys were 0644 and sshd refused them); the owner always
  keeps read and write, since some apps pass no mode. Package files that
  are ELF programs are 0755 (`sshd-session` is run by path).
- `getsockopt(IP_OPTIONS)` says "none" (sshd dropped every connection on
  four zero bytes of IP options).
- A blocking `accept()` or `recv()` on a socket now ends with EINTR when
  a signal comes (Apache's children never saw their SIGTERM: stopping
  took 10.07 s and a kill; now 0.16-0.18 s).
- A service and its children (`app_spawn_as`, inherited by fork) no
  longer run the desktop's loop (`gui_poll`) at each wake: they only
  yield. With it, the password check (PBKDF2, 100000 rounds, in the
  kernel) took 1.2-1.4 s while sshd and Apache waited; now 0.7-0.9 s.

`tools/test_servers_vm.py`: 20 checks - Apache (a file, HEAD, a folder
listing, 404, `.php` refused, 50 requests, 1 MB, its access log), OpenSSH
(password and key logins, a wrong password, scp both ways, sftp, the
fingerprint `sshd` shows, its log), who runs them, the stop - plus the
numbers. QEMU TCG, 2 cores, two runs each:

| | kernel servers (build 473) | Apache / OpenSSH |
|---|---|---|
| start sshd / httpd | 114 ms / 71 ms | 217-233 ms / 381-463 ms |
| stop httpd | 87 ms | 162-182 ms |
| 50 page requests (curl, one at a time) | 0.41 s | 0.82-1.06 s |
| one request, first byte | - | 5-9 ms |
| 1 MB download | 0.06 s | 0.10-0.11 s |
| ssh login + a command | 0.84-1.35 s | 1.76-2.84 s |
| scp 1 MB up / down | (no scp) | 1.9-3.1 s |
| memory | in the kernel | sshd 968 kB; Apache 3 processes, 3.2-3.4 MB each |

An OpenSSH login is slower: 0.3 s before the server's first line
(`sshd` starts `sshd-session`, which starts `sshd-auth`), the password
check, and the rest of the exchange between those three processes.

Idle servers (fixed after): a service now sleeps until a packet, a pipe
or a signal wakes it (500 ms at most) instead of looking every 10-20 ms;
with sshd, Apache and rdpd up and no one connected, 330 task switches a
second more than with none (4535 before) and a CPU-bound job 1 % slower
(94 % before) - `tools/test_idle_cpu_vm.py`. Still open: no TLS for
Apache, no PHP.

### Remote Desktop: FreeRDP, server and client (done, 64-bit)

The kernel's RDP server (`net/rdpd.c`: its own TLS 1.2, uncompressed
64x64 tiles, one client) and the `rdp` app built from the kernel's client
code (`apps/rdp`) are replaced by **FreeRDP 3.34.2** on **OpenSSL 3.5.10**
(`ports/freerdp`, both static; no X11, Wayland, SDL, sound, smartcards,
USB redirection or Kerberos):

- **`rdpd`** is FreeRDP's shadow server with a Banana OS subsystem
  (`ports/freerdp/shadow/banana_shadow.c`): it reads the screen about 16
  times a second, compares it with what the clients have and sends the
  change with whatever codec the client takes (RemoteFX, the graphics
  pipeline, planar...); keys and the mouse go back in as if from this
  machine's own devices. It runs as root, TLS only (FreeRDP's NLA needs NT
  password hashes the system does not keep), and lets in the user logged
  in on the desktop with that user's password (checked by the kernel,
  `BANANA_AUTH_CHECK`; no password set: an empty one), as the kernel's
  server did. Its certificate is FreeRDP's own, in `/etc/rdp/shadow/` (the
  key root's alone); `rdpd` shows its SHA-256 fingerprint. With no one
  connected it sleeps (a second at a time, or until a client's first
  refresh request).
- **`rdp`** is FreeRDP's client with a Banana OS frontend
  (`ports/freerdp/client/bf_freerdp.c`): FreeRDP's GDI draws into the
  window's pixels, the window's keys (scancodes, `win_raw_keys`) and mouse
  go to the server. `rdp [-u user] [-d domain] host[:port]` as before -
  the password asked, then the session in the background while its window
  is open - and any FreeRDP option (`/gfx`, `/cert:...`, `rdp /help`);
  `rdp -F` stays in front with FreeRDP's own prompts.

`net/rdpd_svc.c` keeps the old calls (`rdpd start|stop`, Settings,
start at boot) and starts the server through `kernel/svc.c`; FreeRDP's
shadow CLI gets `--banana-service` (its log in `/var/log/rdpd.log`, a pid
file once it listens) and its configuration in `/etc/rdp`
(`ports/freerdp/patches/banana.patch`). The 32-bit kernel keeps its own
server and client.

New calls (API 38, root only): `screen_size`, `screen_read` (the
desktop's picture, 0x00RRGGBB) and `input_inject` (`BANANA_INJECT_KEY`:
a set-1 scancode; `_MOUSE`: the pointer in pixels and the buttons;
`_WHEEL`). `/proc/session` names the desktop's user.

What the port needed: no C11 `<threads.h>` (WinPR uses `__thread`
then), `struct in_pktinfo`, the Linux modem-line ioctls, `ctermid`,
`getservbyport`, `EREMOTE`/`ETOOMANYREFS` and `PF_LOCAL` - given by
`ports/freerdp/banana_compat.h` for paths Banana OS never takes.

`tools/test_rdp_vm.py` (18 checks): FreeRDP's client on the host
(`tools/rdpview.py`: an Xvfb screen, XTest for the mouse and keys) logs in
to the guest's rdpd and sees the desktop (99.97 % of sampled points the
same as QEMU's screendump); a double-click on the desktop's Terminal icon
and a typed command, both through RDP, make a file in the guest; a wrong
password and another user are turned away; the guest's `rdp` against its
own rdpd and against FreeRDP's shadow server on the host (NLA: the xterm
shows, keys typed reach it); an address nobody answers on. QEMU TCG, 2
cores:

| | kernel rdpd / apps/rdp (before) | FreeRDP |
|---|---|---|
| `rdpd start` (first: the RSA key) | 3.0 s | 1.3-2.8 s |
| `rdpd stop` | 65 ms | 36-141 ms |
| host FreeRDP client to the picture | (not measured) | 2.4 s |
| machine busy, one client watching a still desktop | 10.5 % | 17.4-18.1 % |
| server memory, idle / one client | in the kernel | 9.0 MB / 30.6 MB |
| `rdp` to its window: own server / shadow server (NLA) | 5.6 s / 5.3 s | 5.4-5.7 s / 5.6-7.5 s |
| `rdp` CPU showing the shadow server | 51 % | 14-20 % |
| `rdp` memory | 2.4 MB | 24-41 MB |

The client is cheaper to run (it takes the shadow server's graphics
pipeline instead of 1 MB/s of plain bitmaps) but much larger: FreeRDP,
OpenSSL and all of FreeRDP's codecs, statically linked. The server costs
more CPU than the kernel's while someone watches - it compares the whole
screen each frame and encodes the change - but it compresses, takes
several clients and speaks every client's codecs. Idle (`tools/test_idle_cpu_vm.py`), with sshd, Apache and rdpd up and no one connected: 470-474 task switches a second more than with nothing started (330 with the kernel's rdpd) and a CPU-bound job 1 % slower, as before; the capture thread sleeps while no one is connected, so the rest is FreeRDP's own threads waiting.

### top / htop and zip / unzip: htop and Info-ZIP (done, 64-bit)

The kernel's own `top`, `htop`, `zip` and `unzip` (`shell/shell.c`,
`shell/moncmds.c`, `shell/fscmds.c`, reached through `kcmd`) are replaced
on the 64-bit system by ports, in ring 3:

- **htop 3.5.3** (`ports/htop`): `/bin/htop`, and `/bin/top` runs it too.
  Its Linux backend reads everything from `/proc`; for it `/proc` gained
  `/proc/P/task/P/` (the main thread: Linux lists each thread there, htop
  reads its `stat` from there) and `/proc/P` now belongs to the process's
  user, as on Linux (`stat()` said root for every process, so htop's USER
  column was wrong). `linux/capability.h` is a small stand-in
  (`ports/htop/compat`): there are no capabilities, the call fails and
  htop shows none.
- **Info-ZIP zip 3.0 and unzip 6.0** (`ports/infozip`), with Debian's
  patches (zip 3.0-16, unzip 6.0-32): Info-ZIP never released the
  security fixes (CVE-2014-8139 to CVE-2022-0530, the zip-bomb checks);
  Debian carries them. `/bin/zip`, `/bin/unzip`, `/bin/zipinfo`,
  `/bin/funzip`. unzip's own configure is skipped: its tests declare
  nothing, so GCC 14 fails them all and it turned off errno, directories,
  fchmod... - the build gives the options itself.

The 32-bit kernel keeps its own four commands (step 3). The kernel's ZIP
code (`kernel/zip.c`) stays: packages and the selftest use it.

The C library gained what the ports needed, all standard: `stpcpy`,
`stpncpy`, `strcasestr`, `memmem`, `memrchr`, `strchrnul`; `ffs`, `ffsl`,
`ffsll`, `bcopy`, `bzero`, `bcmp` (`<strings.h>`, which `<string.h>` now
brings in, as glibc's does); C99's `isgreater` and the other quiet
comparisons (`<math.h>`). `ps -e` / `-A` lists every process now (it left
out those with no terminal), and `ps` shows each process's own user (it
printed "banana" for all) - new columns `ruser`, `ruid`, `euid`.

`tools/test_htop_zip_vm.py`: 11 checks - htop's screen is played back
from its output by a small terminal emulator in the test (meters, both
cores, tasks, the process list with users); a 5 MB folder (200 text
files, 2 MB random, an accented name) zipped, listed, tested and
unzipped back identical; unzip refuses `../`; `ps` shows Apache as
`www-data`.

| (QEMU TCG, 2 cores) | kernel's | Info-ZIP |
|---|---|---|
| `zip -r` of the folder | 0.89 s | 1.47-1.59 s |
| `unzip` of it | 0.23 s | 0.52-0.54 s |
| the archive | 3 245 282 bytes | 3 270 527 bytes |

Info-ZIP takes longer: every read and write is a system call from ring 3
(the kernel's command read the files directly), and it writes a
temporary archive and renames it. The packages: htop 0.76 MB, Info-ZIP
0.90 MB.

### df and hostname: coreutils' (done, 64-bit)

`/bin/df` and `/bin/hostname` are coreutils' now (`ports/coreutils` built
them already; `kcmd`'s links were in front). What they needed of the
system was missing, so it is now real:

- **`fs_statfs`** (a new call, 64-bit): the file system a path is on -
  `/` (the installed disk, or the RAM on the live CD: its size MemTotal,
  free MemFree, files the file table's), a mounted volume (the longest
  mount point in front of the path), `/proc`; Linux's `f_type` numbers.
  The C library's `statfs`, `fstatfs`, `statvfs`, `fstatvfs` used to
  answer 4 GB, all free, whatever the path; they ask it now.
- **`getmntent`** reads `/proc/mounts` (it gave one made-up line), and
  `/proc/mounts` names each volume's own type (exfat was called vfat).
- **`sethostname`** (a new call, root only, 64-bit): the kernel's
  `hostname_set` - checked, kept in `/etc/hostname`. The kernel's own
  `hostname NAME` let any user rename the machine; now it is `doas
  hostname NAME`, as on Linux.

The kernel's `df` and `hostname` stay for the 32-bit system (step 3).

`tools/test_df_hostname_vm.py`: 11 checks - df's "/" against
/proc/meminfo, `-h -T -i`, a path's own file system, 20 MB written and
removed showing in `--output=used`, `stat -f` the same figures, a user
refused `hostname x`, root's kept in /etc/hostname and `uname -n`, a bad
name refused.

| (QEMU TCG, 2 cores; 20 runs) | kernel's | coreutils' |
|---|---|---|
| `df` | 0.40 s | 1.23 s |
| `hostname` | 0.36 s | 0.63 s |

About 40 ms more a `df` and 14 ms more a `hostname`: coreutils is one
1.5 MB program for all its commands, loaded each time, and `df` reads
`/proc/mounts` and asks `statfs` per file system.

### cal, dmesg and renice: util-linux's (done, 64-bit)

`ports/util-linux` builds util-linux 2.42's `cal`, `dmesg` and `renice`
(`renice` has no `--enable` switch, so the port compiles its one file
against util-linux's libcommon). What they needed of the system:

- **`klog_read`** (a new call, 64-bit): the kernel's log, its last 64 KiB.
  The C library's `klogctl` (`<sys/klog.h>`) gives it as Linux's
  syslog(2) does, `<6>[    1.234000] text` a line, from the kernel's
  `[    1.234] text` - so `dmesg` reads the times and its options work.
- **`proc_nice`** (a new call, 64-bit): `getpriority`/`setpriority`
  answered 0 and did nothing before. Each task now keeps the user's nice
  apart from its class's (a program on a terminal runs 6 behind the
  desktop): the kernel runs it at class + user's; `getpriority`,
  `/proc/PID/stat` and `ps -o ni` show the user's, 0 to start with, as on
  Linux. A user may only raise their own processes' nice; lowering it or
  touching another user's needs root. coreutils' `nice` works through it
  too (`nice -n 7 prog` starts it at 7).
- The SDK gained what util-linux asks of a Linux C library: `<err.h>`
  (err, warn...: weak, so a program's own wins), `strptime`, `<paths.h>`,
  `<sys/ttydefaults.h>`, `<sys/syslog.h>`, syslog's facilities,
  `timersub` and the other timeval macros, `struct timeval` in
  `<sys/types.h>`, `ENOTBLK`, `O_DIRECT` (no effect), `PR_GET_DUMPABLE`
  (1: util-linux reads no environment variables otherwise).
- A port's name may have a hyphen now (`port_util_linux` in the kernel's
  symbols, "util-linux" as the package).

The kernel's `cal`, `dmesg` and `renice` stay for the 32-bit system.

`tools/test_utillinux_vm.py`: 8 checks - cal's February 2024, -3, a year,
-j; dmesg's boot lines with their times; renice of one's own process to 5
(ps and /proc show it), not back to 2, root's -3, not root's process
(EPERM), not a missing one; `nice -n 7`.

| (QEMU TCG, 2 cores; 20 runs, two passes) | kernel's | util-linux's |
|---|---|---|
| `dmesg` | 0.55-0.83 s | 1.11-1.32 s |
| `cal` | 0.58-0.85 s | 0.87-1.07 s |
| `renice` | 0.49 s | 0.62 s |

Starting a program is most of it (`/bin/true` 20 times: 0.66 s); `dmesg`
also formats each of its ~100 lines.

### edit: GNU nano (done, 64-bit)

`/bin/edit` is a second name for GNU nano 8.7 (`ports/nano`, already in
the image: `bin=nano,edit`), so the kernel's own nano-like editor
(`shell/editor.c`) is left out of the 64-bit kernel; the kernel 8.5 KB
smaller. The keys stay the ones the help gave (Ctrl+O, Ctrl+X, Ctrl+K,
Ctrl+U); nano adds search, undo, syntax colours and ~/.nanorc.

The kernel's editor drew on the local screen only: started from a serial
console or an SSH session it drew its title there and then waited for
keys that never came (the old build's `edit --version` 20 times never
finished). nano works in any terminal.

`tools/test_edit_nano_vm.py`: 4 checks at the serial console - /bin/edit
is nano's, `edit --version`, a new file typed and written with Ctrl+O then
Ctrl+X, a file there with its first line cut (Ctrl+K) and kept on Ctrl+X /
y. `--before` runs the old build's part.

| (QEMU TCG, 2 cores) | kernel's | nano |
|---|---|---|
| `edit --version`, 20 runs | never returned | 0.53-0.58 s |
| at the serial console / over SSH | no | yes |
| 64-bit kernel | 112,408,608 bytes | 112,400,128 bytes |

The 32-bit system keeps the kernel's editor.

### lscpu: util-linux's (done, 64-bit)

`ports/util-linux` builds `lscpu` too (with its libsmartcols). It reads
`/proc/cpuinfo` and `/sys/devices/system/cpu`, which gained what Linux's
has and lscpu builds its topology from: `thread_siblings`, `core_cpus`,
`core_siblings`, `package_cpus` (hex masks, beside the `_list` files) and
`cpufreq/cpuinfo_min_freq`. Without the masks it counted 0 threads, cores
and sockets. The SDK gained `<sys/personality.h>` (`personality()`:
PER_LINUX, the only one) and `CPU_AND`/`CPU_OR`/`CPU_XOR`/`CPU_EQUAL`
(and their `_S` forms) in `<sched.h>`; the port changes one `jmp_buf`
that lscpu uses with `sigsetjmp` to a `sigjmp_buf` (glibc's are one type,
the SDK's not).

What the kernel's showed and util-linux's doesn't: the interrupt
controller and the registers saved for apps (`proc_info`), performance /
efficient cores, each core's load (`htop`).

`tools/test_lscpu_vm.py`: 5 checks with 2 cores - /bin/lscpu is
util-linux's; x86_64, 2 CPUs on line; /proc/cpuinfo's model name; `-e` a
row a CPU; `-p` (CPU, core, socket) and `-J`. `--before` runs the old
build's part.

| (QEMU TCG, 2 cores; 20 runs) | kernel's | util-linux's |
|---|---|---|
| `lscpu` | 0.46 s | 2.8-3.9 s |

lscpu opens, reads and looks for some 200 files; on the second core each
of those calls goes to the first core and back (about 1 ms here: a
missing path's `stat` 1.0-1.2 ms, reading a line of `/proc/version`
3.4 ms, from bash), and that is most of it - starting it (`lscpu
--version`) is 27 ms. The kernel's made no system calls. With one core
(`-smp 1`) the same calls take 0.23-0.93 ms instead of 1.0-3.9 ms: the
way there and back is the cost, for every ported program.

### sync: GNU coreutils' (done, 64-bit)

`ports/coreutils` already had `sync`; kcmd's `sync` (the kernel's
`cmd_sync`, now only in the 32-bit kernel) left `/bin`. What it needed was
the SDK's `sync()`, which did nothing: it now opens `/` and `fsync`s it -
the kernel's `fd_sync` writes the installed disk out (`fsdisk_sync_durable`,
the ext4 journal transaction), as the command did. `syncfs(fd)` is
`fsync(fd)`: there is one disk. coreutils' `sync FILE` / `-d` / `-f` go
through `fsync`, `fdatasync` and `syncfs`.

What the kernel's said and coreutils' doesn't: "not installed - run
'install' first" on the live CD, the space used on the disk after it, and
"the files no longer fit" when the save area is full (coreutils' prints
the error: EIO).

`tools/test_sync_vm.py`: on the live CD /bin/sync is coreutils'; `sync`,
`sync FILE`, `-d`, `-f` answer 0, a missing file 1; and with `--disk` (an
installed system: the disk `test_update_vm.py` leaves) a file written,
synced and the kernel stopped at once (`crashtest panic`) is there at the
next start.

| (QEMU TCG, 2 cores; 20 runs) | kernel's | coreutils' |
|---|---|---|
| `sync`, live CD | 0.38 s | 0.49-0.54 s |
| append a line + `sync`, installed (NVMe) | - | 0.89 s (0.02 s without sync) |

### lspci: pciutils' (done, 64-bit)

`ports/pciutils` builds pciutils 3.15.0's `lspci` (GPL-2.0-or-later) with
only its Linux `/proc/bus/pci` way: sysfs is Linux's, and the I/O ports,
`/dev/mem` and ECAM would be ring 0's. Its names come from the `pci.ids`
in pciutils' release (`/apps/pciutils/pci.ids`). `setpci` is not built:
`/proc/bus/pci` cannot be written.

`kernel/procfs.c` gained `/proc/bus/pci` as Linux has it:
- `devices`: a line per function: bus and devfn, vendor and device, the
  interrupt, the six BARs and the ROM (each one's address with the BAR's
  low bits, a 64-bit BAR whole in the first of its two), and the driver
  that took it (`pci_driver_of`: `lspci -k`). The sizes are 0: sizing a
  BAR turns the device's decoding off for a moment, under a driver that
  is using it. Linux sizes them once at the start.
- `BB/DD.F`: the function's configuration space, read-only: 256 bytes for
  root and the first 64 for other users. As on Linux, some devices do
  something when one of their registers is read, so `lspci -v` as a user
  says `<access denied>` for the capabilities and `doas lspci -vv` shows
  them.

The kernel's `lspci` (`shell/devcmd.c`) is only in the 32-bit kernel now.
kcmd's `/bin/lspci` link left too.

What the kernel's showed and pciutils' doesn't: nothing. pciutils' adds
the capabilities, the subsystem, `-t` (a tree), `-s`/`-d` (one function or
one vendor's), `-x` (the bytes) and `-m` (for scripts).

`tools/test_lspci_vm.py`: 10 checks with an e1000 and an AHCI controller:
- `/bin/lspci` is pciutils';
- `/proc/bus/pci` has `devices` and `00`, and `devices` has a line per
  function;
- a user reads 64 bytes of `00/00.0`, which start with Intel's ID;
- the names come from `pci.ids`;
- `-n`, `-k`, `-v` (the regions), `-t` and `-s` work.

`--before` runs the old build's part.

| (QEMU TCG, 2 cores; 20 runs, 7 functions) | kernel's | pciutils' |
|---|---|---|
| `lspci` | 0.24 s | 2.37-2.65 s |

pciutils' opens `/proc/bus/pci/devices`, then each function's file, and
loads the names it needs from the 1.4 MB `pci.ids`. Each of those calls
goes to the first core and back, as for the other ported programs. The
kernel's read the configuration space and its own short name list
directly.

### ping: iputils' (done, 64-bit)

`ports/iputils` builds iputils 20250605's `ping` (BSD-3-Clause) from
its C files. Its meson build would only pick the options set in the port.
`compat/` adds the Linux names it asks for and the SDK's headers lack:
- `struct iphdr`, `struct icmphdr`, `IPOPT_*` and `ICMP_*` (each header
  `#include_next`s the SDK's);
- the socket options;
- the classic BPF filter structures.

They stay in the port, so the SDK's headers, and every other port built
from them, are unchanged (built with mlibc, the port needs none of it). Its
IPv6 half is iputils' own too: `ping -6` and `ping6` use the same echo
sockets over ICMPv6 (`socket(AF_INET6, SOCK_DGRAM, IPPROTO_ICMPV6)`); with
IPv6 off they say "Address family not supported" (exit 2).

The kernel gained ICMP echo sockets, Linux's "ping sockets":
`socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)`, for any user, no rights:
- `kernel/usock.c` takes the protocol argument it used to ignore. A
  protocol that does not fit the type is now `EPROTONOSUPPORT`, as on
  Linux.
- The socket's "port" is its echo identifier (`bind`, or picked at the
  first send).
- `send` takes only echo requests (type 8, code 0). The kernel puts the
  identifier and the checksum in (`net/icmp.c`, `icmp_sock_send`).
- The echo replies that carry the identifier go to the socket, whole ICMP
  messages without the IP header (`icmp_sock_bind`). The kernel's own
  ping (32-bit) still gets the rest.
- The reply's TTL comes back in the address's `sin_zero[0]` (Banana OS's
  own). The SDK's `recvmsg` makes it an `IP_TTL` control message, as
  Linux gives it with `IP_RECVTTL`, and clears the byte. This happens
  when the caller has room for one and the socket's `SO_PROTOCOL` (new)
  is ICMP.

What the kernel's said and iputils' doesn't:
- 4 requests by default: iputils' goes on until Ctrl+C or `-c`.
- "Destination unreachable" / "time exceeded" for its requests: Linux's
  echo sockets give those through `IP_RECVERR`'s error queue, which
  Banana OS does not have, so a request answered that way shows as lost.

iputils' adds the TTL, times in µs, mdev, `-W`, `-q`, `-f`, `-t`, `-I` and
the rest.

`tools/test_ping_vm.py` (8 checks, as the user banana):
- `/bin/ping` is iputils';
- `-c 3` gets 3 replies, each with its TTL and time, 0% loss and exit 0;
- `-s 1000` gets 1008-byte replies;
- `-q` prints the summary only;
- two pings at once each get their own 3 replies;
- 127.0.0.1 answers;
- an address nobody has (`-W 1`): 100% loss, exit 1;
- `-6`: exit 2.

`tools/test_network_vm.py`'s `ping -c 3 10.0.2.2` now runs iputils' too.
`--before` runs the old build's part.

| (QEMU TCG, 2 cores, user networking; to 10.0.2.2) | kernel's | iputils' |
|---|---|---|
| round trip, 10 requests | min/avg/max 0/0/1 ms (ms steps) | 0.348/0.466/0.874 ms (`-i 0.2`) |
| `ping -c 3`, the whole run | 2021 ms | 2002 ms |

## 3. Apps on the 32-bit kernel in ring 3

The 32-bit kernel gets paging: the first 4 GiB identity-mapped for the
kernel (supervisor), and per app a page directory with its own user pages
- the same `uspace` design as the 64-bit kernel, with 32-bit page tables
(PAE not needed). System calls through `int 0x80` with a TSS ring-0
stack; app pointers checked like on 64-bit. The built-in apps from step 2
then run in ring 3 there too.

Test: `test_os_vm.py --32`, `selftest ring3` (no longer skipped on 32-bit),
the 32-bit apps (store, terminal tools) unchanged.

Steps:
1. Paging on (done): the 32-bit kernel turns paging on at boot
   (`paging_init`, kernel/paging.c) with the first 4 GiB identity-mapped
   in 4 MiB pages (PSE), global (PGE), supervisor only; the memory types
   stay the MTRRs' as without paging. A processor without PSE runs without
   paging as before. Measured with systest on `-cpu qemu32` (TCG, one
   core, three runs each, paging on / off): the cheapest call 26.4-29.6 /
   27.8-31.3 million a second, fd calls 1.42-1.44 / 1.44-1.48 million a
   second, pipe 4 KiB writes 73-80 / 76-81 MB/s, ping-pong 41-43 / 44-47
   us, malloc the same.
2. Apps in ring 3 (done). The kernel has its own GDT (flat kernel and
   user segments, a TSS whose esp0 each task switch sets, no I/O ports
   from ring 3, the double fault a task gate with its own stack). Each app
   gets a page directory of its own (kernel/uspace.c: the kernel's 4 MiB
   pages copied; a 4 KiB table, open to user mode, for each 4 MiB it has
   memory in) with guard pages under its stacks. Its call table is in its
   memory, every function a stub `mov eax, slot; int 0x80; ret`; the
   arguments are copied from its stack as cdecl left them (a long long is
   two words), every pointer checked against its memory (`g_spec`, as on
   64-bit), a 64-bit result back in edx:eax. Calls run on a 128 KiB kernel
   stack per thread; a call ends the thread's time slice when it is over
   (looked at once a timer tick). A processor without 4 MiB pages has no
   paging: apps stay in ring 0 there. Not done on 32-bit: signals, fork.
   `selftest ring3` checks the ring and that reading the kernel's memory,
   or handing it to a call, stops the app. Measured with systest on
   `-cpu qemu32` (TCG, one core, three runs each, ring 3 / ring 0 with
   paging): the cheapest call 0.53-0.67 / 27.2-30.4 million a second, fd
   calls 0.30-0.34 / 1.41-1.45 million a second, pipe 4 KiB writes 69-74
   / 77-83 MB/s, ping-pong 55-63 / 39-44 us, 200000 malloc + free 1.34-1.43
   / 0.19-0.20 s (a call each on 32-bit), boot to the login 3.9 / 3.1 s.
   Under TCG the cost is mostly int 0x80 and iret; not measured on real
   hardware.
3. The built-in apps there, and making calls cheaper (sysenter, malloc in
   the app). `tools/test_desktop32_vm.py` (the taskbar's popups, Notepad)
   fails the same way with apps in ring 3 and in ring 0 (before step 2):
   the popup apps start, but `deskctl action calendar` shows nothing, and
   hidden they each take 0-16% of the core (64-bit: 0-1%). On 32-bit the
   serial shell's input is the keyboard's: a popup or window with the keys
   takes what the serial line types.
