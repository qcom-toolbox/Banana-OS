/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POLARIS_VM_H
#define POLARIS_VM_H
/* Polaris (RX 400 / 500): the apps' own GPU address spaces - VM contexts
 * 1-15 (kernel/polaris_vm.c, after Linux's gmc_v8_0.c and amdgpu_vm.c).
 * GPU.md, section 9, step 4. An app's commands reach only what is mapped in
 * its context: what replaces section 8's command checker. */
#include "types.h"

/* 64 GiB an address space, two levels as amdgpu_vm_adjust_size(64, 9, 1, 40):
 * a page directory, then page tables of 512 entries (2 MiB each) */
#define POL_VM_SIZE   (64ull << 30)

typedef struct pol_vm pol_vm_t;

/* contexts 1-15 set up (each pointing at an empty directory until an app takes
 * it); the page tables' pool: pool_bytes of video memory from pool_off (the
 * CPU-visible part). 0, or -1 (why) */
int  pol_vm_init(uint64_t pool_off, uint64_t pool_bytes, char* why, int cap);
int  pol_vm_ready(void);
uint64_t pol_vm_pool_end(void);                 /* where the page tables' pool ends (video memory offset) */
/* an app's address space (its context number: pol_vm_id) - NULL when all 15 are taken */
pol_vm_t* pol_vm_create(void);
void      pol_vm_destroy(pol_vm_t* vm);
uint32_t  pol_vm_id(const pol_vm_t* vm);
/* n pages of system memory at va (page-aligned, inside POL_VM_SIZE): 0, or -1 */
int  pol_vm_map(pol_vm_t* vm, uint64_t va, const uint64_t* phys, uint32_t n, int writable);
/* n pages of video memory from offset vram_off (page-aligned) at va: 0, or -1 */
int  pol_vm_map_vram(pol_vm_t* vm, uint64_t va, uint64_t vram_off, uint32_t n, int writable);
void pol_vm_unmap(pol_vm_t* vm, uint64_t va, uint32_t n);
/* where va leads in vm (as the card walks it): the physical address (video
 * memory: its MC address), ~0 if not mapped */
uint64_t pol_vm_translate(const pol_vm_t* vm, uint64_t va);
/* the last access outside an app's mappings (contexts 1-15 share the report):
 * 1 and its context and address (then cleared), or 0 */
int  pol_vm_fault(uint32_t* vmid, uint64_t* va);
/* the proof: two address spaces, the same address in each backed by different
 * memory, a job in each writing there; a third job writing where nothing is
 * mapped faults and lands nowhere. 0 (why: what was seen), or -1 (why) */
int  pol_vm_selftest(char* why, int cap);
const char* pol_vm_status(void);

#endif
