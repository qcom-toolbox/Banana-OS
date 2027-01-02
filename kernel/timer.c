/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "timer.h"
#include "latency.h"
#include "types.h"
#include "idt.h"
#include "io.h"
#include "terminal.h"
#include "serial.h"
#include "task.h"
#include "gui.h"
#include "audio.h"
#include "../usb/uvc.h"
#include "splash.h"
#include "gpu.h"
#include "prof.h"
#include "smp.h"
#include "kstring.h"
#include "timer_math.h"

/* IRQ0 still wakes sleepers at 1 kHz. Elapsed time comes from a shared
 * hardware counter, not the CPU's TSC: even a hypervisor advertising an
 * invariant TSC can inherit a broken counter from its host. HPET is the
 * first choice, then the ACPI PM timer; IRQ counting is the last fallback.
 * HPET comparators/routing are untouched: the PIT/local APIC delivers IRQ0. */
#define PIT_CH0 0x40
#define PIT_CMD 0x43
#define PIT_HZ 1000
#define PIT_BASE 1193182u
static volatile uint32_t g_ms;
static volatile uint32_t* g_hpet;
static uint32_t g_period_fs, g_mask;
static uint16_t g_pm_port;
static int g_hpet64;
static uint64_t g_origin, g_ns_base;
/* Only IRQ0 writes the extension. Readers on every core use a sequence
 * counter, so a 24/32-bit rollover never exposes a torn 64-bit epoch. */
static volatile uint32_t g_seq, g_last;
static volatile uint64_t g_elapsed, g_irq_ns;

static uint32_t u32(const uint8_t* p) { uint32_t v; memcpy(&v,p,4); return v; }
static uint64_t u64(const uint8_t* p) { return u32(p) | (uint64_t)u32(p+4)<<32; }
static int table_ok(const uint8_t* p, unsigned minimum) {
    if (!p || (uintptr_t)p<4096 || (uint64_t)(uintptr_t)p>(1ull<<32)-36) return 0;
    unsigned n=u32(p+4);
    if(n<minimum || n>4096 || n>(1ull<<32)-(uintptr_t)p) return 0;
    uint8_t sum=0;for(unsigned i=0;i<n;i++)sum+=p[i];return !sum;
}
static uint64_t hpet_read(void) {
    if(!g_hpet64)return g_hpet[0xf0/4];
#ifdef __x86_64__
    uint64_t v=*(volatile uint64_t*)(g_hpet+0xf0/4);
    if(!timer_maybe_torn(v))return v;
#endif
    uint32_t hi,lo,again;
    do { hi=g_hpet[0xf4/4];lo=g_hpet[0xf0/4];again=g_hpet[0xf4/4]; } while(hi!=again);
    return (uint64_t)hi<<32 | lo;
}
static uint32_t narrow_read(void) { return g_hpet?(uint32_t)hpet_read():inl(g_pm_port); }
static int counter_moves(void) {
    uint32_t first=narrow_read();
    for(unsigned i=0;i<100000;i++)if(narrow_read()!=first)return 1;
    return 0;
}
static void choose_clock(void) {
    const uint8_t* h=acpi_find_table("HPET");
    if(table_ok(h,56) && h[40]==0 && !h[42]) {
        uint64_t address=u64(h+44);
        if(address>=4096 && address<=(1ull<<32)-0x400 && !(address&7)) {
            g_hpet=(volatile uint32_t*)(uintptr_t)address;
            uint32_t cap=g_hpet[0],old=g_hpet[0x10/4];g_period_fs=g_hpet[1];
            if((cap&0xff) && g_period_fs && g_period_fs<=100000000u) {
                g_hpet64=!!(cap&(1u<<13));g_hpet[0x10/4]=old|1;
                if(counter_moves()) { g_mask=0xffffffffu;return; }
                g_hpet[0x10/4]=old;
            }
            g_hpet=NULL;g_hpet64=0;
        }
    }
    const uint8_t* f=acpi_find_table("FACP");
    if(table_ok(f,116) && !(u32(f+112)&(1u<<20))) {
        uint64_t port=u32(f+76);
        if(u32(f+4)>=220 && f[208]==1 && f[209]>=32 && !f[210] && u64(f+212))port=u64(f+212);
        if(port && port<=65532 && f[91]>=4) {
            g_pm_port=(uint16_t)port;g_mask=u32(f+112)&(1u<<8)?0xffffffffu:0xffffffu;
            if(counter_moves())return;
            g_pm_port=0;
        }
    }
}
int timer_has_hardware_clock(void) { return g_hpet || g_pm_port; }
const char* timer_clock_source(void) {
    return g_hpet?(g_hpet64?"HPET 64-bit":"HPET 32-bit"):g_pm_port?"ACPI PM timer":"timer interrupts";
}
static void tick_forget(void);
static void clock_reset(uint64_t ns) {
    g_ns_base=ns;
    g_origin=g_hpet64?hpet_read():0;
    g_last=(g_hpet || g_pm_port)?narrow_read():0;
    g_elapsed=0;g_irq_ns=0;g_seq=0;
    tick_forget();      /* (after a resume: the TSC began again) */
}
uint64_t timer_counter(void) {
    if(g_hpet64)return g_ns_base+timer_hpet_ns(hpet_read()-g_origin,g_period_fs);
    uint32_t seq,last,raw;uint64_t elapsed;
    do {
        seq=__atomic_load_n(&g_seq,__ATOMIC_ACQUIRE);
        if(seq&1)continue;
        last=g_last;elapsed=(g_hpet || g_pm_port)?g_elapsed:g_irq_ns;
        raw=(g_hpet || g_pm_port)?narrow_read():last;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if(seq==__atomic_load_n(&g_seq,__ATOMIC_RELAXED))break;
    } while(1);
    if(!g_hpet && !g_pm_port)return g_ns_base+elapsed;
    elapsed+=timer_wrap_delta(raw,last,g_mask);
    return g_ns_base+(g_hpet?timer_hpet_ns(elapsed,g_period_fs):timer_pm_ns(elapsed));
}
uint64_t timer_counter_per_ms(void) { return 1000000ull; } /* nanoseconds */
uint32_t timer_irq_count(void) { return g_ms; }

/* timer_ms() without a clock read: each tick stores the time it read (ms)
 * and the TSC then. A clock read (HPET / PM timer) exits to the hypervisor
 * in a VM - on a Hyper-V host (VMware Workstation or VirtualBox with
 * Hyper-V or WSL 2 on) at tens of microseconds each - and an idle desktop
 * read it ~14,000 times a second on the boot core, nearly all for
 * timer_ms (the scheduler's sleeps and wake-ups, app sleeps, the desktop's
 * frame loop); busy, ~58,000: with the desktop, the Start menu and the
 * tray all on that core, they crawled (issue 56). The TSC only tells
 * whether the stored time is fresh (under 2 ms old, its rate measured
 * against the clock every second); an old one - the tick late, core 0's
 * interrupts off, a TSC not measured yet or not in step - and the clock is
 * read as before. A ms clock: at most a tick behind the clock read
 * (task_sleep_ms's floor already allowed a 1 ms sleep to be a fraction of
 * that). g_ms_hi keeps what every core is given from going back. */
static volatile uint32_t g_tick_ms, g_ms_hi;
static volatile uint64_t g_tick_tsc, g_tsc_per_ms;
static volatile uint64_t g_tick_ns;       /* ... in ns, for timer_counter_near (with g_tick_tsc under g_tick_seq) */
static volatile uint32_t g_tick_seq;
static uint64_t g_cal_tsc, g_cal_ns;
/* how old a tick may be, in ms, for the TSC to tell the time since: where it
 * runs at one rate whatever the processor does (it says so, or a VM), a tick
 * that is late - another core of the VM had its turn - costs no clock read,
 * which would make it later still */
static int g_tick_good = 2;
static void tsc_look(void) {
#ifdef __x86_64__
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    int vm = (c >> 31) & 1;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000u), "c"(0));
    if (a >= 0x80000007u) __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000007u), "c"(0));
    else d = 0;
    if (vm || (d & (1u << 8))) g_tick_good = 32;
#endif
}
static inline uint64_t tsc_read(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
/* (in the tick, after the clock was extended: its time then, read again only for the 64-bit HPET) */
static uint64_t tick_ns(void) {
    if (g_hpet64) return timer_counter();
    if (g_hpet) return g_ns_base + timer_hpet_ns(g_elapsed, g_period_fs);
    if (g_pm_port) return g_ns_base + timer_pm_ns(g_elapsed);
    return g_ns_base + g_irq_ns;
}
uint64_t timer_tsc_per_ms(void) { return g_tsc_per_ms; }
static void tick_forget(void) { g_tsc_per_ms = 0; g_tick_tsc = 0; g_cal_ns = 0; g_cal_tsc = 0; }
/* (read: the clock was, for this tick - else its time is told by the TSC) */
static void tick_stamp(int read) {
    uint64_t tsc = tsc_read(), ns;
    if (!read) ns = g_tick_ns + (tsc - g_tick_tsc) * 999023ull / g_tsc_per_ms;
    else { ns = tick_ns(); tsc = tsc_read(); }
    if (!read) { }
    else if (!g_cal_ns || tsc <= g_cal_tsc || ns <= g_cal_ns) { g_cal_ns = ns; g_cal_tsc = tsc; }
    else if (ns - g_cal_ns >= 1000000000ull) {           /* (the TSC's rate, again every second) */
        uint64_t per = (tsc - g_cal_tsc) / ((ns - g_cal_ns) / 1000000ull);
        g_tsc_per_ms = per;
        g_cal_ns = ns; g_cal_tsc = tsc;
    }
    __atomic_add_fetch(&g_tick_seq, 1, __ATOMIC_ACQ_REL);
    g_tick_ns = ns;
    g_tick_ms = (uint32_t)(ns / 1000000ull);
    __asm__ volatile("" ::: "memory");                   /* (the time before its TSC: one read fresh is fresh) */
    g_tick_tsc = tsc;
    __atomic_add_fetch(&g_tick_seq, 1, __ATOMIC_ACQ_REL);
}
/* timer_counter() without a clock read, for programs' clocks and files' dates:
 * the last tick's time and what the TSC says has gone by since, a 1024th less
 * (so the next tick, which reads the clock, is not behind it): at most some us
 * behind the clock. The clock itself when that tick is old or the TSC's rate
 * not known - and on a core whose TSC is not in step: each core compares the
 * two once a second. What was given never goes back, on any core. */
#ifdef __x86_64__
static int near_now(uint64_t tsc, uint64_t* out, uint64_t* since) {
    uint64_t per = g_tsc_per_ms, t0, ns;
    uint32_t s;
    do {
        while ((s = __atomic_load_n(&g_tick_seq, __ATOMIC_ACQUIRE)) & 1) __asm__ volatile("pause");
        t0 = g_tick_tsc;
        ns = g_tick_ns;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    } while (__atomic_load_n(&g_tick_seq, __ATOMIC_RELAXED) != s);
    /* (a tick between the reading of the TSC and here: that is its time) */
    uint64_t gone = tsc - t0;
    if ((int64_t)gone < 0 && (int64_t)gone > -(int64_t)(per / 16)) gone = 0;
    if (!per || !t0 || gone >= (uint64_t)g_tick_good * per) return 0;
    *since = gone * 1000000ull / per;
    *out = ns + gone * 999023ull / per;
    return 1;
}
static struct { uint64_t looked; int off; } __attribute__((aligned(64))) g_near_cpu[SMP_MAX_CPUS];
static volatile uint64_t g_near_hi;
uint64_t timer_counter_near(void) {
    enum { SLACK_NS = 25000 };      /* (and the 1024th left out of the time since the tick) */
    int c = cpu_id();
    uint64_t tsc = tsc_read(), per = g_tsc_per_ms, v = 0, before, after, since = 0;
    if (per && tsc - g_near_cpu[c].looked > 1000 * per) {
        int ok = near_now(tsc, &before, &since);
        v = timer_counter();
        ok = ok && before <= v && near_now(tsc_read(), &after, &since) && after + SLACK_NS + since / 1000 >= v;
        g_near_cpu[c].off = !ok;
        g_near_cpu[c].looked = tsc;
    } else if (!per || g_near_cpu[c].off || !near_now(tsc, &v, &since)) v = timer_counter();
    for (uint64_t hi = g_near_hi; ; ) {
        if (v <= hi) return hi;
        if (__atomic_compare_exchange_n(&g_near_hi, &hi, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return v;
    }
}
#else
uint64_t timer_counter_near(void) { return timer_counter(); }
#endif

/* The clock is read on every 4th tick only where the TSC can be trusted (and
 * the last tick was not long ago): in a VM that read is an exit to the host,
 * a thousand a second with nothing to do. */
static int tick_reads(void) {
    static uint32_t n;
    uint64_t per = g_tsc_per_ms, gone = tsc_read() - g_tick_tsc;
    return !(++n & 3) || g_tick_good <= 2 || !per || !g_tick_tsc || (!g_hpet && !g_hpet64 && !g_pm_port) || gone >= (uint64_t)g_tick_good * per;
}

static void timer_irq(void) {
    if (latency_enabled) latency_timer();
    int read = tick_reads();
    __atomic_add_fetch(&g_seq,1,__ATOMIC_ACQ_REL);
    if(read && !g_hpet64 && (g_hpet || g_pm_port)) {
        uint32_t now=narrow_read();g_elapsed+=timer_wrap_delta(now,g_last,g_mask);g_last=now;
    }
    g_irq_ns+=1000000ull;
    __atomic_add_fetch(&g_seq,1,__ATOMIC_RELEASE);
    tick_stamp(read);
    g_ms++;
    serial_kick();      /* drain the serial console's output queue */
    task_smp_tick();    /* app code on the other cores takes turns (kernel/task.c) */
    gui_cursor_tick();  /* the mouse pointer moves even while the desktop's task is busy */
    audio_tick();       /* the sound card's ring stays fed, whatever the tasks do */
    uvc_tick();         /* a webcam's packets taken and queued again (usb/uvc.c) */
    gpu_load_tick(g_ms);/* the GPU's busy bit sampled (only while Task Manager looks) */
    prof_tick(g_ms);    /* prof: the other cores looked at on this tick too */
    splash_tick();      /* the boot screen's dots */
}

void timer_init(void) {
    choose_clock();clock_reset(0);
    tsc_look();
    klog("clock: %s (shared across cores)\n",timer_clock_source());
    uint32_t divisor = PIT_BASE / PIT_HZ;
    outb(PIT_CMD, 0x34);                 /* channel 0, lo/hi byte, mode 2 */
    outb(PIT_CH0, (uint8_t)(divisor & 0xFF));
    outb(PIT_CH0, (uint8_t)((divisor >> 8) & 0xFF));
    g_ms = 0;
    irq_install(0, timer_irq);
}

static uint32_t ms_given(uint32_t v) {
    uint32_t hi = g_ms_hi;
    while ((int32_t)(v - hi) > 0) {
        if (__sync_bool_compare_and_swap(&g_ms_hi, hi, v)) return v;
        hi = g_ms_hi;
    }
    return hi;
}
uint32_t timer_ms(void) {
    uint64_t per = g_tsc_per_ms, t0 = g_tick_tsc;
    __asm__ volatile("" ::: "memory");
    uint32_t snap = g_tick_ms;
    if (per && tsc_read() - t0 < 2 * per) return ms_given(snap);
    return ms_given((uint32_t)(timer_counter_near() / 1000000ull));
}
/* (timer_counter_near: every sleep begins and ends here, over a thousand a
 * second on an idle desktop, and a clock read costs a VM exit - issue 56)
 * the time now, rounded up to the next whole ms: where a wait begins.
 * Rounded down, a 1 ms wait begun at x.9 ms ended at x+1, 0.1 ms on (100 of
 * them took 99 ms); rounded up its end is never earlier than asked, and
 * timer_ms (a tick behind at most) is what ends it. The shared clock
 * (ms_given) still gets the whole ms gone by, not the rounded-up one. */
int timer_passed(uint32_t end) {
    if ((int32_t)(timer_ms() - end) < 0) return 0;
    return (int32_t)((uint32_t)(timer_counter_near() / 1000000ull) - end) >= 0;
}

uint32_t timer_ms_exact(void) {
    uint64_t ns = timer_counter_near();
    uint32_t whole = (uint32_t)(ns / 1000000ull), v = ms_given(whole);
    return v == whole && ns % 1000000ull ? v + 1 : v;
}

/* The 1 kHz IRQ 0 from the HPET instead of the PIT ("legacy replacement":
 * its timer 0 on IRQ 0, the PIT's line cut off) - for boards whose PIT is
 * clock-gated (Intel's "8254 clock gating", the default on many boards since
 * ~2019): no PIT tick ever came and the first sleep (sti; hlt) never woke.
 * Linux does the same (hpet_enable, the HPET as the boot clockevent). The
 * counter is stopped for a moment while timer 0 is set (as hpet_set_periodic);
 * the clock loses those microseconds. */
static int g_hpet_tick;
static int hpet_tick_on(void) {
    if (!g_hpet || !(g_hpet[0] & (1u << 15))) return 0;       /* (no legacy replacement route) */
    uint32_t t0 = g_hpet[0x100/4];
    if (!(t0 & (1u << 4))) return 0;                           /* (timer 0 not periodic-capable) */
    uint32_t delta = 1000000000u / (g_period_fs / 1000u);      /* (one ms in counter ticks) */
    if (!delta) return 0;
    uint32_t cfg = g_hpet[0x10/4];
    g_hpet[0x10/4] = cfg & ~1u;                                /* counter stopped */
    uint32_t now = g_hpet[0xf0/4];
    g_hpet[0x100/4] = (t0 & ~((1u << 1) | (0x1Fu << 9) | (1u << 14))) |
                      (1u << 2) | (1u << 3) | (1u << 6) | (1u << 8);   /* edge, on, periodic, set value, 32-bit */
    g_hpet[0x108/4] = now + delta;
    g_hpet[0x108/4] = delta;
    g_hpet[0x10/4] = cfg | 1u | 2u;                            /* running, legacy replacement */
    g_hpet_tick = 1;
    return 1;
}

/* after sti: does IRQ 0 tick? if not (or "hpettick" asked), the HPET drives it */
void timer_check_tick(int force) {
    if (!force) {
        if (!g_hpet && !g_pm_port) return;                     /* (no other clock to tell) */
        uint32_t c0 = g_ms;
        uint64_t t0 = timer_counter();
        while (g_ms == c0 && timer_counter() - t0 < 50ull * 1000000ull) __asm__ volatile("pause");
        if (g_ms != c0) return;
    }
    if (hpet_tick_on()) {
        uint32_t c0 = g_ms;
        uint64_t t0 = timer_counter();
        while (g_ms - c0 < 3 && timer_counter() - t0 < 50ull * 1000000ull) __asm__ volatile("pause");
        klog("clock: %s - IRQ 0 from the HPET (legacy replacement): %s\n",
             force ? "asked for" : "no PIT tick in 50 ms (clock-gated)", g_ms - c0 >= 3 ? "ticks" : "no ticks either");
    } else klog("clock: no PIT tick in 50 ms, and no HPET timer able to replace it\n");
}

void timer_s3_resume(uint64_t before_ns) {
    if(g_hpet)g_hpet[0x10/4]|=1;
    clock_reset(before_ns);
    uint32_t divisor=PIT_BASE/PIT_HZ;
    outb(PIT_CMD,0x34);outb(PIT_CH0,(uint8_t)divisor);outb(PIT_CH0,(uint8_t)(divisor>>8));
    if(g_hpet_tick){g_hpet_tick=0;hpet_tick_on();}
}

uint32_t timer_ticks(void) {
    return timer_ms() / 10u;
}

void timer_poll(void) {
}

void timer_idle(void) {
    /* sti's one-instruction shadow makes "sti; hlt" atomic: an interrupt
     * can't sneak in between and leave us halted with nothing to wake us */
    __asm__ volatile("sti; hlt" ::: "memory");
}

void timer_sleep_ms(uint32_t ms) {
    terminal_flush();   /* whatever was printed before a blocking wait shows up */
    if (ms == 0) return;
    uint32_t start = timer_ms();
    while ((uint32_t)(timer_ms() - start) < ms) timer_idle();
}
