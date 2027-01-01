/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PAGING_H
#define PAGING_H

#include "types.h"

/*
 * Device memory above 4 GiB. The 64-bit kernel identity-maps the first
 * 4 GiB at boot (boot/boot64.asm); UEFI firmware likes to put 64-bit
 * PCI BARs (NVMe, graphics, sometimes xHCI / HDA) higher than that.
 * mmio_map() identity-maps such a range too (2 MiB pages, uncached), so
 * the physical address can be used as a pointer.
 *
 * Returns 1 if [phys, phys + size) is usable now; the 32-bit kernel cannot
 * reach above 4 GiB (0 then).
 */
int mmio_map(uint64_t phys, uint64_t size);

/* 64-bit kernel: identity-maps RAM above 4 GiB ([phys, phys + size), whole
 * 2 MiB pages, cached) - kernel/hmem.c; 1, or 0 where that is not possible */
int paging_map_ram(uint64_t phys, uint64_t size);

/* 32-bit kernel: paging on, the first 4 GiB identity-mapped (supervisor
 * only) - kernel/kernel.c, first thing; nothing on the 64-bit kernel */
void paging_init(void);

/* 64-bit kernel: unmaps page 0, so NULL pointer accesses fault */
void paging_guard_null(void);

/* 64-bit kernel: makes [addr, addr + size) (4 KiB pages, below 4 GiB)
 * fault on any access (guard = 1) or usable again (guard = 0) - guard
 * pages under app stacks. Returns 0 where that is not possible. */
int  paging_guard(uintptr_t addr, uint32_t size, int guard);

/* Write-combining for framebuffers (64-bit kernel): paging_pat_init() sets
 * the page attribute table on this CPU (every CPU must, before using such
 * pages: the boot one first, each other one when it starts) - PWT alone
 * then means write-combining; paging_set_wc() maps a range so. 0, or -1
 * (32-bit kernel, no PAT). */
void paging_pat_init(void);
int  paging_set_wc(uint64_t phys, uint64_t size);
/* the page-table bits that make a 4 KiB page write-combining (uncached
 * without PAT) */
uint64_t paging_user_wc_bits(void);

/* No-execute (64-bit kernel, a processor with NX): paging_nx_init() turns
 * EFER.NXE on (on the boot core, before the others start: they and S3
 * resume copy its EFER) and marks every page of the kernel's identity map
 * no-execute but the 2 MiB pages its code is in (the low 2 MiB with the
 * application processors' start code among them). paging_nx() is the
 * page-table bit then (bit 63), else 0 - also on the 32-bit kernel, whose
 * page tables have no such bit. */
void     paging_nx_init(void);
uint64_t paging_nx(void);
/* 1 if the kernel's tables let code at addr run (mapped, no no-execute bit) */
int      paging_runnable(uintptr_t addr);
/* 64-bit: the kernel's code and constants are only read from now on (after
 * paging_nx_init(), before the other cores start; "rodata=off" on its
 * command line leaves them be). paging_writable(): 1 if ring 0 may write
 * at addr. */
void     paging_kernel_shut(const char* cmdline);
int      paging_writable(uintptr_t addr);

/* SMEP and SMAP (64-bit kernel, a processor with them): ring 0 cannot run a
 * program's page, nor read or write one but where kernel/uaccess.h opens it.
 * On the boot core, before the others start (they and S3 resume copy its
 * CR4); "nosmep" and "nosmap" on the kernel's command line leave them off. */
void     paging_user_init(const char* cmdline);
void     paging_user_core(void);
/* what is on: bit 0 SMEP, bit 1 SMAP */
int      paging_user_guard(void);
/* 1 if addr is on a page a program may touch, in the tables loaded now */
int      paging_user_page(uintptr_t addr);

/* the kernel's own page tables: what CR3 holds outside of apps
 * (kernel/uspace.c); 0 on a 32-bit processor without PSE (no paging) */
uintptr_t paging_kernel_cr3(void);

#endif
