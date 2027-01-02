/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TASK_H
#define TASK_H

#include "types.h"

/* main shell + sysmon + the daemons + up to TERM_WIN_MAX (gui/gui.c)
 * per-window terminal shells + apps and their threads (kernel/app.c).
 * A task's stack is allocated when it is created, so a free slot costs
 * only its record. */
#define TASK_MAX         256
#define TASK_NAME_MAX    24
/* 16 KiB stack per created task, matching the boot stack (boot/boot.asm)
 * that task 0 already runs on: created tasks can now run a full shell
 * instance (gui/gui.c spawns one per GUI terminal window), which nests
 * shell_readline()/dispatch()/command call frames just as deep as the
 * main console shell does. The old 4 KiB was fine only while the sole
 * created task was sysmon's tiny sampling loop. */
#define TASK_STACK_WORDS 4096

typedef enum {
    TASK_UNUSED = 0,
    TASK_RUNNING,
    TASK_READY,
    TASK_SLEEPING,
    TASK_AWAY            /* running app code on another processor core (or waiting for one) */
} task_state_t;

typedef struct {
    uint32_t     pid;
    char         name[TASK_NAME_MAX];
    task_state_t state;
    uint32_t     cpu_pct;
    uint32_t     ticks_total;
    int          cpu;       /* the core it runs on (0 = the boot core), -1 waiting for one */
    int          prio;      /* TASK_PRIO_* (from nice: < 0 high, >= 5 background) */
    int          nice;      /* -20 (most CPU) .. 19 (least) */
    uint32_t     weight;    /* its share: 1024 at nice 0, x1.25 per step */
    uint32_t     vcsw;      /* switches: it gave the processor up (sleep, wait, yield) */
    uint32_t     icsw;      /* ... its time slice ended / a woken task took over */
    uint32_t     kpreempts; /* ... of those, preempted in kernel code (task_kpreempt) */
    uint32_t     lat_avg_us, lat_max_us;   /* from ready (woken) to running */
    uint32_t     longest_ms;               /* its longest run without letting others in */
} task_info_t;

/* How big a share of the boot core a task gets when several want it:
 * the desktop's task twice a normal one, daemons a quarter. These are
 * nice values -3, 0 and 6 (task_set_nice: any of -20 .. 19). */
#define TASK_PRIO_HIGH       0
#define TASK_PRIO_NORMAL     1
#define TASK_PRIO_BACKGROUND 2

#define TASK_NICE_MIN (-20)
#define TASK_NICE_MAX 19
/* nice value of task pid (`renice`, Task Manager): 0, or -1 (no such task) */
int  task_set_nice(int pid, int nice);
/* the cores task pid may run app code on (bit c: core c): 0, -3 no such
 * task, -22 none of the cores there are; get: the mask (every core: all set) */
int  task_set_affinity(int pid, uint64_t mask);
uint64_t task_get_affinity(int pid);
int  task_boot_barred(void);            /* the calling task is kept off the boot core */
int  task_get_nice(int pid);
/* the nice value a program sees (setpriority, /proc, ps): the user's, on
 * top of the class the system runs the task in (programs on a terminal run
 * 6 behind the desktop) - 0 until someone sets it; -20 .. 19. set: 0, -1 */
int  task_set_unice(int pid, int unice);
int  task_get_unice(int pid);
/* load averages over 1, 5 and 15 minutes (tasks wanting a processor), x100 */
void task_loadavg(uint32_t out[3]);

/* Turns the currently executing context (the boot stack) into task 0. */
void task_init(const char* main_task_name);

/* Spawns the real background stats-sampling thread ("sysmon"). */
void task_start_sysmon(void);

/* Creates a new cooperative kernel thread with its own 16 KiB stack.
 * `entry` takes no arguments and is expected to run forever, calling
 * task_yield()/task_sleep_ms() so other tasks get the CPU. */
int  task_create(const char* name, void (*entry)(void));  /* pid, or -1 if full */
/* Same, on a kmalloc'd stack of stack_bytes (the web browser and the PHP
 * pages of httpd run deeply recursive interpreters). */
int  task_create_stack(const char* name, void (*entry)(void), uint32_t stack_bytes);

/* Voluntarily gives up the CPU to the READY task that has had the least
 * of it (weighted by priority). If nothing else is READY, returns to the
 * caller immediately. */
void task_yield(void);

/* Long CPU work (page layout, scripts, TLS) calls this often: it gives up
 * the CPU only once the task has run for TASK_SLICE_MS, so it is cheap to
 * call in loops and keeps the desktop responsive. */
#define TASK_SLICE_MS 8
void task_maybe_yield(void);
/* 1 when the current task should let another run now: its time slice is
 * over (8 ms, less when many tasks want the processor), or - after at
 * least 1 ms - a sleeping task woke up (a key, a timer, a packet): the
 * woken one takes over at once instead of waiting for the slice. */
int  task_should_yield(void);

/* Kernel preemption. Most of the kernel switches tasks only where its code
 * calls task_yield / task_sleep_ms / task_maybe_yield (it was written for
 * that: shared structures are never seen half-updated). Some kernel code
 * is pure computation on what its caller handed it - image and zlib
 * decoding (stb_image), SVG drawing - and is linked between
 * __kpreempt_start and __kpreempt_end: a timer interrupt that lands there
 * switches tasks like one in app code (the slice is over, or a woken task
 * waits). Rules for that code: no mutable globals, nothing that waits; its
 * calls out (kmalloc, memcpy...) run unpreempted as before. The desktop's
 * task (task 0) is never preempted in kernel code: other tasks may change
 * the windows it is drawing only between its frames. */
void task_kpreempt(uintptr_t ip);       /* kernel/idt.c, every hardware interrupt */

/* the calling task runs an app (kernel/app.c, 64-bit): its page tables
 * and the kernel stack ring 3 enters on, loaded now and at every switch
 * back to it on any core, and what the TLBs keep of them (kernel/tlb.c);
 * (0, NULL, 0) when the app is done */
struct tlb_tag;
void task_set_user(uintptr_t cr3, const struct tlb_tag* tag, uintptr_t rsp0);
/* the calling task's FS base from now on (an app thread's TLS; 64-bit) */
void task_set_fs(uintptr_t base);
uintptr_t task_get_fs(void);              /* (fork: the calling thread's, for its child) */
/* the time (UTC, ns; 0: none) of the file operation the calling task is in: one
 * for all it dates, in the tables (fs/fs.c) and on the disk (fs/ext4.c) */
uint64_t* task_op_time(void);
/* the calling task's current folder (fs/fs.c), its own */
int  task_cwd_of(int pid);                /* a task's current folder (fs/fs.c's index), -1 */
int* task_cwd_slot(void);
/* is folder dir (fs/fs.c's index) some task's current one? */
int  task_in_folder(int dir);
/* folder dir, which was in parent, is no more: the tasks in it are in none now */
void task_folder_gone(int dir, int parent);
const void** task_cred_slot(void);

/* 1 once the scheduler runs (task_init): tasks may sleep */
int  task_ready(void);

/* Real sleep: marks the calling task SLEEPING and does not resume it
 * until at least `ms` milliseconds have passed (or task_wake()). */
void task_sleep_ms(uint32_t ms);
void task_sleep_if(volatile int* addr, int expected, uint32_t ms);   /* unless *addr changed: no lost wake */

/* Ends a task's sleep early (next scheduling pass). IRQ-safe: drivers
 * use it to wake whoever is waiting on their device. */
void task_wake(int pid);
int  task_current_pid(void);
/* Read-only panic snapshot; no scheduler/heap locks, no allocations. */
int task_crash_context(char name[TASK_NAME_MAX], uintptr_t* bottom, uintptr_t* top);

/* Marks the calling task as a daemon (sshd, httpd, ...): it has no
 * terminal of its own, so it never reads the keyboard and Ctrl+C never
 * interrupts it (net_interrupted() is 0) - that input belongs to the
 * shells. Daemons also get the background priority. */
void task_set_background(void);
int  task_is_background(void);
/* TASK_PRIO_* of the calling task */
void task_set_priority(int prio);

int  task_count(void);
void task_snapshot(task_info_t* out, int max_count);
/* task pid's state (task_state_t), processor time used (ms), share now (%): 0, -1 none */
int  task_query(int pid, int* state, uint32_t* cpu_ms, uint32_t* cpu_pct);
/* the processor time task pid has had since it began, on every core, in us (boot core) */
uint64_t task_cpu_us(int pid);
const char* task_state_str(task_state_t s);
/* how busy processor core `cpu` was over the last sysmon sample (0-100) */
uint32_t task_core_pct(int cpu);
/* ... and the milliseconds it ran tasks since boot (the rest: idle - /proc/stat) */
uint64_t task_core_busy_ms(int cpu);
uint64_t task_ctxt_switches(void);      /* task switches on every core since boot (/proc/stat) */
uint64_t task_ap_home_count(void);      /* app threads the tick sent back to the boot core (/proc/stat ap_home) */
/* kernel/app.c, from any core (the tick's interrupt too): what the boot
 * core has for task pid's app thread - 0 nothing, 1 a look now and then
 * (focused terminal app's main thread, web page app, not an app), 2 now
 * (signal, kill) */
int app_wants_home(int pid);

/* ── other processor cores (kernel/smp.c starts them) ───────────────
 * Kernel code only ever runs on the boot core: the kernel is written for
 * one processor. What runs on the others is app code - an app's main
 * thread or its threads (kernel/app.c), whose code touches only the app's
 * own memory. When such a task is interrupted in its own code on the boot
 * core, task_offload() hands it to an idle core; every system call it
 * makes there (and every fault) first brings it back to the boot core. */

/* app_preempt(): the current task is in app code - continue it on
 * another core if one is free. Returns 1 once it runs again (anywhere). */
int  task_offload(void);
/* the calling task never runs on another core (the desktop's own task) */
void task_pin(void);
/* on another core: the current task goes back to the boot core (system calls) */
void task_ap_go_home(void);
/* an IPI arrived (kernel/idt.c) */
void task_ipi(void);
/* a signal was sent to the task, or its end: the core it runs on, if it is
 * another one, looks now and not at the next tick */
void task_tell(int pid);
/* a CPU exception on another core: the app is stopped on the boot core
 * (returns only if no task was running there - a kernel bug, then) */
void task_ap_fault(uint32_t vector, uint32_t err, uintptr_t ip, uintptr_t addr);

/* ── a way back after a crash, for kernel tasks that handle what the
 * network sends (the browser's web engine) ── */
typedef struct { uintptr_t r[8]; } kjmp_buf_t;
int  kjmp_set(kjmp_buf_t* b) __attribute__((returns_twice));   /* 0, then 1 after a crash */
void kjmp_jump(kjmp_buf_t* b, int val) __attribute__((noreturn));
/* A CPU exception in the calling task's own code (not an app's) jumps back
 * to b - kjmp_set returns 1 there - instead of stopping the system. Once
 * used it is gone: set it again (a crash while recovering stops the system). */
void task_set_recover(kjmp_buf_t* b);
/* kernel/idt.c: a CPU exception outside apps - back to the task's recovery
 * point if it has one (then it does not return) */
void task_recover_fault(uint32_t vector, uint32_t err, uintptr_t ip, uintptr_t addr);
/* what the calling task's last crash was ("" if none) */
const char* task_crash_msg(void);
/* the boot core's timer, every millisecond */
void task_smp_tick(void);
/* An app thread's wait on another core sleeps there (kernel/app.c a_wait,
 * from a system call made there, interrupts off): while *addr == expected,
 * until task_unpark(addr) - from any core - or the timeout (-1: none).
 * 0 woken, 1 the timeout passed, 2 only let go (every PARK_SLICE_MS, and by
 * task_wake: the caller looks at the word and its signals again and parks again), -1 not here (the boot
 * core sleeps it instead). */
int  task_park(volatile int* addr, volatile int* word, int proc, int expected, int timeout_ms);   /* (word: addr as the kernel reaches it) */
int  task_unpark(volatile int* addr, int proc, int count);   /* how many of the process it woke (others' at the same address wake too, uncounted) */
int  task_parked(int pid);
int  task_ap_yield(void);   /* sched_yield on another core: behind the waiting threads, if any (1) */
/* Park app cores with their task contexts saved before platform suspend. */
int task_smp_pause(void);
void task_smp_unpause(void);
/* another core's loop (kernel/smp.c), interrupts off: never returns */
void task_ap_loop(int cpu) __attribute__((noreturn));

/* kernel/kwork.c: up to max idle cores woken for kernel work */
void task_kick_idle(int max);

/* another core halted in its idle loop (an interrupt there came from hlt:
 * no kernel lock held - drivers/msi.c runs bottom halves then) */
int task_ap_idle(int cpu);
/* the core has no task: what runs on it next loads its tables first (any core) */
/* what core cpu is at, for a message: its task's name, "at rest" or "in the kernel" */
const char* task_core_name(int cpu);
int task_core_waits(int cpu);

#endif
