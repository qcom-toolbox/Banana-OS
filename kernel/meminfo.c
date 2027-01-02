/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "meminfo.h"
#include "kheap.h"
#include "fs.h"
#include "sysinfo.h"
#include "hmem.h"
#include "timer.h"
#ifndef __x86_64__
#include "builtin_apps.h"
#define pages_spare() 0u
#else
#include "upage.h"
#define builtin_released_bytes() 0u     /* (the 64-bit kernel has no packages in it) */
/* programs' pages come from blocks of 2 MiB (kernel/upage.c): what is free in
 * those is free - the next program's pages come from there first, and they are
 * moved together when something else needs the room. (It was counted as used:
 * after a few programs, tens of MB seemed never to have come back.) */
static uint32_t pages_spare(void) {
    uint64_t used = upage_used_bytes(), held = upage_held_bytes();
    return held > used ? (uint32_t)((held - used) >> 10) : 0;
}
#endif

extern char _kernel_end[];   /* boot/linker.ld: the image starts at 1 MB */

void meminfo_get(meminfo_t* m) {
    uint32_t kernel = (uint32_t)(uintptr_t)_kernel_end - 0x100000u - builtin_released_bytes();   /* (given to the heap) */
    uint32_t heap_total = kheap_total_bytes(), heap_used = kheap_used_bytes();
    uint32_t high_kb = (uint32_t)(hmem_total_bytes() >> 10), high_used_kb = (uint32_t)(hmem_used_bytes() >> 10);
    m->kernel_kb = (kernel + 1023u) >> 10;
    m->total_kb = m->kernel_kb + (heap_total >> 10) + high_kb;
    m->used_kb = m->kernel_kb + ((heap_used + 1023u) >> 10) + high_used_kb;
    m->free_kb = ((heap_total - heap_used) >> 10) + (high_kb - high_used_kb);
    uint32_t spare = pages_spare();
    if (spare > m->used_kb - m->kernel_kb) spare = m->used_kb - m->kernel_kb;     /* (read a moment apart) */
    m->used_kb -= spare;
    m->free_kb += spare;
    /* (these two look at every file: programs ask for the memory each time
     * they start, and the answer of a moment ago will do) */
    static uint32_t when, evictable, files;
    if (!when || timer_ms() - when > 200) { evictable = fs_evictable_bytes(); files = fs_ram_used_bytes(); when = timer_ms() | 1; }
    m->files_kb = (files + 1023u) >> 10;
    m->cached_kb = evictable >> 10;
    m->avail_kb = m->free_kb + m->cached_kb;
    m->largest_kb = kheap_largest_free() >> 10;
    m->installed_kb = sysinfo_get()->mem_kb;
    if (m->installed_kb < m->total_kb) m->installed_kb = m->total_kb;
}
