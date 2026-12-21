# A real ABI and a real user space: the plan

Status: **plan, nothing started** (2026-12-21). The decisions it needs are
at the end.

Goal: Banana OS works like a Unix system from the program's side and from
the system's own side:

- a program talks to the kernel through **numbered system calls**, not
  through a table of functions the kernel writes into it;
- it starts the way an ELF program starts everywhere (`_start`, the stack
  with `argc`, `argv`, `envp` and the auxiliary vector);
- it can be **dynamically linked** (a `PT_INTERP` loader, a shared C
  library);
- the kernel runs only the kernel: the **shell, the window system and the
  services** are ordinary processes started by an `init`.

The work here is long; each step below lands on its own, keeps every
existing app running, and has its own tests.

## Where it stands

- **System calls already exist.** Every entry of `banana_api_t`
  (`sdk/include/banana_api.h`, version 39) is, in a 64-bit app, a 5-byte
  stub `mov r10, rcx; mov eax, SLOT; syscall; ret` that the kernel writes
  into the app's memory (`kernel/app.c`: `uapi`). The kernel's entry is
  `syscall_entry` (`kernel/isr64.asm`, LSTAR set in `kernel/idt.c`), and
  `app_syscall` dispatches on the slot number, checking each call's
  arguments from `g_spec` (182 `SPEC()` lines). So the numbers are the
  table's slot numbers: real, but not promised to anyone.
- **Programs start in Banana's own way**: `_banana_start(api, argc, argv)`
  with `envp` after `argv`. mlibc builds a System V stack itself from that
  (`ports/mlibc/sysdeps/banana/generic/entry.cpp`).
- **Programs are static PIEs.** The kernel loads them and applies
  `R_X86_64_RELATIVE` (and a few symbol relocations against the program
  itself); `PT_INTERP` is ignored on purpose. `dlopen` exists in both C
  libraries, done inside the program.
- **The kernel still holds most of the system**: the shell `banana-sh` is
  the boot thread (task 0, `kernel/kernel.c`, `shell/`: 22 files, about
  12,600 lines), and the window system and desktop are `gui/` (219 files,
  about 70,000 lines). Drivers and most built-in apps already run in ring 3
  (`docs/RING3.md`).
- **Two C libraries**: the SDK's own (`sdk/lib`, used by everything today)
  and mlibc (`ports/mlibc`, `docs/LIBC.md`: being tried, its tests and the
  SDK's posixtest pass).

## Step 1: numbered system calls, as an ABI

1. Freeze the numbers: `sdk/include/banana/syscall.h`, generated from
   `banana_api.h` (`SYS_banana_write = 7`...). A number is never reused or
   moved; a call that goes away answers `-ENOSYS`; new calls take new
   numbers. CI checks the generated file against the table, so a field
   moved in `banana_api_t` fails the build.
2. mlibc's `sysdeps/banana` calls `syscall` itself (inline asm, Linux's
   register convention: number in `rax`, arguments in `rdi rsi rdx r10 r8
   r9`) instead of through `__banana->`. The table stays, for the SDK's
   library and every app already built.
3. A table-less program is one the kernel may start without writing the
   table: an ELF note (`.note.banana`, "abi 1") says so.

Risk: low. The kernel side already exists; this is naming and a promise.
Test: mlibc's VM test, run with the table unmapped.

## Step 2: the standard start

1. For a program with the note, the kernel jumps to `e_entry` with the
   System V stack: `argc`, `argv[]`, `NULL`, `envp[]`, `NULL`, then the
   auxiliary vector (`AT_PHDR`, `AT_PHENT`, `AT_PHNUM`, `AT_PAGESZ`,
   `AT_ENTRY`, `AT_BASE`, `AT_RANDOM`, `AT_EXECFN`, `AT_UID`... and
   `AT_BANANA_API`, the table's address, for programs that still want it).
2. mlibc's `crt1.o` becomes its ordinary `_start`; `entry.cpp`'s copying
   goes.
3. `_banana_start` programs run as today.

Risk: low to medium (the signal-return and thread-start paths read the
same stack). Test: `getauxval`, `posixtest`, a program that walks its
auxiliary vector.

## Step 3: dynamic linking

1. The kernel honours `PT_INTERP`: it maps the program and its
   interpreter, and starts the interpreter with `AT_BASE` / `AT_PHDR` /
   `AT_ENTRY` (as Linux). The kernel's own relocation code stays for
   static programs.
2. mlibc's `ld.so` (its `rtld`, already built) is installed as
   `/lib/ld-banana.so.1`, and mlibc as `/lib/libc.so`.
3. `banana-mlibc-cc` links dynamically by default; static stays an option.
4. The shared-code sharing that makes Ladybird start fast (the kernel
   shares the read-only pages of programs it loaded) has to cover pages
   mapped by `ld.so` through `mmap` of a file: the same cache, keyed on the
   file.

Risk: medium (memory sharing, `fork` of a dynamically linked program,
TLS of shared libraries). Test: posixtest's `dlopen` section, a program
linked against `libc.so`, `fork` + `exec` of one, Ladybird's start time.

## Step 4: one C library

Ports move to mlibc one by one (`docs/LIBC.md`), then `banana-cc` and
`banana.mk` (CI rebuilds hours of ports when those change, so this goes
last and in one go). The SDK's library is kept only for apps built against
it before; new SDKs ship mlibc.

## Step 5: user space out of the kernel

1. **`init`** (process 1, ring 3): reads `/etc/init.d` or a small table,
   starts the services, reaps orphans, restarts what crashed, shuts down.
   The kernel starts `/sbin/init` and nothing else.
2. **The shell**: `banana-sh` becomes a program (`/bin/banana-sh`), started
   by `init` on each console with `getty` / `login` in front. Its built-in
   commands that only call the API become programs (many already are
   ports: coreutils, procps...).
3. **The window system**: `gui/` becomes a ring-3 compositor process (a
   display server): it owns the screen through the display driver host,
   gets input from the kernel's input devices, and talks to apps over a
   socket with shared memory for their windows' pixels. Apps' window calls
   (`win_*` in the table) become messages to it; a small library keeps the
   SDK's window API unchanged on top. This is the biggest piece (about
   70,000 lines move or change) and goes in stages: first the compositor
   and the window protocol with one test app, then the desktop pieces
   (taskbar, Start menu, notifications) as clients, then the built-in apps.
4. **Services**: networking's DHCP and DNS cache, the clock's NTP, the
   audio mixer, the package installer - each a process `init` starts,
   where today they run inside the kernel.
5. **A Unix file layout** for the system's own files: `/usr/bin`,
   `/usr/lib`, `/etc`, `/var`, with `/apps/<name>` kept for apps.

Risk: high, mostly for the window system (input latency, the frame rate
the kernel's compositor reaches today, crash isolation done right).
Test: the OS test suite, the Ladybird test, the desktop's first-frame time
and the input-latency measurements in `docs/latency.md`, before and after
each stage.

## Order

Steps 1 and 2 first (weeks, small risk, and they make every later step
simpler); then 3 and 4 together; then 5, starting with `init` and the
shell, the window system last.

## Decisions needed

1. **The order above**, or the user-space side (step 5) first?
2. **Linux's system-call numbers** instead of Banana's own? That would let
   programs built for Linux run unchanged, but every call would have to
   behave exactly as Linux's (much more work, and the kernel's own calls
   would need translating). The plan assumes Banana's own numbers.
3. **The window system's protocol**: Banana's own (small, made for the
   SDK's API), or Wayland (ports like GTK, Qt and SDL would speak it, but
   it is a large protocol to implement)?
4. **The 32-bit kernel**: does it follow (it has no paging, so no ring 3
   isolation), or does it stay as it is and get only steps 1 and 2?
