/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POLARIS_GMC_H
#define POLARIS_GMC_H
/* Polaris (RX 400 / 500): the memory controller and the GART (kernel/polaris_gmc.c,
 * after Linux's gmc_v8_0.c). GPU.md, section 9, step 2. */
#include "radeon.h"

/* the memory controller programmed and context 0's page table (the GART) on:
 * vram_cpu is the video memory BAR, visible its size, table_off where in it the
 * page table goes (512 KiB). 0 (why: what it set up), or -1 (why: what failed) */
int  pol_gmc_init(radeon_t* r, uintptr_t vram_cpu, uint64_t visible, uint64_t table_off, char* why, int cap);
int  pol_gmc_ready(void);
const char* pol_gmc_status(void);
uint64_t pol_gart_start(void);                  /* its GPU address */
uint32_t pol_gart_pages(void);
/* n pages of system memory at GART page first: their GPU address (0: out of range) */
uint64_t pol_gart_bind(uint32_t first, const uint64_t* phys, uint32_t n);
void     pol_gart_unbind(uint32_t first, uint32_t n);
/* the physical address a GART address leads to, ~0 if none (a check) */
uint64_t pol_gart_translate(uint64_t gpu);

/* for the VM contexts (kernel/polaris_vm.c) */
radeon_t* pol_gmc_card(void);                    /* NULL until the GART is on */
uintptr_t pol_gmc_vram_cpu(void);
uint64_t pol_gmc_vram_start(void);
uint64_t pol_gmc_visible(void);
uint64_t pol_gmc_vram_size(void);                 /* all of it (CONFIG_MEMSIZE) */
uint64_t pol_gmc_dummy(void);                     /* the dummy page (physical) */
void     pol_gmc_hdp_flush(void);                 /* the CPU's writes to video memory seen by the GPU */

#endif
