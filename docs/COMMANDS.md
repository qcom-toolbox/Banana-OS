# Commands

Every command of the shell. Inside Banana OS, `help <command>` shows the same with examples. Back to the [README](../README.md).

## Available Commands

| Command | Description |
|---|---|
| `help [command\|topic]` / `man <command>` / `<command> --help` | A command's page (synopsis, description, options, examples), a topic's commands, or every command by topic; `help -k <word>` / `apropos <word>` search, `help -a` lists all |
| `neofetch` | Show system information |
| `echo <text>` | Print text |
| `clear` | Clear screen |
| `uname` | Show OS/kernel string |
| `whoami` | Print current user |
| `hostname [NAME]` | Display or change the PC name, also editable in Settings > About; saved on installed systems. Changing it needs root (`doas hostname NAME`); on the 64-bit system it is coreutils' `hostname` |
| `date` | Print current date/time (from RTC) |
| `ntp [--set] [server]` | Query network UTC; explicitly set the RTC with `--set` |
| `screenshot [directory]` | Save a PNG capture; Win+Shift+S captures the desktop |
| `notify TITLE [BODY]` | Post a desktop notification; Win+N opens its history |
| `latency [on\|off\|status]` | Opt-in boot-core diagnostics written to serial |
| `ls [-l] [path]` | List a directory (long format with `-l`: mode, owner, group, size and date modified - the time this year, the year for older files; links as `name -> target`) |
| `chmod MODE <file>...` | Change permissions: octal (`755`, `0640`) or symbolic (`u+x`, `go-w`, `a=r`, `u=rwx,g=rx,o=`) |
| `chown OWNER[:GROUP] <file>...` / `chgrp GROUP <file>...` | Change the owner / group (`root`, `banana` or a number) |
| `ln -s [-f] <target> <link>` | Make a symbolic link (`-f` replaces an existing file) |
| `readlink <link>` | Print where a symbolic link points |
| `stat [-L] <path>...` | Everything about a file or folder: type, size, mode, owner, the three dates (`-L` follows links) |
| `fsck [-f] [-y]` | Check the filesystem: the tree in memory, both metadata copies and the extents on the installed disk (`-f`: read every file back against its CRC-32C; `-y`: repair the tree, lost entries go to `/lost+found`) |
| `tar czf <archive>.tar.gz <files...>`, `tar xf`, `tar tf`, `gzip`, `gunzip`, `zcat`, `zgrep`, `zless`... | tar archives and gzip: GNU tar 1.35 and GNU gzip 1.14 (64-bit; `ports/tar`, `ports/gzip`) |
| `xz`, `bzip2`, `zstd` and `unxz`, `xzcat`, `bzcat`, `zstdcat`, `xzgrep`... | The other compressors, which `tar xf` uses for `.tar.xz`, `.tar.bz2` and `.tar.zst` (64-bit: XZ Utils 5.8.1, bzip2 1.0.8, Zstandard 1.5.7) |
| `rsync -a [--delete] <from>/ <to>/` | Copy a folder, only what changed; to another computer over SSH as `user@host:<folder>` (64-bit: rsync 3.4.1) |
| `tree [-a] [folder]`, `file <file>...` | A folder and all below it, drawn; what kind of file each is, by its contents (64-bit: tree 2.2.1, file 5.46) |
| `ps [aux \| -ef] [-o FIELDS] [-p PIDS] [-u USERS] [-C NAME] [--ppid PIDS] [--sort [-]FIELD]`, `pgrep [-l] [-f] [-u USERS] [-P PARENTS] [-t TERMINALS] [<pattern>]`, `pkill [-SIGNAL]` with the same, `pidof <name>` | The processes: all, or those chosen; `ps aux --sort=-rss`: what takes the most memory first. Find or end some by a pattern (64-bit) |
| `killall <name>`, `pstree [-p]`, `fuser [-v] [-k] <file>` | End programs by name; the processes as a tree; who has a file open (64-bit: psmisc 23.7) |
| `tmux` | Several terminals in one, which go on when it is closed: `tmux attach` comes back to them (64-bit: tmux 3.5a) |
| `make`, `jq`, `bc`, `dc` | Build from a Makefile; read and change JSON; calculators of any precision (64-bit: GNU make 4.4.1, jq 1.8.1, GNU bc 1.08.2). `m4` and `lua`: `apt install m4`, `apt install lua` |
| `gcc`, `cc`, `g++`, `c++`, `cpp`, `gcov` | Compile C and C++ programs that run here: GCC 14.3 (64-bit, `apt install gcc`: binutils and the C library's headers come with it). `gcc -o hello hello.c`, then `./hello`; `-static` for a program that carries its own C library ([more](SELFHOST.md)) |
| `as`, `ld`, `ar`, `nm`, `objdump`, `objcopy`, `readelf`, `strip`, `size`, `strings`... | Assemble, link and look into programs: GNU Binutils 2.44 (64-bit, `apt install binutils`) |
| `nasm`, `ndisasm` | The x86 assembler, and its disassembler: NASM (64-bit, `apt install nasm`) |
| `ninja`, `meson` | Two build systems: `meson setup build`, then `ninja -C build` (64-bit, `apt install meson`) |
| `perl`, `prove`, `perldoc`, `cpan` | Perl 5.42 with its modules (64-bit, `apt install perl`); modules in C compile with GCC |
| `cmake`, `ctest` | CMake 3.31: `cmake -B build`, `cmake --build build`, `doas cmake --install build` (64-bit, `apt install cmake`) |
| `bison`, `yacc`, `flex`, `lex` | Make a parser from a grammar, a scanner from patterns: GNU Bison 3.8, flex 2.6 (64-bit, `apt install bison flex`) |
| `autoreconf -i`, `autoconf`, `automake`, `aclocal`, `libtoolize` | Make the `configure` of sources that come from a repository: GNU Autoconf 2.72, Automake 1.17, Libtool 2.5 (64-bit, `apt install libtool`: the other two and `perl` come with it) |
| `pkg-config --cflags --libs <library>` | The options to compile and link with a library: pkgconf 2.3 (64-bit, `apt install pkgconf`) |
| `mcopy`, `mdir`, `mformat`..., `xorriso` | FAT disk images without mounting them (GNU mtools); ISO 9660 images, made and changed (GNU xorriso). 64-bit: `apt install mtools`, `apt install xorriso` |
| `getconf <name>` | A limit or setting of the system, as `getconf PAGESIZE`; `getconf -a` lists them (64-bit) |
| `c99`, `c17`, `c89` | GCC by its names in POSIX, held to that edition of C (64-bit, `apt install gcc`) |
| `ed <file>` | The line editor, for scripts too (64-bit) |
| `pax`, `cpio` | POSIX's archiver: `pax -wf <archive> <files...>` makes one, `pax -rf <archive>` takes it apart, `pax -rw <files...> <folder>` copies; `cpio` for its older archives (64-bit) |
| `iconv -f <from> -t <to> <file>` | A text from one character set to another; `iconv -l` lists them (64-bit) |
| `crontab [-e\|-l\|-r]` | Your table of tasks to run at set times: `crontab -e` edits it, `30 7 * * 1-5 <command>` runs one at 7:30, Monday to Friday. What they print arrives in `mail` (64-bit; [more](USER-GUIDE.md#scheduled-tasks)) |
| `at <time>`, `batch`, `atq`, `atrm <job>` | Commands to run once: `at 17:30 tomorrow`, `at now + 2 hours`, then the commands and Ctrl+D; `batch`: when the computer is not busy; the list of them, and how to cancel one (64-bit) |
| `mail`, `mail -s <subject> <user>` | Read the messages of your tasks and of this computer's other users, or write to one of them (64-bit) |
| `compress`, `uncompress` | The `.Z` files of old Unix systems (64-bit; `tar xf` and `gunzip` read them too) |
| `confine [-r <path>] [-w <path>] [-k net] <command>` | Run a program that may read only the system's files and the paths you name: no other file of yours, no network, no windows unless you say so. `confine -h` lists the rest (64-bit; [more](SECURITY.md)) |
| `time <command>` | How long a command took, and how much processor time. In a script without a shell: `env time` (64-bit) |
| `uuencode`, `uudecode` | A file as text, and back (`-m`: Base64; 64-bit) |
| `locale`, `gencat` | The language settings in use; make a message catalogue for `catgets` (64-bit) |
| `ipcs`, `ipcrm`, `ipcmk` | System V's message queues, semaphores and shared memory: list, remove, make (64-bit) |
| `who`, `users` | Who is logged in, where and since when: `:0` is the desktop, `tty1`... a text console, `pts/0`... a login over `ssh`. `who -b`: when the computer started (64-bit) |
| `w [USER]`, `last [-n N] [USER \| TTY \| reboot]` | Who is logged in and what runs in their terminal; who was, from where and for how long, and when the computer was started and stopped (`/var/log/wtmp`; `-F` whole dates, `-x` the stops too) (64-bit) |
| `mesg [y\|n]` | May others write to this terminal: not before `mesg y` (64-bit) |
| `write <user>`, `talk <user>` | Send lines to the terminal of another user of this computer, or type to each other, each in half of the screen. They have said `mesg y` first (64-bit) |
| `newgrp <group>`, `sg <group> <command>` | A shell, or one command, whose new files belong to another group you are in (64-bit) |
| `lp [-d <printer>] [-n <copies>] [files...]` | Print texts, pictures and PDFs, or what a command writes: `man ls \| lp`. `-P 2-5` takes some pages, `-o landscape`, `-o sides=two-sided-long-edge`, `-o media=a5`... (64-bit; [more](USER-GUIDE.md#printing)) |
| `lpstat [-p]`, `cancel <job>` | What waits at the printers, and how they are; take a job back (64-bit) |
| `mutool` | Draws the pages of a PDF as pictures (`mutool draw -o p%d.png letter.pdf`), takes one apart, puts several together: MuPDF 1.28 (64-bit, `apt install mupdf`) |
| `printers`, `printers find`, `printers add <name> <address>`, `printers usual <name>` | The printers of this computer: those of the network, one more by its address, the one used when none is named, `remove` (64-bit) |
| `ctags <files...>` | Writes `tags`: where each function and type is, for `vim` (Ctrl+]) and `vi`. C, C++, Python, shell, Go, Fortran and Rust; `ctags -x` prints them (64-bit) |
| `cxref <files...>` | Where each name of a C program is declared (`*`) and used: file, function, lines (64-bit) |
| `cflow <files...>` | Which function of a C program calls which: GNU cflow 1.8 (64-bit, `apt install cflow`) |
| `admin`, `get`, `delta`, `prs`, `unget`, `sact`, `rmdel`, `val`, `what`, `sccs` | SCCS, the version control of UNIX: GNU CSSC 1.4 (64-bit, `apt install cssc`). For a project of today, use `git` |
| `python3`, `pip` | Python 3.13 with its standard library, SQLite, SSL, `ctypes`, `pip` and `venv` (64-bit, `apt install python`). `pip install` puts a user's packages in `~/.local`; packages with their own C code are not to be had for Banana OS |
| `java`, `javac`, `jar`, `jshell`, `javap`, `javadoc`, `keytool`... | Java: OpenJDK 17 with its compiler (64-bit, `apt install java`, downloaded). `java Hello.java` runs a program without compiling it first |
| `go`, `gofmt` | The Go language 1.27 (64-bit, `apt install go`, downloaded): `go run hello.go`, `go build`, `go test` |
| `cargo`, `rustc`, `rustfmt`, `cargo-clippy`, `rustdoc` | The Rust language 1.101 (64-bit, `apt install rust`, downloaded; `gcc` comes with it): `cargo new hello`, `cargo run` |
| `mcs`, `csc`, `mono`, `csharp` | C#: Mono 6.14 (64-bit, `apt install mono`, downloaded). `mcs hello.cs`, then `mono hello.exe`; `csharp` is a prompt ([all the languages](LANGUAGES.md)) |
| `patch -p1 < <file>.patch` | apply a diff's changes: GNU patch 2.8 (64-bit; `ports/patch`) |
| `xxd [-r] [-p] <file>`, `hexdump`, `hd` | A file's bytes in hexadecimal; `xxd -r` makes the file of them again (64-bit: vim's `xxd`, util-linux's `hexdump`) |
| `zip [-r] [-9] [-q] <archive>.zip <files...>`, `unzip [-l\|-t] [-o] <archive>.zip [-d <folder>]`, `zipinfo`, `funzip` | ZIP archives: Info-ZIP's zip 3.0 and unzip 6.0 with Debian's security fixes (64-bit; `ports/infozip`). The 32-bit system has its own smaller `zip` and `unzip` |
| `vmtools [on\|off\|time]` | Guest tools: the hypervisor, VMMouse, the QEMU guest agent (Proxmox), VMware's tools channel (with "Autofit guest" resizes), VirtualBox's VMMDev and their state; `off` / `on` from the next start; `time` compares the host's clock with this one |
| `pwd` | Print current directory (full absolute path) |
| `cd [path]` | Change directory (no arg or `~` goes home, `..` up) |
| `mkdir [-p] <dir>` | Create directory (`-p` creates parents too) |
| `rm [-r] <name>` | Remove a file, or a directory with `-r` |
| `touch <file>` | Create an empty file, or set an existing file's date modified to now |
| `cp <src> <dst>` | Copy a file |
| `mv <src> <dst>` | Move/rename a file or directory |
| `edit <file>` | Edit a text file. On the 64-bit system this is GNU nano, in any terminal and over SSH; the 32-bit system has its own nano-like editor, local screen only |
| `cat <file>` | Print file contents (binary files are refused) |
| `grep [-n] <pattern> <file>` | Print lines matching a substring (`-n` numbers them) |
| `wc <file>` | Count lines/words/bytes in a file |
| `head [-n N] <file>` | Print first N lines (default 10) |
| `tail [-n N] <file>` | Print last N lines (default 10) |
| `find [path] [-name <sub>]` | Recursively list files/dirs under path |
| `history` | Show command history |
| `which <cmd>` | Show whether a command is a shell builtin |
| `type <cmd>` | Like `which`, but alias-aware (bash-flavored) |
| `alias [name[=value]]` | List/define a command alias (bash-flavored) |
| `unalias <name>` | Remove an alias |
| `export [NAME=value]` | List/set an environment variable |
| `unset <name>` | Remove an environment variable |
| `env` | List environment variables |
| `chsh [sh\|bash]` | Show/set the default shell persona for new sessions |
| `run <file.sh>` | Execute script line by line |
| `time <command>` | Run a command and print its wall-clock time |
| `uptime [-p \| -s]` | How long the computer has been on, how many are logged in, and the load average (1, 5, 15 minutes); `-p`: in words, `-s`: since when |
| `nice [-n N] command` | Run a command with its nice value raised by N (default 10; negative = more processor time); `nice` alone shows it |
| `flock <file> <command>`, `setsid`, `getopt`, `column -t`, `rev`, `look`, `col`, `colrm`, `namei`, `mcookie`, `fallocate` | util-linux's, for scripts (64-bit; `ports/util-linux`) |
| `zdump [-v] <zone>` | The time in a zone, or its changes of time (64-bit). `TZ=Asia/Tokyo date` runs one program in another zone; the zones are in `/usr/share/zoneinfo` (`ports/tzdata`), the system's own is set with `timezone` |
| `renice [-n] N -p pid...` | Set the nice value (-20 .. 19) of running processes. A user may raise their own processes' only; lowering it, or another user's, needs root (`doas renice`). On the 64-bit system it is util-linux's `renice` |
| `cal [[month] year]` | A month as a calendar (`-3`: three months, `-y` or a year alone: the whole year, `-j`: days of the year). On the 64-bit system util-linux's `cal` |
| `dmesg` | The kernel's log (the last 64 KiB). On the 64-bit system util-linux's `dmesg`: `-T` times of day, `-x`, `--since`... |
| `kptest <picture> [s]` | Checks kernel preemption: tasks decode the picture at once, preempted inside that code; every result must match (32-bit: `kptest <picture> <svg> [s]`, which draws the SVG too) |
| `lscpu [-e] [-p] [-J]` | Processors: model, physical cores, hardware threads (Hyper-Threading), packages, flags; `-e` a table a CPU, `-p` for scripts, `-J` JSON. On the 64-bit system util-linux's (each core's load: `htop`); the 32-bit system's own also shows performance / efficient cores and each one's load |
| `adb devices / shell / exec-out / push / pull / install / logcat / reboot` | Android phones over USB (USB debugging on) |
| `fastboot devices / getvar / flash / erase / boot / reboot` | a phone in its bootloader |
| `firewall [on/off] / allow / deny / limit / delete / default / ping / log` | the firewall (off by default): rules by port, address and program ([NETWORKING.md](NETWORKING.md#the-firewall)) |
| `toggle6 [on\|off]` / `ipv6 [on\|off]` | IPv6 switch (off by default; saved), or address/router information |
| `ping6 HOST` / `nslookup -6 HOST` | IPv6 echo / AAAA DNS lookup |
| `crashtest [preview\|report\|panic\|ud2\|pagefault]` | Safe crash-screen preview/report; the last three modes intentionally halt the OS |
| `selftest opencl` | Compile and check OpenCL barriers, shared local memory and vectors on the CPU |
| `selftest browser [swm]` | Offline framework checks; `swm` tests the live https://swm.mxtpasontop.fr/ site with the browser's network and image decoder |
| `selftest ipv6 [HOST [PORT]]` | Local IPv6 TCP/UDP checks; optional network lookup and TCP connection (default port 80) |
| `sensors` | The processor's temperature (Intel and AMD, real hardware) |
| `gamepad` | The game controllers plugged in: sticks, triggers, buttons held |
| `sched` | The scheduler's view: load average, and per task its nice value, weight, switches, wait for the processor, longest run |
| `htop`, `top` | htop 3.5.3 (64-bit; `ports/htop`): a meter per CPU core, memory, swap, load, the processes as a list or tree (F1 help, F3 search, F4 filter, F5 tree, F6 sort, F9 kill, `q` quits). The 32-bit system has its own smaller `top` and `htop` |
| `free [-h\|-k\|-m\|-g]` | RAM: total, used, free, file data in RAM |
| `df [-h\|-k\|-m] [-i] [-T] [PATH...]` | Disk space of `/` and the USB sticks: size, used, free (`-i`: files and folders, `-T`: the type). On the 64-bit system it is coreutils' `df` (every GNU option: `--output`, `-x`, a path's own file system) |
| `ram_info [-t -u -h -f -p -m]` | Memory usage, including the kernel heap (`-h`) |
| `startx` | Start GUI desktop (on the machine's own screen: not over SSH, nor from a terminal window of the desktop) |
| `stopx` | Quit GUI desktop (not over SSH, nor from a terminal window inside the desktop: use Start > Shut down > Exit to the shell) |
| `start` | Alias of `startx` |
| `stop` | Alias of `stopx` |
| `keyboardctl [layout]` | Show/set keyboard layout: `EN (Default)`, `UK`, `US-Intl`, `FR`, `BE`, `fr_CH`, `de_CH`, `DE`, `ES`, `IT`, `PT`, `BEPO` |
| `loadctl [layout]` | Alias of `keyboardctl` |
| `usbctl` | Show USB legacy handoff state |
| `shutdown [now\|-c]` | Schedule shutdown (60s), immediate shutdown, or cancel - powers off the ACPI way (the firmware's FADT and `\_S5_`), which VMware, VirtualBox, QEMU and real PCs all accept |
| `lsgpu` | Graphics cards: driver, mode, video memory, hardware pointer, backlight |
| `code [folder\|file]` | Banana Code, the code editor (also its desktop icon): F5 compiles and runs programs in [many languages](LANGUAGES.md) |
| `resolution [WxH\|auto]` | The screen's modes, or switch to one (without a graphics driver: the size from the next start) |
| `brightness [0-100]` | A laptop panel's backlight (Intel graphics) |
| `drivers` / `driver load <file>` | Drivers and driver modules (Driver Kit) / load one |
| `writer [file]` / `sheets [file]` | Writer, for letters and documents (`.docx`, text), and Sheets, the spreadsheet (`.xlsx`, `.csv`) |
| `mediaplayer [file]` / `music [file...]` | The Media Player and Music apps |
| `amethyst [server]` | Amethyst Music: stream from an Amethyst server (asked the first time) |
| `autologin [on\|off]` | Log in without the password at boot (also in Settings > Startup) |
| `reboot` | Immediate reboot |
| `halt` | Hard CPU halt |
| `install [number] [--full\|--standard\|--minimal]` | Install Banana OS onto the IDE, SATA, NVMe or virtio disk you choose: it lists the disks and, with several, asks *Which disk?* (or `install 2`), then asks to confirm (`y`), then installs - the others are left alone. `--standard` puts on only the everyday apps, `--minimal` only the App Store (the rest installs from it). Bootable, with a persistent filesystem (live CD/USB only: `install` does not exist on an installed system) |
| `update [number \| FILE.iso] [--yes]` | Replace the installed system with a newer one; files, settings and password are kept. From the live CD or stick: the disk's system (with several disks it asks which one, or `update 2`). On the installed system: from a stick or CD plugged in, an ISO file, else the newest build on the Internet (64-bit) |
| `update --check` / `update --online [--yes]` | Is there a newer build on the Internet? / Download and install it (64-bit). A download that was stopped goes on from there |
| `disks` | List the IDE, SATA (AHCI) and NVMe disks and CD/DVD drives |
| `sync` | Write the installed disk out now (64-bit: GNU coreutils' `sync [-d] [-f] [FILE...]`) |
| **Storage** | |
| `mount [-a]` / `mount <drive>[p<N>] [folder]` | Mounted volumes (USB sticks in `/mnt/usb`, extra disks in `/mnt/sata`, `/mnt/ide`, `/mnt/nvme`, `/mnt/virtio`, a folder per partition); `-a` retries unmounted ones; with a drive or partition name (`sata1`, `sata1p2`) mounts it |
| `lsblk` | The drives as a tree: partitions (MBR primary and logical, GPT), sizes, filesystems, mount points, types. As root, `/dev/<drive>` is the whole drive, to read only (64-bit): `doas dd if=/dev/usb0 of=copy.img bs=1M` |
| `umount [path\|drive]` / `eject` | Unmount a volume, or all of a drive's (`umount sata1`), so it can be pulled out |
| **Apps** | |
| `pkg install <file.bpk>...` | Install (or upgrade) apps built with the SDK |
| `pkg list` / `pkg info <name\|file>` / `pkg remove <name>` | Installed apps, details, uninstall |
| `<app> [args]` / `pkg run <app>` | Run an installed app |
| `pkg ps` | Running apps |
| `apt update` / `apt search <words>` / `apt show <name>` | Package lists from the repositories, find, details |
| `apt install <name>...` / `apt remove <name>...` / `apt autoremove` | Install (with what it needs) / uninstall from repositories |
| `apt upgrade` / `apt list [--installed\|--upgradable]` | Upgrade everything / list packages |
| `apt sources` / `apt add-repo <url> key=<hex>` / `apt remove-repo <url>` | The repositories (`/etc/pkg/sources.list`) |
| `store` | The App Store (desktop) |
| `apps` / `taskmgr` | Open Apps / the Task Manager (desktop running) |
| **Sound** | |
| `play <file.wav>` / `play -s` | Play a WAV file in the background / stop |
| `beep [hz] [ms]` | A tone (sound card, or the PC speaker) |
| `volume [0-100]` | Show / set the volume |
| `lsaudio` | The sound card in use |
| **Networking** | |
| `ifconfig [<if> <ip> [netmask m] [gw g] [dns d]]` | Show the interfaces, or configure one statically |
| `ifconfig <if> up` | Make `eth0` or `usb0` the active interface |
| `lspci [-v] [-k] [-nn] [-t]` | The PCI devices: address, class, maker and name; `-v` regions and capabilities (all of them as root: `doas lspci -vv`), `-k` the driver in use, `-t` a tree. On the 64-bit system pciutils' lspci, reading `/proc/bus/pci` |
| `lsusb` | List USB controllers and devices |
| `hwtest` | Try this computer's hardware and write a report ([HARDWARE.md](HARDWARE.md#does-it-work-on-this-computer)) |
| `usb rescan` | Detect USB devices plugged in or removed since boot |
| `dhcp` | Request a new DHCP lease |
| `ping [-c N] [-s size] [-i sec] [-W sec] [-q] <host>` | ICMP echo: replies with TTL and time, then loss and round trips. On the 64-bit system iputils' ping (until Ctrl+C unless `-c`; IPv4 only); the 32-bit system's own sends 4 |
| `nslookup <host>` / `host <host>` | Resolve a name with DNS |
| `curl [options] <url>` | [curl](https://curl.se) 8.24: HTTP, HTTPS (TLS 1.2 and 1.3), FTP; `-o file` or `-O` saves it, `-L` follows redirects, `-I` shows the headers, `curl --help all` says the rest |
| `wget [options] <url>` | GNU Wget 1.25: downloads a file, continues it (`-c`), or takes a whole site (`-r`) |
| `netstat` | TCP connections |
| `arp` | ARP cache |
| `cryptotest` | Run the crypto known-answer self-tests |
| `ifconfig reset` | Forget the saved network settings (back to DHCP) |
| **Servers** | |
| `passwd [-d]` | Set (or remove) the password of `banana`, used for SSH logins |
| `sshd [status\|start [port]\|stop\|enable [port]\|disable]` | SSH server (OpenSSH on 64-bit, port 22); `enable` also starts it at boot |
| `openssl <command>` | Keys, certificates, checksums, encryption and TLS connections by hand: `openssl s_client -connect host:443`, `openssl sha256 <file>`, `openssl req -x509 -newkey rsa:2048 ...` (64-bit: OpenSSL 3.5.4, `ports/openssl`). The CA certificates are in `/etc/ssl/certs/ca-certificates.crt` |
| `rdpd [status\|start [port]\|stop\|enable [port]\|disable]` | Remote Desktop server (port 3389), off by default |
| `rdp [-F] [-u user] [-d domain] host[:port]` | Remote Desktop client - a window onto another RDP server (64-bit: FreeRDP, which takes its own `/options` too) |
| `httpd [status\|start [port]\|stop\|enable [port]\|disable]` | Web server for `/var/www` (Apache on 64-bit, port 80; `.php` pages run on 32-bit only); `enable` also starts it at boot |
| `httpd expose [port]` / `httpd unexpose` | Forward a public port on your router (UPnP) to the web server, and back |
| **Wallpaper / desktop** | |
| `wallpaper [list\|reset\|preset <n>\|url <url>\|<file> [fill\|fit\|stretch\|center]]` | Show or change the desktop wallpaper |
| `files [folder]` | Open the file explorer (desktop running) |
| `browser [address]` | Open the web browser, optionally at an address (desktop running) |
| `notepad [file]` | Open Notepad, optionally on a file (desktop running) |
| **Shell syntax** | |
| `cmd > file`, `cmd >> file` | Write / append a command's output to a file |
| `cmd1; cmd2`, `cmd1 && cmd2` | Run commands one after the other |
