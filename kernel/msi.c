/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "msi.h"
#include "idt.h"
#include "smp.h"
#include "sysinfo.h"
#include "kstring.h"
#include "serial.h"

#ifdef __x86_64__

typedef struct {
    void (*handler)(void);
    const char* name;
    uint8_t bus, dev, fn;
    uint8_t cap;                         /* the MSI capability's offset */
    uint8_t is64, maskable;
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

/* address, data, mask, enable - one vector */
static void program(msi_t* m, int slot) {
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

int msi_install(const pci_dev_t* d, void (*handler)(void), const char* name) {
    if (!d || !handler || !smp_apic_on() || g_nmsi >= MSI_MAX) return -1;
    if (strstr(sysinfo_get()->cmdline, "nomsi")) return -1;
    int slot = g_nmsi;
    msi_t* m = &g_msi[slot];
    memset(m, 0, sizeof *m);
    m->bus = d->bus; m->dev = d->dev; m->fn = d->fn;
    m->cap = find_cap(m, 0x05);
    if (!m->cap) {
        klog("msi: %s (%02x:%02x.%x) has no MSI capability%s - its INTx line\n", name ? name : "?", m->bus, m->dev, m->fn,
             find_cap(m, 0x11) ? " (MSI-X only)" : "");
        return -1;
    }
    uint16_t ctl = pci_read16(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 2));
    m->is64 = (ctl >> 7) & 1;
    m->maskable = (ctl >> 8) & 1;
    m->cpu = 0;
    m->handler = handler;
    m->name = name ? name : "?";
    __sync_synchronize();
    g_nmsi = slot + 1;
    program(m, slot);
    klog("msi: %s (%02x:%02x.%x) irq %d, vector 0x%x, core 0\n", m->name, m->bus, m->dev, m->fn,
         MSI_IRQ_BASE + slot, IRQ_VEC_MSI + slot);
    return MSI_IRQ_BASE + slot;
}

int msi_count(void) { return g_nmsi; }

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

int irq_set_affinity(int irq, int cpu) {
    if (irq >= 0 && irq < 16) return cpu == 0 ? 0 : -1;
    int s = irq - MSI_IRQ_BASE;
    if (s < 0 || s >= g_nmsi || !cpu_ok(cpu)) return -1;
    msi_t* m = &g_msi[s];
    m->cpu = cpu;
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
const char* msi_info(int irq, uint8_t* bus, uint8_t* dev, uint8_t* fn) { (void)irq; (void)bus; (void)dev; (void)fn; return NULL; }
void msi_run(int slot) { (void)slot; }
int irq_set_affinity(int irq, int cpu) { return irq >= 0 && irq < 16 && cpu == 0 ? 0 : -1; }
int irq_get_affinity(int irq) { (void)irq; return 0; }
void msi_resume(void) {}

#endif
