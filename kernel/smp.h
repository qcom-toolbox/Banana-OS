/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SMP_H
#define SMP_H

#include "types.h"

/*
 * Processor cores. The boot core runs the kernel; the others (once
 * started by smp_init(), 64-bit kernel) run app code - see kernel/task.h.
 */

#define SMP_MAX_CPUS 64
#define SMP_VEC_KICK 0xF0          /* IPI: look at your work (kernel/task.c, task_ipi) */
#define SMP_VEC_TIMER 0xF1         /* the boot core's local APIC timer: the 1 kHz tick */
#define SMP_VEC_SPURIOUS 0xFF

void smp_init(void);
void smp_s3_save(void);
int smp_s3_resume(void);
/* cores in use (1 until the others are started) */
int  cpu_count(void);
/* a core's local APIC id (kernel/numa.c) */
uint32_t smp_apic_id(int cpu);
/* the local APICs are on (device interrupts may come as MSI: drivers/msi.c) */
int  smp_apic_on(void);
/* the core this runs on: 0 = the boot core */
static inline int cpu_id(void) {
#ifndef __x86_64__
    return 0;                                   /* (one core) */
#else
    uint16_t tr;
    __asm__ volatile("str %0" : "=r"(tr));
    return tr <= 0x10 ? 0 : (int)(tr - 0x10) / 16;   /* each core's TSS (kernel/idt.c) */
#endif
}
/* an interrupt to another core (vector SMP_VEC_KICK) */
void smp_send_ipi(int cpu, int vector);
/* Best-effort, bounded stop notification; peers halt in the interrupt path. */
void smp_panic_stop_others(void);
/* end of a local-APIC interrupt (IPIs) */
void smp_eoi(void);
/* the PIT's IRQ 0 comes through an I/O APIC input, ended at the local APIC
 * (boards where the 8259 does not reach the processor: kernel/smp.c) */
int  smp_irq0_routed(void);
void smp_irq0_mask(int masked);
/* TLB shootdown (kernel/zswap.c): the page tables each core runs on (set
 * before it loads them), and every other core on cr3 told to reload them -
 * 0 once they all did, -1 if one did not within timeout_ms */
extern volatile uintptr_t smp_cur_cr3[SMP_MAX_CPUS];
/* ... and, while a core goes from one to the next (kernel/tlb.c), the tables
 * its CR3 still holds: nobody frees them before it is off them (0: none) */
extern volatile uintptr_t smp_old_cr3[SMP_MAX_CPUS];
int  smp_tlb_shootdown(uintptr_t cr3, uint32_t timeout_ms);
/* only told: not waited for */
void smp_tlb_tell(uintptr_t cr3);
/* does another core run the space at cr3 - not only wait for work with its
 * tables still loaded? After tlb_space_changed: one that starts to since
 * looks at the generation first (kernel/tlb.c) */
int  smp_space_running(uintptr_t cr3);
void smp_tlb_service(void);
/* the tables at cr3 are about to be freed: no core stays on them (a waiting
 * one keeps the last app's loaded: kernel/task.c) - 0, or -1 if one did not
 * answer within timeout_ms (64-bit) */
int  smp_space_gone(uintptr_t cr3, uint32_t timeout_ms);
/* fn(arg) on every running core at once - this one too - with interrupts
 * off (on the others from the KICK interrupt); 0 once all returned, -1 if
 * one did not within timeout_ms (it may still run fn later: arg must stay
 * valid). For tests and benchmarks: fn must not sleep or switch tasks. */
int  smp_call_all(void (*fn)(void*), void* arg, uint32_t timeout_ms);
void smp_call_service(void);             /* (the KICK interrupt: kernel/idt.c) */              /* (the KICK interrupt: kernel/idt.c) */
/* the cores found in the ACPI tables (including ones not started) */
int  smp_cores_found(void);

/* Where each logical processor sits: package, physical core, and hardware
 * thread on that core (Hyper-Threading / SMT: two or more logical
 * processors share one core's execution units), from CPUID leaves 0x1F /
 * 0xB (or 1 and 4 on older processors) run on that processor itself. */
#define CPU_TYPE_PLAIN 0
#define CPU_TYPE_PERF  1            /* hybrid processors: a performance core (Intel P-core) */
#define CPU_TYPE_EFF   2            /* ... an efficient core (E-core) */
typedef struct {
    uint32_t apic;                  /* its (x2)APIC id */
    uint16_t pkg, core;             /* package, core within it */
    uint8_t  smt;                   /* hardware thread within the core */
    uint8_t  type;                  /* CPU_TYPE_* */
    int      phys;                  /* the physical core it is on: 0, 1, ... (shared by siblings) */
} cpu_topo_t;
const cpu_topo_t* cpu_topo(int cpu);
int  smp_phys_cores(void);          /* physical cores among the running processors */
int  smp_threads_per_core(void);    /* the most hardware threads one core runs (2 with Hyper-Threading) */
int  smp_x2apic(void);              /* the local APICs run in x2APIC mode */

/* an ACPI table by its 4-letter signature ("FACP", "APIC"...), NULL if none;
 * one at a physical address, if it has that signature (drivers/acpi.c) */
uintptr_t acpi_rsdp_address(void);
const void* acpi_find_table(const char* sig);
const void* acpi_find_table_n(const char* sig, int n);   /* the n-th one (SSDTs) */
const void* acpi_table_at(uint64_t addr, const char* sig);

#endif
