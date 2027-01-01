# How Banana OS works

The source tree, the boot, 64-bit and Secure Boot, and technical notes. Back to the [README](../README.md).

## Project Layout

```
Banana-OS/
├── boot/
│   ├── boot.asm        # Multiboot2 entry point, 32-bit kernel
│   ├── boot64.asm      # Multiboot2 entry of the 64-bit kernel: page tables, long mode
│   └── linker.ld, linker64.ld  # Linker scripts (export _kernel_end for the heap)
├── kernel/             # the core, ring 0: kernel_main, scheduling (task.c), cores (smp.c), interrupts
│                       #   (idt.c, isr*.asm), time (timer.c), memory (kheap, paging, umem, uvm, upage,
│                       #   zswap), system calls and the app loader (app.c, appcall*.asm), /proc
│                       #   (procfs.c, sysload.c), ttys and pipes, packages (pkg, bpk; builtin_apps: the 32-bit kernel's own;
│                       #   repo.c: the repositories, in the 32-bit kernel and in apps/repod, which also
│                       #   installs and removes packages - 64-bit: repodev.c, /dev/repo),
│                       #   users and passwords, the crash screen, boot steps
├── drivers/            # hardware: ACPI and sleep (uACPI: aml_host, laptop), PCI and MSI, storage
│                       #   controllers (ahci, ata, atapi, nvme, sdhci, virtio_blk, scsi: virtio, LSI, PVSCSI), input
│                       #   (keyboard, touchpad, touchscreen, i2chid, gamepad), audio, serial, RTC, sensors, virtio,
│                       #   guest tools (vmtools, qga), the driver module interfaces (driver*, drvhost)
├── gpu/                # graphics: the display (gpu.c, display.c, edid.c), Bochs, virtio-gpu, VMware
│                       #   SVGA, Intel (gpu_intel, gpu_i915*), Radeon and Polaris, the DRM interfaces Mesa
│                       #   uses (gpu_gem, radeon_drm, amdgpu_drm)
├── fs/                 # file systems: the RAM file tree and its disk copy (fs, fsdisk), FAT32, exFAT,
│                       #   ext4, the EFI partition, volumes and block devices, partitions, file operations
├── gui/                # the desktop: windows (gui, winframe; appwin: the apps', whose pixels, events
│                       #   and owners kernel/winsrv.c keeps), drawing and fonts (gfx, font,
│                       #   ttf), the taskbar's panels (startmenu, nettray, calpanel, emojipick - their
│                       #   ring-3 apps compile these files), themes, wallpapers, languages (i18n, lang_*),
│                       #   the login and boot screens, notifications, the clipboard
│                       #   (64-bit: the desktop is a program, apps/desktop, made of these files:
│                       #   docs/WINDOWS.md)
├── usb/                # USB host controllers and devices
├── net/
│   ├── e1000.c         # Intel 8254x NIC driver
│   ├── rtl8139.c       # Realtek RTL8139 NIC driver
│   ├── r8169.c         # Realtek RTL8111/8168, RTL8169, RTL8101/8102 NIC driver
│   ├── pcnet.c         # AMD PCnet-PCI II / PCnet-FAST III NIC driver
│   ├── virtio_net.c    # virtio-net NIC driver (legacy interface)
│   ├── usbnet.c        # Shared plumbing for USB network adapters
│   ├── r8152.c         # Realtek RTL8152/8152B USB Ethernet (Lanberg NC-0100-01, ...)
│   ├── cdc_ecm.c       # USB CDC-ECM class Ethernet (QEMU usb-net, phones, ...)
│   ├── net.c           # Interfaces (eth0, usb0), Ethernet, netd task
│   ├── arp.c ip.c icmp.c udp.c dns.c tcp.c
│   ├── dhcp.c          # DHCP client: in the 32-bit kernel, and in apps/dhcpc (64-bit)
│   ├── dhcpdev.c       # /dev/dhcp, what apps/dhcpc talks to (64-bit)
│   ├── netconf.c       # Saved network configuration (/etc/network.conf)
│   ├── tls.c           # TLS 1.3 client: in the 32-bit kernel, and in apps/fetchd and repod (64-bit)
│   ├── tls12.c         # TLS 1.2 client + server (Remote Desktop)
│   ├── http.c url.c    # HTTP/1.1 client (curl, wget, the browser): where tls.c is; url.c in both kernels
│   ├── fetchdev.c      # http_fetch() and DNS questions on 64-bit: passed on to apps/fetchd (/dev/fetch)
│   ├── httpd.c         # Web server (32-bit; 64-bit: httpd_svc.c starts Apache)
│   ├── httpd_php.c     # .php pages for httpd
│   ├── upnp.c          # UPnP IGD client (httpd expose: port forwarding on the router)
│   ├── sshd.c          # SSH server (32-bit; 64-bit: sshd_svc.c starts OpenSSH)
│   ├── rdpd.c rdp.h    # Remote Desktop server (RDP)
│   └── ntlm.c credssp.c # NTLMv2 + CredSSP (the RDP client's NLA)
├── web/                # Browser engine (64-bit: in apps/webworker; browser.c, remote_page.c, webview.c,
│                       #   media.c and web_policy.c in apps/webhost): html.c (parser + DOM), css.c, layout.c, render.c,
│                       #   script.c + script_lib.c + script_es.c (JavaScript and PHP interpreter),
│                       #   regex.c (regular expressions), jsdom.c (the DOM, ES modules), page.c,
│                       #   prelude.js (web APIs written in JavaScript; prelude.h is generated from it)
├── crypto/             # SHA-256/512, HMAC/HKDF/PBKDF2, ChaCha20, Poly1305, AES-128-GCM, X25519, Ed25519, self-tests
├── shell/
│   ├── shell.c/h       # Banana shell
│   ├── netcmds.c       # ifconfig, ping, curl, wget, ...
│   ├── srvcmds.c       # sshd, rdpd, rdp, httpd, passwd, files, browser, notepad
│   ├── wpcmd.c         # wallpaper command
│   ├── aptcmd.c        # apt / apt-get (32-bit; 64-bit: apps/pkgtools)
│   └── editor.c/h      # Nano-like text editor
├── apps/               # The system's own programs: the desktop, its apps, init, the commands, the services (app.mk: how they are built)
├── sdk/                # The Linux SDK for apps: include/, lib/, banana.mk, tools/bpkg, examples/
├── third_party/        # stb_image (runtime image decoding), lodepng
├── loader/             # Banana Boot, the boot loader
│   ├── mbr.asm         # the MBR of USB sticks and disks (loads bios.bin)
│   ├── bios.asm/.c     # BIOS loader: CD entry, real-mode BIOS calls, menu, ISO9660, ELF, VBE, E820
│   ├── efi.c, efi.h    # UEFI loader (BOOTX64.EFI): menu, FAT file, GOP, memory map, ExitBootServices
│   ├── tramp.S, tramp32.S # UEFI: to 32-bit protected mode (from 64-bit long mode / 32-bit firmware)
│   ├── sha256.h        # UEFI: the kernels checked under Secure Boot
│   ├── keys/           # Secure Boot: Banana OS's certificate (the private key is not here)
│   └── common.h        # the menu, the command line, ELF and Multiboot2 for both
├── tools/mkimage.py    # makes the ISO a hybrid CD/disk image (MBR, EFI partition)
├── tools/repo/         # banana-repo (make, sign and serve package repositories), install-server.sh
├── Makefile
├── build.sh
└── README.md
```

## Banana Boot and 64-bit: how it works

- **One image, two firmwares, three media**: `Banana_OS.iso` is an ISO9660 CD with two El Torito entries - the BIOS loader (`/boot/bios.bin`) and the EFI system partition (`/efi.img`: `EFI/BOOT/BOOTX64.EFI` and the two kernels) - and, for USB sticks and disks, an MBR (`tools/mkimage.py`): its code loads `/boot/bios.bin`, its one partition is `/efi.img`. Written to a disk by `install` (or with `dd` to a USB stick) it boots both ways.
- **BIOS**: the MBR (or, from a CD, the first 2 KiB of `bios.bin`, which El Torito loads) brings the loader to 0x8000. It enables A20, switches to 32-bit protected mode and runs C; every BIOS service (disk reads, keyboard, VBE, E820) is a trip back to real mode through `bios_int`. It finds `/boot/kernel64.bin` in the ISO9660 directory, copies the ELF segments to 1 MiB, picks the VBE mode closest to what the kernel's Multiboot2 header asks for (800x600x32) and starts it.
- **UEFI**: `BOOTX64.EFI` is position-independent C with its own UEFI definitions, linked to an ELF image that `objcopy` turns into a PE program with no relocations. It reads the kernel from its own partition, keeps the GOP mode the firmware set, converts and merges the memory map, calls ExitBootServices, and jumps through `tramp.S`: a 32-bit code segment, paging off, long mode off - the state a BIOS boot gives - so the same kernel entry serves both.
- **The hand-over**: Multiboot2, as GRUB did it - EAX = 0x36D76289, EBX = the information: the command line (`medium=live-cd` or `install`, `nosmp`, `verbose`), the memory map, the framebuffer, the BIOS boot drive or the EFI system table, the ACPI RSDP.
- **Long mode**: both kernels start in 32-bit protected mode on both firmwares. `boot/boot64.asm` checks the CPU, builds page tables mapping the first 4 GiB 1:1 with 2 MiB pages (RAM, PCI device memory and the framebuffer all live there), enables PAE, long mode and paging, loads a 64-bit GDT and jumps to `kernel_main`.
- **Same C code**: both kernels are built from the same sources (`*.o` for i386, `*.o64` for x86_64: `-mcmodel=small -mno-red-zone`, no SSE). Pointer-sized types come from the compiler, the interrupt stubs (`isr64.asm`), the task switch (`task_switch64.asm`), the IDT gate format and the new-task stack frame have 64-bit versions; the heap stays below 3.5 GiB, so DMA addresses still fit the 32-bit registers of the older devices.
- **UEFI quirk**: UEFI firmware leaves the CPU's local APIC enabled with the legacy PIC input masked (a BIOS sets it to pass-through); Banana OS drives interrupts with the 8259 PIC, so it switches the local APIC off at boot - without that, no timer or device interrupt would arrive.
- **Several CPU cores and Hyper-Threading**: the 64-bit kernel starts every logical processor the ACPI tables list (up to 64; xAPIC and x2APIC entries), in x2APIC mode when the firmware uses it or locks it (newer Intel platforms) or ids need it. It knows which logical processors are hardware threads of the same physical core (CPUID 0x1F / 0xB, or 1 / 4 / AMD leaves on older processors) and which cores are performance or efficient ones on hybrid Intel processors, and puts app work on a whole idle core first, then on a sibling thread; `lscpu` shows the cores and threads (from `/sys/devices/system/cpu`), `htop` each one's load. The kernel itself runs on the first core; apps run on all of them - an app's threads compute in parallel (`threads`, `mandel` in /usr/share/extras), and every system call an app makes on another core is carried out on the first one. Task Manager and `top` show which core each app runs on. The 32-bit kernel uses one core.
- **32-bit UEFI**: `BOOTIA32.EFI` is the same C built for IA32 firmware (cdecl, `-malign-double` for the specification's structure layout); there the firmware already runs in 32-bit protected mode, so `tramp32.S` only loads a flat GDT and turns paging off.
- **Memory above 4 GiB** (64-bit): the kernel heap stays below 3.5 GiB (its buffers are DMA buffers for 32-bit devices); the RAM the firmware lists above 4 GiB is mapped at boot and goes to apps' memory, which takes it first (`kernel/hmem.c`) - up to 512 GiB. `free` and Task Manager count it.
- **Not (yet)**: Secure Boot with the keys PCs ship with (Microsoft's) - Banana OS's key must be enrolled, see below; the kernel's own tasks and part of the system calls on other cores than the first ([SMP.md](SMP.md)).

## The image, and what the live system reads from it

`Banana_OS.iso` (`tools/mkiso.sh`) holds:

| Folder | What it is | Used by |
|---|---|---|
| `/boot` | the kernels (`kernel64.bin`, `kernel.bin`) and the BIOS loader | the boot |
| `/efi.img` | the EFI system partition: both UEFI loaders and the kernels | UEFI firmware |
| `/system` | the apps that come with the 64-bit system, **installed** (`tools/mk_sysapps.py`): `/system/apps/<name>` is what `pkg install` makes of the package, `/system/unpack/<name>` its `unpack=` folder (vim's runtime, terminfo...), `/system/extras` the SDK's examples, as packages - all compressed in 128 KB blocks (zisofs). Lists of them: `trees` (name, build, version, size, unpacked folder), `links` (their commands, libraries, licences), `index` (what the App Store shows). An app too big to be a package comes as its folder alone, stored as it is (`tools/mk_treeapp.py`): Ladybird (`ports/ladybird/stage.sh`, `ports/ladybird/manifest`). The all-in-one image has Java there too | both systems |
| `BANANA.SUM`, `SYSTEM.SUM` | the CRC-32 of the kernels and the EFI partition, and of the blocks `/system` is in: an install or update reads the medium back against them first (`tools/iso_sums.py`) | the installer |

**The apps are links to the image first.** The kernel mounts the image's `/system` read-only at `/system` (`fs/fsdisk.c` `fsdisk_mount_system`) - from the CD or stick, or on an installed system from the disk's boot area, which holds the image it was installed or updated from. A folder of it is read the first time something looks in it, a file when it is used. Then `init`, before anything else runs, makes `/apps/<name>` a link to `/system/apps/<name>`, the `unpack=` folder another, and the `/bin`, `/lib` and licence links (`apps/init/image.c`): the first start of any system - live, installed, just updated - has every app at once, with nothing unpacked. It looks at them again only when the image is another one: `/var/lib/pkg/image` is the list they were last linked from. A newer version from a repository stays; one the user removed stays out (`/etc/builtin-apps-skip`). The kernel waits for init to have done that (`/run/init/apps`), and init for the network's settings and the firewall (`/run/init/go`) before it starts services (`kernel/svc.c`).

**On an installed system each is an ordinary folder of the disk.** `repod` copies them, in a process of their own (`apps/repod/image.c`), while somebody waits for it anyway:

- **an installation's last part** (`settle`): the live system's files are the new disk's by then, so its apps become folders there
- **an `update` the running system makes of itself** (`next`): the kernel mounts the image it has just written at `/run/next-system`, and each app that is another one there is copied beside (`/apps/.<name>.next`). `init` puts them in their places at the next start; until then the system goes on with the ones it has
- **otherwise in the background**, 45 s after the start: after an update from a stick or a CD (no `repod` of that system runs then), or from a build before 629. At the lowest priority, 10 MB/s and a quarter of one processor at most. *Settings > System update* says how far it is

An app is copied to `/apps/.<name>.img`, read back from the disk against the list's checksums, and put in the link's place in one step (`fs_replace`: nothing that starts meanwhile misses a program or `/lib/libc.so`). One the disk has no room for (32 MB must stay free; 256 MB or an eighth of the disk by a big one) stays a link and runs from the image. At later starts the programs are checked in the background, and a damaged one is the image's again; `pkg verify` does it at once, `repair` for all of them at the next start. An `update` of the running system copies what is still a link first: the image is about to be written over. Tests: `tools/test_sysapps.py` (on the build computer: both programs, a power cut at every step), `tools/test_update_vm.py`.

**A program's code is in RAM once**, however many processes run it: the pages of its image that nothing writes are made when it is first started and mapped copy-on-write into each process (`xt_get` in `kernel/app.c`), as `/lib/libc.so`'s are when `ld-banana.so` maps it. A start then copies the program's data only. The pages of a program nobody runs any more go a minute after its last start, or at once when memory runs short. A program that is written again gets new ones; who runs the old one keeps the old. The browser's restricted processes have copies of their own, because their memory is counted.

**A program's file is read in pieces** (`prog_t` in `kernel/app.c`) when it is 2 MB or more and not in memory yet: its headers, then the parts its segments name, up to 1 MB at a time, straight into the pages of its image. No block of memory as big as the file is needed (GCC's `cc1plus` as Banana OS compiles it is 342 MB), what no segment names - symbols, debug information - is never read, and the file does not stay in memory beside the program. The pages are the image as the file has it: a program with a dynamic linker has all of them mapped copy-on-write, a static one has those its relocations change copied. The file is held as it is meanwhile (`fs_hold_on_disk`).

**The kernel holds no apps**, no list of them and no installer (64-bit): 13 MB. Up to build 528 the packages were inside `kernel64.bin` (114 MB). The 32-bit kernel still has its apps inside and installs them itself (`kernel/builtin_apps.c`, `kernel/pkg.c`): it is 26 MB in all.

## Secure Boot

Banana Boot's UEFI loaders (`BOOTX64.EFI`, `BOOTIA32.EFI`) are signed with Banana OS's own key - certificate `loader/keys/banana-sb.crt` ("Banana OS Secure Boot 2026", SHA-256 fingerprint `88:91:57:37:6D:10:07:65:90:14:69:1E:C5:B6:83:41:FB:04:FA:A7:76:7D:16:0D:DF:DD:F0:0C:68:A5:14:22`). PCs come trusting Microsoft's keys only, so the firmware refuses Banana OS until the key is enrolled - or turn Secure Boot off, as before. Two ways to enroll it:

- **From the boot menu**: clear the Secure Boot keys in the firmware's settings (this puts it in *setup mode*), start Banana OS from the CD or stick, choose **Enroll Banana OS's Secure Boot keys** and press Y. The certificate becomes the platform key (PK) and is added to KEK and db (what db already holds stays). The signed key files are `EFI/BananaOS/PK.auth`, `KEK.auth`, `db.auth` on the EFI partition.
- **In the firmware's settings**: many firmwares can add a certificate to db from a file (*Secure Boot > Key management > db > Append / Enroll from file*) and keep Microsoft's keys: pick `EFI/BananaOS/BananaOS.cer` on the stick or CD.

With Secure Boot on, the firmware checks the loader's signature, and the loader checks the kernel: it holds the SHA-256 of both kernels it was built with and starts no other ("Secure Boot: the kernel is not the one this loader was built with"). The menu shows *Secure Boot: on / off / setup*. `install` keeps the signature valid: the line it rewrites (`medium=live-cd` -> `install`) is in `EFI/BananaOS/medium.cfg`, not in the signed loaders.

Building: the Makefile signs with `sbsign` when the private key is at `~/.banana-secureboot/banana-sb.key` (the GitHub build gets it from the repository secret `BANANA_SB_KEY`); without it the loaders are built unsigned (a note says so) and boot with Secure Boot off. The private key is never in the repository.

## Technical Notes

- **Bootloader**: Banana Boot, our own (Multiboot2), BIOS and UEFI
- **Architectures**: x86_64 (long mode) and i686 (protected mode), same sources
- **Language**: freestanding C + NASM, no floating point (integer-only graphics and crypto)
- **Graphics**: 32-bit framebuffer + 8x8 bitmap font; the console paints lazily (dirty rows, coalesced scrolling)
- **Interrupts**: PIC remapped to vectors 32-47; IRQ0 (1 kHz timer) and the NIC's IRQ are used, keyboard/mouse stay polled
- **Scheduling**: kernel threads switch where they choose to (app code is also time-sliced by the timer); the next to run is the ready one that has had the least CPU time (counted with the TSC, weighted by its **nice value**, -20 to 19, with Linux's CFS weights: the desktop's task -3, daemons like autosave 6). Busy work gives way after a time slice that shrinks as more tasks compete (16 ms shared, 2-8 ms each) and, after at least 1 ms, as soon as a sleeping task wakes (a key, a timer, a packet): a 5 ms sleep next to busy threads now wakes ~0.6 ms late instead of ~4 ms. The other cores take app code by the least weighted processor time (on any core), for a turn scaled by weight, and the first core takes turns with them. With nothing to run the CPU halts until the next interrupt. **Kernel preemption**: the kernel code that computes for long - picture and zlib decoding (stb_image: PNG, JPEG, GIF, BMP, compressed data) and, on 32-bit, SVG drawing - is preemptible: a timer interrupt in it switches tasks like one in app code (a Wikipedia page used to hold the processor 734 ms while drawing its SVG logo; now a time slice at most). That code keeps no mutable state of its own, and `kptest <picture>` (32-bit: and an SVG) checks it: tasks decode at once, preempted thousands of times, every result compared. The rest of the kernel switches where it chooses, as before (its shared structures are never seen half-updated); the desktop's task is never preempted in kernel code; the kernel log names any task that keeps the processor over 50 ms. `nice`, `renice`, Task Manager's *Processes* tab (right-click: High ... Low) change priorities; `sched` shows each task's switches, wait for the processor and longest run, `uptime` and `htop` the load average
- **Multicore** (64-bit): the other cores are started with INIT/STARTUP IPIs through a real-mode trampoline at 0x8000 and run app code taken from a queue; the boot core's local APIC is on in "virtual wire" mode (the 8259 still delivers the device interrupts), IPIs move tasks between cores. A system call made on another core is sent to the boot core and back, unless it can be done where it was made (`syscall_here` in `kernel/app.c`: pipes, connected sockets, memory maps, signal masks, a file tree lookup or a missing path that `fs_stat_now` answers from memory, `/dev/null`-like devices, `/proc` texts once opened, descriptors closed while others still hold them...); a thread brought home stays for its next two quick calls rather than bouncing out and back. A core waiting for work keeps the last app's page tables loaded, so one coming back finds them (and its TLB entries) still there; `uspace_destroy` has every core still on them load the kernel's first (`smp_space_gone`)
- **Memory**: physical = virtual (32-bit: paging off; 64-bit: the first 4 GiB identity-mapped), kernel heap from the Multiboot2 memory map, so heap buffers double as DMA buffers. 64-bit apps run in ring 3 on page tables of their own: a copy of that map in which only the app's 2 MiB blocks of memory are open to user mode (`kernel/uspace.c`, `kernel/umem.c`)
- **The kernel and programs' memory** (64-bit): on a processor with **SMEP** the kernel cannot run a program's page, and with **SMAP** it cannot read or write one except where it says so (Intel since Ivy Bridge and Broadwell, AMD since Zen; `/proc/cpuinfo` lists `smep` and `smap`, `dmesg` says what is on). A pointer gone wrong in the kernel, or one a program slipped into it, then faults instead of reaching what the program put there.
  - `kernel/uaccess.h` is the only way in: `user_copy()`, or `user_open()` ... `user_close()` around a copy or a loop. Interrupts, faults and system calls enter the kernel with it shut, and each task has its own state (`kernel/task_switch64.asm`), as a copy may wait for a page from the disk
  - A system call does not work in the program's memory: what its arguments point at is copied before it and what it changed is put back after it ("the pointers of a call" in `kernel/app.c`), so another thread cannot change what was checked. Big buffers (`read`, `write`, sockets, pictures) are copied by the call, straight to where they go. One call has the memory open from beginning to end: `drv_call`, for driver hosts, which are root's
  - A graphics driver's request (`drm_ioctl`, `gpu_call`) is a structure that points at others. Each piece is copied once with `app_user_read()` (`kernel/app.c`), and it is the copy that is checked and used; answers go back with `app_user_write()`. Waiting for the card lets the program's other threads make requests: a buffer held across a wait is pinned, the rest is looked up again after it
  - Pages that are not the program's own (shared memory, a card's buffers) are taken out of its tables before they are given to anyone else: `uvm_forget_frames()` looks at each page, as the program may have unmapped some or mapped something else there. If it fails (no room for one more range), they stay held
  - A new call: give its arguments the right letters in `spec_init()`; a pointer inside a structure needs `call_copy()` or `call_str()`
  - **Places in memory**: a program's code, its dynamic linker, its stack and what it maps start at random pages of the first TiB of its mmap region (`any_place()` in `kernel/app.c`, `vm_find()` in `kernel/uspace.c`); a fork keeps its parent's. `/proc/sys/kernel/randomize_va_space` says `2`, or `0` with `noaslr` on the kernel's command line
  - **The kernel's stacks**: functions with arrays check a random canary before they return (gcc's `-fstack-protector-strong`, `kernel/stackguard.c`); a changed one stops the system with "stack overrun in the function at ..."
  - **What is not written**: the kernel's code and constants (`paging_kernel_shut()` in `kernel/paging.c`; `rodata=off` on its command line leaves them be), and a program's, whose pages have the rights of their segments (`elf_protect()` in `kernel/app.c`). `ld.so` binds a program and its libraries before they start, then shuts the tables of addresses it wrote (`PT_GNU_RELRO`, linked with `-z relro -z now`). A program may still open its own pages with `mprotect`, as a JIT or a debugger does
  - **Programs' stacks**: the system's programs, the ports and `libc.so` are built with `-fstack-protector-strong` too; the canary is random for each program, and a changed one ends it ("Stack smashing detected!", `SIGABRT`). Not built so: Mesa, LLVM, Java, FFmpeg, Go, Rust
  - **Confined programs** ([SECURITY.md](SECURITY.md)): a process that called `confine` has `p->confine` (`kernel/confined.c`), which its children share. `cred()`'s paths go through `within()` in `fs/fs.c`; the calls it may make are `confine_table()`'s in `kernel/app.c`, where a call nobody listed is refused; `confine_hides()` keeps other processes from it. A new call, or a new way to a file, a device or another process: say there what a confined program gets
  - `smaplog` on the kernel's command line logs a forgotten access (what, where, from where) and lets it through, to find them all in one run; `nosmep` and `nosmap` turn them off, which the boot menu's "one CPU core" entry does
- **Input**:
  - PS/2 keyboard (`0x60` / `0x64`)
  - PS/2 mouse AUX packets
  - COM1 serial
- **Kernel load address**: `0x100000` (1 MiB)

## 100% Custom Kernel

This project uses no existing OS kernel:

- custom assembly entry point
- custom framebuffer + terminal stack
- custom keyboard/mouse handling
- custom shell and in-memory filesystem
- custom NIC drivers, TCP/IP stack and TLS
- custom linker script and build chain

The kernel, boot loader, drivers, network stack, shell and desktop are Banana OS's own. Third-party code is limited to the image decoders (stb_image, lodepng, libwebp) and the ported programs - TinyCC in Banana Code, FFmpeg in Media Player, Mesa, OpenJDK, LWJGL and LLVM - see `THIRD-PARTY-NOTICES`.
