#!/usr/bin/env python3
# (trial only) the kernel checks its heap every second, and that nobody writes to an app page that is free
import sys
from pathlib import Path
R = Path(sys.argv[1] if len(sys.argv) > 1 else '.')
def r(f, a, b, n=1):
    p = R / f; s = p.read_text(); assert s.count(a) == n, (f, a, s.count(a)); p.write_text(s.replace(a, b))
p = R / 'kernel/kheap.c'
p.write_text(p.read_text() + '''
#include "serial.h"
#include "idt.h"
#include "task.h"
static void hw_line(const char* what, uintptr_t a) {
    static char l[200];
    if (a < 0x100000 || a >= 0xE0000000u) { ksnprintf(l, sizeof l, "%s %p: not in the heap\\n", what, (void*)a); serial_panic_write(l); return; }
    a &= ~(uintptr_t)15;
    for (int k = -4; k < 6; k++) {
        const uint64_t* w = (const uint64_t*)(a + (intptr_t)k * 32);
        ksnprintf(l, sizeof l, "%s %p%s %llx %llx %llx %llx\\n", what, (const void*)w, k ? "  " : " *", (unsigned long long)w[0],
                  (unsigned long long)w[1], (unsigned long long)w[2], (unsigned long long)w[3]);
        serial_panic_write(l);
    }
}
static int hw_in(const void* p) { return (uintptr_t)p >= 0x100000 && (uintptr_t)p < 0xE0000000u && !((uintptr_t)p & 15); }
void heapwatch(void) {
    task_set_background();
    for (uint32_t round = 0;; round++) {
        task_sleep_ms(1000);
        const char* why = NULL;
        uint32_t n = 0;
        uintptr_t f = spin_lock_irq(&g_lock);
        block_t* prev = NULL, *b;
        for (b = g_head; b; prev = b, b = b->next, n++) {
            if (!hw_in(b)) why = "a next that is no block";
            else if (b->used != 0 && b->used != HEAP_MAGIC && b->used != HEAP_CACHED) why = "a header overwritten";
            else if (b->prev != prev) why = "a back link wrong";
            else if (!b->used) {
                flink_t* l = LINKS(b);
                if ((l->next && !hw_in(l->next)) || (l->prev && !hw_in(l->prev))) why = "a free block's links overwritten";
                else if (l->next && LINKS(l->next)->prev != b) why = "a free list broken";
            }
            if (why) break;
        }
        if (why) {
            serial_panic_write("\\n*** HEAPWATCH: ");
            serial_panic_write(why);
            serial_panic_write("\\n");
            hw_line("prev", (uintptr_t)prev);
            hw_line("this", (uintptr_t)b);
            kernel_panic(why);
        }
        static struct { uint32_t size, n; } h[64];
        int nh = 0;
        if (round % 10 == 0) for (b = g_head; b; b = b->next) {
            if (!b->used || b->size < 4096) continue;
            int k = 0;
            while (k < nh && h[k].size != b->size) k++;
            if (k == nh) { if (nh == 64) continue; h[nh].size = b->size; h[nh++].n = 0; }
            h[k].n++;
        }
        spin_unlock_irq(&g_lock, f);
        if (round % 10 == 0) {
            uint64_t upage_used_bytes(void), upage_held_bytes(void);
            klog("heapwatch: %u blocks fine, app pages %llu KiB in %llu KiB:", n, (unsigned long long)(upage_used_bytes() >> 10), (unsigned long long)(upage_held_bytes() >> 10));
            for (int k = 0; k < nh; k++) if ((uint64_t)h[k].size * h[k].n > (1u << 20)) klog(" %ux%u", h[k].n, h[k].size);
            klog("\\n");
        }
    }
}
''')
r('kernel/zswap.c', '    task_create("zswap", zswap_task);\n', '    task_create("zswap", zswap_task);\n    void heapwatch(void);\n    task_create("heapwatch", heapwatch);\n')
U = 'kernel/upage.c'
s = (R / U).read_text()
i = s.index('/* (the lock held) one of c\'s free pages */')
s = s[:i] + '''#include "idt.h"
#include "serial.h"
#define DEAD 0xDBDBDBDBDBDBDBDBull
static void dead_fill(uintptr_t a) { uint64_t* w = (uint64_t*)a; for (int i = 0; i < 512; i++) w[i] = DEAD; }
static void dead_check(uintptr_t a) {
    const uint64_t* w = (const uint64_t*)a;
    for (int i = 0; i < 512; i++) if (w[i] != DEAD) {
        static char l[160];
        serial_panic_write("\\n*** UPAGE: a free page was written to\\n");
        for (int k = i & ~3; k < 512 && k < (i & ~3) + 32; k += 4) {
            ksnprintf(l, sizeof l, "  %p+%x: %llx %llx %llx %llx\\n", (void*)a, k * 8, (unsigned long long)w[k], (unsigned long long)w[k + 1], (unsigned long long)w[k + 2], (unsigned long long)w[k + 3]);
            serial_panic_write(l);
        }
        kernel_panic("a free app page was written to");
    }
}
''' + s[i:]
def rr(a, b):
    global s
    assert s.count(a) == 1, (a, s.count(a)); s = s.replace(a, b)
rr('    if (!mem) { kfree(c); return NULL; }\n    c->base = mem;\n', '    if (!mem) { kfree(c); return NULL; }\n    c->base = mem;\n    for (uint32_t i = 0; i < c->npages; i++) dead_fill_(mem + (uintptr_t)i * 4096u);\n')
rr('static pchunk_t* new_chunk(void) {\n', 'static void dead_fill_(uintptr_t a) { uint64_t* w = (uint64_t*)a; for (int i = 0; i < 512; i++) w[i] = 0xDBDBDBDBDBDBDBDBull; }\nstatic pchunk_t* new_chunk(void) {\n')
rr('        g_used += 4096;\n', '        g_used += 4096;\n        dead_check(c->base + (uintptr_t)(w * 64 + b) * 4096u);\n')
rr('        g_used -= 4096;\n        c->nused--;\n', '        g_used -= 4096;\n        dead_fill((uintptr_t)p & ~(uintptr_t)4095);\n        c->nused--;\n')
(R / U).write_text(s)
print('heap watch: in')
