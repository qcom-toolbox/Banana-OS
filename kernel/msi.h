/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MSI_H
#define MSI_H

#include "types.h"
#include "pci.h"

/* Message-signalled interrupts (PCI MSI, 64-bit kernel with the local APIC
 * on). A device that has the MSI capability writes its interrupt straight
 * to one core's local APIC - not through the 8259, which reaches core 0
 * only - so which core runs its handler can be chosen and changed.
 *
 * msi_install: the device's interrupt as MSI (one vector, INTx off) - or,
 * with no MSI capability, MSI-X: entry 0 of its table, every other entry
 * masked (a driver points all its sources at entry 0: msi_is_msix) -
 * handled by `handler` on core 0 at first; its IRQ number (MSI_IRQ_BASE
 * and up: /proc/interrupts, `irqaffinity`), or -1 when it has no MSI, the
 * local APIC is off, all MSI_MAX are taken or the command line says
 * "nomsi" - the caller then uses its INTx line (irq_install).
 * Handlers may then run on any core: what they touch must allow that
 * (read and acknowledge the device, task_wake / io_wake / net_irq_notify). */
#define MSI_IRQ_BASE 16
#define MSI_MAX      32
int  msi_install(const pci_dev_t* d, void (*handler)(void), const char* name);
int  msi_is_msix(int irq);              /* (virtio and NVMe set their vectors / masks for it) */
int  msi_count(void);                    /* installed so far: IRQs MSI_IRQ_BASE .. + n - 1 */
/* the device of an MSI IRQ: its driver's name, NULL if there is none */
const char* msi_info(int irq, uint8_t* bus, uint8_t* dev, uint8_t* fn);

/* Interrupt affinity: the core IRQ irq is delivered to. Lines 0-15 (the
 * 8259) can only be core 0's. irq_set_affinity: 0, or -1 (no such IRQ or
 * core, or a line other than to core 0). */
int  irq_set_affinity(int irq, int cpu);
int  irq_get_affinity(int irq);

void msi_run(int slot);                  /* (the interrupt: kernel/idt.c) */
void msi_resume(void);                   /* after S3: every device's MSI set again */

#endif
