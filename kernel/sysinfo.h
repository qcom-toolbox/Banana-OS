/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SYSINFO_H
#define SYSINFO_H

#include "types.h"

typedef struct {
    char     cpu_vendor[13];    /* e.g. "GenuineIntel" */
    char     cpu_brand[49];     /* full CPU name string */
    uint32_t cpu_cores;         /* physical cores per package (best effort) */
    uint32_t cpu_threads;       /* logical threads per package */
    uint32_t cpu_family;
    uint32_t cpu_model;
    uint32_t cpu_stepping;
    uint32_t cpu_has_ht;        /* 1 if Hyper-Threading flag set */
    uint32_t mem_kb;            /* usable firmware RAM in KiB, including above 4 GiB */
    int      uefi;              /* booted through UEFI firmware (else BIOS) */
    char     cmdline[256];      /* from the loader ("medium=live-cd", "boottsc=...") */
    uint32_t biosdev;           /* BIOS boot drive (0x80.. = hard disk), if has_biosdev */
    int      has_biosdev;
    uint8_t  rsdp[36];          /* GRUB's copy of the ACPI RSDP (kernel/smp.c), if has_rsdp */
    int      has_rsdp;
    char     names[4][96];      /* by the firmware: the computer's maker and model, its version, its board, the firmware's own */
    uint32_t s3_wake_page;      /* available conventional RAM reserved for the wake trampoline */
} sysinfo_t;

void sysinfo_init(uint32_t mb_info_addr);
void sysinfo_init_mb2(uint32_t mb2_info_addr);
const sysinfo_t* sysinfo_get(void);

/* 1 when started from a CD/DVD (the live system), not from an installed disk */
int sysinfo_live_boot(void);
void sysinfo_log_boot(void);

#endif
