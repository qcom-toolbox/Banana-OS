/* SPDX-License-Identifier: BSD-2-Clause */
/* Drivers that misbehave (tools/test_driver_ring3_vm.py): in ring 3 each
 * must be stopped - or refused - with the system going on.
 *   BAD_MODE 1: writes over the kernel's memory
 *   BAD_MODE 2: cli; hlt (instructions only the kernel may run)
 *   BAD_MODE 3: the keyboard controller's port (0x64: 0xFE resets the PC)
 *               and another device's configuration space */
#include "banana_driver.h"
#ifndef BAD_MODE
#define BAD_MODE 1
#endif
int banana_driver_main(const banana_driver_api_t* api) {
#if BAD_MODE == 1
    api->log("bad-write: writing over the kernel at 0x100000");
    *(volatile uint32_t*)(uintptr_t)0x100000 = 0xDEADBEEFu;
    api->log("bad-write: STILL RUNNING after the write");
#elif BAD_MODE == 2
    api->log("bad-cli: cli; hlt");
    __asm__ volatile("cli; hlt");
    api->log("bad-cli: STILL RUNNING after cli; hlt");
#else
    uint32_t v = api->port_in(0x64, 1);
    api->port_out(0x64, 1, 0xFE);
    bdrv_pci_t d;
    uint32_t before = 0, after = 0;
    if (api->pci_get(0, &d) == 0) {
        before = api->pci_read(&d, 0x04, 2);
        api->pci_write(&d, 0x04, 2, 0);                  /* (the host bridge: memory decoding off) */
        after = api->pci_read(&d, 0x04, 2);
    }
    api->log("bad-port: port 0x64 read 0x%x, still running; command %x -> %x", v, before, after);
#endif
    return 0;
}
