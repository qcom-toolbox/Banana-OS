/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "msi.h"
#include "idt.h"
#include "smp.h"
#include "sysinfo.h"
#include "kstring.h"
#include "serial.h"
#include "task.h"

#ifdef __x86_64__

typedef struct {
    void (*handler)(void);
    void (*bh)(void);                    /* the bottom half (msi_set_bh), or NULL */
    const char* name;
    uint8_t bus, dev, fn;
    uint8_t cap;                         /* the MSI (or MSI-X) capability's offset */
    uint8_t is64, maskable;
    uint8_t msix;                        /* MSI-X: entry 0 of its table, the others masked */
    volatile uint32_t* table;            /* (MSI-X: in one of the device's BARs) */
    uint32_t entries;
    volatile int cpu;
} msi_t;

static msi_t g_msi[MSI_MAX];
static volatile int g_nmsi;

static uint8_t cfg8(const msi_t* m, uint8_t off) {
    return (uint8_t)(pci_read32(m->bus, m->dev, m->fn, (uint8_t)(off & 0xFC)) >> ((off & 3) * 8));
}

/* the capability with this id, 0 if none */
static uint8_t find_cap(const msi_t* m, uint8_t id) {
    if (!(pci_read16(m->bus, m->dev, m->fn, 0x06) & 0x10)) return 0;    /* no list */
    uint8_t p = cfg8(m, 0x34) & 0xFC;
    for (int i = 0; p >= 0x40 && i < 48; i++) {
        if (cfg8(m, p) == id) return p;
        p = cfg8(m, (uint8_t)(p + 1)) & 0xFC;
    }
    return 0;
}

/* (without interrupt remapping an MSI names its core by an 8-bit APIC id) */
static int cpu_ok(int cpu) { return cpu >= 0 && cpu < cpu_count() && smp_apic_id(cpu) < 256; }

static uint8_t data_off(const msi_t* m) { return (uint8_t)(m->cap + (m->is64 ? 12 : 8)); }

static uint32_t address(int cpu) { return 0xFEE00000u | (smp_apic_id(cpu) << 12); }  /* fixed, physical */

/* MSI-X: the function masked while its table is written, entry 0 to the
 * core, every other entry masked (what the device may raise there is
 * dropped: the drivers here point all their sources at entry 0) */
static void program_msix(msi_t* m, int slot) {
    uint16_t ctl = pci_read16(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 2));
    pci_write16(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 2), (uint16_t)(ctl | 0xC000u));   /* on, all masked */
    for (uint32_t i = 1; i < m->entries; i++) m->table[i * 4 + 3] |= 1u;
    m->table[3] |= 1u;
    m->table[0] = address(m->cpu);
    m->table[1] = 0;
    m->table[2] = (uint32_t)(IRQ_VEC_MSI + slot);
    m->table[3] &= ~1u;
    uint16_t cmd = pci_read16(m->bus, m->dev, m->fn, 0x04);
    pci_write16(m->bus, m->dev, m->fn, 0x04, (uint16_t)(cmd | 0x400));                   /* INTx off */
    pci_write16(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 2), (uint16_t)((ctl & ~0x4000u) | 0x8000u));
}

/* address, data, mask, enable - one vector */
static void program(msi_t* m, int slot) {
    if (m->msix) { program_msix(m, slot); return; }
    uint16_t ctl = pci_read16(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 2));
    pci_write16(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 2), (uint16_t)(ctl & ~0x71u));   /* off, one vector */
    pci_write32(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 4), address(m->cpu));
    if (m->is64) pci_write32(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 8), 0);
    pci_write16(m->bus, m->dev, m->fn, data_off(m), (uint16_t)(IRQ_VEC_MSI + slot));     /* edge, fixed */
    if (m->maskable) pci_write32(m->bus, m->dev, m->fn, (uint8_t)(data_off(m) + 4), 0);
    uint16_t cmd = pci_read16(m->bus, m->dev, m->fn, 0x04);
    pci_write16(m->bus, m->dev, m->fn, 0x04, (uint16_t)(cmd | 0x400));                   /* INTx off */
    pci_write16(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 2), (uint16_t)((ctl & ~0x70u) | 1u));
}

/* where a new MSI goes: spread over the cores other than 0 (the boot core
 * runs the desktop and every kernel task; with a bottom half the receive
 * work moves with the interrupt - docs/SMP.md), "irqcore0" on the command
 * line keeps them all on core 0 */
static int default_cpu(int slot) {
    int n = cpu_count();
    if (n < 2 || strstr(sysinfo_get()->cmdline, "irqcore0")) return 0;
    int c = 1 + slot % (n - 1);
    return cpu_ok(c) ? c : 0;
}

int msi_install(const pci_dev_t* d, void (*handler)(void), const char* name) {
    if (!d || !handler || !smp_apic_on() || g_nmsi >= MSI_MAX) return -1;
    if (strstr(sysinfo_get()->cmdline, "nomsi")) return -1;
    /* the same device again (a driver started anew: resume): its slot */
    for (int s = 0; s < g_nmsi; s++)
        if (g_msi[s].bus == d->bus && g_msi[s].dev == d->dev && g_msi[s].fn == d->fn) {
            g_msi[s].handler = handler;
            program(&g_msi[s], s);
            return MSI_IRQ_BASE + s;
        }
    int slot = g_nmsi;
    msi_t* m = &g_msi[slot];
    memset(m, 0, sizeof *m);
    m->bus = d->bus; m->dev = d->dev; m->fn = d->fn;
    m->cap = find_cap(m, 0x05);
    if (!m->cap && (m->cap = find_cap(m, 0x11)) != 0) {
        /* MSI-X: the table's BAR and offset */
        uint32_t t = pci_read32(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 4));
        int io = 1;
        uintptr_t bar = (t & 7) < 6 ? pci_bar(d, (int)(t & 7), &io) : 0;
        if (!bar || io) {
            klog("msi: %s (%02x:%02x.%x): its MSI-X table is out of reach - its INTx line\n", name ? name : "?", m->bus, m->dev, m->fn);
            return -1;
        }
        m->msix = 1;
        m->table = (volatile uint32_t*)(bar + (t & ~7u));
        m->entries = (pci_read16(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 2)) & 0x7FFu) + 1;
        m->maskable = 1;
    } else if (!m->cap) {
        klog("msi: %s (%02x:%02x.%x) has neither MSI nor MSI-X - its INTx line\n", name ? name : "?", m->bus, m->dev, m->fn);
        return -1;
    } else {
        uint16_t ctl = pci_read16(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 2));
        m->is64 = (ctl >> 7) & 1;
        m->maskable = (ctl >> 8) & 1;
    }
    m->cpu = default_cpu(slot);
    m->handler = handler;
    m->name = name ? name : "?";
    __sync_synchronize();
    g_nmsi = slot + 1;
    program(m, slot);
    klog("msi: %s (%02x:%02x.%x) irq %d, %s, vector 0x%x, core %d\n", m->name, m->bus, m->dev, m->fn,
         MSI_IRQ_BASE + slot, m->msix ? "MSI-X" : "MSI", IRQ_VEC_MSI + slot, m->cpu);
    return MSI_IRQ_BASE + slot;
}

int msi_count(void) { return g_nmsi; }

int msi_is_msix(int irq) {
    int s = irq - MSI_IRQ_BASE;
    return s >= 0 && s < g_nmsi && g_msi[s].msix;
}

const char* msi_info(int irq, uint8_t* bus, uint8_t* dev, uint8_t* fn) {
    int s = irq - MSI_IRQ_BASE;
    if (s < 0 || s >= g_nmsi) return NULL;
    if (bus) *bus = g_msi[s].bus;
    if (dev) *dev = g_msi[s].dev;
    if (fn) *fn = g_msi[s].fn;
    return g_msi[s].name;
}

void msi_run(int slot) {
    if (slot >= 0 && slot < g_nmsi && g_msi[slot].handler) g_msi[slot].handler();
}

static struct { volatile uint8_t on; } __attribute__((aligned(64))) g_bh_here[SMP_MAX_CPUS];   /* (every interrupt: a line per core) */
static volatile int g_bh_on = 1;

void msi_set_bh(int irq, void (*fn)(void)) {
    int s = irq - MSI_IRQ_BASE;
    if (s >= 0 && s < g_nmsi) g_msi[s].bh = fn;
}

void msi_bh_enable(int on) { g_bh_on = on; }
int  msi_bh_enabled(void) { return g_bh_on; }

int msi_bh_here(void) {
    int c = cpu_id();
    return c > 0 && c < SMP_MAX_CPUS && g_bh_here[c].on;
}

int msi_bh_begin(int slot, int from_user) {
    int c = cpu_id();
    if (c <= 0 || c >= SMP_MAX_CPUS || !g_bh_on || slot < 0 || slot >= g_nmsi || !g_msi[slot].bh) return 0;
    if (!from_user && !task_ap_idle(c)) return 0;       /* (kernel code there may hold a lock) */
    g_bh_here[c].on = 1;
    return 1;
}

void msi_bh_end(int slot) {
    g_msi[slot].bh();
    g_bh_here[cpu_id()].on = 0;
}

int irq_set_affinity(int irq, int cpu) {
    if (irq >= 0 && irq < 16) return cpu == 0 ? 0 : -1;
    int s = irq - MSI_IRQ_BASE;
    if (s < 0 || s >= g_nmsi || !cpu_ok(cpu)) return -1;
    msi_t* m = &g_msi[s];
    m->cpu = cpu;
    if (m->msix) {                       /* (entry 0 masked while its address changes) */
        m->table[3] |= 1u;
        m->table[0] = address(cpu);
        m->table[3] &= ~1u;
        return 0;
    }
    /* one 32-bit write: the device sends to the old core or the new one,
     * never half of each (an interrupt already on its way still arrives) */
    uint8_t mask = (uint8_t)(data_off(m) + 4);
    if (m->maskable) pci_write32(m->bus, m->dev, m->fn, mask, 1);
    pci_write32(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 4), address(cpu));
    if (m->maskable) pci_write32(m->bus, m->dev, m->fn, mask, 0);
    return 0;
}

int irq_get_affinity(int irq) {
    int s = irq - MSI_IRQ_BASE;
    return s >= 0 && s < g_nmsi ? g_msi[s].cpu : 0;
}

void msi_resume(void) {
    for (int s = 0; s < g_nmsi; s++) program(&g_msi[s], s);
}

#else   /* 32-bit: the 8259 only */

int msi_install(const pci_dev_t* d, void (*handler)(void), const char* name) { (void)d; (void)handler; (void)name; return -1; }
int msi_count(void) { return 0; }
int msi_is_msix(int irq) { (void)irq; return 0; }
const char* msi_info(int irq, uint8_t* bus, uint8_t* dev, uint8_t* fn) { (void)irq; (void)bus; (void)dev; (void)fn; return NULL; }
void msi_run(int slot) { (void)slot; }
void msi_set_bh(int irq, void (*fn)(void)) { (void)irq; (void)fn; }
int  msi_bh_here(void) { return 0; }
void msi_bh_enable(int on) { (void)on; }
int  msi_bh_enabled(void) { return 0; }
int  msi_bh_begin(int slot, int from_user) { (void)slot; (void)from_user; return 0; }
void msi_bh_end(int slot) { (void)slot; }
int irq_set_affinity(int irq, int cpu) { return irq >= 0 && irq < 16 && cpu == 0 ? 0 : -1; }
int irq_get_affinity(int irq) { (void)irq; return 0; }
void msi_resume(void) {}

#endif
