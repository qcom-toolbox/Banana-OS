# 🍌 Banana OS 0.6

Banana OS is an operating system written from scratch: its own 64-bit kernel, boot loader, drivers, TCP/IP stack and desktop (no Linux kernel, no external OS kernel). It starts on **UEFI and BIOS** computers and in QEMU, VirtualBox and VMware, runs real programs - the Ladybird browser, Bash, Git, Python, Java, Go, Rust, GCC - and builds itself.

```
  ____                                   ___  ____
 | __ )  __ _ _ __   __ _ _ __   __ _   / _ \/ ___|
 |  _ \ / _` | '_ \ / _` | '_ \ / _` | | | | \___ \
 | |_) | (_| | | | | (_| | | | | (_| | | |_| |___) |
 |____/ \__,_|_| |_|\__,_|_| |_|\__,_|  \___/|____/
```

![The desktop, with neofetch in a terminal](assets/screenshots/gui-desktop.png)

| | |
|---|---|
| ![Ladybird showing a page of this repository on GitHub](assets/screenshots/browser.png) | ![Banana Code with a Python program and what it printed](assets/screenshots/code.png) |
| **Ladybird**, a complete web browser | **Banana Code**: write a program, F5 runs it |
| ![The App Store's developer tools](assets/screenshots/store.png) | ![Settings > System update with a newer build available](assets/screenshots/update.png) |
| **App Store**: over 100 packages, also with `apt`; new versions from [Banana-Packages](https://github.com/qcom-toolbox/Banana-Packages) | **System update**: new builds from the Internet |

## Highlights

**The desktop**
- Windows with the keyboard and the mouse (snapping, resizing, four virtual desktops), a taskbar with network status and a Start menu that searches programs and files; in English, French, German, Italian and Romansh
- Files, Terminal (tabs), Notepad, Task Manager, Settings, Writer (letters and documents), Sheets (a spreadsheet), App Store, Banana Code, music and video players, Photos, Camera; one clipboard with a history for all of them
- **Ladybird**, each page in its own processes, on 64-bit computers with 1 GB of memory; a small classic browser below that
- Remote desktop in both directions (RDP)

**Programs**
- **Programming, on Banana OS itself**: Python, Java, Go, Rust, C#, C, C++ and Bash - written in Banana Code, compiled and run with F5, or from a terminal (`apt install python`...; [how](docs/LANGUAGES.md))
- GCC for C and C++, with which **Banana OS builds itself**, from the kernel to the image ([how](docs/SELFHOST.md))
- Unix programs: Bash, Zsh, Git, Neovim, Vim, tmux, OpenSSH, curl, rsync, Perl, FFmpeg, the GNU tools, and `./configure`, `make`, CMake or Meson to build others
- OpenGL with Mesa and OpenCL; an [SDK](sdk/README.md) to make apps on a PC

**The system**
- A kernel in C and NASM that uses every core; programs, the desktop and most services run in user mode (ring 3), each in its own memory, with [numbered system calls](docs/ABI.md) and the [mlibc](docs/LIBC.md) C library (64-bit)
- Installs onto an IDE, SATA or NVMe disk, and **updates itself from the Internet** (*Settings > System update*, or `update`) with your files and settings kept
- Users and Unix permissions: `doas`, `su`, `adduser`, a gentle administrator prompt on the desktop ([how](docs/USER-GUIDE.md#users-and-administrator-rights))
- Networking: DHCP, DNS, IPv6, HTTPS; an SSH server and a web server with PHP pages ([how](docs/NETWORKING.md))

**Hardware**
- Network cards: Intel e1000, AMD PCnet, virtio-net, Realtek RTL8139 and RTL8111/8168, USB adapters (RTL8152/8152B, CDC-ECM), some Wi-Fi cards ([status per device](docs/driver-status.md))
- Disks and drives: IDE, SATA (AHCI), NVMe, USB sticks, CD and DVD
- Keyboards, mice, touchpads (PS/2, USB, Synaptics PS/2, I2C HID precision touchpads) and touchscreens (USB, I2C HID) with taps, two-finger scrolling, gestures and an on-screen keyboard
- Sound and microphones (HD Audio, AC'97, Ensoniq AudioPCI, USB), USB webcams
- A panic screen instead of silent reboots, and a serial console on COM1

It is experimental, and tested mostly in virtual machines: expect surprises on real hardware.

## Requirements

- CPU : Yes (any x86-64 CPU runs the 64-bit kernel; an i686 runs the 32-bit one)
- Firmware : UEFI or BIOS (legacy/CSM not required on UEFI machines; Secure Boot must be off - the ISO is not signed)
- RAM : 256 MB (the live CD reads its apps from the CD: about 55 MB used after the start; decoding a large photo for a wallpaper needs width x height x 3 bytes; 1 GB for the Ladybird browser, better 2, which falls back to the classic one below that)
- GPU : any sort of graphics accelerator should do it
- Keyboard / Mouse : PS/2 or USB; most laptop touchpads
- Network : Intel e1000 (82540EM/82543GC/82545EM), AMD PCnet (PCnet-PCI II, PCnet-FAST III), virtio-net, Realtek RTL8139, Realtek RTL8111/8168/8169/8101, or a USB adapter (Realtek RTL8152/8152B such as the Lanberg NC-0100-01, CDC-ECM) - optional
- USB : xHCI or EHCI controller for USB devices - optional
- Not hating AI slop

## Quick start

### Build (Ubuntu/Debian)

#### Quick build

```bash
chmod +x build.sh
./build.sh
```

#### Manual build

```bash
sudo apt-get install nasm gcc-multilib binutils xorriso mtools python3
make
# Output: Banana_OS.iso (kernel.bin = 32-bit, kernel64.bin = 64-bit inside)
make ISO_KERNELS=64 Banana_OS.iso     # the release's image: the 64-bit kernel only
make Banana_OS-32.iso                 # the 32-bit kernel only
make FULL=1 ISO_KERNELS=64 MESA_BPK=.../mesa-x86_64.bpk JAVA_BPK=.../java.bpk Banana_OS.iso
                                      # the all-in-one: Mesa, every port, Java
```

### The release's images

Each prerelease (GitHub Releases, `build-N`) has:

| File | What |
|---|---|
| `Banana_OS.iso` | the standard image, 64-bit |
| `Banana_OS-32.iso` | the 32-bit system alone, for processors without 64-bit support (no Unix ports, Terminal, Java or Mesa) |
| `Banana_OS-mesa.iso` | the 64-bit image with the Mesa OpenGL runtime (GPU.md) |
| `Banana_OS-full.iso` | all-in-one: Mesa, every Unix port (Neovim and Git too) and Java, installed from the image at the first start; 2 GiB RAM recommended. Added when its build finishes - it never holds a release up |
| `java.bpk` | Java (OpenJDK 17 with its compiler, LWJGL, OpenGL) for the 64-bit images, which download it with `apt install java` - a release always has it |
| `go-x86_64.bpk`, `rust-x86_64.bpk`, `mono-x86_64.bpk` | Go, Rust and C# for the 64-bit images, which download them with `apt install go`, `rust` or `mono` |
| `Banana_OS-sources.tar` | the corresponding source of everything in them (upstream archives with their SHA-256, the repository at the tag) |

Every image carries the licences in `/LICENSES` (and the system in `/usr/share/licenses`; each package's at `/usr/share/licenses/<name>`); THIRD-PARTY-NOTICES says which applies to what. `update` refuses an image without the kernel the computer runs.

No GRUB: the boot loaders are built from `loader/` with the same tools as the kernel (`nasm`, `gcc`, `ld`; `objcopy` turns the UEFI one into a PE program), `mtools` makes the EFI partition, `xorriso` the ISO.

### Run in QEMU

```bash
make run          # BIOS, 64-bit kernel
make run-uefi     # the same ISO on UEFI firmware (apt install ovmf)
make run-32       # a 32-bit-only CPU: the menu falls back to the 32-bit kernel
# or by hand
qemu-system-x86_64 -cdrom Banana_OS.iso -m 256 -nic user,model=e1000 -serial stdio
qemu-system-x86_64 -bios /usr/share/ovmf/OVMF.fd -cdrom Banana_OS.iso -m 256 -nic user,model=e1000 -serial stdio
```

The boot menu has both entries - **Banana OS 0.6 (64-bit)** and **(32-bit)**; the default is the 64-bit one when the CPU has long mode (CPUID), the 32-bit one otherwise. An image with one kernel (the release's) starts that one whichever entry is chosen; the 64-bit images on a 32-bit processor say to use `Banana_OS-32.iso`.

### Run in VirtualBox

1. Create a new VM:
   - Name: `Banana OS 0.6`
   - Type: `Other`
   - Version: `Other/Unknown (64-bit)`
2. Assign at least **256 MB RAM** (1 GB for Ladybird, better 2)
3. Network: Adapter 1, **NAT**, **Intel PRO/1000 MT Desktop**
4. No virtual disk required (add one to use `install`)
5. Attach `Banana_OS.iso` as optical media
6. Optional: **System → Motherboard → Enable EFI** to boot it the UEFI way
7. Boot

## Documentation

| | |
|---|---|
| [Changelog](CHANGELOG.md) | what changed, build by build |
| [Using Banana OS](docs/USER-GUIDE.md) | the desktop, Files, the browser, sound, wallpapers, shells, installing to a disk |
| [Commands](docs/COMMANDS.md) | every shell command (`help <command>` inside Banana OS) |
| [Networking](docs/NETWORKING.md) | network cards, Wi-Fi, SSH and web servers, remote desktop |
| [Hardware](docs/HARDWARE.md) | USB, storage, graphics drivers, the Driver Kit ([status per device](docs/driver-status.md)) |
| [Apps and the SDK](docs/APPS.md) | apt and the App Store, OpenGL, OpenCL, hosting a repository ([SDK](sdk/README.md)) |
| [Security](docs/SECURITY.md) | who may do what, programs with fewer rights (`confine`), what is missing |
| [How it works](docs/INTERNALS.md) | the source tree, Banana Boot, 64-bit, the image and the live CD, Secure Boot, technical notes |
| [The C library](docs/LIBC.md) | the apps C library today, and the plan to move to mlibc |
| [A real ABI and user space](docs/ABI.md) | the plan: numbered system calls, the standard start, dynamic linking, init and the window system out of the kernel |
| [Programming on Banana OS](docs/LANGUAGES.md) | Python, Java, Go, Rust, C#, C and C++: installing them, writing and running programs |
| [Building Banana OS on Banana OS](docs/SELFHOST.md) | GCC on Banana OS, and the system built there |
| [Testing](docs/TESTING.md) | the tests inside Banana OS and on the build host |
| [Roadmap](ROADMAP.md) · [GPU](GPU.md) | what comes next; the graphics work |
| [Contributors](CONTRIBUTORS.md) | who made Banana OS |

## Testing

Every test and how to run it is in **[docs/TESTING.md](docs/TESTING.md)**. In short:

| Where | Command | What it checks |
|---|---|---|
| Banana OS | `selftest [ring3\|memory\|limits\|cores\|opencl\|ipv6 [host [port]]]` | User mode, RAM above 4 GiB, app / thread / file limits, system calls on every core, OpenCL, IPv6 (local, then optionally over the network) |
| Banana OS | `fstest [-k] <mount point>` | A FAT32 / exFAT drive end to end: writes, appends, renames, 300 files, deletes, a remount, every byte read back |
| Banana OS | `crashtest [preview\|report\|panic\|ud2\|pagefault]` | The crash screen (the last three halt the system) |
| Banana OS | `fsck [-f]`, `vmtools`, `help --check` | The filesystem, the guest tools, the help pages |
| Linux host | `tools/test_all.py [--host\|--vm]` | The whole OS: every host test, the ext4 suite, then every VM test, one report in `build/logs/all/report.md` |
| Linux host | `tools/dev.sh build\|run\|test\|apps [bios\|uefi\|32]` | Builds, boots in QEMU, fails on a panic, runs selftest and the example apps over the serial console |
| Linux host | `tools/serialtest.py ... -- <qemu args>` | Types commands at Banana OS's serial console and checks their output |
| Linux host | `tools/test-exfat.sh [bios\|uefi]` | exFAT: fstest in QEMU, then `fsck.exfat` and `tools/exfat_check.py` on Linux |
| Linux host | `tools/test_opencl.sh [x86_64\|i686]` | The OpenCL runtime and cltest, built for the host, 1 and 4 workers |
| Linux host | `python3 tools/test_crashscreen.py` | The crash screen's renderer, with preview PNGs in `build/test/crashscreen/` |

Recent host regressions cover DHCP lease states, DNS TCP fallback, descriptor synchronization, PNG encoding, notifications, NTP, command output and latency diagnostics. The `tools/test_*.py` runners for these features support `--sanitize` and `--32`; `tools/check_screenshot_png.py` independently decodes the PNG produced by the screenshot tests. `sh tools/ext4test/run.sh` checks filesystem errors and journal recovery against `e2fsck`.

For the already-built ISO, run `bash tools/ci-boot.sh bios` and `bash tools/ci-boot.sh uefi`. `BASE_ISO=/path/to/previous.iso bash tools/ci-install-test.sh bios` (or `uefi`) also checks installation, upgrade to the current ISO and persistence. These scripts use disposable disk images. QEMU and host regressions do not qualify physical GPU, disk-cache, network-adapter or RTC behavior.

## To do

- **32-bit app isolation** - the 64-bit kernel already runs apps in ring 3 with separate address spaces (build 141). The 32-bit kernel still needs paging and equivalent isolation; its apps currently run in ring 0.

## Licence

Banana OS is free software under the **GNU General Public License, version 3 or later** (`LICENSE`). The **SDK** (`sdk/`) and Banana OS's own files in `ports/` stay under the **BSD 2-Clause License** (`sdk/LICENSE`), so apps built with the SDK may use any licence, open or closed. Every source file names its licence on its first line (`SPDX-License-Identifier`); `COPYRIGHT` explains which part is under which, and `THIRD-PARTY-NOTICES` lists the bundled components and their own licences. Banana OS was under the BSD 2-Clause License until October 2026; copies published before then keep that licence.
