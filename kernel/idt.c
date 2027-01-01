/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "latency.h"
#include "kheap.h"
#include "idt.h"
#include "prof.h"
#include "crash.h"
#include "types.h"
#include "fb.h"
#include "serial.h"
#include "app.h"
#include "kstring.h"
#include "smp.h"
#include "msi.h"
#include "task.h"
#include "timer.h"
#include "uspace.h"
#include "uaccess.h"
#include "spec.h"
#include "kpti.h"
#include "sysinfo.h"
#include "uvm.h"
#include "paging.h"

#ifdef __x86_64__
/* long mode: 16-byte gates with a 64-bit handler address */
struct idt_entry {
    uint16_t base_lo;
    uint16_t sel;
    uint8_t  ist;
    uint8_t  flags;
    uint16_t base_mid;
    uint32_t base_hi;
    uint32_t reserved;
} __attribute__((packed));

struct idt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

/* What kernel/isr64.asm pushes, low address -> high address: the 15
 * general registers, int_no/err_code from the stub, then the frame the
 * CPU pushes in long mode (always including rsp/ss). */
typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t int_no, err_code;
    uint64_t rip, cs, rflags, rsp, ss;
} registers_t;
#define REG_IP(r) ((r)->rip)
#else
struct idt_entry {
    uint16_t base_lo;
    uint16_t sel;
    uint8_t  always0;
    uint8_t  flags;
    uint16_t base_hi;
} __attribute__((packed));

struct idt_ptr {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));

/* Layout matches, low address -> high address, exactly what isr.asm pushes:
 * pushad (eax,ecx,edx,ebx,esp,ebp,esi,edi in *push* order -> edi ends up at
 * the lowest address), then ds/es/fs/gs, then int_no/err_code from the ISR
 * stub, then eip/cs/eflags pushed by the CPU itself, and the app's esp/ss
 * after them only when it came from ring 3 (cs & 3). Declared here
 * low-to-high to mirror memory order. */
typedef struct {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_unused, ebx, edx, ecx, eax;
    uint32_t int_no, err_code;
    uint32_t eip, cs, eflags;
    uint32_t useresp, ss;                 /* (ring 3 only) */
} registers_t;
#define REG_IP(r) ((r)->eip)
#endif

#ifdef __x86_64__
/* (a program's page tables have it even where they leave the kernel out: kernel/kpti.h) */
ENTRY_BSS
#endif
static struct idt_entry idt[256];
static struct idt_ptr   idtp;

/* The Multiboot2 spec guarantees a flat 32-bit code/data GDT is loaded,
 * but does NOT guarantee which selector values GRUB used for it - 0x08
 * is a common convention, not a promise. Read the CS we're actually
 * running with instead of assuming, so a fault handler doesn't itself
 * fault trying to load a guessed-wrong segment into a gate. */
/* (The 32-bit kernel loads its own GDT first, kernel/idt.c tss_init.) */
static uint16_t read_cs(void) {
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    return cs;
}

static void idt_set_gate(uint8_t num, uintptr_t base, uint16_t sel, uint8_t flags) {
    idt[num].base_lo = (uint16_t)(base & 0xFFFF);
    idt[num].sel     = sel;
    idt[num].flags   = flags;
#ifdef __x86_64__
    idt[num].ist      = 0;
    idt[num].base_mid = (uint16_t)((base >> 16) & 0xFFFF);
    idt[num].base_hi  = (uint32_t)((uint64_t)base >> 32);
    idt[num].reserved = 0;
#else
    idt[num].always0 = 0;
    idt[num].base_hi = (uint16_t)((base >> 16) & 0xFFFF);
#endif
}

extern void isr0(void);  extern void isr1(void);  extern void isr2(void);  extern void isr3(void);
extern void isr4(void);  extern void isr5(void);  extern void isr6(void);  extern void isr7(void);
extern void isr8(void);  extern void isr9(void);  extern void isr10(void); extern void isr11(void);
extern void isr12(void); extern void isr13(void); extern void isr14(void); extern void isr15(void);
extern void isr16(void); extern void isr17(void); extern void isr18(void); extern void isr19(void);
extern void isr20(void); extern void isr21(void); extern void isr22(void); extern void isr23(void);
extern void isr24(void); extern void isr25(void); extern void isr26(void); extern void isr27(void);
extern void isr28(void); extern void isr29(void); extern void isr30(void); extern void isr31(void);

static void (*const isr_stubs[32])(void) = {
    isr0,  isr1,  isr2,  isr3,  isr4,  isr5,  isr6,  isr7,
    isr8,  isr9,  isr10, isr11, isr12, isr13, isr14, isr15,
    isr16, isr17, isr18, isr19, isr20, isr21, isr22, isr23,
    isr24, isr25, isr26, isr27, isr28, isr29, isr30, isr31,
};

static const char* const exception_names[32] = {
    "Divide Error", "Debug", "NMI", "Breakpoint", "Overflow",
    "BOUND Range Exceeded", "Invalid Opcode", "Device Not Available",
    "Double Fault", "Coprocessor Segment Overrun", "Invalid TSS",
    "Segment Not Present", "Stack-Segment Fault", "General Protection Fault",
    "Page Fault", "Reserved", "x87 Floating-Point Exception", "Alignment Check",
    "Machine Check", "SIMD Floating-Point Exception", "Virtualization Exception",
    "Control Protection Exception", "Reserved", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved", "Hypervisor Injection", "VMM Communication Exception",
    "Security Exception", "Reserved",
};

/* Register capture stays beside the architecture-specific interrupt frame;
 * the shared renderer never needs to know the ISR assembly layout. */
void kernel_panic(const char* what) {
    if(crash_in_progress())crash_abort_nested();
    static crash_report_t reports[SMP_MAX_CPUS];
    int cpu=cpu_id();
    if(cpu<0 || cpu>=SMP_MAX_CPUS)cpu=0;
    crash_report_t* r=&reports[cpu];
    memset(r,0,sizeof(*r));
    r->ip=(uintptr_t)__builtin_return_address(0);
#ifdef __x86_64__
    __asm__ volatile("mov %%rsp,%0; mov %%rbp,%1; pushfq; pop %2":"=r"(r->sp),"=r"(r->bp),"=r"(r->flags));
#else
    __asm__ volatile("mov %%esp,%0; mov %%ebp,%1; pushfl; pop %2":"=r"(r->sp),"=r"(r->bp),"=r"(r->flags));
#endif
    uint16_t cs,ss;
    __asm__ volatile("mov %%cs,%0; mov %%ss,%1":"=r"(cs),"=r"(ss));
    r->cs=cs;r->ss=ss;
    kstrlcpy(r->reason,what?what:"Unspecified kernel check failure",sizeof(r->reason));
    crash_fatal(r);
}

static void fatal_exception(registers_t* regs) __attribute__((noreturn));
static void fatal_exception(registers_t* regs) {
    crash_report_t r;
    memset(&r,0,sizeof(r));
    r.exception=1;r.vector=(uint32_t)regs->int_no;r.error=(uint32_t)regs->err_code;
    r.ip=(uintptr_t)REG_IP(regs);r.cs=(uintptr_t)regs->cs;
    kstrlcpy(r.reason,r.vector<32?exception_names[r.vector]:"Unknown CPU exception",sizeof(r.reason));
#ifdef __x86_64__
    r.sp=regs->rsp;r.bp=regs->rbp;r.flags=regs->rflags;r.ss=regs->ss;
    uintptr_t values[]={regs->rax,regs->rbx,regs->rcx,regs->rdx,regs->rsi,regs->rdi,regs->rbp,
        regs->r8,regs->r9,regs->r10,regs->r11,regs->r12,regs->r13,regs->r14,regs->r15};
#else
    /* Ring 0 -> ring 0: the CPU did not push ESP/SS. The pre-interrupt
     * stack pointer is the byte after EFLAGS, not pushad's saved ESP. */
    r.bp=regs->ebp;r.flags=regs->eflags;
    if(regs->cs&3){r.sp=regs->useresp;r.ss=regs->ss;}
    else{r.sp=(uintptr_t)&regs->useresp;uint16_t ss;__asm__ volatile("mov %%ss,%0":"=r"(ss));r.ss=ss;}
    uintptr_t values[]={regs->eax,regs->ebx,regs->ecx,regs->edx,regs->esi,regs->edi,regs->ebp};
#endif
    memcpy(r.reg,values,sizeof(values));
    crash_fatal(&r);
}

extern char __ktext_end[];                             /* boot/linker64.ld */

#ifdef __x86_64__
/* A page fault of the kernel's own code on a program's memory it had no
 * window open on (SMAP), or that it tried to run (SMEP): 1, a bug - said,
 * then treated as any bad pointer in a system call; 0: something else.
 * With "smaplog" on the kernel's command line, 2: the access is noted, once
 * for each place, and goes on - to find what still needs a window. */
#define TRESPASS_MAX 256
static struct { uintptr_t ip, from; } g_trespass[TRESPASS_MAX];
static int g_ntrespass, g_smaplog = -1;
const char* prof_ksym(uintptr_t ip, uint32_t* off);    /* kernel/prof.c */

/* one such access on purpose (selftest): 1 if the processor refused it */
static volatile uintptr_t g_probe;
extern char user_probe_rd[], user_probe_rd_end[], user_probe_wr[], user_probe_wr_end[];
__attribute__((noinline, noclone)) int user_probe(uintptr_t addr, int how) {
    int refused = 0;
    g_probe = addr;
    if (how == 0) __asm__ volatile("user_probe_rd: movb (%1), %%cl; user_probe_rd_end:" : "+a"(refused) : "r"(addr) : "rcx", "memory");
    else if (how == 1) __asm__ volatile("user_probe_wr: movb $0xC3, (%1); user_probe_wr_end:" : "+a"(refused) : "r"(addr) : "memory");
    else __asm__ volatile("call *%1" : "+a"(refused) : "r"(addr) : "memory", "cc");       /* (a ret there) */
    g_probe = 0;
    return refused;
}

static int user_trespass(uintptr_t addr, registers_t* regs) {
    int run = (regs->err_code & 0x10) != 0;
    if (!run && (!g_smap || (regs->rflags & EFLAGS_AC))) return 0;
    if (addr - UVM_BASE >= UVM_SIZE && !((regs->err_code & 1) && paging_user_page(addr))) return 0;
    if (g_probe == addr && (run || regs->rip == (uintptr_t)user_probe_rd || regs->rip == (uintptr_t)user_probe_wr)) {
        if (run) { regs->rip = *(const uintptr_t*)regs->rsp; regs->rsp += 8; }
        else regs->rip = regs->rip == (uintptr_t)user_probe_rd ? (uintptr_t)user_probe_rd_end : (uintptr_t)user_probe_wr_end;
        regs->rax = 1;
        return 2;
    }
    if (g_smaplog < 0) g_smaplog = strstr(sysinfo_get()->cmdline, "smaplog") != NULL;
    /* who called: what looks like return addresses on the stack */
    uint32_t off = 0;
    char from[200];
    int len = 0, n = 0;
    uintptr_t first = 0;
    from[0] = 0;
    for (const uintptr_t* sp = (const uintptr_t*)regs->rsp; n < 5 && sp < (const uintptr_t*)regs->rsp + 160 && ((uintptr_t)sp & 0xFFFu) >= 8; sp++) {
        const char* s = *sp >= 0x100000 && *sp < (uintptr_t)__ktext_end ? prof_ksym(*sp, &off) : NULL;
        if (!s || !off) continue;
        if (!first) first = *sp;
        len += ksnprintf(from + len, sizeof(from) - (size_t)len, " < %s+%x", s, off);
        if (len >= (int)sizeof(from) - 40) break;
        n++;
    }
    int seen = 0;
    for (int i = 0; i < g_ntrespass && i < TRESPASS_MAX; i++) if (g_trespass[i].ip == regs->rip && g_trespass[i].from == first) seen = 1;
    if (!seen) {
        int i = __sync_fetch_and_add(&g_ntrespass, 1);
        if (i < TRESPASS_MAX) { g_trespass[i].ip = regs->rip; g_trespass[i].from = first; }
        const char* s = prof_ksym(regs->rip, &off);
        klog("kernel: %s a program's memory (%p) with no window on it: %s+%x%s%s\n", run ? "ran" : regs->err_code & 2 ? "wrote" : "read",
             (void*)addr, s ? s : "?", s ? off : 0, from, regs->rflags & 0x200 ? "" : " (interrupts off)");
    }
    if (!g_smaplog || run) return 1;
    regs->rflags |= EFLAGS_AC;
    return 2;
}
#endif

void isr_handler(registers_t* regs) {
    crash_stop_secondary();
    uint32_t n = regs->int_no;
    if(crash_in_progress())crash_abort_nested();
#ifdef __x86_64__
    /* a processor register that is not there, asked for carefully (kernel/spec.h) */
    if (n == 13 && !(regs->cs & 3)) {
        uintptr_t on = spec_msr_fault((uintptr_t)REG_IP(regs));
        if (on) { REG_IP(regs) = on; return; }
    }
#endif

    /* a page an app mapped, touched for the first time (by it, or by a system
     * call working for it): it gets its memory and the access goes on */
    if (n == 14) {
        uintptr_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
#ifdef __x86_64__
        int ints_on = (regs->rflags & 0x200) != 0;
#else
        int ints_on = (regs->eflags & 0x200) != 0;
#endif
#ifdef __x86_64__
        /* the kernel on a program's memory, with no window open on it or to
         * run it (kernel/uaccess.h): never mended, the page is not what is wrong */
        int trespass = (regs->cs & 3) != 3 ? user_trespass(cr2, regs) : 0;
        if (trespass == 2) return;
        if (!trespass)
#endif
        if (app_vm_fault(cr2, (uint32_t)regs->err_code, (regs->cs & 3) == 3, ints_on)) return;
        /* (it may have waited - for the disk, for memory - while other faults came:
         * CR2 is this fault's again for what follows) */
        __asm__ volatile("mov %0, %%cr2" :: "r"(cr2));
    }

    /* app memory another core still knew as the kernel's: try it again */
    if (n == 14 && (regs->cs & 3) == 3) {
        uintptr_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        if (uspace_fault_is_stale(cr2, (uint32_t)regs->err_code)) return;
    }

#ifdef __x86_64__
    /* app code faulted and has a handler for it: the signal (SIGSEGV...) */
    if (n < 32 && n != 2 && n != 8 && n != 18 && (regs->cs & 3) == 3 && app_signal_fault(regs)) return;
#endif

#ifdef __x86_64__
    /* the kernel's own code, with interrupts off: it may hold a lock (the
     * heap's, an app's memory's). Left behind with its app, the lock would
     * stay taken and every core wait for it, one after the other, without a
     * word: the system stops and says where instead. (Not for an address of
     * the app's: the call it made ends with it.) */
    if (n < 32 && n != 2 && !(regs->cs & 3) && !(regs->rflags & 0x200)) {
        uintptr_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        if (n != 14 || (regs->err_code & 0x10) || ((cr2 < UVM_BASE || cr2 - UVM_BASE >= UVM_SIZE) && !paging_user_page(cr2))) fatal_exception(regs);
        klog("kernel: a program's page (%p) was needed with interrupts off, at %p\n", (void*)cr2, (void*)(uintptr_t)REG_IP(regs));
    }
#endif

    /* on another core it is app code that faulted: the app is stopped on
     * the boot core (kernel/task.c) - this returns only for a kernel bug */
    if (n < 32 && cpu_id() != 0) {
        uintptr_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        task_ap_fault(n, (uint32_t)regs->err_code, (uintptr_t)REG_IP(regs), cr2);
        fatal_exception(regs);
    }

    /* an app that crashed is stopped; only kernel faults are fatal */
    if (n < 32 && n != 2 && n != 8 && n != 18) {
        uintptr_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        app_fault(n, (uint32_t)regs->err_code, (uintptr_t)REG_IP(regs), cr2);
        /* a kernel task that can recover (the browser) goes back to its recovery point */
        task_recover_fault(n, (uint32_t)regs->err_code, (uintptr_t)REG_IP(regs), cr2);
    }

    fatal_exception(regs);

}

/* ── hardware IRQs (8259 PIC) ───────────────────────────────────────
 * The PICs are remapped to vectors 32-47 (out of the CPU exception
 * range) and every line starts masked: drivers opt in with
 * irq_install(). Keyboard and mouse stay polled as before - only the
 * timer (and the NIC, to wake the CPU from hlt) use interrupts. */

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1

static inline void pic_outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0,%1" :: "a"(v), "Nd"(p)); }
static inline uint8_t pic_inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void pic_wait(void) { pic_outb(0x80, 0); }

extern void irq0(void);  extern void irq1(void);  extern void irq2(void);  extern void irq3(void);
extern void irq4(void);  extern void irq5(void);  extern void irq6(void);  extern void irq7(void);
extern void irq8(void);  extern void irq9(void);  extern void irq10(void); extern void irq11(void);
extern void irq12(void); extern void irq13(void); extern void irq14(void); extern void irq15(void);

static void (*const irq_stubs[16])(void) = {
    irq0, irq1, irq2,  irq3,  irq4,  irq5,  irq6,  irq7,
    irq8, irq9, irq10, irq11, irq12, irq13, irq14, irq15,
};

/* PCI interrupt lines are shared (e.g. the NIC and a USB controller on
 * IRQ 11), so each line keeps a short chain; every handler checks its own
 * device and returns quietly when it was not the source. */
#define IRQ_CHAIN 4
static void (*irq_handlers[16][IRQ_CHAIN])(void);

/* how many interrupts each core took, and the time in their handlers (ns):
 * /proc/interrupts. Per core (each writes only its own row: no shared
 * cache line). Lines 0-15, then the local timer and the KICK IPI. */
static struct {
    uint32_t n[IRQ_STAT_N];
    uint64_t ns[IRQ_STAT_N];
} __attribute__((aligned(64))) g_irqstat[SMP_MAX_CPUS];
static inline void irq_count(int line, uint64_t t0) {
    int c = cpu_id();
    if (c < 0 || c >= SMP_MAX_CPUS) return;
    g_irqstat[c].n[line]++;
    g_irqstat[c].ns[line] += timer_counter_near() - t0;
}
void irq_stat(int cpu, int line, uint32_t* count, uint64_t* ns) {
    *count = 0; *ns = 0;
    if (cpu < 0 || cpu >= SMP_MAX_CPUS || line < 0 || line >= IRQ_STAT_N) return;
    *count = g_irqstat[cpu].n[line];
    *ns = g_irqstat[cpu].ns[line];
}
int irq_line_used(int line) { return line >= 0 && line < 16 && irq_handlers[line][0] != NULL; }
static uint16_t irq_mask = 0xFFFF;
static uint16_t irq_held;                   /* (irq_hold) masked until a ring-3 driver handled it */

static void pic_apply_mask(void) {
    uint16_t m = irq_mask | irq_held;
    /* the cascade line (IRQ2) must be open for anything on the slave */
    if ((m & 0xFF00) != 0xFF00) m &= (uint16_t)~(1u << 2);
    pic_outb(PIC1_DATA, (uint8_t)(m & 0xFF));
    pic_outb(PIC2_DATA, (uint8_t)(m >> 8));
}

static void pic_remap(void) {
    pic_outb(PIC1_CMD, 0x11); pic_wait();   /* ICW1: init + ICW4 */
    pic_outb(PIC2_CMD, 0x11); pic_wait();
    pic_outb(PIC1_DATA, 32);  pic_wait();   /* ICW2: vector offsets */
    pic_outb(PIC2_DATA, 40);  pic_wait();
    pic_outb(PIC1_DATA, 4);   pic_wait();   /* ICW3: slave on IRQ2 */
    pic_outb(PIC2_DATA, 2);   pic_wait();
    pic_outb(PIC1_DATA, 0x01); pic_wait();  /* ICW4: 8086 mode */
    pic_outb(PIC2_DATA, 0x01); pic_wait();
    pic_apply_mask();
}

void irq_install(int irq, void (*handler)(void)) {
    if (irq < 0 || irq > 15) return;
    for (int i = 0; i < IRQ_CHAIN; i++) {
        if (irq_handlers[irq][i] == handler) break;
        if (!irq_handlers[irq][i]) { irq_handlers[irq][i] = handler; break; }
    }
    irq_mask &= (uint16_t)~(1u << irq);
    pic_apply_mask();
}

void irq_hold(int line, int hold) {
    if (line < 1 || line > 15 || line == 2) return;
    uintptr_t f;
    __asm__ volatile("pushf\n\tpop %0\n\tcli" : "=r"(f) :: "memory");
    if (hold) irq_held |= (uint16_t)(1u << line);
    else irq_held &= (uint16_t)~(1u << line);
    pic_apply_mask();
    if (f & 0x200) __asm__ volatile("sti" ::: "memory");
}

void irq_handler(registers_t* regs) {
    crash_stop_secondary();
    int irq = (int)regs->int_no - 32;
    if (irq < 0 || irq > 15) return;

    /* Spurious IRQ7/15: the PIC's in-service bit isn't set, so it must
     * not be acknowledged (IRQ15 still needs the master's EOI). */
    if (irq == 7 || irq == 15) {
        uint16_t cmd = (irq == 7) ? PIC1_CMD : PIC2_CMD;
        pic_outb(cmd, 0x0B);  /* read ISR */
        if (!(pic_inb(cmd) & 0x80)) {
            if (irq == 15) pic_outb(PIC1_CMD, 0x20);
            return;
        }
    }

    if (irq == 0) prof_hit((uintptr_t)REG_IP(regs), (regs->cs & 3) == 3);   /* (prof: the PIT's tick) */
    uint64_t service_start = latency_stamp();
    uint64_t t0 = timer_counter_near();
    for (int i = 0; i < IRQ_CHAIN && irq_handlers[irq][i]; i++) irq_handlers[irq][i]();
    irq_count(irq, t0);

    /* An interrupt storm: a line that fires without end (a device on a
     * shared line that no driver here quiets - the BIOS's USB 1.1
     * controllers next to the USB 2.0 one, on older Intel chipsets) leaves
     * the processor no time for anything else: the boot stood still. More
     * than 5000 in 100 ms is no real device's load: the line is masked
     * (its drivers poll too, they go on). */
    if (irq != 0) {
        static uint32_t win[16], cnt[16];
        uint32_t now = timer_irq_count();
        if (now - win[irq] >= 100) { win[irq] = now; cnt[irq] = 0; }
        if (++cnt[irq] > 5000) {
            irq_mask |= (uint16_t)(1u << irq);
            pic_apply_mask();
            klog("irq %d: interrupt storm (a device nobody answers) - the line is masked\n", irq);
        }
    }

    if (irq == 0 && smp_irq0_routed()) smp_eoi();      /* (from the I/O APIC, not the 8259) */
    else {
        if (irq >= 8) pic_outb(PIC2_CMD, 0x20);
        pic_outb(PIC1_CMD, 0x20);
    }
    latency_service(service_start);
    /* app code is safe to switch away from (kernel code is not) */
    app_preempt((uintptr_t)REG_IP(regs), (regs->cs & 3) == 3, regs);
    task_kpreempt((uintptr_t)REG_IP(regs));     /* (kernel code that may be preempted) */
}

/* UEFI firmware hands over with the local APIC enabled and its LINT0
 * input (where the 8259 PIC's interrupt line arrives) masked, so no
 * hardware interrupt would ever reach the CPU - a BIOS sets LINT0 to
 * "ExtINT" pass-through instead. Banana OS uses the 8259, so the local
 * APIC is switched off: the CPU then takes the PIC's INTR directly. */
static int g_boot_x2apic, g_x2apic_locked;
int lapic_boot_x2apic(void) { return g_boot_x2apic; }
int lapic_x2apic_locked(void) { return g_x2apic_locked; }

static void msr_wr(uint32_t msr, uint32_t lo, uint32_t hi) { __asm__ volatile("wrmsr" : : "a"(lo), "d"(hi), "c"(msr)); }
static uint32_t msr_rd(uint32_t msr, uint32_t* hi) {
    uint32_t lo, h;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(h) : "c"(msr));
    if (hi) *hi = h;
    return lo;
}

/* Newer Intel platforms can lock the local APIC in x2APIC mode ("legacy
 * xAPIC disabled"): switching it off then faults. IA32_ARCH_CAPABILITIES
 * bit 21 says whether IA32_XAPIC_DISABLE_STATUS (0xBD) exists; its bit 0
 * says the lock is on. */
static int x2apic_is_locked(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0), "c"(0));
    if (a < 7) return 0;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7), "c"(0));
    if (!(d & (1u << 29))) return 0;                    /* no IA32_ARCH_CAPABILITIES */
    if (!(msr_rd(0x10A, NULL) & (1u << 21))) return 0;
    return msr_rd(0xBD, NULL) & 1;
}

/* QEMU without KVM. Up to 8.2 (Ubuntu 24.04's) an APIC switched off there is
 * gone from CPUID for good, across resets too: the BIOS then sets none up
 * after a restart, the reset has masked LINT0, and the 8259's interrupts
 * never come again - Banana Boot's countdown stood still. */
static int in_qemu_tcg(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(c & (1u << 31))) return 0;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x40000000u), "c"(0));
    return b == 0x54474354u && c == 0x43544743u && d == 0x47435447u;      /* "TCGTCGTCGTCG" */
}

static void lapic_off(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(d & (1u << 9)) || !(d & (1u << 5))) return;  /* no APIC / no MSRs */
    uint32_t hi, lo = msr_rd(0x1B, &hi);
    if (!(lo & (1u << 11))) return;                     /* already off */
    g_boot_x2apic = (lo & (1u << 10)) != 0;
    if (g_boot_x2apic && x2apic_is_locked()) {
        /* it must stay on: as a BIOS sets it, the 8259's interrupts pass
         * through LINT0 (ExtINT) - registers as MSRs 0x800 + offset / 16 */
        g_x2apic_locked = 1;
        msr_wr(0x808, 0, 0);                            /* TPR: everything */
        msr_wr(0x832, 0x10000, 0);                      /* LVT timer: masked */
        msr_wr(0x837, 0x10000, 0);                      /* LVT error: masked */
        msr_wr(0x835, 0x700, 0);                        /* LINT0: ExtINT */
        msr_wr(0x836, 0x400, 0);                        /* LINT1: NMI */
        msr_wr(0x80F, 0x1FF, 0);                        /* SVR: on, spurious vector 0xFF */
        return;
    }
    if (!g_boot_x2apic && !hi && (lo & 0xFFFFF000u) && in_qemu_tcg()) {
        /* it stays on, set as a BIOS does: the 8259 through LINT0 */
        volatile uint32_t* apic = (volatile uint32_t*)(uintptr_t)(lo & 0xFFFFF000u);
        apic[0x80 / 4] = 0;                             /* TPR: everything */
        apic[0x320 / 4] = 0x10000;                      /* LVT timer: masked */
        apic[0x370 / 4] = 0x10000;                      /* LVT error: masked */
        apic[0x350 / 4] = 0x700;                        /* LINT0: ExtINT */
        apic[0x360 / 4] = 0x400;                        /* LINT1: NMI */
        apic[0xF0 / 4] = 0x1FF;                         /* SVR: on, spurious vector 0xFF */
        return;
    }
    lo &= ~((1u << 11) | (1u << 10));                   /* EN and x2APIC EXTD (x2APIC -> off is allowed) */
    msr_wr(0x1B, lo, hi);
}

/* Before a restart, in a virtual machine: the local APIC back on, its LINT0
 * passing the 8259's interrupts through (ExtINT), as a BIOS leaves it. QEMU
 * (and maybe others) keeps an APIC switched off by lapic_off() off across
 * the reset, with LINT0 masked: the BIOS then never got its timer interrupt
 * and Banana Boot's countdown stood still. A real PC's reset clears it all
 * (and some processors cannot switch a disabled APIC back on: not there). */
void lapic_before_reset(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(c & (1u << 31)) || !(d & (1u << 5))) return;  /* not a VM / no MSRs */
    if (g_x2apic_locked) return;                        /* (it never went off) */
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1Bu));
    if (!(lo & (1u << 11))) {
        lo |= 1u << 11;
        __asm__ volatile("wrmsr" : : "a"(lo), "d"(hi), "c"(0x1Bu));
    }
    uintptr_t base = (uintptr_t)(lo & 0xFFFFF000u);
    if (!base || hi) return;
    volatile uint32_t* apic = (volatile uint32_t*)base;
    apic[0xF0 / 4] = 0x1FF;                             /* SVR: on, spurious vector 0xFF */
    apic[0x350 / 4] = 0x700;                            /* LINT0: ExtINT */
    apic[0x360 / 4] = 0x400;                            /* LINT1: NMI */
}

#ifdef __x86_64__
/* A TSS for its interrupt stack table: page faults, stack faults and double
 * faults run on a stack of their own, so an app that ran into the guard
 * page under its stack (kernel/app.c) gets a clean "stack overflow"
 * instead of a fault while pushing the fault's frame (a triple fault). */
struct tss64 {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap;
} __attribute__((packed));

/* One TSS per processor core (kernel/smp.c), each with its own fault
 * stack; core n's is at selector 0x10 + 16 * n, which is also how a core
 * knows which one it is (cpu_id(), kernel/smp.h). */
ENTRY_BSS static struct tss64 g_tss[SMP_MAX_CPUS];
/* core 0's fault stack; the others' come from the heap when they start
 * (64 static ones were 1 MB, for cores most machines do not have) */
#define FAULT_STACK 16384u
static uint8_t g_fault_stack0[FAULT_STACK] __attribute__((aligned(16)));
/* null, 64-bit code (0x08), a TSS (16 bytes) per core, then ring 3's data
 * and code (apps: kernel/app.c) - in that order, which sysret needs - then
 * a kernel code and data pair for the syscall instruction (it loads SS from
 * the selector after its CS: after 0x08 comes core 0's TSS, which iretq
 * would refuse as a stack segment) */
#define GDT_USER (2 + 2 * SMP_MAX_CPUS)
#define GDT_KSYS (GDT_USER + 2)
ENTRY_BSS static uint64_t g_gdt[GDT_KSYS + 2];
uint16_t idt_data_selector(void) { return (GDT_KSYS + 1) * 8; }
/* the selectors apps run with (kernel/appcall64.asm) */
uint64_t g_user_ss = (GDT_USER * 8) | 3;
uint64_t g_user_cs = ((GDT_USER + 1) * 8) | 3;

/* each core's area for syscall_entry (kernel/isr64.asm), reached through
 * GS (swapgs): the kernel stack of the task running there - the TSS's
 * rsp0 - and a place to keep the app's stack pointer; the rest: kpti.h */
ENTRY_BSS percpu_t g_percpu[SMP_MAX_CPUS] __attribute__((aligned(64)));
ENTRY_BSS kpti_core_t g_kpti_core[SMP_MAX_CPUS];

void tss_set_rsp0(int cpu, uintptr_t rsp0) {
    if (cpu < 0 || cpu >= SMP_MAX_CPUS) return;
    if (!kpti_on()) g_tss[cpu].rsp[0] = rsp0;            /* (else the entry stack, always) */
    g_percpu[cpu].kstack = rsp0;
}

static void wrmsr64(uint32_t msr, uint64_t v) {
    __asm__ volatile("wrmsr" :: "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}
static uint64_t rdmsr64(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return lo | ((uint64_t)hi << 32);
}

int idt_has_syscall(void) {
    static int has = -1;
    if (has < 0) {
        uint32_t a = 0x80000000u, b, c, d;
        __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
        has = 0;
        if (a >= 0x80000001u) {
            a = 0x80000001u;
            __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
            has = (d >> 11) & 1;                        /* SYSCALL / SYSRET */
        }
    }
    return has;
}

extern void syscall_entry(void);
extern void kpti_syscall(void);
extern uint8_t kpti_gates[];

/* the syscall instruction on this core: where it goes, with which
 * selectors and flags cleared, and this core's area for swapgs */
static void syscall_cpu_init(int cpu) {
    if (!idt_has_syscall()) return;
    wrmsr64(0xC0000080, rdmsr64(0xC0000080) | 1);       /* EFER.SCE */
    /* STAR: syscall loads CS = GDT_KSYS, SS = the next one; sysret
     * CS = base + 16 (ring 3's 64-bit code), SS = base + 8 (its data) */
    wrmsr64(0xC0000081, ((uint64_t)((GDT_USER * 8 - 8) | 3) << 48) | ((uint64_t)(GDT_KSYS * 8) << 32));
    wrmsr64(0xC0000082, (uint64_t)(uintptr_t)(kpti_on() ? kpti_syscall : syscall_entry));   /* LSTAR */
    wrmsr64(0xC0000084, 0x47700);                       /* FMASK: IF, TF, DF, IOPL, NT, AC off on entry */
    wrmsr64(0xC0000101, 0);                             /* GS base: the app's (none) */
    wrmsr64(0xC0000102, (uint64_t)(uintptr_t)&g_percpu[cpu]);          /* KERNEL_GS_BASE: swapgs's */
}

static void gdt_load_cpu(int cpu) {
    g_gdt[2+2*cpu]&=~(2ull<<40); /* CPU reset cleared TR, not the busy bit in RAM */
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) gp = { sizeof(g_gdt) - 1, (uint64_t)(uintptr_t)g_gdt };
    __asm__ volatile("lgdt %0" :: "m"(gp));
    /* long mode ignores the data segments, but iretq reloads SS from the
     * interrupt frame: the old selectors must not point at the TSS slot */
    __asm__ volatile("xor %%eax, %%eax; mov %%ax, %%ss; mov %%ax, %%ds; mov %%ax, %%es; mov %%ax, %%fs; mov %%ax, %%gs"
                     ::: "rax", "memory");
    __asm__ volatile("ltr %w0" :: "r"((uint16_t)(0x10 + 16 * cpu)));
    syscall_cpu_init(cpu);                  /* (at boot, on each core as it starts, after a wake) */
}

static void tss_init(void) {
    memset(g_tss, 0, sizeof(g_tss));
    g_gdt[0] = 0;
    g_gdt[1] = 0x00AF9A000000FFFFull;      /* the same code segment as boot64.asm's */
    for (int c = 0; c < SMP_MAX_CPUS; c++) {
        struct tss64* t = &g_tss[c];
        if (c == 0) t->ist[0] = (uint64_t)(uintptr_t)(g_fault_stack0 + FAULT_STACK);
        t->iomap = sizeof(*t);
        uint64_t base = (uint64_t)(uintptr_t)t, limit = sizeof(*t) - 1;
        g_gdt[2 + 2 * c] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ull << 40) |
                           (((limit >> 16) & 0xF) << 48) | (((base >> 24) & 0xFF) << 56);
        g_gdt[3 + 2 * c] = base >> 32;
    }
    g_gdt[GDT_USER] = 0x00CFF2000000FFFFull;        /* data, ring 3 */
    g_gdt[GDT_USER + 1] = 0x00AFFA000000FFFFull;    /* 64-bit code, ring 3 */
    g_gdt[GDT_KSYS] = 0x00AF9A000000FFFFull;        /* 64-bit code, ring 0 (as 0x08): syscall's */
    g_gdt[GDT_KSYS + 1] = 0x00CF92000000FFFFull;    /* data, ring 0: syscall's stack segment */
    gdt_load_cpu(0);
}

/* core cpu's stack for the faults its own may be the reason of. Without the
 * kernel in a program's page tables the processor starts on a small one
 * they do have (kernel/kpti64.asm) */
static void fault_stack(int cpu, uint64_t end) {
    kpti_core_t* k = &g_kpti_core[cpu];
    k->fault_stack = end;
    g_percpu[cpu].estack = (uint64_t)(uintptr_t)(k->entry + sizeof(k->entry));
    if (kpti_on()) g_tss[cpu].rsp[0] = g_percpu[cpu].estack;
    g_tss[cpu].ist[0] = kpti_on() ? (uint64_t)(uintptr_t)(k->fault + sizeof(k->fault)) : end;
}

void idt_kpti(void) {
    for (int i = 0; i < 256; i++) idt_set_gate((uint8_t)i, (uintptr_t)kpti_gates + 16u * (uint32_t)i, 0x08, i == SYSCALL_VECTOR ? 0xEE : 0x8E);
    idt[2].ist = idt[8].ist = idt[18].ist = 1;      /* (NMI, double fault, machine check: from anywhere) */
    fault_stack(0, (uint64_t)(uintptr_t)(g_fault_stack0 + FAULT_STACK));
    syscall_cpu_init(0);
}

/* another core, starting (kernel/smp.c) */
void idt_ap_init(int cpu) {
    if (cpu > 0 && cpu < SMP_MAX_CPUS && !g_tss[cpu].ist[0]) {
        uint8_t* s = (uint8_t*)kmalloc(FAULT_STACK);
        if (s) fault_stack(cpu, (uint64_t)(uintptr_t)(s + FAULT_STACK));
    }
    gdt_load_cpu(cpu);
    __asm__ volatile("lidt %0" : : "m"(idtp));
}

extern void ipi_stub(void);
extern void syscall_stub(void);
extern void stray_stub(void);
extern void spurious_stub(void);
extern void lapic_timer_stub(void);

extern void msi0(void); extern void msi1(void); extern void msi2(void); extern void msi3(void); extern void msi4(void); extern void msi5(void); extern void msi6(void); extern void msi7(void);
extern void msi8(void); extern void msi9(void); extern void msi10(void); extern void msi11(void); extern void msi12(void); extern void msi13(void); extern void msi14(void); extern void msi15(void);
extern void msi16(void); extern void msi17(void); extern void msi18(void); extern void msi19(void); extern void msi20(void); extern void msi21(void); extern void msi22(void); extern void msi23(void);
extern void msi24(void); extern void msi25(void); extern void msi26(void); extern void msi27(void); extern void msi28(void); extern void msi29(void); extern void msi30(void); extern void msi31(void);
static void (*const msi_stubs[32])(void) = {
    msi0, msi1, msi2, msi3, msi4, msi5, msi6, msi7,
    msi8, msi9, msi10, msi11, msi12, msi13, msi14, msi15,
    msi16, msi17, msi18, msi19, msi20, msi21, msi22, msi23,
    msi24, msi25, msi26, msi27, msi28, msi29, msi30, msi31,
};

/* an MSI (drivers/msi.c): on whichever core the device was told to send it to */
void msi_irq_handler(registers_t* regs) {
    crash_stop_secondary();
    int slot = (int)regs->int_no - IRQ_VEC_MSI;
    int bh = msi_bh_begin(slot, (regs->cs & 3) == 3);
    uint64_t t0 = timer_counter_near();
    msi_run(slot);
    if (slot >= 0 && slot < 32) irq_count(IRQ_STAT_MSI + slot, t0);
    smp_eoi();
    if (bh) msi_bh_end(slot);               /* (interrupts still off) */
    if (cpu_id() == 0) {
        app_preempt((uintptr_t)REG_IP(regs), (regs->cs & 3) == 3, regs);
        task_kpreempt((uintptr_t)REG_IP(regs));
    }
}

/* local-APIC interrupts: kernel/isr64.asm */
void ipi_handler(registers_t* regs) {
    crash_stop_secondary();
    if (regs->int_no == SMP_VEC_TIMER || regs->int_no == SMP_VEC_KICK)
        prof_hit((uintptr_t)REG_IP(regs), (regs->cs & 3) == 3);          /* (prof: where this core was) */
    if (regs->int_no == SMP_VEC_TIMER) {
        uint64_t service_start = latency_stamp();
        uint64_t t0 = timer_counter_near();
        /* the boot core's local APIC timer, standing in for the PIT (IRQ 0) */
        for (int i = 0; i < IRQ_CHAIN && irq_handlers[0][i]; i++) irq_handlers[0][i]();
        irq_count(IRQ_STAT_LOC, t0);
        smp_eoi();
        latency_service(service_start);
        app_preempt((uintptr_t)REG_IP(regs), (regs->cs & 3) == 3, regs);
        task_kpreempt((uintptr_t)REG_IP(regs));
        return;
    }
    smp_eoi();
    if (regs->int_no == SMP_VEC_KICK) {
        uint64_t t0 = timer_counter_near();
        smp_tlb_service();
        smp_call_service();
        irq_count(IRQ_STAT_IPI, t0);           /* (before task_ipi: it may switch tasks) */
        task_ipi();
        if ((regs->cs & 3) == 3) app_told((uintptr_t)REG_IP(regs), regs);
    }
}

/* kernel/smp.c: the timer's handlers (IRQ 0) run from the local APIC
 * timer from now on (1), or from the PIT again (0) */
void irq_timer_from_lapic(int on) {
    if (on) irq_mask |= 1u;
    else irq_mask &= (uint16_t)~1u;
    pic_apply_mask();
    smp_irq0_mask(on);
}
#else
/* ── the 32-bit kernel's own segments (one core) ─────────────────────
 * Flat segments for the kernel (0x08 code, 0x10 data) and for apps in
 * ring 3 (0x1B code, 0x23 data), a TSS (the kernel stack ring 3 enters
 * on: esp0, set at each task switch) and a second TSS the double fault
 * switches to (its own stack: the one it happened on may be what broke).
 * The I/O permission map lies past the TSS's limit: no port from ring 3. */
struct tss32 {
    uint32_t link, esp0, ss0, esp1, ss1, esp2, ss2, cr3;
    uint32_t eip, eflags, eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs, ldt;
    uint16_t trap, iomap;
} __attribute__((packed));

#define GDT32_TSS   5
#define GDT32_DFTSS 6
#define FAULT_STACK 16384u
static uint64_t g_gdt32[7] __attribute__((aligned(8)));
static struct tss32 g_tss32 __attribute__((aligned(128)));
static struct tss32 g_dftss32 __attribute__((aligned(128)));
static uint8_t g_df_stack[FAULT_STACK] __attribute__((aligned(16)));
uint16_t g_user_cs = 0x1B, g_user_ss = 0x23;

static uint64_t tss_desc(const struct tss32* t) {
    uint64_t base = (uint32_t)(uintptr_t)t, limit = sizeof(*t) - 1;
    return (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ull << 40) |
           (((limit >> 16) & 0xF) << 48) | ((base >> 24) << 56);
}

void tss_set_rsp0(int cpu, uintptr_t rsp0) { (void)cpu; g_tss32.esp0 = (uint32_t)rsp0; }
int idt_has_syscall(void) { return 0; }
extern void syscall_stub(void);

/* the double fault, in its own task: nothing it may rely on is left */
static void df_task(void) {
    crash_report_t r;
    memset(&r, 0, sizeof(r));
    r.exception = 1; r.vector = 8;
    r.ip = g_tss32.eip; r.cs = g_tss32.cs; r.sp = g_tss32.esp; r.bp = g_tss32.ebp;
    r.flags = g_tss32.eflags; r.ss = g_tss32.ss;
    uintptr_t values[] = { g_tss32.eax, g_tss32.ebx, g_tss32.ecx, g_tss32.edx, g_tss32.esi, g_tss32.edi, g_tss32.ebp };
    memcpy(r.reg, values, sizeof(values));
    kstrlcpy(r.reason, exception_names[8], sizeof(r.reason));
    crash_fatal(&r);
}

static void gdt_load_cpu(int cpu) {
    (void)cpu;
    g_gdt32[GDT32_TSS] &= ~(2ull << 40);     /* (busy: a CPU reset cleared TR, not the bit in RAM) */
    g_gdt32[GDT32_DFTSS] &= ~(2ull << 40);
    struct { uint16_t limit; uint32_t base; } __attribute__((packed)) gp = { sizeof(g_gdt32) - 1, (uint32_t)(uintptr_t)g_gdt32 };
    __asm__ volatile("lgdt %0; ljmp $0x08, $1f; 1: "
                     "mov $0x10, %%ax; mov %%ax, %%ds; mov %%ax, %%es; mov %%ax, %%ss; "
                     "mov %%ax, %%fs; mov %%ax, %%gs; mov $0x28, %%ax; ltr %%ax"
                     :: "m"(gp) : "eax", "memory");
}

static void tss_init(void) {
    memset(&g_tss32, 0, sizeof(g_tss32));
    memset(&g_dftss32, 0, sizeof(g_dftss32));
    g_tss32.ss0 = 0x10;
    g_tss32.iomap = sizeof(g_tss32);
    struct tss32* d = &g_dftss32;
    d->esp0 = d->esp = (uint32_t)(uintptr_t)(g_df_stack + FAULT_STACK);
    d->ss0 = d->ss = d->ds = d->es = d->fs = d->gs = 0x10;
    d->cs = 0x08;
    d->eip = (uint32_t)(uintptr_t)df_task;
    d->eflags = 0x2;                         /* interrupts off */
    d->cr3 = (uint32_t)paging_kernel_cr3();
    d->iomap = sizeof(*d);
    g_gdt32[0] = 0;
    g_gdt32[1] = 0x00CF9A000000FFFFull;      /* code, ring 0 */
    g_gdt32[2] = 0x00CF92000000FFFFull;      /* data, ring 0 */
    g_gdt32[3] = 0x00CFFA000000FFFFull;      /* code, ring 3 */
    g_gdt32[4] = 0x00CFF2000000FFFFull;      /* data, ring 3 */
    g_gdt32[GDT32_TSS] = tss_desc(&g_tss32);
    g_gdt32[GDT32_DFTSS] = tss_desc(&g_dftss32);
    gdt_load_cpu(0);
}
#endif

void idt_s3_resume(void) {
    gdt_load_cpu(0);
    __asm__ volatile("lidt %0" :: "m"(idtp));
    pic_remap();
    msi_resume();
}

void idt_init(void) {
    idtp.limit = (uint16_t)(sizeof(idt) - 1);
    idtp.base  = (uintptr_t)&idt;

#ifndef __x86_64__
    tss_init();                            /* (the kernel's own segments from here on: 0x08 code) */
#endif
    uint16_t code_sel = read_cs();

    for (int i = 0; i < 256; i++) idt_set_gate((uint8_t)i, 0, 0, 0);
    for (int i = 0; i < 32; i++) {
        idt_set_gate((uint8_t)i, (uintptr_t)isr_stubs[i], code_sel, 0x8E);
    }
#ifdef __x86_64__
    tss_init();
    idt[8].ist = 1;                        /* double fault */
    idt[12].ist = 1;                       /* stack fault */
    /* (not the page fault: it runs on the stack it happened on - the thread's
     * own kernel stack for app code - so it may wait for the disk: a page
     * in the swap area, kernel/zswap.c. A kernel stack overflowing into its
     * guard page still ends in a double fault, on the fault stack.) */
#else
    idt_set_gate(8, 0, GDT32_DFTSS << 3, 0x85);   /* double fault: a task gate */
#endif
    for (int i = 0; i < 16; i++) {
        idt_set_gate((uint8_t)(32 + i), (uintptr_t)irq_stubs[i], code_sel, 0x8E);
    }
#ifdef __x86_64__
    for (int i = 48; i < 256; i++) idt_set_gate((uint8_t)i, (uintptr_t)stray_stub, code_sel, 0x8E);
    for (int i = 0; i < 32; i++) idt_set_gate((uint8_t)(IRQ_VEC_MSI + i), (uintptr_t)msi_stubs[i], code_sel, 0x8E);
    idt_set_gate(SMP_VEC_KICK, (uintptr_t)ipi_stub, code_sel, 0x8E);
    idt_set_gate(SMP_VEC_TIMER, (uintptr_t)lapic_timer_stub, code_sel, 0x8E);
    idt_set_gate(SMP_VEC_SPURIOUS, (uintptr_t)spurious_stub, code_sel, 0x8E);
    idt_set_gate(SYSCALL_VECTOR, (uintptr_t)syscall_stub, code_sel, 0xEE);   /* callable from ring 3 */
#else
    idt_set_gate(SYSCALL_VECTOR, (uintptr_t)syscall_stub, code_sel, 0xEE);   /* (kernel/app.c: apps in ring 3) */
#endif

    __asm__ volatile("lidt %0" : : "m"(idtp));
    lapic_off();
    pic_remap();
}
