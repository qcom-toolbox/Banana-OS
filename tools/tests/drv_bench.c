/* SPDX-License-Identifier: BSD-2-Clause */
/* dkbench: what a Driver Kit driver pays for its calls, its device's
 * registers and its interrupts (QEMU -device edu), ring 0 against ring 3
 * (tools/test_driver_ring3_vm.py --bench). */
#include "banana_driver.h"
static uint64_t g_regs;
static volatile int g_done;
static volatile uint32_t g_irqs;
static void irq(void* ctx) {
    (void)ctx;
    uint32_t st = *bdrv_reg32(g_regs, 0x24);
    if (!st) return;
    *bdrv_reg32(g_regs, 0x64) = st;
    g_irqs++;
    g_done = 1;
}
static int probe(const bdrv_pci_t* d) {
    bdrv->pci_enable(d);
    int io = 0;
    g_regs = bdrv->pci_bar(d, 0, &io);
    if (!g_regs || io) return -1;
    uint32_t t0 = bdrv->ticks_ms();
    uint32_t sum = 0;
    for (int i = 0; i < 20000; i++) sum += bdrv->pci_read(d, 0, 4);
    uint32_t t1 = bdrv->ticks_ms();
    bdrv->log("dkbench: 20000 kernel calls (pci_read) in %u ms", t1 - t0);
    t0 = bdrv->ticks_ms();
    for (int i = 0; i < 200000; i++) sum += *bdrv_reg32(g_regs, 0x00);
    t1 = bdrv->ticks_ms();
    bdrv->log("dkbench: 200000 register reads in %u ms (%x)", t1 - t0, sum & 1);
    if (!d->irq_line || d->irq_line > 15 || bdrv->irq_install(d->irq_line, irq, 0) != 0) {
        bdrv->log("dkbench: no interrupt line");
        return 0;
    }
    int ok = 0;
    t0 = bdrv->ticks_ms();
    for (int i = 0; i < 500; i++) {
        g_done = 0;
        *bdrv_reg32(g_regs, 0x20) = 0x80;           /* an interrupt when done */
        *bdrv_reg32(g_regs, 0x08) = 5;              /* 5! */
        uint32_t s = bdrv->ticks_ms();
        while (!g_done && bdrv->ticks_ms() - s < 200) ;
        if (g_done) ok++;
    }
    t1 = bdrv->ticks_ms();
    bdrv->log("dkbench: %d of 500 interrupts in %u ms", ok, t1 - t0);
    return 0;
}
static const bdrv_pci_id_t IDS[] = { { 0x1234, 0x11E8, 0xFF, 0xFF } };
static const bdrv_pci_driver_t DRV = { "dkbench", "Driver Kit benchmark (QEMU edu)", IDS, 1, probe };
int banana_driver_main(const banana_driver_api_t* api) {
    return api->register_pci_driver(&DRV) > 0 ? 0 : 1;
}
