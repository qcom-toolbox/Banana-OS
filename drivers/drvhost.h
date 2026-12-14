/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DRVHOST_H
#define DRVHOST_H
#include "types.h"
/*
 * Driver Kit drivers in ring 3 (64-bit kernel): each one in a process of
 * its own, the driver host (apps/drvhost; sdk/include/banana_drvhost.h).
 * This is the kernel's side: starting the host, its system call
 * (drv_call), the kernel's calls into the driver, its interrupts, and what
 * happens when it stops.
 */

/* starts the host for driver module mod (driver.c's index) on the driver
 * file path, and waits until its banana_driver_main returned: 0 (*status:
 * what it returned), or -1 with err */
int  drvhost_start(int mod, const char* path, const char* name, int* status, char* err, int ecap);

/* the host's system call (kernel/app.c: only from the host of mod) */
long drvhost_syscall(int mod, int op, long a, long b, long c, long d, long e);

/* the host of mod ended (exit, crash, killed): its devices are let go */
void drvhost_exited(int mod, int code, const char* why);

/* a call into the driver: fn(a[0..5]) run by the host. `in` is copied into
 * the call's slot of the shared area first and `out` back from it after
 * (if waited for); ptr[i]: a[arg] = the slot's address + off */
typedef struct { int arg; uint32_t off; } dh_ptr_t;
typedef struct {
    uintptr_t   fn;
    uint64_t    a[6];
    int         async;                 /* 1: queued, nobody waits (the result is 0) */
    const void* in;  uint32_t in_len;
    void*       out; uint32_t out_len;
    dh_ptr_t    ptr[2]; int nptr;
    uint32_t    timeout_ms;            /* 0: 3000 */
    const void* tag;                   /* async: not queued again while one with it waits */
    volatile int* store;               /* async: where its result goes when it comes */
} dh_req_t;
int  drvhost_call(int mod, dh_req_t* r);
/* a call with this tag is running now (a network card's poll: receive
 * is allowed only then) */
int  drvhost_running(int mod, const void* tag);
int  drvhost_alive(int mod);

/* `drivers`: "ring 3, app 12, 40 calls" / "stopped: ..." */
void drvhost_describe(int mod, char* buf, int cap);
/* a display's framebuffer the host gave (its address there): the physical
 * address, if it is memory of the driver's devices (else 0) */
uint64_t drvhost_fb_phys(int mod, uint64_t va);

/* drivers/driver.c's side of it */
#include "pci.h"
#ifdef BANANA_DRIVER_H
int  driver_r3_display(int mod, uintptr_t ud, const bdrv_display_t* copy, const char* name, const bdrv_pci_t* dev);
#endif
void driver_r3_bound(int mod, const pci_dev_t* d);
void driver_r3_gone(int mod);
#endif
