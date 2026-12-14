/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef BANANA_DRVHOST_H
#define BANANA_DRVHOST_H
/*
 * A Driver Kit driver in ring 3 (64-bit kernel): the driver's code runs in
 * a process of its own, the driver host (apps/drvhost), which gives it the
 * Driver Kit's table (driver-sdk/banana_driver.h) - every entry a call of
 * the host's that asks the kernel with the system call drv_call (API
 * version 37, only for a process the kernel started as a driver host).
 *
 * The kernel's calls into the driver (a display's set_mode, a network
 * card's send, a USB driver's attach, a power provider's sample...) are
 * requests the host's worker threads take (DH_CALL_WAIT), run, and answer
 * (DH_CALL_DONE). Data for them is in the call's slot of the shared area
 * (DH_SHARED): memory of the host's that the kernel reaches too.
 *
 * Interrupts: the kernel holds the line (masked) from the interrupt until
 * the host's thread for it ran the driver's handlers (DH_IRQ_WAIT,
 * DH_IRQ_DONE).
 *
 * The kernel (drivers/drvhost.c) checks everything: a driver reaches only
 * the PCI functions it was offered or took, their memory and I/O ports
 * (a display also VGA's), memory it was given.
 */
#ifdef BANANA_KERNEL
#include "../kernel/types.h"
#else
#include <stdint.h>
#endif

#define DH_VERSION    1u
#define DH_SLOTS      32               /* calls in flight */
#define DH_SLOT_BYTES 16384u           /* each call's data: a 64x64 cursor fits */
#define DH_SHARED_BYTES (DH_SLOTS * DH_SLOT_BYTES)
#define DH_WORKERS    4                /* the host's threads taking calls */

enum {
    DH_LOAD = 1,     /* a path, b uintptr_t* entry: the driver's image, loaded in the host */
    DH_LOG,          /* a text */
    DH_PCI_GET,      /* a index, b bdrv_pci_t* */
    DH_PCI_READ,     /* a bdrv_pci_t*, b offset, c width: the value */
    DH_PCI_WRITE,    /* a bdrv_pci_t*, b offset, c width, d value (a function it may drive) */
    DH_PCI_BAR,      /* a bdrv_pci_t*, b bar, c int* is_io: memory mapped in the host, or the port base */
    DH_PCI_ENABLE,   /* a bdrv_pci_t*: bus master, memory, I/O on - and the function is the driver's */
    DH_PCI_IDS,      /* a bdrv_pci_id_t*, b count: what the driver asks for (register_pci_driver) */
    DH_PCI_OFFER,    /* a bdrv_pci_t*: about to probe it: 0 if it may (else -1) */
    DH_PCI_PROBED,   /* a bdrv_pci_t*, b probe's result, c the driver's name */
    DH_PORT_IN,      /* a port, b width */
    DH_PORT_OUT,     /* a port, b width, c value */
    DH_MMIO_MAP,     /* a physical address, b size: mapped in the host */
    DH_DMA_ALLOC,    /* a size, b alignment, c uint64_t* physical: memory at its physical address */
    DH_IRQ_INSTALL,  /* a line */
    DH_IRQ_WAIT,     /* a line: 1 an interrupt came (the line held), 0 none yet, -1 stop */
    DH_IRQ_DONE,     /* a line: the handlers ran, release it */
    DH_SHARED,       /* the shared area's address */
    DH_CALL_WAIT,    /* a worker, b dh_call_t*: 1 a call, 0 none yet, -1 stop */
    DH_CALL_DONE,    /* a the call's id, b its result */
    DH_STATUS,       /* a what banana_driver_main returned */
    DH_REG_DISPLAY,  /* a bdrv_display_t*, b bdrv_pci_t* (or 0) */
    DH_EXT,          /* a an extension call (DHX_*), b uint64_t args[6]: the extension tables' calls */
    DH_VA_PHYS,      /* a an address of the host's memory or a mapping: its physical address */
};

/* the extension tables' calls (banana_driver_ext.h), DH_EXT */
enum {
    DHX_NET_ADD = 1, DHX_NET_REMOVE, DHX_NET_RX,
    DHX_WIFI_ADD, DHX_WIFI_REMOVE, DHX_WIFI_RX,
    DHX_USB_ADD, DHX_USB_INFO, DHX_USB_CONFIG, DHX_USB_CONTROL, DHX_USB_ENDPOINT, DHX_USB_DMA,
    DHX_XFER_CREATE, DHX_XFER_SUBMIT, DHX_XFER_STATUS, DHX_XFER_RELEASE,
    DHX_POWER_SNAPSHOT, DHX_POWER_ADD, DHX_POWER_REMOVE, DHX_BRIGHTNESS, DHX_POWER_ROLE, DHX_USBC_STATUS,
    DHX_FW_READ,
};

/* a call into the driver: fn(a[0], ... a[5]); its result is an int */
typedef struct {
    uint32_t id;                       /* DH_CALL_DONE's */
    uint32_t flags;                    /* DH_ASYNC: nobody waits for the result */
    uint64_t fn;
    uint64_t a[6];
} dh_call_t;
#define DH_ASYNC 1u

#endif
