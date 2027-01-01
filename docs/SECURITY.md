# Security

What keeps a program, a user or a stranger on the network from getting more
than they should, and what does not yet. Everything here is the 64-bit
system's; the 32-bit one runs its programs in the kernel's memory and protects
nothing from them (RING3.md).

## Who may do what

- **Users.** Every process runs as a user; files have an owner, a group and a
  mode. One user's home, processes and terminals are closed to
  the others. Root may do everything; `doas` lets a user of the group `wheel`
  act as root, with `/etc/doas.conf` for finer rules
  ([COMMANDS.md](COMMANDS.md)).
- **Orders to the system** (the clock, the network, drives, packages) are
  files and system calls that ask who is calling: a command has no more rights
  than the person who typed it. A window may ask for the password instead.
- **Passwords** are kept as PBKDF2-SHA256 hashes in `/etc/shadow`, which only
  root reads; a wrong one costs time.

## A program with fewer rights: confine

A program that reads what strangers wrote - a web page, a picture, an archive -
can have a mistake in it that lets them take it over. `confine` makes that
worth little: the process gives up its user's rights but those it names, for
good.

    confine -r notes.zip -w out unzip -d out notes.zip    # no other file of yours, no network
    confine -k net curl https://example.org               # the network, and no file of yours
    confine sh                                            # a shell to look around in

`confine -h` lists what it can keep. A program does it for itself, once it has
opened what it needs (`<confine.h>`, which says what the letters and the bits
are):

    static const char* const mine[] = { "r/usr/share/dict", "w/home/me/out", NULL };
    if (confine(CONFINE_NET, mine) != 0) perror("confine");

- **Files**: only what is in the paths it names, to read, to run or to write.
  Links and `..` do not lead out: where a path ends up is what counts. Anything
  else is "permission denied", whether it is there or not. What is open stays
  open, as it was opened.
- **Processes**: it knows of those confined with it and no others - it cannot
  list them, signal them or read their `/proc`.
- **The network**, the sound, the microphone, the camera, the clipboard,
  windows, the graphics card, memory and sockets shared by a name, new code in
  memory, starting programs: each only when it is kept.
- **Never**: becoming another user (`doas` too), orders to the system, packages.
- What it starts has the same. It can give up more, never take anything back.

`/proc/PID/status` says `Confined: 1`; `dmesg` names the first calls it was
refused. The kernel's side is `kernel/confined.c` (the paths), `within()` in
`fs/fs.c` (every file's rights pass there) and `confine_table()` in
`kernel/app.c` - the calls a confined program may make: one that is not in it
is refused, so a new system call is closed until somebody thought about it.

**The browser** works so. Ladybird is ten programs; those that read a page's
text, pictures, sound and video, and the one that speaks with the servers, each
confine themselves before the first byte arrives. A page's process can read the
browser's own fonts and nothing else of the disk, has no network but through the
network process, which has no files but its cache. The classic browser's pages
run in workers with less still ([browser-isolation.md](browser-isolation.md)).

**Downloads** too: what fetches a page, a package or a system update for
another program is a process of nobody's, with the network and no file but
`/etc`'s.

## Memory

[INTERNALS.md](INTERNALS.md) has the details.

- Each program is in an address space of its own, at random places. Its code and
  constants cannot be written, its data cannot be run, and so for the kernel.
- A function that writes past its array ends its program instead of returning
  (the system's programs and the ports; not Mesa, LLVM, Java, FFmpeg, Go, Rust).
- With SMEP and SMAP the processor itself keeps the kernel out of programs'
  memory, except in the copies that are meant.

## The processor's own leaks

What a processor runs ahead of time leaves traces a program can read (Meltdown,
Spectre, MDS...). At each start the 64-bit kernel looks at the processor and does
what it needs; `cat /sys/devices/system/cpu/vulnerabilities/*` says what that is.

- **Meltdown** (Intel's up to about 2018): the kernel is not in a program's page
  tables while it runs. This costs time at every system call; newer processors
  and AMD's do not need it.
- **Spectre v2**: the kernel's indirect jumps do not use what programs taught the
  processor, and it forgets that between programs of different users, and around
  a program that gave up rights (`confine`, the browsers' pages).
- **Spectre v1**: the numbers of system calls and files cannot be used ahead of
  the check, nor can a program's memory be read before it.
- **MDS, TAA, RFDS, TSA**: the processor's buffers are emptied on the way back to
  a program, if the processor can do that (on Intel's from before 2019 it takes
  microcode from a BIOS update: the system brings none).
- **L1TF**: no page table entry names memory it does not mean.

Two threads of one core (Hyper-Threading) share more than this covers: turn it
off in the BIOS if people who do not trust each other use the computer. Programs
are not protected from themselves: a browser's page from another page of the same
process, for example. All of this was tested in QEMU and not with attacks on real
processors.

It can be turned off: `mitigations=off` on the kernel's command line, as the boot
menu's entry for computers that do not start does.

## The network

- The firewall (`firewall on`, or Settings) refuses connections nobody asked
  for. It is off until it is turned on.
- HTTPS servers' certificates are checked
  ([NETWORKING.md](NETWORKING.md)); so are the signatures of packages and of
  system updates, with keys that are part of the system.

## What is missing

- **Devices can read all memory**: there is no IOMMU support, so a hostile
  Thunderbolt or PCI device, or a driver host's mistake with a card, has it all.
- **The disk is not encrypted.** Who has the computer in their hands has the files.
- **Limits are a process's own** (`ulimit`): a user who starts many can still
  slow the others down.
- Programs are not confined unless they, or you, ask for it: an app from the
  App Store has the rights of who started it.
- Nobody outside the project has audited it.

Found something? Open an issue on GitHub.
