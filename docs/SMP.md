# SMP: where Banana OS stands and the plan to scale

This is the audit and the migration plan for making Banana OS a symmetric
multiprocessing kernel: no global kernel lock and no core that everything
has to pass through. The kernel isn't there yet. This document says what is
true today, what has been measured and what order the work goes in. Each step
is a separate, tested commit.

Target: any x86-64 (x86-64-v1 baseline, `-march=x86-64 -mtune=generic`), with
newer instructions only behind CPUID checks. Hybrid P/E-core and 3D V-Cache
tuning are out of scope.

## 1. How it works today

| What | Where it runs | Mutual exclusion |
|---|---|---|
| All kernel tasks: desktop (`gui.c`), drivers, network stack, file systems, shell | core 0, cooperative (`task_yield`) | implicit: one core, plus `cli`/`irq_save` against interrupts |
| Device interrupts (8259 / I/O APIC virtual wire, MSI) | core 0 | interrupts off |
| The 1 kHz tick (LAPIC timer), sleepers, sysmon | core 0 | - |
| App user code (every thread of every app) | any core: a queue per core (`g_rq`, `q_push`/`q_pop`) feeds the other cores (`task_ap_loop`), idle ones steal | one lock per queue |
| App system calls | core 0 (`task_ap_go_home`), except those in `g_local[]` (`kernel/app.c`), which run on the caller's core | the subsystem's own spinlock (heap, VM, window buffers, parking) |
| An app thread on another core | sent back to core 0 at least every `AP_HOME_MS` (100 ms) so core 0 sees Ctrl+C, End task and painting | - |

So "4 cores seen, 1 used" was accurate for everything except app user code.
Even app threads were pulled back to core 0 on every system call that wasn't
local, and every wait (semaphore, mutex, condition variable) slept on core 0.

## 2. CPU 0 bottlenecks, by impact

1. **App waits** (`a_wait`): every semaphore, mutex or condvar wait went to
   core 0, and the woken thread ran there until a free core took it. The
   software GL hands each core its rows twice per frame, so a multi-threaded
   renderer ran mostly on core 0. **Fixed in step 1** (`task_park`).
2. **Window frames** (`win_update`) and **window events** (`win_event`): one
   trip to core 0 per frame, or per poll, for every app. **Fixed in step 1.**
3. **All other system calls** (files, sockets, time, process control): core 0.
   This is the largest remaining item, and it is mostly blocked on item 5.
4. **Device interrupts** all land on core 0, and the drivers' bottom halves
   run there in kernel tasks: network RX/TX, storage, USB input, audio.
   Measured (step 4): the handlers themselves are small - ~3% of core 0
   during a 17-20 MB/s download; the bottom halves (`netd`) are the cost.
5. **The kernel itself is single-threaded by design**: the desktop, drivers,
   network and file systems share state with no locks (section 3). Until
   that state is locked or partitioned, none of it can run elsewhere.
6. **Scheduling decisions**: app threads had one global queue and lock (`g_qlock`); **step 2 split it per core**. The tick, sleeper wakeups and `AP_HOME_MS` recalls still come from core 0.
7. **The heap**: one spinlock (`kheap.c g_lock`) for every `kmalloc`/`kfree`
   from every core. **Step 3** put a per-core cache of small blocks in front
   of it (larger blocks still take the lock).

## 3. Global state audit

`tools/smp/globals_audit.py` lists every writable global (`.data` and `.bss`)
in the 64-bit kernel objects. It gives the declaration and a first,
heuristic owner class. The full table is `docs/smp-globals.csv`. Totals
(2,256 symbols, 8.4 MiB, 204 files):

| Class | Count | Meaning, and what it needs |
|---|---|---|
| shared | 1,447 | mutable, shared within a subsystem: a lock, a partition, or a single owner task |
| object | 514 | one device or window. Driver state kept as globals: becomes per-device structs, each with its own lock |
| stats | 154 | counters: per-CPU counters summed on read, not atomics |
| boot | 64 | set once, read after: read-mostly, no lock needed after boot |
| sync | 38 | locks and sequence words |
| cpu | 21 | already per CPU (`g_ap[]`, `g_sleep_parked[]`...) |
| task | 18 | per task or app (`g_tasks[]`...) |

By subsystem: desktop 602 (`gui.c` alone 142), kernel misc 405, GPU 364,
file systems 173, network drivers 114, scheduler 82, network stack 70,
shell 67, audio/video 62, input 58, apps 48, memory 48, IRQ/time 44.

What this means: about 1,450 of the globals assume one core. Making them
atomic one by one would be wrong (torn multi-field updates) and slow, so the
plan doesn't do that. It moves whole subsystems: each gets one owner, either
a lock around its state or a single task that owns it and that other cores
message.

## 4. Critical synchronization problems

- **Implicit exclusion by "only core 0"**: any code moved to another core
  without its subsystem's lock races with everything on core 0. This is why
  every new local syscall needs its own lock (`g_lock` in `kernel/winsrv.c`,
  `g_park_lock` in `task.c`).
- **`cli` as a lock**: much kernel code protects data against interrupt
  handlers with `cli` alone. On SMP that excludes nothing from other cores.
- **Interrupt context on core 0 only**: drivers assume their handler and
  their task run on the same core.
- **Wait/wake races** across cores: a wake between "check the value" and
  "sleep" is lost unless both sides use one lock. `task_park` checks the value
  under `g_park_lock`, and the waker takes the same lock. Every future
  sleep/wake primitive needs that pattern.
- **TLB**: page-table changes for an app running on several cores need
  shootdowns (`kernel/tlb.c` does it for app spaces today; it has to stay
  correct as more paths go local).

## 5. Migration plan (in order, each step tested and benchmarked)

1. **App waits and window I/O off core 0.** *Done.* Waits park on their own
   core (`task_park`/`task_unpark`, at most 50 ms per park, timeouts honoured).
   `win_update` and `win_event` run locally under `kernel/winsrv.c`'s lock. Core time
   is accounted in microseconds. Test: `systest pool` (a semaphore-driven
   thread pool, like the GL renderer) plus timed waits.
2. *Done.* **Per-CPU run queues with stealing** for app threads, replacing the global
   `g_q`. Each core has its own queue and lock; an idle core steals from the
   busiest. A woken or queued thread goes to its last core if that one is
   idle (warm cache), else an idle core, else the shortest queue; a thread
   whose turn ends goes behind the others in the longest queue.
   - *Done: affinity.* Each thread has a mask of cores it may run app code
     on (`sched_setaffinity`, `pthread_setaffinity_np`; the app interface's
     `sched_affinity`, version 36; a new thread gets its creator's). Queueing,
     stealing, waking an idle core and the end of a turn only use cores in
     it; a thread allowed only on core 0 goes there instead of a queue; one
     kept off core 0 is sent on after every call made there (it still visits
     core 0 for calls that run there - kernel work, not its own code); a
     thread on a core it may no longer use is moved by that core's tick.
     Core 0 only takes queued threads it may run. Test: `systest affinity`
     (in `selftest cores`): a thread allowed one core at a time keeps the
     same APIC id throughout and a different one for each core.
3. *Done (the heap).* **Per-CPU heap caches**: 8 size classes (16-256
   bytes), up to 32 blocks each per core, refilled and given back 16 at a
   time under the heap lock; a block freed on another core goes into that
   core's cache. Also `smp_call_all` (a function on every core at once, for
   tests) and `selftest heap` measuring every core at once. Still to do:
   per-CPU statistics counters (each converted with the subsystem that owns
   it).
4. *Done, re-planned after measuring.* **Where core 0's time goes, and app
   threads off it.** New counters: `/proc/interrupts` (per core, with the
   time in handlers), `/proc/stat` `intr` and `ctxt`, and `/proc/syscalls`
   (each app call: done on the app's core, sent home, or made on core 0).
   - A 30 MB download at 4 CPUs (e1000): the card's interrupt handlers took
     33 ms of the ~1.2 s core 0 was busy (~3%), the timer's 98 ms; the rest
     was `netd` and the calls of `curl`, made on core 0. So moving device
     interrupts (I/O APIC routing through ACPI, or MSI per driver - the kind
     of change that already failed on real boards) would gain ~3%: put off.
   - `/proc/syscalls` showed almost every app call made *on* core 0: a thread
     was moved back to a free core only when the timer caught it in app code
     (`app_preempt`), and one that makes many calls is mostly caught in the
     kernel. Now a call on core 0 sends the thread back to a free core when
     it ran app code for 0.2 ms or more before the call, or the call could
     have run anywhere (a thread making other calls back to back stays).
   - Calls that may run anywhere sent everything home when any argument
     pointed into the mapped region (thread stacks, big allocations - it
     may be compressed away). Now plain numbers are never looked at (`wake`,
     `wait`, `vm_*`), and typed pointers go through a per-core buffer,
     copied in and out through the page tables under the space's `vm_lock`
     (a page there now stays until this core answers the shootdown, after
     the call); a wait reads its word the same way and parks again after
     each 50 ms let-go (`task_park` returns 2) instead of returning early.
   - `time_utc` runs anywhere from the cached clock (a sequence counter; the
     CMOS is read on core 0).
   - `sched_yield` runs anywhere: behind the threads waiting for a core, if
     any (`task_ap_yield`).
   - `sigprocmask` (`sig_mask`) runs anywhere; one that unblocks a waiting
     signal goes home, so the signal arrives before the call returns.
5. **Kernel work queues on all cores**: driver bottom halves and deferred
   work as work items on per-CPU queues with stealing, instead of kernel
   tasks pinned to core 0.
   - *Done, first part: `kernel/kwork.c`.* `kwork_for(fn, arg, n)` runs
     `fn(arg, i)` for every i on the caller's core and on the idle ones:
     the caller posts the job and wakes up to n-1 idle cores
     (`task_kick_idle`); an idle core, with no app thread to run, takes
     items (`task_ap_loop`, marked busy meanwhile so app threads go
     elsewhere); items are claimed one at a time from one counter, so a
     slow core takes fewer - the stealing, without a queue per core. One
     job at a time (a second caller runs its items itself); the job lives
     in one global place, and the caller waits until no core is inside it
     before returning. Only work touching nothing but its own item may go
     there: the rest of the kernel is still core 0's. `/proc/stat` line
     `kwork`: jobs, items on the caller's core, items on the others.
   - *First user: compressing app pages* (`kernel/uspace.c page_out`).
     Each batch of up to 64 pages, already out of the app's tables and
     forgotten by every core, is compressed on all of them at once, each
     page into its own buffer and each core with its own hash table
     (allocated at boot); the stores and table updates stay one at a
     time. `selftest swap` (32 MiB, 8,307 pages, forced), 3 runs (QEMU
     TCG, 2-core host):

     | CPUs | Before | After |
     |---|---|---|
     | 4 | 685-871 ms | 523-589 ms |
     | 2 | 696-727 ms | 507-546 ms |

     At 4 CPUs, `/proc/stat` showed 4,966 of 8,834 pages packed on the
     other cores (56%); 1 CPU: 952 ms (no other core: the caller alone);
     8 CPUs: 618 ms. 4 CPUs gain no more than 2: the host has 2 cores. Driver bottom
     halves (`netd`, storage, USB, audio) are not moved: they share
     their subsystem's state (step 6 first).
6. **Subsystem locks, one subsystem at a time** (network stack, then VFS and
   file systems, then the rest), each followed by moving its system calls to
   `g_local`. The desktop compositor stays one owner task, with apps
   messaging it (already true for window buffers).
   - *Network, measured first.* New `systest tcp [MIB]`: MIB MiB through a
     loopback TCP connection (127.0.0.1), one thread writing 16 KiB pieces,
     another reading them with `recv()` then `read()`, the bytes checked.
     It ran at 0.47 MB/s at 2 and 4 CPUs: a packet to ourselves waited in
     `net/ip.c`'s loopback queue until `netd`'s next poll, every 20 ms, so
     each round trip (data, then its ACK) took one. Now queueing one wakes
     `netd` (`net_kick`, any core), and `net_poll` keeps delivering what
     its own replies queue, up to 16 rounds. 64 MiB, 3 runs of each call
     (QEMU TCG, 2-core host):

     | CPUs | Before | After |
     |---|---|---|
     | 4 | 0.47 MB/s | 12.3-17.7 MB/s |
     | 2 | 0.47 MB/s | 10.4-11.0 MB/s |

     *Tried and held back:* a TCP read on the app's core when bytes have
     arrived (a lock per connection's receive ring shared with `netd`, a
     number per slot so a freed and reused connection is never read, the
     window update sent by `netd`, a socket's last close handed to `netd`).
     90% of the reads ran on the app's core, and throughput did not move
     (13.4-15.0 MB/s at 4 CPUs, 10.5-11.1 at 2): the protocol work, the
     writer's sends and the copies into the ring are all still on core 0.
     It comes back with the rest of the stack's locking, when it can be
     measured paying off.
   - *Done: pipes.* Each process's descriptor table has a lock (`fd_lock`)
     for its writers (install, close, `dup2`); a call on another core takes
     its reference under it, so a close on core 0 cannot free the
     description under it. `read`/`write` on a pipe run on the app's core
     when they can finish at once: something to read (or the end), or room
     for the whole write (up to 16 KiB, all or nothing:
     `kpipe_write_all_now`). Anything else - files, terminals, sockets, a
     read or write that would wait, a write with no reader (SIGPIPE) - goes
     home before anything changed.
   - *Done: waiting for a pipe on the app's core.* A read with nothing there
     or a write without room parks on its own core (`kpipe_park`: any pipe
     change wakes it, it tries again - maybe on another core); a signal, a
     kill or an exit sends it home first. A pipe not written yet goes home
     (`kpipe_write_all_now` -12: its buffer is made there - the first try
     parked on -11 for it, and both ends slept for ever). A spin of 20 us
     before parking was tried and measured: no difference, dropped.
   - *Done: file lookups on the app's core.* `stat` (`fs_ustat`) and
     `readdir` on what the file tree already has in memory run there with
     the app's rights (`fs_stat_now`, `fs_readdir_now`), without a lock:
     the boot core makes `g_tree_seq` odd while it links or unlinks an
     entry or reloads the tree, and a lookup that saw it change (or odd)
     goes home. The tables are chunks that are never moved or freed, so a
     stale index reads an old entry, not freed memory. A folder not read
     from the disk yet, a symbolic link to follow, `/proc`, no right, not
     there, an older program (its `/home/banana`) - home, which gives the
     error. Path strings in the app's mapped memory (its image, a thread's
     stack) are copied to the core's own buffer when their pages are
     there; before, any such string sent the call home.
   - *Done: descriptors and signal actions.* The calls most often still
     sent home (a mixed workload's `/proc/syscalls`: `close` 1636,
     `fd_info` 1186, `sig_action` 1128, `tls_set` 664) run on the app's
     core: `sig_action` (a byte and an atomic bit), `tls_set` (the thread's
     FS base, loaded on its core), `close` of a pipe's end (its release
     takes the pipe lock; a call on core 0 using it holds a reference of
     its own), `fd_info` of a pipe or a file (read under `fd_lock`, no
     reference taken - a file's last one is let go on core 0). `fd_close`
     now clears close-on-exec with the slot, under the lock.
   - *Done: pipe, dup, dup2, fcntl.* `fd_pipe` makes and installs both
     ends on the app's core; `fd_dup` takes its reference under `fd_lock`
     only once a slot is had, and replaces (dup2) only an empty slot or a
     pipe's end; `fd_fcntl` on anything but a socket. `fd_install` now
     finds and takes the free slot under the lock (two cores installing at
     once could take the same one), and dup2 on core 0 replaces the slot in
     one step instead of closing it first (POSIX: atomic).
   - *Done: fstat of an open file.* `fs_fdstat` of a file runs on the
     app's core under `fd_lock` (the table's reference keeps the file),
     read like a lookup (`fs_fdstat_now`: redone on core 0 if the tree
     changed). The hard-link rings now change inside the tree's count too
     (`ring_leave`, `fs_link`, `fs_join_links`): a walk on another core
     never sees half a ring.
   - *Done: the network stack's lock.* The stack (`net/*.c`, the socket
     layer `kernel/usock.c`) is under one recursive lock (`net/netlock.c`,
     `NET_GUARD` at each entry point). Its owner is the task, so a call
     that sleeps (`net_wait`, a TCP send waiting for window) lets it go
     around the sleep (`net_lock_drop`/`net_lock_take`, `NET_YIELD`). On
     core 0 a waiter spins, but yields when the owner is another core-0
     task (it could not run otherwise). With it, `send`/`recv` and
     `read`/`write` on a TCP or UDP socket run on the app's core
     (`usock_send_now`, `usock_recv_now`) when they can finish at once:
     the lock taken within 20 us (`net_trylock`), bytes or room there.
     Anything else - a connect, a wait, flags, an address - goes home
     first. A frame sent on another core waits in a 64-slot queue for
     `netd` (`eth_send`: drivers stay on core 0), which is kicked; core 0
     drains it before sending its own. A socket's last close from another
     core is handed to `netd` (`usock_reap`). `net_wait`'s waiters are a
     bitmap of every task, all woken by `netd`'s deliveries. `/proc/stat`
     line `netlock`: waits on core 0, trylocks that gave up, yields,
     socket reads and writes done on the app's core, frames queued and
     dropped.

     New `systest fetch IP PORT [MIB]`: MIB MiB down from and up to
     `tools/tcp_pattern_server.py` on the host (10.0.2.2, QEMU user
     network, e1000), each byte checked here and by the server. Loopback
     with `systest tcp 32`, 2 runs each of `recv()` and `read()`; against
     the build before (QEMU TCG, 2-core host):

     | CPUs | loopback before | loopback after | down before | down after | up before | up after |
     |---|---|---|---|---|---|---|
     | 2 | 9.6-11.0 MB/s | 15.0-16.7 MB/s | 22.4-23.0 MB/s | 20.7-27.9 MB/s | 7.4-8.1 MB/s | 7.1-8.2 MB/s |
     | 4 | 14.3-18.6 MB/s | 15.2-17.9 MB/s | 18.4-25.0 MB/s | 26.0-29.2 MB/s | 7.7-8.3 MB/s | 7.1-8.3 MB/s |
     | 8 | 13.6-18.3 MB/s | 15.7-19.0 MB/s | | | | |

     Loopback at 2 CPUs gains the most (the reader and writer no longer
     take turns on core 0); at 4 and 8 the host's two cores are the limit.
     Down at 4 CPUs is faster, the rest within the spread: the card's
     driver and the protocol work are still `netd`'s on core 0. In a fetch
     run 4,890-6,074 frames were queued, none dropped; core 0 waited for
     the lock 78-131 times and yielded 0 times. The thread pool, pipe and
     descriptor benchmarks the same within noise. All selftest groups pass
     at 2 and 4 CPUs, POSIX three times in a row, network, IPv6 and pipes.
   - Measured first: gears (4 threads, software GL) at 4 CPUs is no longer
     held by the kernel. `prof` over 15 s: every core 65-70% busy, 54.5% of
     all time in its own code, 13% in the kernel; its idle time is its main
     thread (20%) holding back its three render threads (12% each).
7. **Read-mostly data**: RCU-style (copy, publish, free after a grace
   period) for the task table lookups, the mount table and network routes.
   - *Audited: nothing to convert there.* The task table is a fixed array
     indexed by pid (`kernel/task.c g_tasks`), the mount table a fixed
     array (`fs/fs.c mounts`), both read without a lock already; routes
     are read only by `netd` on core 0. `/proc/lockstat` shows no wait on
     any of them. The read-mostly locks it does show are an address
     space's `vm_lock` (`uvm_owns`) and a process's `fd_lock`.
   - *Tried and held back: `vm_lock`.* See "Lock contention" below: a
     sequence count, outgrown arrays kept until the space goes - its waits
     left the table, throughput did not move.
   - *Tried and held back: descriptor lookups for pipe I/O.* A small RCU
     (`kernel/rcu.c`): a reader bumps a count on its own cache line (odd
     while inside, interrupts off, a fence), a writer's `rcu_synchronize`
     waits only for cores seen inside. `pipe_here` took its pipe's
     reference without `fd_lock` (only while one is left), `kfile_put`
     waited for readers before freeing. Against the build before (QEMU
     TCG, 2-core host, 3 runs of `systest pipe`, 2 of `fdcalls` and
     `pool`):

     | | 4 CPUs before | 4 CPUs after | 8 CPUs before | 8 CPUs after |
     |---|---|---|---|---|
     | pipe, 4 KiB writes | 74-79 MB/s | 66-77 | 48-72 | 64-77 |
     | pipe, round trip | 189-206 us | 187-219 | 189-215 | 179-225 |
     | `fdcalls` | 70-76 k/s | 79-84 k | 82-96 k | 88-93 k |
     | `fd_lock` waits | 8,595 | 8,082 | 18,384 | 18,314 |

     All within run-to-run noise; frees waited for a reader 35 and 70
     times. `fd_lock`'s waits come from its writers (`fd_install`, `dup`,
     `fcntl`), not from pipe lookups. Back with a workload where readers
     of one table on many cores are measured waiting.
8. **The scheduler tick and `AP_HOME_MS`**: per-CPU timers, and signals
   delivered by IPI instead of recalling every thread to core 0 every 100 ms.
   - *Done: the recall.* A thread on another core goes back to core 0 only
     when core 0 has something for it (`app_wants_home`, flags only): a
     signal it does not block, a kill, End task or an exit - at once (core
     0's SMP tick looks every 5 ms and kicks that core); the focused
     terminal app's main thread and a web page's app every `AP_HOME_MS`
     (100 ms) as before - keys are polled on core 0 (`breathe`), and the
     page's CPU budget is checked there; any other thread every
     `AP_HOME_MAX_MS` (1 s). `/proc/stat` `ap_home` counts the trips. A
     first try kept every thread of the focused app on 100 ms: the trips did
     not change at all (a command run in a terminal is that app).
   - *Per-CPU timers: tried, measured, held back.* Each other core ran its
     own local APIC timer (core 0's calibration, every 5 ms) while it ran
     an app thread, off while idle, and decided its thread's turn itself;
     core 0's tick stopped looking at them. Against the build before it
     (QEMU TCG, 2-core host): `systest spin`, `pool` and `fdcalls` within
     run-to-run noise at 2, 4 and 8 CPUs; the kicks the other cores
     received (`/proc/interrupts` RES) about the same at 8 CPUs (3,155,
     2,744, 1,959... before; 3,032, 3,104, 1,981... after) - most come from
     wakes (`q_push`), not from the tick's scan; core 0's busy time the
     same (`/proc/stat` cpu0 2,502 and 2,498); and each busy core took
     ~1,000 more timer interrupts a run. Core 0's scan of the cores every
     5 ms is not a cost it can be seen paying here. Worth trying again on
     many cores (32+) on real hardware, where it could be.
9. **NUMA**: node-local allocation once the topology code reports nodes.
   Single-socket targets don't need it first.
   - *Done: the nodes.* `kernel/numa.c` reads the ACPI SRAT at boot: each
     core's node (local APIC and x2APIC entries) and each memory range's.
     No SRAT: one node with everything. `/proc/numa` lists the nodes, their
     cores, their memory and how much of the kernel heap lies in each.
     Booted in QEMU (TCG, 2-core host), `selftest cores` passing in each:

     | Layout | `/proc/numa` |
     |---|---|
     | 4 CPUs, 2 GiB, no SRAT | 1 node: cores 0-3, heap 2,022 MiB |
     | 2 nodes x 1 GiB, 2 cores each | node 0: heap 998 MiB; node 1: 1,023 MiB |
     | 2 sockets x 4 cores, 3 GiB each | node 0: heap 3,046 MiB; node 1: **0** |
     | 4 nodes x 512 MiB, 2 cores each | 486, 512, 512, 511 MiB |

   - *Not done: node-local allocation, and why.* All kernel and app memory
     comes from the kernel heap, which lies below 4 GiB (its blocks have
     32-bit sizes and addresses). On a two-socket machine the firmware puts
     the first node's memory first, so with 4 GiB or more per node the
     whole heap is node 0's - the third layout above: node 1's 3 GiB are
     not used at all. Placing memory by node needs the heap (or a page
     allocator beside it) to reach memory above 4 GiB first; until then
     every core already allocates from the same node, and there is nothing
     to choose. A two-socket machine to measure the difference on is
     needed as well (QEMU gives every node the same speed).

## 6. Benchmarks

`systest pool`: N workers (N = cores, 2 to 16) × 400 rounds, each round
started and finished through semaphores. It reports rounds per second, the
cores used and the share of work on core 0. Also 10 timed waits of 20 ms
(none may end early; the slowest must be ≤ 120 ms). Run it in QEMU with
`-accel tcg,thread=multi -smp N`. The build VM has 2 host cores and no KVM,
so numbers for more than 2 vCPUs are only indicative. Real-hardware runs
are needed before claiming anything about 8 or 16 cores.

| Build | 2 CPUs | 4 CPUs | 8 CPUs |
|---|---|---|---|
| before step 1 | 606-647 rounds/s (3 runs) | 216 rounds/s | - |
| step 1 | 377-769 rounds/s (7 runs) | 261-448 rounds/s | 159-213 rounds/s |
| step 2 | 785-907 rounds/s (4 runs) | 276-442 rounds/s | 181-213 rounds/s |

Steps 1 and 2 were measured alternately, booting each image in turn, 4 runs
each. At 4 and 8 CPUs the 2-core host is the limit (at most 3-4 cores ever
seen busy), so those columns show no regression and nothing more. About
55-60% of the bands run on core 0 in every build: core 0 runs app code when
every other core is busy, as it should.

`selftest heap` (step 3): every core does 20,000 `kmalloc`+`kfree` pairs of
16-256 bytes at the same time, then frees blocks another core allocated.
Two runs each:

| Build | 1 core alone | 2 CPUs together | 4 CPUs together |
|---|---|---|---|
| step 2 (one lock) | 365-424 ns a pair | 0.79-1.22 M pairs/s (14-23% of 2x one core) | 0.60-0.78 M pairs/s (6-8% of 4x) |
| step 3 (per-core caches) | 168-243 ns a pair | 5.07-9.82 M pairs/s (61-97% of 2x) | 4.91-6.81 M pairs/s (20-30% of 4x: the 2-core host) |

With one lock, two cores together did fewer allocations than one core alone.

`systest pool` after step 4 (step 3 and step 4 booted in turn, 2 runs of 2
pools each):

| Build | 2 CPUs | 4 CPUs |
|---|---|---|
| step 3 | 879-959 rounds/s, 59-67% on core 0 | 435-512 rounds/s, 2 cores used, 54-63% on core 0 |
| step 4 | 896-1320 rounds/s, 44-46% on core 0 | 516-725 rounds/s, all 4 cores used, 3-5% on core 0 |

`systest pipe 32` (step 6, pipes): one thread writes 32 MiB into a pipe in
4 KiB writes, another reads and checks every byte; then 1 MiB in 100-byte
writes. Both images booted in turn, 2 rounds of 3 runs (the 4 KiB columns: the
second round only):

| Build | 4 KiB writes, 2 CPUs | 4 KiB writes, 4 CPUs | 100-byte writes, 2 CPUs | 100-byte writes, 4 CPUs |
|---|---|---|---|---|
| before | 28-36 MB/s | 32-37 MB/s | 6.7-8.1 MB/s | 5.8-7.4 MB/s |
| pipes on the app's core | 73-92 MB/s | 53-74 MB/s | 27-29 MB/s | 13.8-17.5 MB/s, none on core 0 |

Waiting on the app's core too (`systest pipe` adds a ping-pong: one byte
there and back through two pipes, 2000 times - a wake each way). The
committed build and the new one with the same systest, booted in turn, 2
rounds of 3 runs:

| Build | 4 KiB, 2 CPUs | 4 KiB, 4 CPUs | 100-byte, 2 CPUs | 100-byte, 4 CPUs | ping-pong, 2 CPUs | ping-pong, 4 CPUs |
|---|---|---|---|---|---|---|
| pipes on the app's core | 86-99 MB/s | 42-78 MB/s | 22-32 MB/s | 13-17 MB/s | 429-530 us | 484-674 us |
| waits there too | 74-100 MB/s | 67-78 MB/s | 22-29 MB/s | 10.5-12.9 MB/s | 210-375 us | 172-204 us |

The round trip is 2.5-3x faster at 4 CPUs; 100-byte writes at 4 CPUs are
slower: the reader, woken at once, reads about twice as often (~7000 reads
for the MiB instead of ~3400) - a reader that went to core 0 to wait came
back later to more bytes.

`/proc/syscalls` for the same workload (download, `selftest cores`, `selftest
posix`): before step 4 `ticks_ms` 283,839 / `uptime_ns` 275,270 calls made on
core 0, none on another core; after, 250,255 / 237,282 done on the app's core
and 628 / 4 on core 0; `wait` 7,421 and `wake` 13,531 on the app's core.

`systest spin 3000` (step 8): a busy thread per core for 3 s, no calls at
all, run in the foreground of the serial console; the work done and the
trips to core 0 (`/proc/stat` `ap_home`). Both images have the counter;
booted in turn, 2 rounds of 3 runs:

| Build | trips/s, 4 CPUs | trips/s, 2 CPUs | rounds/s, 4 CPUs | rounds/s, 2 CPUs |
|---|---|---|---|---|
| every thread every 100 ms | 26-27 | 9 | 89-103 k | 52-91 k |
| only when core 0 has something | 2-3 | 0-1 | 92-100 k | 88-94 k |

Ctrl+C on `systest spin 60000` (main thread sleeping on core 0) and on
`systest spin 60000 join` (main thread waiting on another core): stopped
every time in both builds; the prompt back after 0.4-2.9 s before and
0.8-2.0 s after (the serial console's own pace), 0.08-0.15 s with `join`.

`systest fsstat 3000` (step 6, the file tree): a thread per core lists a
folder of 40 files and stats each one, for 3 s. The committed build with
the same systest and the new one, booted in turn, 2 rounds; the calls from
`/proc/syscalls` (made on the app's core / on core 0):

| Build | lookups/s, 4 CPUs | lookups/s, 2 CPUs | on the app's core, 4 CPUs | on the app's core, 2 CPUs |
|---|---|---|---|---|
| every lookup on core 0 | 45-47 k | 40-48 k | none (~144-149 k on core 0) | none (~124-155 k on core 0) |
| on the app's core | 48-50 k | 49-51 k | ~117 k (~34 k on core 0) | ~75 k (~78 k on core 0) |

The calls left on core 0 are the thread that runs there. The gain is small
here: QEMU runs the 4 CPUs on a 2-core host, and a lookup on core 0 was
already cheap - what changed is that core 0 no longer does the others'.
`systest pool` and `systest spin` the same within noise. A first build
found every lookup sent home (the strings were in mapped memory) and was
3-4x slower than before: a call tried here and sent home costs more than
one made on core 0.

`systest fdcalls 3000` (descriptors and signal actions): a thread per
core does sigaction, pipe, write, fd_info on both ends, dup and three
closes, for 3 s, checking every answer. The committed build with the same
systest and the new one, booted in turn, 2 rounds (the new one: 3 runs);
the four calls during fdcalls, `pool`, `spin` and `selftest posix` from
`/proc/syscalls` (on the app's core / sent home):

| Build | calls/s, 4 CPUs | calls/s, 2 CPUs | the four, 4 CPUs | the four, 2 CPUs |
|---|---|---|---|---|
| on core 0 | 28-31 k | 33-35 k | 0 / 16-18 k | 0 / 11-14 k |
| on the app's core | 30-32 k | 36-37 k | 41-50 k / 190 | 32-34 k / 140 |

`pipe` and `dup` in the loop still go home, so the loop's rate moves
little. `systest pool` at 4 CPUs: 505-653 rounds/s against 649-663 (this
host's spread for it has been 274-661); `spin` the same within noise.

`systest fdcalls 3000` with dup2 and fcntl added (19 calls a round), the
committed build and the one with pipe/dup/dup2/fcntl on the app's core,
booted in turn, 2 rounds; `fd_pipe` + `fd_dup` + `fd_fcntl` from
`/proc/syscalls` (on the app's core / sent home):

| Build | calls/s, 4 CPUs | calls/s, 2 CPUs | the three, 4 CPUs | the three, 2 CPUs |
|---|---|---|---|---|
| sent home | 37-42 k | 47-51 k | 0 / 16-18 k | 0 / 11-13 k |
| on the app's core | 86-93 k | 75-83 k | 81-84 k / ~60 | 41-47 k / ~25 |

`systest pool` at 4 CPUs, run twice before and twice after fdcalls, 2
boots each: 655-715 rounds/s committed, 614-716 new - no change after
fdcalls; the new build's mean is ~5% lower, inside the spread.

`systest fdcalls 3000` with an fstat of an open file added (20 calls a
round), the committed build and the one with fstat on the app's core,
booted in turn: 2 rounds at 4 CPUs, 4 boots at 2 CPUs:

| Build | calls/s, 4 CPUs | calls/s, 2 CPUs | fstat on the app's core / sent home, 4 CPUs |
|---|---|---|---|
| fstat sent home | 60-61 k | 55-60 k | 0 / ~8,000 |
| on the app's core | 90 k | 41-78 k | ~10,800 / 2-3 |

The 41 k run at 2 CPUs was a slow one for the host (`spin` 78 k against
94-101 k); the others 62-78 k. `systest pool` at 2 CPUs, twice before and
twice after fdcalls, 2 boots each: 1114-1600 rounds/s committed, 1294-1509
new - the same.

### Other CPU counts and layouts

The build after the fstat step, every selftest group (cores, limits,
posix, clock, malloc, tlb, heap, syscall, boot, swap, memory) and the
benchmarks, at each count (QEMU TCG on a 2-core host, one package of N
cores unless said):

| CPUs | Selftest groups | Notes |
|---|---|---|
| 1 | all pass | the checks that need a second core skip themselves |
| 2, 4 | all pass | (every step) |
| 8 | all pass | |
| 16 | all pass | |
| 32 | all pass | `selftest swap` failed once: its helper compressed after a fixed 2.5 s, while the app was still writing its 32 MiB (32 virtual cores on 2 host cores boot and run slower). It now waits until the app's pages stop growing; passed on 2 boots since |
| 16 as 2 packages x 4 cores x 2 threads | all pass | topology read right: 8 physical cores, 2 threads each, packages 0 and 1 |

Throughput does not grow past 2 CPUs here: the host has 2 cores, so
these runs check correctness, not scaling (`systest fdcalls` 180-209 k
calls/s at 1 CPU, 90-108 k at 4-32: more virtual CPUs than host cores
cost). Threads off core 0 still go back to it once a second (step 8):
6 trips a second at 8 CPUs, 12-14 at 16 and 32.

### Hyperthreads

The core picked for a woken or queued thread is an idle one whose other
hardware threads are idle too (a whole physical core), and on hybrid
processors a performance core first. `systest smt [MS]` checks it: one
busy thread per physical core (less the boot core's), and every 20 ms,
whether two of them share one physical core while another physical core
has none. 5 s runs, 3 each (QEMU TCG, 2-core host):

| Layout | Threads | Samples with two on one core, another empty |
|---|---|---|
| 1 package x 4 cores x 2 threads (8 CPUs) | 3 | 0 of 229, 0 of 234, 0 of 234 |
| 2 packages x 4 cores x 2 threads (16 CPUs) | 7 | 2 of 207, 1 of 214, 1 of 219 |

Under 1% of samples, so the queue choice was left as it is: a thread
returns to its last core when that core is idle, even if the core's
other hardware thread is busy; the measured case does not hit it.
Packages are not used for placement yet (no NUMA, step 9).

### Lock contention (`/proc/lockstat`)

`spin_lock` takes a free lock in one instruction, as before; a lock found
taken goes to `spin_lock_slow` (`kernel/lockstat.c`), which waits, times
the wait (TSC) and counts it in the core's own table - plain stores, the
lock being held then (shared atomics there made the waits longer). The
file adds the cores up: each lock's address, the place of its longest
wait, the times found taken, total and longest wait. Addresses of global
locks resolve with `nm kernel64.bin`; others are in the heap (per process,
per address space).

Cost: the free path is unchanged; `systest fdcalls`, `pool`, `spin`,
`fsstat` and `selftest heap` within run-to-run noise of the build before
(3 runs each at 4 and 8 CPUs; the heap check 450-750 ns a pair before,
510-670 after).

All workloads (`systest fdcalls`, `fsstat`, `pool`, `spin`, `pipe`, `tcp`,
`selftest heap`, `swap`), 8 CPUs, ~35 s:

| Lock | Waited at | Times taken | Total wait |
|---|---|---|---|
| an address space's `vm_lock` (several) | `uvm_copy_out_now`, `uvm_owns`, `uvm_copy_in_now` | ~130,000 | ~3.4 s |
| the test process's `fd_lock` (in `g_procs`) | `fd_install`, `app_syscall` | 22,700 | 1.57 s |
| the heap, `kheap.c g_lock` | `kmalloc`, `kfree` | 7,000 | 1.14 s |
| pipes, `kfile.c g_lock` | `kpipe_nread` | 7,200 | 0.42 s |

Read with care here: the longest waits are 10-30 ms, a host scheduling
slice - 8 virtual CPUs on 2 host cores, a lock's holder is often a
virtual CPU the host stopped. The table says which locks are held most
often, not how they would contend on 8 real cores.

*Tried with it and held back:* `uvm_owns` (every pointer an app passes)
reading the address space's ranges without `vm_lock` - a sequence count
per space, bumped around `vma_add`/`vma_cut`, outgrown arrays kept until
the space goes. Its waits left the table; `fdcalls`, `fsstat`, `pool` and
`pipe` stayed within noise at 4 and 8 CPUs (the waiting moved to
`fd_lock` and the heap). Back when it can be measured paying off.

*Then done another way (reader/writer lock):* an address space's
`vm_lock` is now a reader/writer spinlock (`rwspin_t`, `kernel/spinlock.h`).
Copying to or from an app's mapped region on another core
(`uvm_copy_in_now`, `uvm_copy_out_now`, up to 16 KiB each), `uvm_owns` and
`uvm_int_now` only read its ranges and page tables: they take it shared,
any number of cores at once. Faults, mapping, unmapping, protection, fork
and compression take it alone; a writer waiting keeps new readers out.
The scheduler's park lock became a `spinlock_t`, so `/proc/lockstat`
counts it too.

Before and after, alternating boots, 3 each (`systest pipes 4`, `pipe`,
`fdcalls`, `fsstat`, `pool`; QEMU TCG, 2-core host):

| | before | after |
|---|---|---|
| `vm_lock` waits per run, 4 CPUs | 0.35-0.48 s | none in the table |
| `vm_lock` waits per run, 8 CPUs | 1.2-2.1 s | none in the table |
| `fdcalls`, 8 CPUs | 92-102 k calls/s | 100-105 k |
| `pool`, 8 CPUs | 244-340 rounds/s | 333-351 |
| `pipes 4`, `pipe`, `fsstat`, 4 and 8 CPUs | | within the spread |

The longest waits left: the heap's lock (`kmalloc`/`kfree` of blocks
too big for the per-core caches), one process's `fd_lock`, the park lock
(~0.1 s per run at 8 CPUs).

*The park lock, per task:* every park and every wake on every core took
one lock (`g_park_lock`, 82-101 ms of waits per run at 8 CPUs once
lockstat could see it). Each task's park state now has its own lock
(`task_t.park_lk`); `task_unpark` looks over the tasks without a lock and
takes only a candidate's. The lost-wake race the one lock closed is closed
by order: a parker marks itself GOING, then (full barrier) reads the word
for the last time; a waker changes the word, then (full barrier) looks for
parkers - one of them sees the other. `park_tick` (the timeouts, still
core 0's) takes each parked task's lock in turn. Before and after,
alternating boots, 3 each:

| | before | after |
|---|---|---|
| park lock waits per run, 8 CPUs | 82-101 ms | none (no task's lock in the table) |
| ping-pong, 8 CPUs | 254-288 us | 222-258 |
| `pipes 4`, 8 CPUs | 50.1-60.0 MB/s | 53.5-60.7 |
| `wakelat` median, 4 / 8 CPUs | 1.6-1.8 ms / 66-79 us | 1.7-3.0 ms / 84-91 us |
| `fdcalls`, `pool`, 4 and 8 CPUs | | within the spread |

### Wake-up latency (`systest wakelat`)

`systest wakelat [N [BUSY]]`: a thread stamps the time and wakes another
(`wait`/`wake`), which reads the clock as soon as it runs; N wakes, with
BUSY threads spinning meanwhile. Median, 99th percentile and longest.

Before: a thread woken while every core was busy waited for one running
thread's turn to end (10-60 ms by weight). Now a running thread gives
way once it has run 4 ms and has had more weighted run time than a
waiting thread by 4 ms (`wake_preempt`, `kernel/task.c`), and a wake that
finds every core busy kicks the core it is queued on to look at once.

2000 wakes, QEMU (TCG, 2-core host), microseconds, median / 99%:

| CPUs | busy threads | before | after |
|---|---|---|---|
| 2 | 0 | 8-10 / 1,150-2,540 | 13 / 1,620 |
| 2 | 1 | 1,700-1,740 / 3,100-22,700 | 1,930 / 5,580 |
| 2 | 4 | 17,400-18,700 / 24,600-24,800 | 200-1,850 / 2,560-8,840 |
| 4 | 0 | 44-58 / 450-2,370 | 47 / 830 |
| 4 | 3 | 1,740-1,840 / 9,600-16,400 | 1,750 / 7,010 |
| 4 | 8 | 1,820-4,150 / 6,700-17,800 | 970-1,160 / 9,200-9,620 |
| 8 | 0 | 47-51 / 425-1,050 | 48 / 330 |
| 8 | 7 | 2,270-2,680 / 17,400-29,000 | 2,610 / 15,500 |
| 8 | 16 | 5,580-6,930 / 36,800-42,500 | 2,040-2,230 / 14,800-16,700 |

With fewer busy threads than cores the wait is the host's (a virtual CPU
waking from `hlt` on 2 host cores), not the scheduler's; nothing changed
there. Throughput: `systest pool` at 4 CPUs 593-676 rounds/s before,
585-673 after (one slow run of the host 428); 8 CPUs 257-338 before,
351-352 after (one 248); 2 CPUs 772 before, 1,223-1,333 after. `systest
spin`'s slowest thread 18.0 k -> 22.3 k rounds/s at 4 CPUs, 7.0 k -> 6.4 k
at 8. A 2 ms threshold was tried too: the 2N-busy median 0.7-0.9 ms at
4 CPUs, but `pool` there 476-621 rounds/s - a fifth less at worst.

### Is core 0 still needed? (`systest hogN`)

`systest hogN TEST...` runs TEST while a thread kept on core N
(`sched_affinity`) spins the whole time. With `hog0`, app work that still
had to pass through core 0 would stall behind it; `hog1` is the control:
the same lost core (on a 2-core host every spinning thread takes host
time wherever it is), not the boot one. One run each, QEMU TCG, 2-core
host:

| 4 CPUs | nothing | core 1 busy | core 0 busy |
|---|---|---|---|
| `pool` (rounds/s) | 608-624 | 271-279 | 412-516 |
| `fdcalls` (calls/s) | 54.7 k | 38.4 k | 52.1-65.8 k |
| `fsstat` (lookups/s) | 47.3 k | 36.2 k | 37.8-47.0 k |
| `pipe` 4 KiB writes | 64.5 MB/s | 28.1 | 37.2-44.7 |
| `pipe` round trip | 247 us | 390 | 216-221 |
| `tcp` (loopback) | 15.4-15.6 MB/s | 10.1-10.6 | 8.3-11.4 |
| `spin` (all threads) | 89.5 k/s | 69.4 k | 75.2-86.7 k |

| 8 CPUs | nothing | core 1 busy | core 0 busy |
|---|---|---|---|
| `pool` | 303-317 | 194-197 | 212-269 |
| `fdcalls` | 59.3 k | 40.3 k | 66.2-80.0 k |
| `fsstat` | 47.2 k | 36.8 k | 43.4-46.7 k |
| `pipe` 4 KiB writes | 67.1 MB/s | 32.0 | 41.2-50.7 |
| `tcp` | 12.1-15.0 MB/s | 8.3-9.5 | 9.3-11.1 |

(core 0 busy: two boots, the ranges cover both.) Losing core 0 to a busy thread costs app work no
more than losing core 1 - mostly less: the thread kept on core 0 gets
less of it (100 k rounds/s against 160 k on core 1; 9-19 k during
`fdcalls`, whose descriptor creation and closes of files still go there).
App threads no longer need core 0. Loopback TCP drops either way (its
protocol work is `netd`'s, on core 0, but no more with core 0 busy than
with core 1): the network, the desktop, drivers and file I/O that misses
the cache are still core 0's.

### Scaling, 1 to 8 CPUs

The same benchmarks, nothing else running (one run each):

| CPUs | 1 | 2 | 4 | 8 |
|---|---|---|---|---|
| `fdcalls` (N threads, calls/s) | 186 k (1 thread) | 72 k | 55 k | 59 k |
| `fsstat` (lookups/s) | 44.9 k | 51.4 k | 47.3 k | 47.2 k |
| `pipe` 4 KiB writes | 48 MB/s | 89 | 65 | 67 |
| `pipe` round trip | 131 us | 253 | 247 | 241 |
| `tcp` (recv) | 10.6 MB/s | 10.8 | 15.4 | 12.1 |
| `spin` (all threads) | 51.6 k/s | 94.9 k | 89.5 k | 88.8 k |

`spin`: 1 -> 2 CPUs x1.84; past 2 the host's 2 cores are the limit, so
4 and 8 CPUs show the cost of more virtual CPUs than host cores, not the
kernel's scaling. `fdcalls` at 1 CPU is one thread with nobody to share
its process's descriptor lock; from 2 on, N threads of one process take
turns at it (`/proc/lockstat`: `fd_lock`). A round trip through a pipe is
faster on one core (no wake of another core). Scaling past 2 cores: see
"Scaling, 1 to 16 CPUs (KVM, a 16-core host)" below.

### A lock per pipe

Every pipe and socket pair in the system shared one spinlock
(`kernel/kfile.c` `g_lock`): two unrelated pipes on two cores waited for
each other. Now each pipe (or socket pair) has its own lock, shared by
its two ends and both directions, in one allocation with the directions
themselves (`struct kpair`: making a pipe takes one `kmalloc` instead of
three). The waiters still share one generation word (`g_gen`).

New `systest pipes N [MIB]`: N pipes at once, a writer and a reader
thread each, every byte checked. QEMU TCG, 2-core host, the build before
against this one, alternating boots, three each:

| | before (one lock) | a lock per pipe |
|---|---|---|
| 4 CPUs, 2 pipes | 41.8-63.3 MB/s | 42.9-64.3 |
| 4 CPUs, 4 pipes | 51.6-57.9 MB/s | 44.3-57.6 |
| 2 CPUs, 2 pipes | 42.5-68.9 MB/s | 60.1-70.9 |
| 2 CPUs, 4 pipes | 57.4-63.8 MB/s | 51.7-66.4 |
| `fdcalls`, 4 CPUs | 48-70 k calls/s | 70-89 k |
| `fdcalls`, 2 CPUs | 56-77 k calls/s | 68-80 k |
| ping-pong, 2 CPUs (12 runs) | median ~215 us | ~227 us |

Within the spread: on this host two pipes rarely took the lock at the
same moment. What changed is that no pipe waits for another's lock any
more (`/proc/lockstat` shows each pipe's lock separately).

Tried as well and held back: threads waiting on another core parked on
their own pipe's generation instead of the shared one (woken only by
their pipe). Several pipes at once went faster (4 CPUs, 4 pipes
56.6-70.6 MB/s), but the one-byte ping-pong slowed from ~245 to ~305 us
at 2 CPUs (12 runs each; the same lock with the shared word: ~250) -
with the shared word a thread is woken by its partner's read already,
just before the byte it waits for arrives.

### Cache lines two cores write

Per-core data kept as packed arrays (`x[SMP_MAX_CPUS]`) puts four to
sixteen cores' entries on one 64-byte line: each core writes only its
own, yet every write takes the line from the others. The per-core
arrays were gone through for ones written on a hot path:

| Array | Written | Now |
|---|---|---|
| `app.c` `g_vm_probe_at`, `g_vm_probe_calls`, `g_vm_exit_at` | every system call on a core other than 0 (the hypervisor-exit check) | `g_vmx[]`, a line per core |
| `app.c` `g_pipe_here`, `g_sock_here` (16 bytes a core) | every pipe / socket read or write done on its core | a line per core |
| `msi.c` `g_bh_here` (a byte a core) | every MSI interrupt with a bottom half | a line per core |
| `task.c` `g_rq`, `g_ap`; `kheap.c` `g_pc`; `idt.c` `g_percpu`; `app.c` `g_scstat` | every switch, allocation, call | already a line (or more) each |
| `idt.c` `g_tss` (104 bytes each) | `rsp0` when a core switches to an app thread | left: its size is the TSS limit; one store per switch |
| the rest (`g_core_busy`, `g_io_err_c`, `g_ap_miss`, `g_tlb_req`...) | by core 0's sampling, on errors, or written by one core for another (an IPI's request: shared by design) | left |

New `systest calls [MS]`: a thread per core makes the cheapest call
(`cpu_count`, answered on its own core) for 2 s. Before and after,
alternating boots, 3 each, two runs per boot (QEMU TCG, 2-core host):

| | before | after |
|---|---|---|
| 4 CPUs | 817-901 k calls/s | 890-993 k |
| 2 CPUs | 678-810 k calls/s | 738-869 k |
| `fdcalls`, pipe, ping-pong | | within the spread |

### Device interrupts: MSI and affinity (`irqaffinity`)

Device interrupts came through the 8259 (in the 64-bit kernel through the
local APIC's LINT0 or an I/O APIC input in ExtINT mode), which reaches
core 0 only. Now a PCI device with the MSI capability is told to write its
interrupt straight to one core's local APIC (`drivers/msi.c`: one vector
from 0x50-0x6F, physical destination, INTx off). The network cards of the
e1000 driver (e1000e, igb: not the 82540EM, which has no MSI), AHCI,
xHCI, virtio-net, virtio-blk and NVMe ask for it; one with MSI-X and no
MSI gets entry 0 of its MSI-X table (in one of its BARs), every other
entry masked. virtio then points its configuration changes and every
queue at vector 0 (and, legacy, finds its device configuration 4 bytes
on; its ISR is not used), NVMe stops using its INTMS/INTMC masks. A
device with neither, the local APIC off, or "nomsi" on the command line
keeps its line. The handler runs on the core the interrupt arrives
at (`msi_irq_handler`): these handlers only read and acknowledge their
device and wake a task (`net_irq_notify`, `io_wake`); AHCI's bits for its
task are set atomically. A wake from another core kicks core 0 when it is
halted, instead of leaving it until its next tick.

`irqaffinity` lists them and moves one (`irqaffinity 16 1`) or all
(`irqaffinity all 1`) to another core: one 32-bit write of the message
address (masked around it where the device can mask). They start spread
over the cores other than 0 (below; "irqcore0" on the command line keeps
them on core 0). `/proc/interrupts` shows them as `PCI-MSI`, with their core.

QEMU q35 (AHCI), e1000e, TCG on a 2-core host; `systest fetch` (16 MiB
down and up, three runs per boot), the build before (8259) against this
one with the card's interrupt on core 0 and on core 1:

| | 8259 (before) | MSI, core 0 | MSI, core 1 |
|---|---|---|---|
| 4 CPUs down | 19.7-27.9 MB/s | 24.6-27.5 | 19.4-27.2 |
| 4 CPUs up | 7.7-8.3 MB/s | 7.2-8.4 | 7.6-8.4 |
| 2 CPUs down | 26.6-28.2 MB/s | 19.7-27.7 | 21.5-27.5 |
| 2 CPUs up | 7.8-8.2 MB/s | 7.5-8.4 | 8.0-8.3 |
| the card's interrupts, time in handlers (4 CPUs) | 30,597, 261 ms on core 0 | 25,337, 127 ms on core 0 | 16,572, 184 ms on core 1 |
| (2 CPUs) | 30,919, 251 ms | 24,416, 127 ms | 17,086, 154 ms |

Throughput is the same within the spread either way: the protocol work
is `netd`'s on core 0, and the card's handlers were ~3% of core 0's time
(step 4). What changed is that time: an MSI on core 0 costs 5.0 us
instead of 8.5 (no 8259 to acknowledge), so core 0 spends half as long in
the card's interrupts; on core 1 it spends none, and core 1 9-11 us each
(the kick to core 0 included). So, as long as the protocol work stayed
netd's, they stayed on core 0 by default (now: below).
All selftest groups pass at 2 and 4 CPUs on the usual machine (no MSI
device there), and network, IPv6, pipes, cores and POSIX on q35 with both
devices' interrupts on core 1. `selftest disk` with a blank SATA disk on
q35 reads the same data twice correctly with the interrupt on either core;
its "other tasks run while it reads" check fails there, as it does on the
build before (every command finishes within its short spin). Real
hardware not tried: MSI is what Linux and Windows use on every PCIe
device, but this kernel never asked a real one for it before.

MSI-X, the same way (QEMU q35, TCG, 2-core host): virtio-net (modern),
`systest fetch` 16 MiB, two runs per setting, the settings in the order
core 1, 0, 1, 0 in one boot (the build before, INTx: eight runs in one
boot):

| virtio-net | INTx (before) | MSI-X, core 0 | MSI-X, core 1 |
|---|---|---|---|
| 4 CPUs down | 13.8-19.0 MB/s | 15.9-18.4 | 19.6-21.6 |
| 4 CPUs up | 7.0-8.1 MB/s | 7.8-8.2 | 7.3-7.8 |
| 2 CPUs down | 15.9-17.8 MB/s | 14.5-16.4 | 16.5-21.2 |
| 2 CPUs up | 7.1-8.1 MB/s | 7.0-8.0 | 7.4-7.7 |

Legacy virtio (i440fx, `disable-modern=on`), one run each: down 13.7 ->
21.7 MB/s at 4 CPUs and 14.6 -> 21.4 at 2 with the card's interrupt on core
1. Here moving it pays: downloads a fifth to a half faster, uploads the
same - unlike the e1000e above. Why this card and not that one is not
known yet (each interrupt costs core 1 more than core 0, 13-19 us against
5); it stays on core 0 by default until it is understood and seen on real
hardware. virtio-blk and NVMe read the same data correctly with their
interrupts on either core, xHCI enumerates a USB tablet. `selftest disk`'s
"other tasks run while it reads" check fails now and then on these QEMU
disks (1 of 3 runs on the build before, 1 of 3 on this one): not this
change. All selftest groups pass at 2 and 4 CPUs on the usual machine,
POSIX three times in a row, network, IPv6 and pipes.

### Received frames on the interrupt's core (bottom half), spread by default

With the interrupt on core 1, its handler only woke `netd` on core 0,
which then read the card's ring and ran IP and TCP: moving the interrupt
moved almost nothing. Now a network card whose rings and doorbell need no
other lock (`netdev_t.any_core`: e1000/e1000e/igb and virtio-net) gets a
bottom half (`msi_set_bh`): after the handler acknowledged the interrupt,
still on that core with interrupts off, `net_rx_here` takes the network
stack's lock if it is free (`net_trylock`), polls that card (up to 4
rounds), runs the protocol work and the TCP flush, and wakes the waiting
socket readers. It runs only when the core was interrupted in user mode or
while idle - never inside kernel code that may hold a lock it needs - and
a busy lock falls back to waking `netd` as before. A frame sent from
another core with nothing queued goes out there too (`eth_send`). `irqaffinity
bh off` turns it off; `/proc/stat`'s `netrx` line counts its runs, the
frames it handled, the busy-lock fallbacks and the frames sent off core 0.

Bottom half on against off, interrupt on core 1, alternating in one boot
(QEMU q35, TCG, 2-core host, `systest fetch` 16 MiB):

| | down, off | down, on | core 0 busy per pair of runs, off -> on |
|---|---|---|---|
| e1000e, 4 CPUs | 20.7-28.0 MB/s | 33.2-36.1 | ~300-370 -> 140-200 ticks |
| e1000e, 2 CPUs | 19.1-29.0 MB/s | 31.8-36.0 | 172-350 -> 173-183 |
| virtio-net, 4 CPUs | 18.8-22.1 MB/s | 19.1-24.7 | ~510-530 -> ~320-340 |
| virtio-net, 2 CPUs | 18.0-21.1 MB/s | 23.3-26.6 | 307-498 -> 318-326 |

Uploads the same either way (the sender's TCP work runs where the app
calls). The lock was busy for 10-37% of the runs (netd or another core in
the stack): those frames went to netd.

So MSI interrupts now start spread over the cores other than 0
(`1 + slot % (cores - 1)`; one core: core 0). The default against
everything on core 0 (`irqaffinity all 0`, which is the old behaviour:
no bottom half on core 0), 2 CPUs, three runs per boot, two boots each:

| | spread (new default) | all on core 0 |
|---|---|---|
| e1000e down | 27.5-34.2 MB/s | 19.8-27.9 |
| e1000e up | 6.9-8.4 MB/s | 7.2-8.3 |
| virtio-net down | 19.7-27.5 MB/s | 16.8-20.8 |
| virtio-net up | 6.7-7.6 MB/s | 6.3-8.1 |
| core 0 busy ticks per boot | 2,009-2,263 | 2,271-2,494 |
| frames handled off core 0 | 65,739-69,796 | 3 |

At 4 and 8 CPUs the card, the disk (NVMe, virtio-blk, AHCI) and xHCI land
on different cores; every selftest group, POSIX (x3), network, IPv6,
pipes and cores pass at 4 and 2 CPUs, the device groups also at 1 and 8
CPUs on q35 with e1000e + NVMe + xHCI and with virtio-net + virtio-blk
(`selftest disk`'s timing check fails as on the build before).

### x86-64-v1 (the baseline every 64-bit x86 has)

*Booted on a v1 processor.* QEMU's `-cpu Opteron_G1,-pni` (the first
AMD64, SSE3 taken off: `/proc/cpuinfo` lists `fpu ... cmov ... mmx fxsr
sse sse2 ... lm` and nothing newer - no SSE3, SSSE3, SSE4, POPCNT,
CMPXCHG16B, AVX). TCG raises #UD for an instruction whose CPUID bit is
off, so anything unguarded would crash. Passed: every group of
`selftest` at 4 and 2 CPUs, `selftest posix` three times in a row at
both, `selftest browser` (76), `browser libjsdom` (30: the LibJS worker,
whose UTF-8 code picks SIMD by CPUID), `net`, `ipv6`, `pipes`, `utf8`,
`zip`; `selftest avx` skips ("no AVX on this processor"). Not run: `browser
libjs` and `llvmpipe` (optional packages, not in the image).

*Scanned:* `tools/check_isa.py` disassembles ELF files and packages
(`.bpk`, `.bpk.z`: every 64-bit ELF in them) and lists instructions above
v1 by function. Of 66 shipped binaries, 52 have none; the kernel's are
`rdrand` (after CPUID, `kernel/random.c`) and `tzcnt` - GCC's `rep bsf`
for `__builtin_ctz`, which an older processor runs as `bsf`, the same
result. The others:

| Binary | Instructions | Why it is safe |
|---|---|---|
| `systest` | AVX (49) | `systest avx`, after CPUID and XGETBV |
| `gawk`, `git`, `neovim` | `tzcnt` only | `rep bsf`, as above |
| `coreutils` | AVX2, PCLMUL (87) | `cksum`'s CRC, chosen by CPUID at run time (upstream) |
| `git-remote-https` | AES-NI, PCLMUL | the TLS library's, chosen by CPUID |
| `libjsworker`, `libjsprobe` | SSSE3 to AVX2, POPCNT, LZCNT | simdutf, chosen by CPUID; libjsdom passed on v1 |
| `amethyst`, `music`, `mediaplayer`, `webmedia` | SSE3 to AVX2 | the codec library's, chosen by CPUID (not run on v1 here) |
| Mesa (`libOSMesa.so`, optional) | SSE4.1 to AVX2 in 1,042 functions | its own CPU detection (not run: not in the image) |

The stripped apps cannot be checked function by function; the media apps
and Mesa rest on their libraries' detection, not on a run here. Real
hardware (a pre-2008 64-bit processor) not tried.

### Scaling, 1 to 16 CPUs (KVM, a 16-core host)

The numbers above came from a 2-core host, where anything past 2 CPUs
measured the host. These are from a Ryzen 9 5950X (16 cores, 32
threads; Windows 11, WSL 2 Ubuntu 24.04, so KVM runs nested inside
Hyper-V), QEMU `-accel kvm -cpu host -m 2G`, one boot per column, each
benchmark run twice (the ranges); another developer's QEMU VMs shared
the host for part of the time. Build: this step's (below).

| CPUs | 1 | 2 | 4 | 8 | 16 |
|---|---|---|---|---|---|
| `spin` (a thread per CPU, rounds/s in all) | 247-252 k | 549-551 k | 1.16 M | 2.31 M | 4.67 M |
| `selftest heap` (`kmalloc`+`kfree` pairs/s, every core at once) | - | 64-107 M | 153-166 M | 311-313 M | 479-553 M |
| `fsstat` (a thread per CPU, `readdir` + `stat`, lookups/s) | 19.1-20.1 k | 38.4-38.6 k | 74.0-74.2 k | 112-117 k | 127-132 k |
| `pipes` (N pipes at once, MB/s in all) | 44-51 (2 pipes) | 221-224 (2) | 533-616 (4) | 945-1,040 (8) | 1,579-1,945 (8) |
| `calls` (a thread per CPU, `cpu_count`, calls/s) | 6.8 M | 13.8 M | 26.0-26.5 M | 52.7-53.1 M | 78-96 M |
| `fdcalls` (one process, a thread per CPU, calls/s) | 596-623 k | 468-546 k | 194-216 k | 219-228 k | 218-230 k |
| `pool` (N workers, rounds/s) | 1.90-1.93 k | 3.31-3.57 k | 2.68-2.76 k | 2.30-2.31 k | 1.44 k |
| `pipe` 4 KiB writes, one pipe (MB/s) | 72 | 280-302 | 479 | 436 | 425 |
| `pipe` round trip (us) | 212 | 137-142 | 89 | 94 | 88 |
| `tcp` loopback, `read` (MB/s) | 41.2-41.5 | 26.3-29.5 | 30.7-35.4 | 20.1-41.5 | 28.1-32.5 |
| `wakelat`, nothing busy (median wake, us) | 1,729 | 43-44 | 22 | 22 | 22 |

What scales: work that stays on its own core and in its own data -
`spin` x8.5 from 2 to 16 CPUs (x1.0 per thread), the kernel heap with
its per-core caches x5-8, independent pipes x7-9, file lookups through
the seqcount x3.4 (x5 per thread from 1 CPU at 16 threads: the folder
is one, its entries shared lines), and `calls` (the `calls` row: after
"A VM exit a millisecond, timed by the TSC" below - before it, 6.0,
8.7, 13.6, 16-20 and 22-23 M, x2.6 from 2 to 16 CPUs).

What does not scale, by design or known:
- `fdcalls`: N threads of one process making and closing descriptors
  take turns at that process's `fd_lock` (and descriptor creation and
  closing of files go to the boot core): flat from 4 CPUs on, and only
  3-4 cores ever busy. Linux's descriptor table has one lock per process
  too; separate processes do not share it.
- `pool`: N workers meet at one semaphore every round; more workers,
  more waiting.
- `tcp` loopback: one connection, its protocol work in `netd` on core 0.
- `pipe`: one pipe is one writer and one reader, so 2 cores at most.
- 1 CPU: wakes wait for the next 1 ms tick (`wakelat` 1.7 ms) - the
  same on every count where the core that should run the woken thread
  is busy; with an idle core the wake is 22-44 us.

Scaling past 16 CPUs, on several sockets (NUMA) or on bare metal was not
measured: the host has 16 cores, one socket, and the guest is nested.

### System calls on the boot core: no shared clock read (KVM)

KVM showed the boot core making system calls 100 times slower than the
others: `calls` at 1 CPU 59 k calls/s (17 us a call), against 1.3 M per
thread on the other cores. `app_syscall` read the shared clock twice a
call (`timer_counter()`: an HPET or ACPI PM timer read) only to decide
whether the thread should leave the boot core, and in a VM each such
read exits to the hypervisor - nested, to two of them. The other cores
had avoided it for this reason already (`vm_exit_now_and_then`). Both
stamps are now the TSC, which is enough for a hint: each is taken on the
core leaving or entering the call, the rate is measured against the
clock once, 10 ms after the first call (3,770 ticks per us here), and a
TSC that drifts only moves the 0.2 ms threshold. Nothing that keeps time
uses it.

KVM, the build before and this one, booted side by side, two runs or
more each:

| | before | after |
|---|---|---|
| 1 CPU: `calls` | 59.1-59.5 k/s | 6.00-6.07 M/s |
| 1 CPU: `fdcalls` | 54.2-54.9 k/s | 596-623 k/s |
| 1 CPU: `fsstat` | 15.5-15.6 k/s | 19.1-20.1 k/s |
| 1 CPU: `pipe` 4 KiB writes / round trip | 43 MB/s / 301 us | 72 MB/s / 212 us |
| 1 CPU: `pool` | 1.32-1.37 k/s | 1.90-1.93 k/s |
| 2 CPUs: `fdcalls` | 97-99 k/s | 468-546 k/s |
| 2 CPUs: `calls` | 2.62-2.63 M/s | 8.62-8.81 M/s |
| 2 CPUs: `pipe` 4 KiB writes | 132-136 MB/s | 280-302 MB/s |
| 2 CPUs: `pipe` round trip | 81-92 us (9 runs) | 136-144 us (12 runs) |
| 2 CPUs: `pool` | 3.70-4.04 k/s (8 runs) | 3.23-3.57 k/s (11 runs) |
| 8 CPUs: `calls` / `pipes` / `fdcalls` | 15.2 M / 926 MB/s / 194 k | 20.5 M / 1,040 MB/s / 228 k |
| 8 CPUs: `fsstat` (warm) | 109-113 k | 112-117 k |
| 16 CPUs: `calls` / `pipes` / `fdcalls` | 18.6 M / 1,428 MB/s / 206 k | 21.6 M / 1,579 MB/s / 230 k |
| 16 CPUs: `fsstat` | 125-131 k | 127-132 k |

The cost: at 2 CPUs a pipe round trip and `pool` got slower. Counted
(`/proc/syscalls` and the offloads, instrumented): offloads for time
are the same, but with the boot core's calls fast, the thread there
makes more of them in a row, is sent off after the third ("anywhere",
5,464 such offloads during `systest pipe` instead of 3,787) and
more often shares core 1 with the other end of the pipe. At 4 to 16
CPUs the round trip is the same as before (88-94 us), and at 1 CPU
faster. Real hardware reads the HPET in about 0.5-1 us, so there the
gain per call on the boot core is smaller; not measured.

Tests: `test_os_vm.py` 64-bit (selftest 362, posixtest 142, shelltest,
browser) and 32-bit (selftest 314, posixtest 103), 0 failed;
14 `selftest` groups (ring3, memory, limits, cores, clock, malloc,
syscall, heap, tlb, pipes, swap, time, utf8, zip) and posixtest (142)
at 1 and 4 CPUs under KVM, 0 failed. (The whole `selftest` under KVM:
see the next section.)

### The CD under KVM, and a VM exit a millisecond timed by the TSC

*The CD.* The whole `selftest` seemed to hang under KVM after its TCP
checks (`kcmd ran 95190 ms without letting others in`), on every build.
Sampling core 0's instruction pointer through QEMU's monitor showed it in
`atapi_read_blocks`: the next check (`the App Store's list...`) unpacks
the 66 built-in packages from the CD and hashes them, and the CD driver
read each 2 KiB sector with 1,024 `inw` instructions. Under KVM each is
an exit to the hypervisor (nested: to two), under TCG only a function
call, so the TCG runs never showed it. It now reads with `rep insw`
(as `drivers/ata.c` already did), which KVM takes a page at a time. The
whole `selftest` under KVM: did not finish (the check still running after
94 s); now 367 passed, 0 failed in 38.8 s at 2 CPUs, 40.5 s at 4, 49.9 s
at 16, the check holding core 0 at most ~2 s. Under TCG the same
(selftest 45.3 -> 45.7 s).

*`calls` past 2 CPUs.* Per thread, `calls` fell from 4.4 M at 2 CPUs to
1.4 M at 16. `vm_exit_now_and_then` makes a core running app code exit
to the hypervisor once a millisecond (VirtualBox on Hyper-V froze
without it), and to tell when a millisecond had passed it read the
shared clock every 32 calls - every ~30 us on a core making calls. QEMU
emulates the HPET in its own process, behind its one global lock: 16
cores reading it queued there. With the function switched off (an
experiment) `calls` was 14.5 M at 2 CPUs and 101 M at 16. Now, once the
TSC's rate is measured (the boot core's stamps, above), the TSC alone
says when a millisecond has passed; the clock is read every 4,096 calls
only in case the TSC stands still. The exits still come: 34,215 port
0x80 writes in a 2 s `calls` run at 16 CPUs (15 busy cores: ~1.1 per
core per ms), 2,694 at 2 CPUs (one busy core: ~1.3).

KVM, `calls` (3 runs each):

| CPUs | 1 | 2 | 4 | 8 | 16 |
|---|---|---|---|---|---|
| before | 6.0-6.1 M | 8.6-8.8 M | 13.5-13.7 M | 16.0-20.5 M | 21.6-23.0 M |
| after | 6.8 M | 13.8 M | 26.0-26.5 M | 52.7-53.1 M | 78-96 M |
| per thread after | 6.8 M | 6.9 M | 6.5-6.6 M | 6.6 M | 4.9-6.0 M |

What is left at 16 CPUs (78-96 against 101 M without the exits at all)
is the exits themselves: port 0x80 is QEMU's too, 16 k of them a second.

Tests: `test_os_vm.py` 64-bit (selftest 362, posixtest 142, shelltest,
browser) and 32-bit (selftest 314, posixtest 103), 0 failed; the whole
`selftest` (367) and posixtest (143) at 2, 4 and 16 CPUs under KVM,
0 failed.

Not measured yet (later steps add each with the change that needs it):
context-switch cost, cache-line contention.

### timer_ms from the tick: the desktop on a Hyper-V host (issue 56)

Issue 56: the ring-3 Start menu, the taskbar and the network menu slowed
to seconds per frame in VMware with 8 CPUs, after heavy apps had been
opened and closed. VMware Workstation and VirtualBox run on Hyper-V when
Hyper-V or WSL 2 is on in Windows, and each VM exit costs tens of
microseconds there. Reading the HPET or the ACPI PM timer is one exit. On
the boot core, where the desktop, the Start menu and the tray apps run,
the kernel read that clock:

| QEMU TCG, 4 CPUs, `-vga vmware`, a build that counts the reads | before | now |
|---|---|---|
| boot core's clock reads, idle desktop | 16,400/s | 9,500/s (1,000 of them the tick's) |
| the same, Start menu open | 16,600/s | 9,600/s |
| the same, the browser on a large page and 6 apps open | 57,600/s | 15,700/s |
| the same, those apps ended | 16,200/s | 9,500/s |

At 57,600 exits a second of tens of microseconds each, the clock alone
keeps the boot core busy.

Two thirds of the reads were `timer_ms()`, counted by caller with a
temporary counter (idle desktop, per second):
- the scheduler's sleeps and wake-ups: `task_yield` 2,900, `a_sleep`
  1,050, `task_sleep_ms` 810, `wake_expired` 540;
- the desktop's frame loop: about 525 each in `desk_refresh`,
  `gui_poll_body`, the two notification checks and `timer_ticks`;
- `breathe` 700 and `populate` 650.

The rest were `timer_counter()`: `switch_to` 2,800, the IPI handler 2,000.

`timer_ms()` now returns the time the 1 kHz tick read last
(`kernel/timer.c`: `tick_stamp`):
- The TSC is only the freshness check. The tick stores the TSC too, and
  the stored time is used only while the TSC says it is under 2 ms old.
  The TSC's rate is measured against the clock every second.
- An older stored time means the clock is read as before. That covers the
  tick being late, core 0 with interrupts off, a TSC not measured yet
  (and after a resume), and cores whose TSCs are not in step.
- `g_ms_hi` keeps the value from going back between cores and paths.
- Where a wait begins, `timer_ms_exact()` reads the clock (`task_sleep_ms`,
  `task_sleep_if`, the apps' sleep and wait). A wait still lasts at least
  what it asked, even though the stored time that ends it can be a tick
  behind. posixtest's "100 waits of 1 ms" check failed without this.

`timer_counter()` (nanoseconds: CPU time, `switch_to`, the IPI handler) still
reads the clock, and so does each wait's start; that is most of what is left.

Under QEMU the clock is cheap, so the Start menu's time there (Ctrl+T,
"notepad", Enter to Notepad's window: 0.4-0.8 s, before and after heavy
apps, with either build) does not show the problem; one earlier run
measured 1.8 s after the apps on the old build, and it did not happen
again. `tools/test_startmenu_load_vm.py` checks that it stays under twice
the first time. Not measured on VMware or on a Hyper-V host yet.

#### What still left the virtual machine (build-612, issue 56 again)

The lag was still there with only Settings open, then Files. Counted from
QEMU's traces (each device register read or written is an exit to the
host's own program, the dearest kind; 4 CPUs, `-M q35 -vga vmware`, an
installed system):

| exits a second | build-612 | now | with x2APIC |
|---|---|---|---|
| desktop, nothing open | 3,739 | 1,302 | 658 |
| Settings open | 10,001 | 1,271 | 608 |
| Settings and Files open | 5,324 | 1,564 | 625 |

(The last column leaves out what an x2APIC does through its MSRs: about 650
interrupts ended and 20 to 90 wake-ups sent. Those still exit, but the host
need not decode an instruction, and a wake-up is one exit, not three.)

- **The clock**: 150 HPET reads a second are left, of 1,900 to 4,800.
  `timer_ms_exact()` and `timer_passed()`, where every sleep begins and
  ends, use the TSC since the last tick (`timer_counter_near`). In a VM, or
  with an invariant TSC, a tick may be 32 ms late before the clock is read
  instead (2 ms before: a late tick made every caller read it, which made
  the next tick later), and only every 4th tick reads it.
- **The keyboard's port** (0x64): 800 looks a second for the desktop and
  the shells; every 4 ms is enough when nothing came for 50 ms.
- **x2APIC in a VM** where the host allows it without interrupt remapping:
  KVM, and VMware when its backdoor says so (`vmtools_x2apic`).
- **VMware's write tracing** is not in the table, for QEMU has none: the
  host watches the framebuffer's pages for writes, and each page written
  between two of its looks faults into it. A full-HD picture is over 2,000
  pages. The driver tells the host about every change anyway, so it turns
  that off (`SVGA_REG_TRACES`), as Linux does, and does not write the "new
  work" register while the host is still busy with the last one.
  `lsgpu` says how often it was told and whether tracing is off.
