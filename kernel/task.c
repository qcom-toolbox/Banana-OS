/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "task.h"
#include "spinlock.h"
#include "kwork.h"
#include "latency.h"
#include "idt.h"
#include "kstring.h"
#include "timer.h"
#include "terminal.h"
#include "kheap.h"
#include "smp.h"
#include "app.h"
#include "serial.h"
#include "paging.h"
#include "fpu.h"
#include "tlb.h"

#define KSTACK_GUARD (16u << 10)

/*
 * Real cooperative kernel threads, scheduled fairly.
 *
 * Each task owns its own stack. task_switch() (kernel/task_switch.asm) saves
 * the outgoing task's callee-saved registers on its own stack, records the
 * resulting esp, then loads esp for the incoming task and restores its
 * registers with a plain `ret`. Kernel code switches only where a task
 * calls task_yield()/task_sleep_ms() itself (app code is also switched
 * away from by the timer - kernel/app.c, app_preempt). When every task is
 * asleep the scheduler halts the CPU until the next interrupt.
 *
 * Which task runs next: the READY one that has had the least processor
 * time so far ("virtual run time"), counted with the shared monotonic counter,
 * weighted by its priority - the desktop's task counts its time at half rate, the
 * daemons (autosave, sshd...) at four times, so under load the desktop
 * gets twice a normal task's share and a daemon a quarter. A task that
 * wakes from a sleep (a key press, a timer, a packet) starts just ahead of
 * the others instead of at the back of a queue, so it runs at the next
 * switch: interactive tasks answer quickly even while others compute. A
 * task that slept is not credited the whole sleep, though - only a few
 * ms - so it cannot then hog the CPU to "catch up".
 *
 * CPU% and run times are real: measured with the shared monotonic counter
 * across each task's actual run spans; halted (idle) time is charged to no task.
 *
 * Shares come from nice values (-20 .. 19, the weights of Linux's CFS:
 * each step is ~1.25x). Long work gives way after a time slice that
 * shrinks as more tasks want the processor (16 ms shared, 2 to 8 ms
 * each), and as soon as a sleeping task wakes (after at least 1 ms):
 * app code is switched away from by the timer for that, kernel code
 * where it calls task_maybe_yield(). The other cores take app code by
 * the least weighted time used there, for a slice scaled by weight.
 */

typedef struct task {
    uintptr_t*   sp;                      /* saved stack pointer when not running */
    uintptr_t*   guard;                   /* the bottom of its stack: GUARD_WORDS of GUARD_MAGIC */
    uint32_t     pid;
    char         name[TASK_NAME_MAX];
    volatile task_state_t state;
    void         (*entry)(void);
    uint32_t     sleep_until_tick;        /* timer_ms() */
    uint64_t     run_start;               /* counter when it got the boot core */
    uint64_t     window_cyc;              /* boot-core time since the last cpu_pct sample */
    uint64_t     life_cyc;                /* ... for the task's life */
    volatile uint32_t away_window_us;     /* time on other cores (added by them), in microseconds */
    uint32_t     away_life_ms, away_life_us;  /* (_us: what is not yet a whole ms) */
    volatile uint32_t adding, added;      /* those changing these now, and how often it was done (task_cpu_us) */
    /* parked on another core: a wait (kernel/app.c, the SDK's semaphores and
     * condition variables) that sleeps there - no trip to the boot core */
    volatile int park_state;              /* PARK_* (under park_lk) */
    /* (checks: a thread in two queues, or run while a core is still on
     * its stack, would run on two stacks at once - a crash anywhere later,
     * issue 53; stopped where it happens instead, with its name) */
    volatile int queued;                  /* in a core's queue */
    volatile int on_ap;                   /* a core other than the boot core runs it, or is still on its stack */
    spinlock_t   park_lk;                 /* its park state: the parker, wakers, its core */
    volatile int* park_addr;              /* what it waits on */
    int          park_proc;               /* ... in this process (-1: the kernel's) */
    uint32_t     park_until;              /* when it is let go anyway (timer_ms) */
    uint32_t     park_timeout_at;         /* ... and when its own timeout is (if park_timed) */
    int          park_timed;
    volatile int park_result;             /* 0 woken, 1 its timeout passed, 2 only let go */
    uint32_t     cpu_pct;
    uint64_t     vruntime;                /* weighted cycles: who runs next */
    uint32_t     weight;                  /* from nice: 1024 at 0 */
    int          prio;
    int          nice, nice_set;          /* nice_set: chosen by the user (inherited by its threads) */
    int          base, unice;             /* its class's nice (task_set_priority), and the user's on top:
                                           * nice = base + unice once nice_set (unice: what setpriority sees) */
    uint64_t     switched_in;             /* counter when it last got the boot core */
    uint64_t     longest_cyc;             /* longest run without a switch */
    uint64_t     ready_tsc;               /* when it became ready (0: not waiting) */
    uint64_t     lat_sum_cyc, lat_max_cyc;
    uint32_t     lat_n, vcsw, icsw, kpreempts;
    uint64_t     here_cyc;                /* boot-core time since it last came there */
    uint32_t     ap_vr;                   /* weighted us of processor time, any core: whose turn for one */
    int          pinned;                  /* never runs on another core */
    uint64_t     aff;                     /* cores it may run app code on (bit c: core c); 0 any */
    int          no_kpreempt;             /* never preempted in kernel code (the desktop's task) */
    volatile int cpu;                     /* 0 boot core, n another core, -1 waiting for one */
    int          last_ap;                 /* the other core it last ran on (0 none): queued there first */
    volatile int came_home;               /* back from another core: vruntime caught up first */
    int          vt;                      /* terminal output target, restored on switch-in */
    int          background;              /* daemon: never reads the keyboard (task_set_background) */
    void*        stack_mem;               /* kmalloc'd stack (task_create_stack), or NULL */
    uintptr_t    stack_top;               /* bounds for panic diagnostics */
    uintptr_t    kguard;                  /* unmapped pages under that stack (64-bit), or 0 */
    uint32_t     fault_vec, fault_err;    /* a fault on another core, reported on the boot core */
    uintptr_t    fault_ip, fault_addr;
    kjmp_buf_t*  recover;                 /* where a crash in its own code goes (task_set_recover) */
    char         crash[112];              /* what the last one was */
    uint8_t      fpu[FPU_AREA] __attribute__((aligned(64)));   /* FPU/SSE/AVX registers while switched out (xsave: 64-byte aligned) */
    uintptr_t    cr3;                     /* running an app: its page tables (0: the kernel's) */
    const struct tlb_tag* tag;            /* ... and what the TLBs keep of them (kernel/tlb.c) */
    uintptr_t    rsp0;                    /* ... and the kernel stack ring 3 enters on (0: none) */
    uintptr_t    fs_base;                 /* ... and its thread pointer (TLS, 64-bit): task_set_fs */
    uint64_t     op_time;                 /* the time of the file operation it is in (task_op_time) */
    int          cwd;                     /* its current folder (fs/fs.c's index): inherited from its creator */
    const void*  fs_cred;                 /* whose rights its file operations have now (fs/fs.c; NULL: the kernel's) */
} task_t;

static task_t           g_tasks[TASK_MAX];
static int              g_count = 0;
static task_t* volatile g_current = NULL;   /* on the boot core */
static task_t           g_idle;             /* the boot core's idle loop (see task_offload) */
static uintptr_t        g_idle_stack[TASK_STACK_WORDS] __attribute__((aligned(16)));
static task_t*          g_prev;             /* switched away from: finish_switch() */
static uint64_t         g_min_vr;           /* the smallest vruntime of the runnable tasks */
static uint64_t         g_counter_per_ms = 1000000;

extern void task_switch(uintptr_t** old_sp_store, uintptr_t* new_sp);

static inline uintptr_t irq_save(void) {
    uintptr_t f;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(f) :: "memory");
    if (latency_enabled) latency_irq_begin(f);
    return f;
}
static inline void irq_restore(uintptr_t f) {
    if (latency_enabled) latency_irq_end(f);
    if (f & 0x200) __asm__ volatile("sti" ::: "memory");
}

static void set_name(char* dst, const char* src, int maxlen) {
    int i = 0;
    while (i < maxlen - 1 && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static int task_index(const task_t* t) {
    return (int)(t - g_tasks);
}

/* CFS's weights: nice 0 = 1024, each step ~1.25x */
static const uint32_t NICE_WEIGHT[40] = {
    88761, 71755, 56483, 46273, 36291, 29154, 23254, 18705, 14949, 11916,
     9548,  7620,  6100,  4904,  3906,  3121,  2501,  1991,  1586,  1277,
     1024,   820,   655,   526,   423,   335,   272,   215,   172,   137,
      110,    87,    70,    56,    45,    36,    29,    23,    18,    15,
};

static int nice_of(int prio) {
    return prio == TASK_PRIO_HIGH ? -3 : prio == TASK_PRIO_BACKGROUND ? 6 : 0;
}
static int prio_of(int nice) {
    return nice < 0 ? TASK_PRIO_HIGH : nice >= 5 ? TASK_PRIO_BACKGROUND : TASK_PRIO_NORMAL;
}
static void set_nice(task_t* t, int nice) {
    if (nice < TASK_NICE_MIN) nice = TASK_NICE_MIN;
    if (nice > TASK_NICE_MAX) nice = TASK_NICE_MAX;
    t->nice = nice;
    t->weight = NICE_WEIGHT[nice + 20];
    t->prio = prio_of(nice);
}

/* sleepers: the earliest deadline (wakeup preemption looks at it), and a
 * task_wake() that came from an interrupt */
static volatile uint32_t g_next_wake;
static volatile int      g_have_sleeper, g_wake_pending;
static int               g_nr_ready = 1;    /* runnable on the boot core at the last pick */
static int               g_involuntary;     /* the coming switch is a preemption */

/* Reached only if a task's entry function ever returns (it shouldn't). */
static void task_exit_stub(void) {
    for (;;) __asm__ volatile("hlt");
}

/* Every task has its own FPU/SSE/AVX registers (apps compute with float
 * and double, maybe AVX; the browser's JavaScript uses the x87): saved when
 * a task is switched out, restored when it comes back - kernel/fpu.c. */

/* ── tasks waiting for another core ──────────────────────────────── */

struct ap;
static void ap_switch_out_park(struct ap* a, task_t* t);
static volatile int g_boot_idle;   /* the boot core is halted with nothing of its own to run */
/* App threads waiting for a core: one queue per core, each with its own
 * lock and on its own cache line (there was one queue and one lock for all).
 * A thread goes to the core it last ran on when that one is free (its cache
 * is warm there), else to a free core, else to the shortest queue; a core
 * whose queue is empty takes one from the longest (stealing). Core 0 runs
 * the kernel: nothing is queued for it, it only steals when every other
 * core is busy (task_yield). */
typedef struct {
    volatile int lock;
    volatile int len;
    int          head;
    task_t*      q[TASK_MAX];
} __attribute__((aligned(64))) rq_t;
static rq_t g_rq[SMP_MAX_CPUS];

static void rq_lock(rq_t* r)   { while (__sync_lock_test_and_set(&r->lock, 1)) while (r->lock) __asm__ volatile("pause"); }
static void rq_unlock(rq_t* r) { __sync_lock_release(&r->lock); }
static int q_waiting(void);

typedef struct ap {
    uintptr_t*       idle_sp;     /* its loop's stack while a task runs */
    task_t* volatile task;
    volatile int     idle;        /* halted, waiting for work */
    volatile int     reason;      /* why the task stopped */
    volatile uint32_t since;      /* timer_ms() when the task got it */
    volatile int     used;        /* has run app code: 1, logged: 2 */
    struct task*     first;       /* the first task it ran */
    volatile uint32_t busy_us;    /* time running tasks since the last sysmon sample (us) */
    volatile uint32_t counted_us; /* the running task's time is in busy_us up to here */
    volatile uint32_t since_us;   /* when the task got it, in us (the time counted) */
} ap_t;

#define AP_REQUEUE 1              /* others are waiting: back into the queue */
#define AP_HOME    2              /* back to the boot core */
#define AP_PARK    3              /* waiting (task_park): parked until woken */

/* the shared counter in microseconds (32 bits: differences only) */
static uint32_t now_us(void) { return (uint32_t)(timer_counter_near() / 1000u); }
#define AP_SLICE_MS 20            /* a core's turn when more tasks than cores want one */
#define AP_HOME_MS  100           /* a thread the boot core may have work for (app_wants_home 1) goes home this often */
#define AP_HOME_MAX_MS 1000       /* ... and any thread at least this often, even with nothing for it */

/* Sent home by the tick (task_ipi), not by its own call: /proc/stat ap_home */
static volatile uint64_t g_ap_home_n;
uint64_t task_ap_home_count(void) { return g_ap_home_n; }

/* the thread on a core, running for ran ms: due back on the boot core? A
 * signal, a kill, End task: at once (app_wants_home 2 - the boot core's
 * tick looks every 5 ms and kicks the core). The focused terminal app's
 * main thread and a web page's app's threads: every AP_HOME_MS, as before
 * (Ctrl+C is read from the keyboard there; the page's CPU budget). Any
 * other: every AP_HOME_MAX_MS - the boot core has nothing for it */
static int ap_due_home(task_t* t, uint32_t ran) {
    if (ran >= AP_HOME_MAX_MS) return 1;
    int w = app_wants_home((int)t->pid);
    return w >= 2 || (w == 1 && ran >= AP_HOME_MS);
}

static ap_t g_ap[SMP_MAX_CPUS];
static volatile int g_sleep_pause;
static volatile int g_sleep_parked[SMP_MAX_CPUS];
static uint32_t g_core_pct[SMP_MAX_CPUS];   /* per core, from sysmon's last sample */
static uint64_t g_core_busy[SMP_MAX_CPUS];  /* per core: milliseconds it ran tasks, since boot (/proc/stat) */

/* The idle core to wake for queued work: best one whose hardware-thread
 * siblings are idle too (a whole physical core: Hyper-Threading siblings
 * share its execution units, so two busy threads on one core run slower
 * than on two), and on hybrid processors a performance core before an
 * efficient one. The boot core counts as busy (it runs the kernel). */
static int core_busy(int c) { return c == 0 || !g_ap[c].idle; }
int task_ap_idle(int cpu) { return cpu > 0 && cpu < SMP_MAX_CPUS && g_ap[cpu].idle; }
const char* task_core_name(int cpu) {
    task_t* t = cpu > 0 && cpu < SMP_MAX_CPUS ? g_ap[cpu].task : NULL;
    return t ? t->name : task_ap_idle(cpu) ? "at rest" : "in the kernel";
}
int task_core_waits(int cpu) { return cpu ? task_ap_idle(cpu) : *(task_t* volatile*)&g_current == &g_idle; }

/* may t run app code on core c (its affinity, sched_setaffinity)? */
static inline int aff_ok(const task_t* t, int c) { return !t->aff || ((t->aff >> c) & 1); }
/* t may run only on the boot core */
static inline int aff_boot_only(const task_t* t) { return t->aff == 1; }

static int pick_idle_core_for(const task_t* t) {
    if(g_sleep_pause)return -1;
    int best = -1, best_score = -1, n = cpu_count();
    for (int c = 1; c < n; c++) {
        if (!g_ap[c].idle || !aff_ok(t, c)) continue;
        const cpu_topo_t* tc = cpu_topo(c);
        int alone = 1;
        for (int s = 0; s < n; s++)
            if (s != c && cpu_topo(s)->phys == tc->phys && core_busy(s)) { alone = 0; break; }
        int score = (alone ? 4 : 0) + (tc->type != CPU_TYPE_EFF ? 2 : 0);
        if (score > best_score) { best_score = score; best = c; }
    }
    return best;
}

/* kernel work was shared out (kernel/kwork.c): up to max idle cores woken */
void task_kick_idle(int max) {
    int n = cpu_count(), me = cpu_id();
    for (int c = 1; c < n && max > 0; c++)
        if (c != me && g_ap[c].idle && !g_sleep_pause) { smp_send_ipi(c, SMP_VEC_KICK); max--; }
}

/* threads waiting in all the queues (a snapshot: each length on its own) */
static int q_waiting(void) {
    int n = 0, nc = cpu_count();
    for (int c = 1; c < nc; c++) n += g_rq[c].len;
    return n;
}

/* the other core with the most waiting (-1 none waiting) */
static int rq_longest(int not) {
    int best = -1, bl = 0, nc = cpu_count();
    for (int c = 1; c < nc; c++)
        if (c != not && g_rq[c].len > bl) { bl = g_rq[c].len; best = c; }
    return best;
}

static uint32_t g_ap_min_vr;
static void sched_bug(const char* what, const task_t* t) __attribute__((noreturn));
static void sched_bug(const char* what, const task_t* t) {
    static char msg[96];
    ksnprintf(msg, sizeof(msg), "scheduler: task %u (%s) %s", t->pid, t->name, what);
    kernel_panic(msg);
}

static void rq_add(int c, task_t* t) {
    rq_t* r = &g_rq[c];
    if (__sync_lock_test_and_set(&t->queued, 1)) sched_bug("queued twice", t);
    rq_lock(r);
    r->q[(r->head + r->len) % TASK_MAX] = t;
    r->len++;
    rq_unlock(r);
}

/* where a queued thread goes: see g_rq */
static int q_target(const task_t* t) {
    int nc = cpu_count();
    int last = t->last_ap;
    if (last > 0 && last < nc && g_ap[last].idle && aff_ok(t, last)) return last;
    int c = pick_idle_core_for(t);
    if (c > 0) return c;
    /* the shortest queue of a core it may use (its last one if as short) */
    int best = -1, bl = 0x7fffffff;
    if (last > 0 && last < nc && aff_ok(t, last)) { best = last; bl = g_rq[last].len; }
    for (int k = 1; k < nc; k++)
        if (aff_ok(t, k) && g_rq[k].len < bl) { bl = g_rq[k].len; best = k; }
    return best > 0 ? best : 1;
}

/* queued on core c, which is woken if idle (any core may call it) */
static void q_push_on(task_t* t, int c) {
    /* allowed only on the boot core: it goes there (as AP_HOME), never into
     * a queue no other core may take it from */
    if (aff_boot_only(t)) {
        t->cpu = 0;
        t->came_home = 1;
        __sync_synchronize();
        t->state = TASK_READY;
        smp_send_ipi(0, SMP_VEC_KICK);
        return;
    }
    /* one that was away a long time starts just behind the others, not
     * with all that time as credit */
    if ((int32_t)(g_ap_min_vr - 40000u - t->ap_vr) > 0) t->ap_vr = g_ap_min_vr - 40000u;
    uintptr_t f = irq_save();
    rq_add(c, t);
    if (g_ap[c].idle) { if (c != cpu_id()) smp_send_ipi(c, SMP_VEC_KICK); }
    else {
        /* its core is busy: another idle one steals it */
        int i = pick_idle_core_for(t);
        if (i > 0 && i != cpu_id()) smp_send_ipi(i, SMP_VEC_KICK);
        /* no other core free, but the boot core halted with nothing to do: it
         * takes the task (task_yield) - woken now, not at its next tick */
        else if (i <= 0 && g_boot_idle && cpu_id() != 0 && aff_ok(t, 0)) smp_send_ipi(0, SMP_VEC_KICK);
        /* every core busy: the one it is queued on looks now whether its
         * thread gives way (wake_preempt), not at the boot core's next scan */
        else if (i <= 0 && c != cpu_id()) smp_send_ipi(c, SMP_VEC_KICK);
    }
    irq_restore(f);
}
static void q_push(task_t* t) { q_push_on(t, q_target(t)); }

/* the task in core c's queue that has had the least (weighted) time on
 * the other cores - a heavy number cruncher does not keep a light thread
 * waiting - of those core `for` may run (affinity) */
static task_t* rq_take(int c, int for_cpu) {
    rq_t* r = &g_rq[c];
    if (!r->len) return NULL;
    rq_lock(r);
    task_t* t = NULL;
    if (r->len) {
        int best = -1;
        for (int k = 0; k < r->len; k++) {
            task_t* x = r->q[(r->head + k) % TASK_MAX];
            if (!aff_ok(x, for_cpu)) continue;
            if (best < 0 || (int32_t)(x->ap_vr - r->q[(r->head + best) % TASK_MAX]->ap_vr) < 0) best = k;
        }
        if (best < 0) { rq_unlock(r); return NULL; }
        t = r->q[(r->head + best) % TASK_MAX];
        t->queued = 0;
        for (int k = best; k > 0; k--)                     /* close the gap: the others keep their order */
            r->q[(r->head + k) % TASK_MAX] = r->q[(r->head + k - 1) % TASK_MAX];
        r->head = (r->head + 1) % TASK_MAX;
        r->len--;
    }
    rq_unlock(r);
    return t;
}

/* the next task for core `cpu`: its own queue, else one stolen from the
 * longest other queue (one lock held at a time) */
static task_t* q_pop(int cpu) {
    uintptr_t f = irq_save();
    task_t* t = cpu > 0 ? rq_take(cpu, cpu) : NULL;
    /* the longest other queue first; then any (its threads may all be kept
     * off this core) */
    int v = t ? -1 : rq_longest(cpu);
    if (v > 0) t = rq_take(v, cpu);
    for (int k = 1; !t && v >= 0 && k < cpu_count(); k++)
        if (k != cpu && k != v && g_rq[k].len) t = rq_take(k, cpu);
    if (t && (int32_t)(t->ap_vr - g_ap_min_vr) > 0) g_ap_min_vr = t->ap_vr;
    irq_restore(f);
    return t;
}

/* 1 if some waiting task has had less weighted time than vr */
static int q_any_less(uint32_t vr) {
    int nc = cpu_count();
    for (int c = 1; c < nc; c++) {
        rq_t* r = &g_rq[c];
        if (!r->len) continue;
        uintptr_t f = irq_save();
        rq_lock(r);
        int less = 0;
        for (int k = 0; k < r->len; k++)
            if ((int32_t)(r->q[(r->head + k) % TASK_MAX]->ap_vr - vr) < 0) { less = 1; break; }
        rq_unlock(r);
        irq_restore(f);
        if (less) return 1;
    }
    return 0;
}

/* a task's turn on another core: AP_SLICE_MS at nice 0, longer / shorter by weight */
static uint32_t ap_slice(const task_t* t) {
    uint32_t s = AP_SLICE_MS * t->weight / 1024u;
    return s < 10 ? 10 : s > 60 ? 60 : s;
}

/* Wake-up preemption: a thread woken while every core is busy waited for
 * a running one's turn to end (10-60 ms; systest wakelat: ~2 ms median,
 * 20+ ms at the 99th percentile). Now a running thread gives way once it
 * has run AP_WAKE_GRAN_MS and has had more (weighted) time than a waiting
 * one by as much again. 4 ms: 2 ms cut latency a little more but cost
 * systest pool up to a fifth at 4 cores; 4 ms kept pool at its old rate. */
#define AP_WAKE_GRAN_MS 4
static uint32_t now_us(void);
static int wake_preempt(const ap_t* a, const task_t* t, uint32_t ran) {
    if (ran < AP_WAKE_GRAN_MS) return 0;
    uint32_t cur = t->ap_vr + (now_us() - a->since_us) * 1024u / (t->weight ? t->weight : 1024u);
    return q_any_less(cur - AP_WAKE_GRAN_MS * 1000u);
}

/* queued threads core cpu may run (affinity: not every one) */
static int q_waiting_for(int cpu) {
    int n = 0, nc = cpu_count();
    for (int c = 1; c < nc; c++) {
        rq_t* r = &g_rq[c];
        for (int k = 0; k < r->len; k++) {        /* (a snapshot, unlocked: a hint) */
            task_t* x = r->q[(r->head + k) % TASK_MAX];
            if (x && aff_ok(x, cpu)) n++;
        }
    }
    return n;
}

static int idle_cores(void) {
    int n = 0;
    for (int c = 1; c < cpu_count(); c++) if (g_ap[c].idle) n++;
    return n;
}

/* ── waits that sleep on the core they were made on ──────────────────
 * An app thread that waits (kernel/app.c a_wait: the SDK's semaphores,
 * mutexes, condition variables, Java's park) used to go to the boot core
 * to sleep there; woken, it ran there until a free core took it again.
 * A renderer handing each core its rows every frame went through the boot
 * core twice per core per frame - the other cores sat at nearly 0%.
 * Now the thread parks: its core goes on with other work (or halts), and
 * task_unpark (wake, from any core) or task_wake (a kill, a signal) puts it
 * in the queue for a free core. A parked thread is let go every
 * PARK_SLICE_MS anyway (a spurious wakeup, which every waiter allows): it
 * comes back through the system call, which sends it to the boot core if
 * its app is being stopped or has a signal - nothing waits on it longer.
 * States: GOING (on its core still, switching out), PARKED (off its stack),
 * WOKEN (woken while GOING: its core queues it once it is off its stack). */
enum { PARK_NONE = 0, PARK_GOING, PARK_PARKED, PARK_WOKEN };
#define PARK_SLICE_MS 50

/* Each task's park state has its own lock (task_t.park_lk): a wake for one
 * address never waits for another's. (It was one lock for all, which every
 * park and wake on every core took.) A parker shows it is GOING before it
 * looks at the word for the last time, and a waker changes the word before
 * it looks for parkers - both with a full barrier between - so one of them
 * sees the other. */
static volatile int      g_nparked;          /* GOING + PARKED (atomic) */
static volatile uint32_t g_park_next;        /* the earliest park_until (may be early: a scan finds none) */
static void park_lock(task_t* t)   { spin_lock(&t->park_lk); }
static void park_unlock(task_t* t) { spin_unlock(&t->park_lk); }

/* (park lock held) t woken: 1 if the caller must queue it now */
static int park_release(task_t* t, int result) {
    t->park_result = result;
    __sync_fetch_and_sub(&g_nparked, 1);
    if (t->park_state == PARK_PARKED) { t->park_state = PARK_NONE; return 1; }
    t->park_state = PARK_WOKEN;             /* its core queues it once it is off its stack */
    return 0;
}

static void park_queue(task_t* t) {
    t->cpu = -1;
    q_push(t);
}

int task_park(volatile int* addr, volatile int* word, int proc, int expected, int timeout_ms) {
    int c = cpu_id();
    if (c <= 0 || c >= SMP_MAX_CPUS || g_sleep_pause) return -1;
    ap_t* a = &g_ap[c];
    task_t* t = a->task;
    if (!t) return -1;
    if (timeout_ms == 0) return *word != expected ? 0 : 1;
    uint32_t now = timer_ms();
    park_lock(t);
    t->park_addr = addr;
    t->park_proc = proc;
    t->park_timed = timeout_ms > 0;
    t->park_timeout_at = now + (uint32_t)(timeout_ms > 0 ? timeout_ms : 0);
    t->park_until = now + (t->park_timed && (uint32_t)timeout_ms < PARK_SLICE_MS ? (uint32_t)timeout_ms : PARK_SLICE_MS);
    t->park_result = 0;
    int was = __sync_fetch_and_add(&g_nparked, 1);
    t->park_state = PARK_GOING;
    /* (after GOING: park_tick either sees it, or this lands after its reset) */
    if (!was || (int32_t)(t->park_until - g_park_next) < 0) g_park_next = t->park_until;
    __sync_synchronize();                  /* (GOING seen before the word is read: a waker's change is seen, or it sees GOING) */
    if (*word != expected) {                /* (changed meanwhile: no sleep) */
        t->park_state = PARK_NONE;
        __sync_fetch_and_sub(&g_nparked, 1);
        park_unlock(t);
        return 0;
    }
    park_unlock(t);
    ap_switch_out_park(a, t);
    /* woken (here, or on another core - or the boot core, which runs queued
     * app threads when every core is busy) */
    return t->park_result;
}

int task_unpark(volatile int* addr, int proc, int count) {
    __sync_synchronize();                   /* (the caller's change to the word first: task_park) */
    if (!g_nparked || !addr) return 0;
    task_t* go[TASK_MAX];
    int n = 0, q = 0;
    uintptr_t f = irq_save();
    for (int i = 0; i < g_count && g_nparked; i++) {
        task_t* t = &g_tasks[i];
        if ((t->park_state != PARK_GOING && t->park_state != PARK_PARKED) || t->park_addr != addr) continue;
        park_lock(t);
        int hit = (t->park_state == PARK_GOING || t->park_state == PARK_PARKED) && t->park_addr == addr;
        int mine = t->park_proc == proc;
        if (hit && park_release(t, 0)) go[q++] = t;
        park_unlock(t);
        if (hit && mine && ++n >= count && count > 0) break;
    }
    for (int k = 0; k < q; k++) park_queue(go[k]);
    irq_restore(f);
    return n;
}

/* (task_wake: a kill, a signal - only let go: it looks at those itself) */
static void unpark_task(task_t* t) {
    if (!g_nparked) return;
    uintptr_t f = irq_save();
    park_lock(t);
    int go = (t->park_state == PARK_GOING || t->park_state == PARK_PARKED) && park_release(t, 2);
    park_unlock(t);
    if (go) park_queue(t);
    irq_restore(f);
}

/* the boot core's tick: timeouts and the PARK_SLICE_MS turns */
static void park_tick(void) {
    if (!g_nparked) return;
    uint32_t now = timer_ms();
    if ((int32_t)(now - g_park_next) < 0) return;
    task_t* go[TASK_MAX];
    int q = 0;
    uintptr_t f = irq_save();
    uint32_t next = now + PARK_SLICE_MS;
    g_park_next = next;                     /* (a park meanwhile may set it earlier) */
    __sync_synchronize();                   /* (then the states: a park whose time this overwrote is GOING by now) */
    for (int i = 0; i < g_count; i++) {
        task_t* t = &g_tasks[i];
        if (t->park_state != PARK_GOING && t->park_state != PARK_PARKED) continue;
        park_lock(t);
        if (t->park_state == PARK_GOING || t->park_state == PARK_PARKED) {
            if ((int32_t)(now - t->park_until) >= 0) {
                /* 1 its timeout passed; 2 only let go (its waiter looks again) */
                if (park_release(t, t->park_timed && (int32_t)(now - t->park_timeout_at) >= 0 ? 1 : 2)) go[q++] = t;
            } else if ((int32_t)(t->park_until - next) < 0) next = t->park_until;
        }
        park_unlock(t);
    }
    if ((int32_t)(next - g_park_next) < 0) g_park_next = next;
    for (int k = 0; k < q; k++) park_queue(go[k]);
    irq_restore(f);
}

int task_parked(int pid) {
    return pid >= 0 && pid < g_count && (g_tasks[pid].park_state == PARK_GOING || g_tasks[pid].park_state == PARK_PARKED);
}

/* ── the boot core's scheduler ───────────────────────────────────── */

/* between these, its times do not add up: whoever reads them on another core looks again */
static inline void times_begin(task_t* t) { __sync_fetch_and_add(&t->adding, 1); }
static inline void times_end(task_t* t)   { __sync_fetch_and_add(&t->added, 1); __sync_fetch_and_sub(&t->adding, 1); }

/* the time since it got the CPU: its statistics and its virtual run time */
static void account(task_t* t) {
    uint64_t now = timer_counter_near();
    uint64_t d = now - t->run_start;
    if (t == &g_idle) { t->run_start = now; return; }
    times_begin(t);
    t->run_start = now;
    t->life_cyc += d;
    times_end(t);
    t->window_cyc += d;
    t->here_cyc += d;
    t->vruntime += d * 1024u / t->weight;
    uint64_t per_us = g_counter_per_ms / 1000u ? g_counter_per_ms / 1000u : 1;
    t->ap_vr += (uint32_t)(d / per_us * 1024u / t->weight);
    uint64_t span = now - t->switched_in;
    if (t->switched_in && span > t->longest_cyc) t->longest_cyc = span;
}

/* a task that slept (or came back from another core) starts just ahead of
 * the others - a few ms of credit, not the whole time it was away */
static void catch_up(task_t* t) {
    uint64_t credit = 6u * g_counter_per_ms;
    uint64_t floor = g_min_vr > credit ? g_min_vr - credit : 0;
    if (t->vruntime < floor) t->vruntime = floor;
}

static void wake_expired(uint32_t now_ms) {
    g_wake_pending = 0;
    int sleepers = 0;
    uint32_t next = now_ms + 0x7FFFFFFFu;
    uint64_t tsc = 0;
    for (int i = 0; i < g_count; i++) {
        task_t* t = &g_tasks[i];
        if (t->state != TASK_SLEEPING) continue;
        if ((int32_t)(now_ms - t->sleep_until_tick) >= 0) {
            catch_up(t);
            if (!tsc) tsc = timer_counter_near();
            t->ready_tsc = tsc;
            t->state = TASK_READY;
        } else {
            sleepers++;
            if ((int32_t)(t->sleep_until_tick - next) < 0) next = t->sleep_until_tick;
        }
    }
    uintptr_t f = irq_save();               /* (a task_wake() from an interrupt meanwhile wins) */
    if (!g_wake_pending) { g_next_wake = next; g_have_sleeper = sleepers; }
    irq_restore(f);
}

/* The READY task with the least virtual run time other than cur (ties go
 * round robin after cur); cur itself only if nothing else is READY. */
static task_t* pick_next(task_t* cur) {
    task_t* best = NULL;
    uint64_t min_vr = ~0ull;
    int start = (cur == &g_idle || !cur) ? 0 : task_index(cur) + 1;
    int nr = 0;
    for (int k = 0; k < g_count; k++) {
        task_t* t = &g_tasks[(start + k) % g_count];
        if (t->state != TASK_READY && t->state != TASK_RUNNING) continue;
        nr++;
        if (t->came_home) { t->came_home = 0; t->here_cyc = 0; catch_up(t); }
        if (t->vruntime < min_vr) min_vr = t->vruntime;
        if (t->state != TASK_READY || t == cur) continue;
        if (!best || t->vruntime < best->vruntime) best = t;
    }
    if (min_vr != ~0ull && min_vr > g_min_vr) g_min_vr = min_vr;
    g_nr_ready = nr ? nr : 1;
    if (!best && cur && cur != &g_idle && cur->state == TASK_READY) best = cur;
    return best;
}

/* runs in the task switched to, right after the switch: the task just left
 * is now off its stack - one going to another core can be queued now */
static void finish_switch(void) {
    task_t* p = g_prev;
    g_prev = NULL;
    if (p && p->state == TASK_AWAY && p->cpu < 0) q_push(p);
}

/* back in a task after a switch - on the boot core, or on another one */
static void after_switch(task_t* self) {
    fpu_restore(self->fpu);
    if (cpu_id() != 0) return;
    finish_switch();
    self->run_start = timer_counter_near();
    self->switched_in = self->run_start;
    /* every task has its own idea of which terminal it writes to */
    terminal_vt_set_active(self->vt);
}

/* The bottom words of every stack hold a known pattern; a task that used
 * more stack than it has wrote over them. Found when it is switched away
 * from: the panic screen names it - a clear stop, rather than other
 * memory quietly overwritten (a hang, or a crash somewhere else later). */
extern char stack_bottom[];
#define GUARD_WORDS 16
#define GUARD_MAGIC ((uintptr_t)0x57AC6E4D57AC6E4Dull)

static void guard_set(task_t* t, uintptr_t* bottom) {
    t->guard = bottom;
    for (int i = 0; i < GUARD_WORDS; i++) bottom[i] = GUARD_MAGIC;
}

static void guard_check(task_t* t) {
    if (!t->guard) return;
    for (int i = 0; i < GUARD_WORDS; i++)
        if (t->guard[i] != GUARD_MAGIC) {
            static char msg[80];
            ksnprintf(msg, sizeof(msg), "stack overflow in task %u (%s)", t->pid, t->name);
            kernel_panic(msg);
        }
}

/* the page tables and the ring-3 entry stack of task t, on processor core
 * cpu (kernel/app.c: apps run on their own, kernel/uspace.c) */
static void enter_space(const task_t* t, int cpu) {
#ifdef __x86_64__
    if (t->rsp0) tss_set_rsp0(cpu, t->rsp0);
    /* (loaded again only if another space - or this one changed since:
     * what the TLB has of the kernel, and with PCIDs of the space, is kept) */
    tlb_load(t->cr3 ? t->cr3 : paging_kernel_cr3(), t->cr3 ? t->tag : NULL);
    /* its thread pointer (an app thread's TLS; the kernel does not use FS) */
    __asm__ volatile("wrmsr" :: "a"((uint32_t)t->fs_base), "d"((uint32_t)((uint64_t)t->fs_base >> 32)), "c"(0xC0000100u));
#else
    (void)cpu;
    if (t->rsp0) tss_set_rsp0(0, t->rsp0);
    tlb_load(t->cr3 ? t->cr3 : paging_kernel_cr3(), t->cr3 ? t->tag : NULL);
#endif
}

void task_set_user(uintptr_t cr3, const struct tlb_tag* tag, uintptr_t rsp0) {
    task_t* t = g_current;
    if (!t) return;
    t->cr3 = cr3;
    t->tag = tag;
    t->rsp0 = rsp0;
    enter_space(t, 0);
}

static task_t* calling_task(void);
void task_set_fs(uintptr_t base) {
    task_t* t = calling_task();             /* (on another core: the thread there) */
    if (!t) return;
    t->fs_base = base;
    if (cpu_id() == 0) { enter_space(t, 0); return; }
    __asm__ volatile("wrmsr" :: "a"((uint32_t)base), "d"((uint32_t)((uint64_t)base >> 32)), "c"(0xC0000100u));
}

/* task switches per core (/proc/stat ctxt): each core counts its own */
static struct { uint64_t n; } __attribute__((aligned(64))) g_ctxt[SMP_MAX_CPUS];
uint64_t task_ctxt_switches(void) {
    uint64_t s = 0;
    for (int c = 0; c < cpu_count() && c < SMP_MAX_CPUS; c++) s += g_ctxt[c].n;
    return s;
}

static void switch_to(task_t* cur, task_t* nxt) {
    g_ctxt[0].n++;
    if (nxt->on_ap) sched_bug("run on the boot core while another core has it", nxt);
    uint64_t now = timer_counter_near();
    int invol = g_involuntary;
    g_involuntary = 0;
    nxt->state = TASK_RUNNING;
    nxt->cpu = 0;
    nxt->run_start = now;
    if (nxt->ready_tsc) {                   /* how long it waited to run */
        uint64_t lat = now - nxt->ready_tsc;
        nxt->ready_tsc = 0;
        nxt->lat_sum_cyc += lat;
        nxt->lat_n++;
        if (lat > nxt->lat_max_cyc) nxt->lat_max_cyc = lat;
    }
    nxt->switched_in = now;                 /* (it offered the processor: a new run starts, switch or not) */
    if (nxt == cur) return;
    if (cur != &g_idle) {
        if (invol) cur->icsw++;
        else cur->vcsw++;
    }
    nxt->switched_in = now;
    /* a background command (or another window) running in between must
     * not leave its terminal selected for us */
    cur->vt = terminal_vt_get_active();
    g_current = nxt;
    g_prev = cur;
    guard_check(cur);
    fpu_save(cur->fpu);
#ifdef __x86_64__
    /* (the idle loop keeps the tables it finds, as another core's waiting
     * loop does - an app thread that went out to a core and comes back for
     * its next call finds them loaded) */
    if (nxt != &g_idle) enter_space(nxt, 0);
#else
    enter_space(nxt, 0);
#endif
    task_switch(&cur->sp, nxt->sp);
    after_switch(cur);
}

/* Landing pad for a freshly created task's first switch-in. task_switch()
 * reaches this via `ret`, so on entry esp already looks exactly like a
 * normal 0-argument call - no arguments need passing here. */
static void task_trampoline(void) {
    finish_switch();
    /* a fresh task starts with clean FPU/SSE/AVX registers - nothing of
     * the task that ran before it (fninit alone left the SSE ones) */
    fpu_reset();
    g_current->run_start = timer_counter_near();
    g_current->switched_in = g_current->run_start;
    terminal_vt_set_active(g_current->vt);
    __asm__ volatile("sti");
    g_current->entry();
    g_current->state = TASK_UNUSED;
    for (;;) task_yield();
}

/* a fake call frame so task_switch()'s epilogue (pop the callee-saved
 * registers; ret) lands in `to` as if it had just been called with zero
 * arguments, on the stack below top */
static uintptr_t* fake_frame(uintptr_t* sp, void (*to)(void)) {
#ifdef __x86_64__
    /* the flags (AC off), r15 r14 r13 r12 rbx rbp, then the return addresses;
     * the slot after `to`'s address sits at 8 mod 16, like after a call */
    sp -= 8;
    for (int i = 0; i < 6; i++) sp[i] = 0;
    sp[6] = (uintptr_t)to;                  /* task_switch's `ret` target */
    sp[7] = (uintptr_t)task_exit_stub;      /* `to`'s own `ret` target */
    *--sp = 2;                              /* (rflags with nothing set) */
#else
    sp -= 6;
    for (int i = 0; i < 4; i++) sp[i] = 0;  /* edi esi ebx ebp */
    sp[4] = (uintptr_t)to;
    sp[5] = (uintptr_t)task_exit_stub;
#endif
    return sp;
}

static void idle_entry(void) {
    for (;;) task_yield();
}


static int g_boot_cwd;                     /* the current folder before the tasks (task_cwd_slot) */
void task_init(const char* main_task_name) {
    for (int i = 0; i < TASK_MAX; i++) g_tasks[i].state = TASK_UNUSED;
    g_counter_per_ms = timer_counter_per_ms();

    task_t* t = &g_tasks[0];
    t->pid = 0;
    set_name(t->name, main_task_name, TASK_NAME_MAX);
    t->state = TASK_RUNNING;
    t->entry = NULL;
    t->sp = NULL;
    set_nice(t, nice_of(TASK_PRIO_HIGH));   /* the desktop and the main shell */
    t->pinned = 1;
    t->no_kpreempt = 1;                     /* (see task_kpreempt) */
    t->run_start = timer_counter_near();
    t->switched_in = t->run_start;
    t->stack_top = (uintptr_t)stack_bottom + 65536;
    t->cwd = g_boot_cwd;                    /* (where fs/fs.c put it before the tasks: $HOME) */
    guard_set(t, (uintptr_t*)stack_bottom);  /* the boot stack (boot/boot*.asm) */

    set_name(g_idle.name, "idle", TASK_NAME_MAX);
    g_idle.entry = idle_entry;
    g_idle.weight = 1024;
    g_idle.pinned = 1;
    g_idle.prio = TASK_PRIO_NORMAL;
    g_idle.sp = fake_frame(&g_idle_stack[TASK_STACK_WORDS], task_trampoline);
    g_idle.stack_top = (uintptr_t)(g_idle_stack + TASK_STACK_WORDS);
    guard_set(&g_idle, g_idle_stack);

    g_count = 1;
    g_current = t;
}

int task_create(const char* name, void (*entry)(void)) {
    return task_create_stack(name, entry, 0);
}

int task_create_stack(const char* name, void (*entry)(void), uint32_t stack_bytes) {
    /* a finished task's slot (apps run as tasks that end) is reused */
    task_t* t = NULL;
    for (int i = 1; i < g_count; i++) {
        if (g_tasks[i].state == TASK_UNUSED && &g_tasks[i] != g_current) { t = &g_tasks[i]; break; }
    }
    if (!t) {
        if (g_count >= TASK_MAX) return -1;
        t = &g_tasks[g_count];
        t->pid = (uint32_t)g_count;
        t->stack_mem = NULL;
        g_count++;
    }
    /* the old stack of a reused slot is free now: nothing runs on it */
    if (t->kguard) { paging_guard(t->kguard, KSTACK_GUARD, 0); t->kguard = 0; }
    if (t->stack_mem) { kfree(t->stack_mem); t->stack_mem = NULL; }
    set_name(t->name, name, TASK_NAME_MAX);
    t->entry = entry;
    t->sleep_until_tick = 0;
    t->window_cyc = 0;
    t->life_cyc = 0;
    t->away_window_us = 0;
    t->away_life_ms = t->away_life_us = 0;
    t->park_state = PARK_NONE;
    t->last_ap = 0;
    t->cpu_pct = 0;
    t->vt = 0;
    t->background = 0;
    t->recover = NULL;
    t->crash[0] = 0;
    /* a nice value the user chose is inherited (an app's threads) */
    t->cwd = g_current ? g_current->cwd : 0;          /* (a new task starts where its creator is) */
    t->fs_cred = NULL;                                /* (the kernel's rights: an app's call sets its own) */
    t->nice_set = g_current && g_current != &g_idle && g_current->nice_set;
    t->base = t->nice_set ? g_current->base : 0;
    t->unice = t->nice_set ? g_current->unice : 0;
    set_nice(t, t->nice_set ? g_current->nice : 0);
    t->switched_in = 0;
    t->longest_cyc = 0;
    t->ready_tsc = timer_counter_near();
    t->lat_sum_cyc = t->lat_max_cyc = 0;
    t->lat_n = t->vcsw = t->icsw = t->kpreempts = 0;
    t->ap_vr = 0;
    t->pinned = 0;
    t->aff = g_current && g_current != &g_idle ? g_current->aff : 0;   /* (an app's threads: its creator's) */
    t->no_kpreempt = 0;
    t->cpu = 0;
    t->came_home = 0;
    t->cr3 = 0;
    t->tag = NULL;
    t->rsp0 = 0;
    t->fs_base = 0;
    t->vruntime = g_min_vr;                 /* a new task starts level with the others */

    /* Keep stacks allocated on demand; large kernel tasks also get the
     * upstream guard pages underneath them (the browser's recovery path). */
    uint32_t minimum = TASK_STACK_WORDS * sizeof(uintptr_t);
    if (stack_bytes < minimum) stack_bytes = minimum;
    uint32_t extra = stack_bytes > minimum ? KSTACK_GUARD + 4096 : 0;
    uint8_t* mem = (uint8_t*)kmalloc(stack_bytes + extra + 16);
    if (!mem) { t->state = TASK_UNUSED; return -1; }
    t->stack_mem = mem;
    if (extra) {
        uintptr_t g = ((uintptr_t)mem + 4095) & ~(uintptr_t)4095;
        if (paging_guard(g, KSTACK_GUARD, 1)) t->kguard = g;
    }
    uintptr_t* sp = (uintptr_t*)(((uintptr_t)mem + stack_bytes + extra) & ~(uintptr_t)15);
    t->sp = fake_frame(sp, task_trampoline);
    t->stack_top = (uintptr_t)sp;
    guard_set(t, t->kguard ? (uintptr_t*)(t->kguard + KSTACK_GUARD) :
              (uintptr_t*)(((uintptr_t)mem + 15) & ~(uintptr_t)15));

    t->state = TASK_READY;
    return (int)t->pid;
}

void task_yield(void) {
    task_t* cur = g_current;
    account(cur);
    if (cur->state == TASK_RUNNING) { cur->state = TASK_READY; cur->ready_tsc = timer_counter_near(); }

    task_t* nxt;
    for (;;) {
        wake_expired(timer_ms());
        nxt = pick_next(cur);
        if (nxt) break;
        /* every core busy and app code waiting for one: run it here meanwhile */
        if (q_waiting_for(0) && !idle_cores()) {
            task_t* s = q_pop(0);
            if (s) { s->cpu = 0; s->came_home = 1; s->state = TASK_READY; continue; }
        }
        /* Every task is asleep: halt until the next interrupt (timer, a
         * device that task_wake()s a sleeper, or a core sending a task
         * back - or queuing one no other core is free for: q_push kicks
         * us while g_boot_idle) instead of spinning. Halted time is
         * charged to no task. */
        __asm__ volatile("cli" ::: "memory");
        g_boot_idle = 1;
        __sync_synchronize();
        if (q_waiting_for(0) && !idle_cores()) { g_boot_idle = 0; __asm__ volatile("sti" ::: "memory"); continue; }
        timer_idle();                       /* (sti; hlt: a kick after the check still wakes us) */
        g_boot_idle = 0;
    }
    switch_to(cur, nxt);
}

void task_sleep_ms(uint32_t ms) {
    if (ms == 0) ms = 1;
    uint32_t until = timer_ms_exact() + ms;
    g_current->sleep_until_tick = until;
    g_current->state = TASK_SLEEPING;
    uintptr_t f = irq_save();
    if (!g_have_sleeper || (int32_t)(until - g_next_wake) < 0) g_next_wake = until;
    g_have_sleeper = 1;
    irq_restore(f);
    /* task_yield() only picks READY tasks, and a sleeper only becomes
     * READY once its deadline passes (or task_wake()), so one call is
     * enough - no early-wakeup guard loop needed. */
    task_yield();
}

/* task_sleep_ms, unless *addr != expected: the check made once the task
 * is marked asleep - so a waker that changes the word, then calls
 * task_wake, either is seen here or finds it asleep (no wake is lost) */
void task_sleep_if(volatile int* addr, int expected, uint32_t ms) {
    if (ms == 0) ms = 1;
    uint32_t until = timer_ms_exact() + ms;
    uintptr_t f = irq_save();
    g_current->sleep_until_tick = until;
    g_current->state = TASK_SLEEPING;
    __sync_synchronize();
    if (*addr != expected) { g_current->state = TASK_RUNNING; irq_restore(f); return; }
    if (!g_have_sleeper || (int32_t)(until - g_next_wake) < 0) g_next_wake = until;
    g_have_sleeper = 1;
    irq_restore(f);
    task_yield();
}

int task_crash_context(char name[TASK_NAME_MAX], uintptr_t* bottom, uintptr_t* top) {
    int c = cpu_id();
    task_t* t = c > 0 && c < SMP_MAX_CPUS ? g_ap[c].task : g_current;
    *bottom = *top = 0;
    name[0] = 0;
    uintptr_t p = (uintptr_t)t, first = (uintptr_t)g_tasks;
    if (t != &g_idle && (p < first || p >= (uintptr_t)(g_tasks + TASK_MAX) || (p-first)%sizeof(task_t))) return -1;
    for (int i=0;i<TASK_NAME_MAX-1;i++) { name[i]=t->name[i]; if(!name[i])break; }
    name[TASK_NAME_MAX-1]=0;
    *bottom=(uintptr_t)t->guard+GUARD_WORDS*sizeof(uintptr_t);
    *top=t->stack_top;
#ifdef __x86_64__
    /* (an app's: a system call or a fault of its runs on that stack) */
    uintptr_t sp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    if (t->rsp0 && sp < t->rsp0 && t->rsp0 - sp < (128u << 10)) { *bottom = sp; *top = t->rsp0; }
#endif
    return (int)t->pid;
}

int task_ready(void) { return g_current != NULL; }

int task_current_pid(void) {
    /* on another core: the app task running there (a system call made there, kernel/app.c) */
    int c = cpu_id();
    if (c > 0 && c < SMP_MAX_CPUS) {
        task_t* t = g_ap[c].task;
        return t ? (int)t->pid : -1;
    }
    return g_current ? (int)g_current->pid : 0;
}

void task_wake(int pid) {
    /* Safe from IRQ context: only moves the deadline, and the scheduler
     * re-checks deadlines after every hlt. */
    if (pid < 0 || pid >= g_count) return;
    unpark_task(&g_tasks[pid]);
    if (g_tasks[pid].state == TASK_SLEEPING) {
        g_tasks[pid].sleep_until_tick = timer_ms();
        g_wake_pending = 1;                 /* (task_should_yield: someone woke) */
        /* (from another core - an MSI there: drivers/msi.c - core 0 may be halted) */
        if (cpu_id() != 0 && g_boot_idle) smp_send_ipi(0, SMP_VEC_KICK);
    }
}

int task_count(void) {
    return g_count;
}

void task_snapshot(task_info_t* out, int max_count) {
    int n = (g_count < max_count) ? g_count : max_count;
    uint64_t per_tick = g_counter_per_ms * 10u;  /* 100 Hz ticks */
    for (int i = 0; i < n; i++) {
        task_t* t = &g_tasks[i];
        out[i].pid = t->pid;
        set_name(out[i].name, t->name, TASK_NAME_MAX);
        out[i].state = t->state == TASK_AWAY && t->park_state == PARK_PARKED ? TASK_SLEEPING : t->state;
        out[i].cpu_pct = t->cpu_pct;
        out[i].ticks_total = (uint32_t)(t->life_cyc / per_tick) + t->away_life_ms / 10u;
        out[i].cpu = t->state == TASK_AWAY ? t->cpu : 0;
        out[i].prio = t->prio;
        out[i].nice = t->nice;
        out[i].weight = t->weight;
        out[i].vcsw = t->vcsw;
        out[i].icsw = t->icsw;
        out[i].kpreempts = t->kpreempts;
        uint64_t per_us = g_counter_per_ms / 1000u ? g_counter_per_ms / 1000u : 1;
        out[i].lat_avg_us = t->lat_n ? (uint32_t)(t->lat_sum_cyc / t->lat_n / per_us) : 0;
        out[i].lat_max_us = (uint32_t)(t->lat_max_cyc / per_us);
        out[i].longest_ms = (uint32_t)(t->longest_cyc / g_counter_per_ms);
    }
}

/* one task's state, the processor time it used (ms) and its share now (ps) */
int task_query(int pid, int* state, uint32_t* cpu_ms, uint32_t* cpu_pct) {
    uint64_t per_tick = g_counter_per_ms * 10u;
    for (int i = 0; i < g_count; i++) {
        task_t* t = &g_tasks[i];
        if ((int)t->pid != pid || t->state == TASK_UNUSED) continue;
        if (state) *state = t->state;
        if (cpu_ms) *cpu_ms = (uint32_t)(t->life_cyc / per_tick) * 10u + t->away_life_ms;
        if (cpu_pct) *cpu_pct = t->cpu_pct;
        return 0;
    }
    return -1;
}

uint64_t task_cpu_us(int pid) {
    uint64_t per_us = g_counter_per_ms / 1000u ? g_counter_per_ms / 1000u : 1;
    for (int i = 0; i < g_count; i++) {
        task_t* t = &g_tasks[i];
        if ((int)t->pid != pid || t->state == TASK_UNUSED) continue;
        uint64_t us = 0;
        for (int tries = 0; tries < 1000; tries++) {
            uint32_t was = t->added;
            int busy = t->adding != 0;
            __sync_synchronize();
            us = t->life_cyc / per_us + t->away_life_ms * 1000ull + t->away_life_us + t->away_window_us;
            if (t == g_current) us += (timer_counter_near() - t->run_start) / per_us;
            else for (int c = 1; c < cpu_count() && c < SMP_MAX_CPUS; c++) {
                if (g_ap[c].task != t) continue;
                uint32_t now = now_us(), since = g_ap[c].since_us;
                if ((int32_t)(now - since) > 0) us += now - since;
            }
            __sync_synchronize();
            if (!busy && !t->adding && t->added == was) break;
            __asm__ volatile("pause");
        }
        return us;
    }
    return 0;
}

const char* task_state_str(task_state_t s) {
    if (s == TASK_RUNNING)  return "running";
    if (s == TASK_READY)    return "ready";
    if (s == TASK_SLEEPING) return "sleep";
    if (s == TASK_AWAY)     return "core";
    return "unused";
}

/* ── sysmon: a real background thread ───────────────────────────────
 * Wakes on its own schedule (task_sleep_ms, not driven by top/shell) and
 * samples real per-task run time into cpu_pct. This is the same kind of
 * work a userspace `top`-feeding daemon does on a real OS: periodic
 * sampling, decoupled from whether anyone is currently looking at it. */
static void recompute_cpu_window(void) {
    /* Percent of wall-clock time since the last sample, so an idle
     * system shows mostly-0% tasks instead of shares that always sum
     * to 100%. Time on other cores counts too (a task can show up to
     * 100% of one core). */
    static uint32_t last_sample_ms = 0;
    uint32_t now = timer_ms();
    uint32_t total = now - last_sample_ms;
    last_sample_ms = now;
    if (total == 0) total = 1;
    uint32_t boot_ms = 0;
    for (int i = 0; i < g_count; i++) {
        task_t* t = &g_tasks[i];
        times_begin(t);
        uint32_t away_us = __sync_fetch_and_and(&t->away_window_us, 0);
        t->away_life_us += away_us;
        t->away_life_ms += t->away_life_us / 1000u;
        t->away_life_us %= 1000u;
        times_end(t);
        uint64_t per_us = g_counter_per_ms / 1000u ? g_counter_per_ms / 1000u : 1;
        uint32_t here_us = (uint32_t)(t->window_cyc / per_us);
        boot_ms += here_us / 1000u;
        t->window_cyc = 0;
        uint32_t pct = (uint32_t)(((uint64_t)here_us + away_us) / 10u / total);   /* (us * 100 / (total ms * 1000)) */
        t->cpu_pct = pct > 100 ? 100 : pct;
    }
    /* each core: the time it ran tasks (the boot core's idle loop and halts count as idle) */
    g_core_pct[0] = boot_ms * 100u / total > 100 ? 100 : boot_ms * 100u / total;
    g_core_busy[0] += boot_ms > total ? total : boot_ms;
    for (int c = 1; c < cpu_count() && c < SMP_MAX_CPUS; c++) {
        uint32_t us = __sync_fetch_and_and(&g_ap[c].busy_us, 0);
        if (g_ap[c].task) {                                    /* (still running one) */
            uint32_t to = now_us(), from = g_ap[c].counted_us;
            if ((int32_t)(to - from) > 0) { us += to - from; g_ap[c].counted_us = to; }
        }
        uint32_t ms = us / 1000u;
        g_core_pct[c] = ms * 100u / total > 100 ? 100 : ms * 100u / total;
        g_core_busy[c] += ms > total ? total : ms;
    }
}

uint64_t task_core_busy_ms(int cpu) {
    return cpu >= 0 && cpu < SMP_MAX_CPUS ? g_core_busy[cpu] : 0;
}

uint32_t task_core_pct(int cpu) {
    return cpu >= 0 && cpu < SMP_MAX_CPUS ? g_core_pct[cpu] : 0;
}

/* load average, as Linux counts it: tasks running or wanting a processor,
 * averaged every 5 s into exponentially decaying 1 / 5 / 15 minute
 * figures (fixed point, 11 bits) - here from 25 samples per 5 s */
static uint32_t g_load[3];                  /* x2048 */
static void sample_load(void) {
    static uint32_t sum, n;
    int run = 0;
    for (int i = 0; i < g_count; i++) {
        task_t* t = &g_tasks[i];
        if (t == g_current) continue;       /* (sysmon itself) */
        if (t->state == TASK_READY || t->state == TASK_RUNNING || (t->state == TASK_AWAY && t->park_state != PARK_PARKED)) run++;
    }
    sum += (uint32_t)run;
    if (++n < 25) return;
    uint32_t active = sum * 2048u / n;
    sum = n = 0;
    static const uint32_t E[3] = { 1884, 2014, 2037 };     /* 2048 * e^(-5 s / 1, 5, 15 min) */
    for (int k = 0; k < 3; k++) g_load[k] = (g_load[k] * E[k] + active * (2048u - E[k])) >> 11;
}

void task_loadavg(uint32_t out[3]) {
    for (int k = 0; k < 3; k++) out[k] = (g_load[k] * 100u + 1024u) >> 11;
}

/* a task that kept the processor long (a new record over 50 ms): logged */
static void report_long_runs(void) {
    static uint32_t reported[TASK_MAX];
    for (int i = 0; i < g_count; i++) {
        task_t* t = &g_tasks[i];
        uint32_t ms = (uint32_t)(t->longest_cyc / g_counter_per_ms);
        if (t->state == TASK_UNUSED || ms < 50 || ms <= reported[i] + reported[i] / 4) continue;
        reported[i] = ms;
        klog("sched: %s (task %d) ran %u ms without letting others in\n", t->name, i, ms);
    }
}

static void sysmon_entry(void) {
    task_set_background();
    for (;;) {
        recompute_cpu_window();
        sample_load();
        latency_poll();
        if (timer_ms() > 15000) report_long_runs();     /* (after the boot) */
        for (int c = 1; c < cpu_count(); c++)
            if (g_ap[c].used == 1) {
                g_ap[c].used = 2;
                klog("smp: core %d runs app code (first: %s)\n", c, g_ap[c].first->name);
            }
        task_sleep_ms(200);
    }
}

void task_start_sysmon(void) {
    task_create("sysmon", sysmon_entry);
}

void task_set_background(void) {
    g_current->background = 1;
    task_set_priority(TASK_PRIO_BACKGROUND);
}

int task_is_background(void) {
    return g_current ? g_current->background : 0;
}

void task_set_priority(int prio) {
    task_t* t = g_current;
    if (!t || t == &g_idle || prio < TASK_PRIO_HIGH || prio > TASK_PRIO_BACKGROUND) return;
    account(t);
    t->base = nice_of(prio);
    set_nice(t, t->nice_set ? t->base + t->unice : t->base);   /* (the user's choice stays, on top) */
}

/* the cores task pid may run app code on (sched_setaffinity): bit c is core
 * c; outside the cores there are: dropped; none left: -22. A thread on a
 * core it may no longer use is moved by that core's tick (kicked now) */
int task_set_affinity(int pid, uint64_t mask) {
    if (pid < 0 || pid >= g_count || g_tasks[pid].state == TASK_UNUSED) return -3;
    int nc = cpu_count();
    uint64_t all = nc >= 64 ? ~0ull : (1ull << nc) - 1;
    mask &= all;
    if (!mask) return -22;
    task_t* t = &g_tasks[pid];
    t->aff = mask == all ? 0 : mask;
    int c = t->cpu;
    if (c > 0 && c < nc && !aff_ok(t, c)) smp_send_ipi(c, SMP_VEC_KICK);
    return 0;
}

uint64_t task_get_affinity(int pid) {
    int nc = cpu_count();
    uint64_t all = nc >= 64 ? ~0ull : (1ull << nc) - 1;
    if (pid < 0 || pid >= g_count) return 0;
    return g_tasks[pid].aff ? g_tasks[pid].aff & all : all;
}

/* the calling task may not run app code on the boot core (app_syscall
 * sends it to another core after a call made here) */
int task_boot_barred(void) {
    task_t* t = g_current;
    return t && t != &g_idle && cpu_count() > 1 && !aff_ok(t, 0);
}

int task_set_nice(int pid, int nice) {
    if (pid < 0 || pid >= g_count) return -1;
    task_t* t = &g_tasks[pid];
    if (t->state == TASK_UNUSED) return -1;
    if (t == g_current) account(t);
    set_nice(t, nice);
    t->nice_set = 1;
    t->unice = t->nice - t->base;
    return 0;
}

int task_get_nice(int pid) {
    if (pid < 0 || pid >= g_count || g_tasks[pid].state == TASK_UNUSED) return 0;
    return g_tasks[pid].nice;
}

int task_set_unice(int pid, int unice) {
    if (pid < 0 || pid >= g_count) return -1;
    task_t* t = &g_tasks[pid];
    if (t->state == TASK_UNUSED) return -1;
    if (unice < TASK_NICE_MIN) unice = TASK_NICE_MIN;
    if (unice > TASK_NICE_MAX) unice = TASK_NICE_MAX;
    if (t == g_current) account(t);
    t->unice = unice;
    t->nice_set = 1;
    set_nice(t, t->base + unice);
    return 0;
}

int task_get_unice(int pid) {
    if (pid < 0 || pid >= g_count || g_tasks[pid].state == TASK_UNUSED) return 0;
    return g_tasks[pid].nice_set ? g_tasks[pid].unice : 0;
}

int task_should_yield(void) {
    task_t* t = g_current;
    if (!t || t == &g_idle) return 0;
    uint64_t ran = timer_counter_near() - t->run_start;
    /* the slice: 16 ms shared by the tasks that want the processor, 2 to 8 ms each */
    uint32_t slice = 16u / (uint32_t)g_nr_ready;
    if (slice < 2) slice = 2;
    if (slice > TASK_SLICE_MS) slice = TASK_SLICE_MS;
    if (ran >= (uint64_t)slice * g_counter_per_ms) return 1;
    if (ran < g_counter_per_ms) return 0;       /* at least 1 ms, or switching costs more than it gives */
    /* a sleeper's time has come (or a driver woke one) */
    return g_wake_pending || (g_have_sleeper && (int32_t)(timer_ms() - g_next_wake) >= 0);
}

extern char __kpreempt_start[], __kpreempt_end[];

void task_kpreempt(uintptr_t ip) {
    if (ip < (uintptr_t)__kpreempt_start || ip >= (uintptr_t)__kpreempt_end) return;
    if (cpu_id() != 0) return;
    task_t* t = g_current;
    if (!t || t == &g_idle || t->no_kpreempt || t->state != TASK_RUNNING) return;
    if (!task_should_yield()) return;
    /* (the interrupt was acknowledged: kernel/idt.c) - as task_maybe_yield
     * would here, with interrupts on as the interrupted code had them */
    __asm__ volatile("sti");
    g_involuntary = 1;
    t->kpreempts++;
    task_yield();
    __asm__ volatile("cli");
}

void task_maybe_yield(void) {
    if (task_should_yield()) {
        g_involuntary = 1;
        task_yield();
    }
}

/* ── other cores ─────────────────────────────────────────────────── */

void task_pin(void) {
    if (g_current) g_current->pinned = 1;
}

int task_offload(void) {
    task_t* cur = g_current;
    if (cpu_count() < 2 || cur == &g_idle || cur->pinned || cur->state != TASK_RUNNING) return 0;
    if (aff_boot_only(cur)) return 0;               /* (sched_setaffinity: this core only) */
    if (aff_ok(cur, 0) && idle_cores() <= q_waiting()) {
        /* no core free: the boot core takes turns with the other cores -
         * after its slice, it goes into the queue if a waiting task has
         * had less processor time (else the busy threads stuck here would
         * share one core while the others share the rest) */
        if (!q_waiting() || cur->here_cyc + (timer_counter_near() - cur->run_start) < (uint64_t)ap_slice(cur) * g_counter_per_ms) return 0;
        if (!q_any_less(cur->ap_vr)) return 0;
    }
    /* (interrupts stay on, as in task_yield: the task switched to expects them) */
    account(cur);
    cur->state = TASK_AWAY;
    cur->cpu = -1;                          /* queued by finish_switch(), once off its stack */
    wake_expired(timer_ms());
    task_t* nxt = pick_next(cur);
    switch_to(cur, nxt ? nxt : &g_idle);
    /* running again - on another core, or back on this one */
    return 1;
}

/* the task running on this core stops here (interrupts off) */
static void ap_switch_out(ap_t* a, task_t* t, int reason) {
    a->reason = reason;
    fpu_save(t->fpu);
    task_switch(&t->sp, a->idle_sp);
    after_switch(t);
}
static void ap_switch_out_park(struct ap* a, task_t* t) { ap_switch_out(a, t, AP_PARK); }

void task_ap_loop(int cpu) {
    ap_t* a = &g_ap[cpu];
    for (;;) {
        __asm__ volatile("cli");
        if(g_sleep_pause) {
            a->idle=1;__sync_synchronize();g_sleep_parked[cpu]=1;
            __asm__ volatile("sti; hlt; cli" ::: "memory");
            continue;
        }
        g_sleep_parked[cpu]=0;
        task_t* t = q_pop(cpu);
        if (!t) {
            /* nothing of the apps': the kernel's work, if it shared some
             * out (kernel/kwork.c) - not idle meanwhile, or app threads
             * would be sent here */
            if (kwork_pending()) {
                a->idle = 0;
                __sync_synchronize();
                kwork_run();
            }
            a->idle = 1;
            __sync_synchronize();
            /* "sti; hlt" is atomic: a kick sent after the queue check still wakes us.
             * (Only what this core may run keeps it awake: with a thread queued
             * that may not run here, it went round and round with interrupts off,
             * deaf to the others - and a fork waiting for its TLB waited for ever) */
            if (!q_waiting_for(cpu) && !kwork_pending()) __asm__ volatile("sti; hlt; cli" ::: "memory");
            continue;
        }
        a->idle = 0;
        a->since = timer_ms();
        a->since_us = now_us();
        a->counted_us = a->since_us;
        if (__sync_lock_test_and_set(&t->on_ap, 1)) sched_bug("started on two cores", t);
        t->cpu = cpu;
        t->last_ap = cpu;
        a->task = t;
        if (!a->used) { a->first = t; a->used = 1; }   /* sysmon logs it (the kernel is not ours here) */
        /* its page tables (forgotten first if the boot core changed them
         * since - guard pages: kernel/tlb.c) */
        enter_space(t, cpu);
        g_ctxt[cpu].n++;
        task_switch(&a->idle_sp, t->sp);
#ifndef __x86_64__
        enter_space(&g_idle, cpu);          /* the kernel's tables again: t's may go away */
#endif
        /* (64-bit: t's tables stay loaded while this core waits - a thread
         * coming back from a call on the boot core finds them, and what the
         * TLB has of them, still here: no reload (an emulator forgets its
         * whole TLB at every CR3 load). Before they go, uspace_destroy has
         * every core still on them load the kernel's: smp_space_gone) */
        /* t stopped: a system call, its turn ended, or a fault */
        uint32_t end = now_us();
        times_begin(t);
        a->task = NULL;
        __sync_fetch_and_add(&t->away_window_us, end - a->since_us);
        times_end(t);
        __sync_lock_release(&t->on_ap);     /* (off its stack: it may be queued again from here on) */
        t->ap_vr += (end - a->since_us) * 1024u / t->weight + 1;
        __sync_fetch_and_add(&a->busy_us, end - a->counted_us);
        if (a->reason == AP_REQUEUE) {
            /* its turn is over because others wait: it goes behind them in
             * the longest queue - this core then takes the one waiting
             * longest for time (its own queue, or stolen) */
            t->cpu = -1;
            int v = rq_longest(-1);
            q_push_on(t, v > 0 && aff_ok(t, v) ? v : aff_ok(t, cpu) ? cpu : q_target(t));
        } else if (a->reason == AP_PARK) {
            /* off its stack now: queued if a wake came meanwhile, else parked */
            t->cpu = -1;
            park_lock(t);
            int go = t->park_state == PARK_WOKEN;
            t->park_state = go ? PARK_NONE : PARK_PARKED;
            park_unlock(t);
            if (go) q_push(t);
        } else {
            t->cpu = 0;
            t->came_home = 1;
            __sync_synchronize();
            t->state = TASK_READY;          /* its context is saved: the boot core may run it */
            smp_send_ipi(0, SMP_VEC_KICK);
        }
    }
}

/* sched_yield on another core (interrupts off): if threads wait for a
 * core, this one goes behind them (as at the end of its turn); 1 if it
 * gave the core away (it runs again later, maybe elsewhere) */
int task_ap_yield(void) {
    int c = cpu_id();
    if (c <= 0 || c >= SMP_MAX_CPUS || !g_ap[c].task || g_sleep_pause || !q_waiting_for(c)) return 0;
    ap_switch_out(&g_ap[c], g_ap[c].task, AP_REQUEUE);
    return 1;
}

void task_ap_go_home(void) {
    int c = cpu_id();
    if (c <= 0 || c >= SMP_MAX_CPUS || !g_ap[c].task) return;
    ap_switch_out(&g_ap[c], g_ap[c].task, AP_HOME);
}

void task_ipi(void) {
    int c = cpu_id();
    if (c <= 0 || c >= SMP_MAX_CPUS) return;   /* the boot core: woken from hlt, nothing else */
    ap_t* a = &g_ap[c];
    task_t* t = a->task;
    if (!t) return;                         /* the idle loop looks at the queue itself */
    if(g_sleep_pause){ap_switch_out(a,t,AP_HOME);return;}
    uint32_t ran = timer_ms() - a->since;
    if (ap_due_home(t, ran)) { __sync_fetch_and_add(&g_ap_home_n, 1); ap_switch_out(a, t, AP_HOME); }
    else if (!aff_ok(t, c)) ap_switch_out(a, t, AP_REQUEUE);   /* (its affinity changed: q_push finds it a core) */
    else if (q_waiting_for(c) && (ran >= ap_slice(t) || wake_preempt(a, t, ran))) ap_switch_out(a, t, AP_REQUEUE);
}

void task_tell(int pid) {
    if (pid < 0 || pid >= g_count) return;
    const task_t* t = &g_tasks[pid];
    int me = cpu_id();
    if (me != 0 && t == g_current) { smp_send_ipi(0, SMP_VEC_KICK); return; }
    for (int c = 1; c < cpu_count() && c < SMP_MAX_CPUS; c++)
        if (c != me && g_ap[c].task == t) { smp_send_ipi(c, SMP_VEC_KICK); return; }
}

void task_smp_tick(void) {
    static uint32_t n;
    if (cpu_count() < 2) return;
    park_tick();
    if (++n % 5) return;
    uint32_t now = timer_ms();
    if (q_waiting())                        /* (an idle core that may run one of them: woken again) */
        for (int c = 1; c < cpu_count(); c++)
            if (g_ap[c].idle && q_waiting_for(c)) { smp_send_ipi(c, SMP_VEC_KICK); break; }
    for (int c = 1; c < cpu_count(); c++) {
        ap_t* a = &g_ap[c];
        if (!a->task) continue;
        uint32_t ran = now - a->since;
        task_t* t = a->task;
        if (!t) continue;
        if (ap_due_home(t, ran) || !aff_ok(t, c) || (q_waiting_for(c) && (ran >= ap_slice(t) || wake_preempt(a, t, ran)))) smp_send_ipi(c, SMP_VEC_KICK);
    }
}

int task_smp_pause(void) {
    g_sleep_pause=1;__sync_synchronize();
    for(int c=1;c<cpu_count();c++)smp_send_ipi(c,SMP_VEC_KICK);
    uint32_t start=timer_ms();
    for(;;) {
        int all=1;
        for(int c=1;c<cpu_count();c++)if(!g_sleep_parked[c])all=0;
        if(all)return 0;
        if(timer_ms()-start>1000){task_smp_unpause();return -1;}
        timer_idle();
    }
}
void task_smp_unpause(void) {
    g_current->run_start=timer_counter_near();g_current->switched_in=g_current->run_start;
    g_sleep_pause=0;__sync_synchronize();
    for(int c=1;c<cpu_count();c++){g_sleep_parked[c]=0;smp_send_ipi(c,SMP_VEC_KICK);}
}

/* the boot core takes over a task that faulted elsewhere: app_fault() stops the app */
static void ap_fault_landing(void) {
    finish_switch();
    fpu_reset();
    task_t* self = g_current;
    self->run_start = timer_counter_near();
    terminal_vt_set_active(self->vt);
    app_fault(self->fault_vec, self->fault_err, self->fault_ip, self->fault_addr);
    for (;;) task_yield();                  /* (app_fault does not return for an app) */
}

void task_ap_fault(uint32_t vector, uint32_t err, uintptr_t ip, uintptr_t addr) {
    int c = cpu_id();
    if (c <= 0 || c >= SMP_MAX_CPUS || vector == 2 || vector == 8 || vector == 18) return;
    ap_t* a = &g_ap[c];
    task_t* t = a->task;
    if (!t) return;
    /* where the task entered its app code: the kernel stack below that is free */
    uintptr_t ksp = app_fault_stack((int)t->pid);
    if (!ksp) return;
    t->fault_vec = vector;
    t->fault_err = err;
    t->fault_ip = ip;
    t->fault_addr = addr;
    t->sp = fake_frame((uintptr_t*)((ksp - 512) & ~(uintptr_t)15), ap_fault_landing);
    a->reason = AP_HOME;
    /* the faulting context is left behind: back to this core's loop */
    uintptr_t* dropped;
    task_switch(&dropped, a->idle_sp);
}

/* ── recovery from a crash in a kernel task's own code ── */
void task_set_recover(kjmp_buf_t* b) {
    if (g_current) g_current->recover = b;
}

const char* task_crash_msg(void) {
    return g_current ? g_current->crash : "";
}

void task_recover_fault(uint32_t vector, uint32_t err, uintptr_t ip, uintptr_t addr) {
    task_t* t = g_current;
    if (cpu_id() != 0 || !t || !t->recover || vector == 2 || vector == 8 || vector == 18) return;
    kjmp_buf_t* b = t->recover;
    t->recover = NULL;                      /* a crash while recovering: the system stops */
    ksnprintf(t->crash, sizeof(t->crash), "CPU exception %u at %p (address %p, error %x)",
              vector, (void*)ip, (void*)addr, err);
    klog("%s: crashed - %s - recovered\n", t->name, t->crash);
    /* in through an interrupt gate (interrupts off), maybe on the fault
     * stack: the task goes on on its own stack, as when it set b */
    __asm__ volatile("sti");
    kjmp_jump(b, 1);
}

/* the calling task's current folder (fs/fs.c): each task has its own - a
 * shell's cd does not move the others; before the scheduler runs, one for all */
/* the task calling: on another core, the app thread running there (a
 * call made there, kernel/app.c) - g_current is the boot core's */
static task_t* calling_task(void) {
    int c = cpu_id();
    if (c > 0 && c < SMP_MAX_CPUS && g_ap[c].task) return g_ap[c].task;
    return g_current;
}

uint64_t* task_op_time(void) {
    static uint64_t boot;
    task_t* t = calling_task();
    return t ? &t->op_time : &boot;
}

int* task_cwd_slot(void) {
    task_t* t = calling_task();
    return t ? &t->cwd : &g_boot_cwd;
}

/* the current folder of a task (/proc/PID/cwd); -1: no such task */
int task_cwd_of(int pid) {
    return pid >= 0 && pid < g_count && g_tasks[pid].state != TASK_UNUSED ? g_tasks[pid].cwd : -1;
}

int task_in_folder(int dir) {
    if (g_boot_cwd == dir) return 1;
    for (int i = 0; i < g_count; i++) if (g_tasks[i].cwd == dir && g_tasks[i].state != TASK_UNUSED) return 1;
    return 0;
}

/* (what cwd is then: fs/fs.c. Also for those whose folder was in this one) */
void task_folder_gone(int dir, int parent) {
    if (g_boot_cwd == dir) g_boot_cwd = 0;
    for (int i = 0; i < g_count; i++)
        if (g_tasks[i].cwd == dir || g_tasks[i].cwd == -2 - dir) g_tasks[i].cwd = parent < 0 ? -1 : -2 - parent;
}

/* the calling task's file rights (fs/fs.c, fs_cred_t*): set by an app's
 * file system calls for their duration, NULL - the kernel's - otherwise */
const void** task_cred_slot(void) {
    static const void* boot;
    task_t* t = calling_task();
    return t ? &t->fs_cred : &boot;
}

uintptr_t task_get_fs(void) { return g_current ? g_current->fs_base : 0; }
