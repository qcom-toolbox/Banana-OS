/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Driver Kit drivers in ring 3: the kernel's side (drivers/drvhost.h,
 * sdk/include/banana_drvhost.h). A driver module runs in its host's
 * process (apps/drvhost); everything it asks the kernel for comes here
 * through drv_call and is checked against what the driver was given:
 *  - PCI functions: ones that match the IDs it registered and no other
 *    driver drives (a display may take its card from the built-in driver),
 *    offered before its probe and kept if the probe took them;
 *  - their memory BARs (mapped uncached into the host) and I/O BARs, and a
 *    display's VGA ports and memory;
 *  - DMA memory: the host's own, at its physical address;
 *  - interrupts: its devices' legacy lines, held masked from the
 *    interrupt until its handlers ran in the host.
 * The kernel's calls into the driver are queued for the host's workers;
 * a driver that does not answer in time, or whose host ends, is stopped
 * and its devices let go. */
#ifdef __x86_64__
#define BANANA_KERNEL
#include "../driver-sdk/banana_driver.h"
#include "../driver-sdk/banana_driver_ext.h"
#include "../sdk/include/banana_drvhost.h"
#include "drvhost.h"
#include "ubuf.h"
#include "driver.h"
#include "driver_ext.h"
#include "app.h"
#include "gpu.h"
#include "idt.h"
#define io_wait io_port_pause              /* (io.h's port pause, not iowait.h's wait) */
#include "io.h"
#undef io_wait
#include "fs.h"
#include "iowait.h"
#include "kheap.h"
#include "kstring.h"
#include "paging.h"
#include "pci.h"
#include "serial.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"

#define MODS     16                    /* driver.c's MOD_MAX */
#define DEVS     8                     /* PCI functions a driver may have */
#define MAPS     32
#define IRQS     4
#define IDS      64

enum { S_FREE, S_QUEUED, S_TAKEN, S_DONE };
typedef struct {
    volatile int state;
    uint32_t     id;
    dh_call_t    c;
    volatile int result;
    int          async;
    const void*  tag;
    volatile int* store;               /* (async) its result, for the caller to look at later */
    volatile int waiter;               /* the task waiting for it (-1: none) */
    iowait_t     w;
} slot_t;

typedef struct {
    uint8_t bus, dev, fn, cls;
    int     taken;                     /* its probe took it (else: offered now) */
} pdev_t;

typedef struct {
    int          used, app, dead, started;
    int          status;
    char         name[32];
    char         why[80];
    uint8_t*     shared;               /* DH_SHARED: the host's memory, the kernel's address too */
    spinlock_t   lock;
    slot_t       slot[DH_SLOTS];
    uint32_t     next_id;
    iowait_t     worker[DH_WORKERS];
    iowait_t     statusw;
    bdrv_pci_id_t ids[IDS]; int nids;
    pdev_t       dev[DEVS]; int ndev;
    struct { uintptr_t va; uint64_t phys, size; } map[MAPS]; int nmap;
    struct { int line; volatile int pending; iowait_t w; } irq[IRQS]; int nirq;
    uint32_t     calls, async_calls, timeouts;
} hmod_t;

static hmod_t g_m[MODS];

static hmod_t* mod_of(int mod) { return mod >= 0 && mod < MODS && g_m[mod].used ? &g_m[mod] : NULL; }
int drvhost_alive(int mod) { hmod_t* m = mod_of(mod); return m && !m->dead; }

/* ── calls into the driver ───────────────────────────────────────── */
static void wake_workers(hmod_t* m) { for (int i = 0; i < DH_WORKERS; i++) io_wake(&m->worker[i]); }

static int slot_done(void* ctx) { return ((slot_t*)ctx)->state == S_DONE; }

int drvhost_running(int mod, const void* tag) {
    hmod_t* m = mod_of(mod);
    if (!m || !tag) return 0;
    for (int i = 0; i < DH_SLOTS; i++) if (m->slot[i].state == S_TAKEN && m->slot[i].tag == tag) return 1;
    return 0;
}

static void kill_host(hmod_t* m, const char* why) {
    if (m->dead) return;
    ksnprintf(m->why, sizeof(m->why), "%s", why);
    klog("driver %s: %s - stopped\n", m->name, why);
    app_kill(m->app);
}

int drvhost_call(int mod, dh_req_t* r) {
    hmod_t* m = mod_of(mod);
    if (!m || m->dead || !r->fn || r->in_len > DH_SLOT_BYTES || r->out_len > DH_SLOT_BYTES) return -1;
    if (!r->async && !io_can_sleep()) return -1;          /* (nowhere to wait: a caller with interrupts off) */
    if ((r->in_len && ubuf_is(r->in)) || (r->out_len && ubuf_is(r->out))) {      /* (a program's memory: kernel/ubuf.h) */
        dh_req_t k = *r;
        uint8_t* b = (uint8_t*)kmalloc(r->in_len + r->out_len);
        if (!b) return -1;
        if (r->in_len) { memcpy(b, r->in, r->in_len); k.in = b; }
        if (r->out_len) { memcpy(b + r->in_len, r->out, r->out_len); k.out = b + r->in_len; }
        int rc = drvhost_call(mod, &k);
        if (r->out_len) memcpy(r->out, b + r->in_len, r->out_len);
        kfree(b);
        return rc;
    }
    uintptr_t f = spin_lock_irq(&m->lock);
    if (r->async && r->tag)
        for (int i = 0; i < DH_SLOTS; i++)
            /* one at a time, as in ring 0: a poll never overlaps itself */
            if ((m->slot[i].state == S_QUEUED || m->slot[i].state == S_TAKEN) && m->slot[i].tag == r->tag) { spin_unlock_irq(&m->lock, f); return 0; }
    int k = -1;
    for (int i = 0; i < DH_SLOTS; i++) if (m->slot[i].state == S_FREE) { k = i; break; }
    if (k < 0) { spin_unlock_irq(&m->lock, f); return -1; }
    slot_t* s = &m->slot[k];
    uint8_t* data = m->shared + (uint32_t)k * DH_SLOT_BYTES;
    if (r->in_len) memcpy(data, r->in, r->in_len);
    if (r->out_len > r->in_len) memset(data + r->in_len, 0, r->out_len - r->in_len);
    s->id = ++m->next_id ? m->next_id : ++m->next_id;
    s->c.id = s->id;
    s->c.flags = r->async ? DH_ASYNC : 0;
    s->c.fn = r->fn;
    for (int i = 0; i < 6; i++) s->c.a[i] = r->a[i];
    for (int i = 0; i < r->nptr && i < 2; i++)
        if (r->ptr[i].arg >= 0 && r->ptr[i].arg < 6) s->c.a[r->ptr[i].arg] = (uint64_t)(uintptr_t)(data + r->ptr[i].off);
    s->async = r->async;
    s->tag = r->tag;
    s->store = r->async ? r->store : NULL;
    s->waiter = r->async ? -1 : task_current_pid();
    s->w.pid = -1; s->w.busy = 0;
    s->result = -1;
    __sync_synchronize();
    s->state = S_QUEUED;
    m->calls++;
    if (r->async) m->async_calls++;
    spin_unlock_irq(&m->lock, f);
    wake_workers(m);
    if (r->async) return 0;
    uint32_t limit = r->timeout_ms ? r->timeout_ms : 3000u;
    uint32_t t0 = timer_ms();
    while (s->state != S_DONE && !m->dead && timer_ms() - t0 < limit)
        io_wait(&s->w, slot_done, s, 100, 1);
    int result;
    f = spin_lock_irq(&m->lock);
    if (s->state == S_DONE) {
        result = s->result;
        if (r->out_len) memcpy(r->out, data, r->out_len);
        s->state = S_FREE;
        spin_unlock_irq(&m->lock, f);
        return result;
    }
    s->waiter = -1;                                     /* (left behind: freed when answered or the host ends) */
    s->async = 1;
    spin_unlock_irq(&m->lock, f);
    if (!m->dead) { m->timeouts++; kill_host(m, "it did not answer a call in time"); }
    return -1;
}

/* ── what the driver may reach ───────────────────────────────────── */
static void from_dev(const pci_dev_t* d, bdrv_pci_t* o) {
    memset(o, 0, sizeof(*o));
    o->bus = d->bus; o->dev = d->dev; o->fn = d->fn; o->irq_line = d->irq_line;
    o->vendor = d->vendor; o->device = d->device;
    o->class_code = d->class_code; o->subclass = d->subclass; o->prog_if = d->prog_if;
    o->revision = (uint8_t)pci_read32(d->bus, d->dev, d->fn, 0x08);
}
/* the real function at bus:dev.fn (what the host says about it is not trusted) */
typedef struct { uint8_t bus, dev, fn; pci_dev_t out; int found; } find_t;
static int find_cb(const pci_dev_t* d, void* ctx) {
    find_t* f = ctx;
    if (d->bus == f->bus && d->dev == f->dev && d->fn == f->fn) { f->out = *d; f->found = 1; return 1; }
    return 0;
}
static int real_dev(const bdrv_pci_t* b, pci_dev_t* out) {
    if (b->dev > 31 || b->fn > 7) return 0;
    find_t f = { b->bus, b->dev, b->fn, {0}, 0 };
    pci_scan(find_cb, &f);
    if (f.found) *out = f.out;
    return f.found;
}
static pdev_t* has_dev(hmod_t* m, const pci_dev_t* d) {
    for (int i = 0; i < m->ndev; i++)
        if (m->dev[i].bus == d->bus && m->dev[i].dev == d->dev && m->dev[i].fn == d->fn) return &m->dev[i];
    return NULL;
}
static int id_match(hmod_t* m, const pci_dev_t* d) {
    for (int i = 0; i < m->nids; i++) {
        const bdrv_pci_id_t* id = &m->ids[i];
        if ((id->vendor == 0xFFFF || id->vendor == d->vendor) && (id->device == 0xFFFF || id->device == d->device) &&
            (id->class_code == 0xFF || id->class_code == d->class_code) && (id->subclass == 0xFF || id->subclass == d->subclass))
            return 1;
    }
    return 0;
}
/* bus:dev.fn from the host's bdrv_pci_t, if it is one of the driver's */
static pdev_t* mine(hmod_t* m, const bdrv_pci_t* b, pci_dev_t* d) {
    pci_dev_t t;
    if (!real_dev(b, &t)) return NULL;
    if (d) *d = t;
    return has_dev(m, &t);
}
static int port_ok(hmod_t* m, uint32_t port, int width) {
    if (width != 1 && width != 2 && width != 4) return 0;
    uint32_t end = port + (uint32_t)width;
    for (int i = 0; i < m->ndev; i++) {
        pdev_t* p = &m->dev[i];
        if (p->cls == 0x03 && ((port >= 0x3B0 && end <= 0x3E0) || (port >= 0x1CE && end <= 0x1D1))) return 1;
        pci_dev_t d = { p->bus, p->dev, p->fn, 0, 0, 0, 0, 0, 0 };
        for (int b = 0; b < 6; b++) {
            int io = 0;
            uintptr_t base = pci_bar(&d, b, &io);
            if (io && base && port >= base && end <= base + 256) return 1;
        }
    }
    return 0;
}
static int mem_ok(hmod_t* m, uint64_t phys, uint64_t size) {
    for (int i = 0; i < m->ndev; i++) {
        pdev_t* p = &m->dev[i];
        if (p->cls == 0x03 && phys >= 0xA0000 && phys + size <= 0xC0000) return 1;
        pci_dev_t d = { p->bus, p->dev, p->fn, 0, 0, 0, 0, 0, 0 };
        for (int b = 0; b < 6; b++) {
            int io = 0;
            uint64_t base = pci_bar(&d, b, &io), n = io ? 0 : pci_bar_size(&d, b);
            if (!io && base && n && phys >= base && phys + size <= base + n) return 1;
        }
    }
    return 0;
}
/* a physical range mapped into the host (uncached); the same range twice: the first mapping */
static uintptr_t map_phys(hmod_t* m, uint64_t phys, uint64_t size) {
    for (int i = 0; i < m->nmap; i++)
        if (phys >= m->map[i].phys && phys + size <= m->map[i].phys + m->map[i].size)
            return m->map[i].va + (uintptr_t)(phys - m->map[i].phys);
    if (m->nmap == MAPS || !size || size > (512ull << 20)) return 0;
    uint64_t first = phys & ~4095ull, last = (phys + size + 4095) & ~4095ull;
    uintptr_t va = app_driver_map_phys(first, last - first);
    if (!va) return 0;
    m->map[m->nmap].va = va; m->map[m->nmap].phys = first; m->map[m->nmap].size = last - first;
    m->nmap++;
    return va + (uintptr_t)(phys - first);
}
/* an address the host gave back (a display's framebuffer): its physical address */
static uint64_t host_phys(hmod_t* m, uint64_t va) {
    for (int i = 0; i < m->nmap; i++)
        if (va >= m->map[i].va && va < m->map[i].va + m->map[i].size) return m->map[i].phys + (va - m->map[i].va);
    return app_driver_va_phys((uintptr_t)va);
}

/* ── interrupts ──────────────────────────────────────────────────── */
static void irq_line_fired(int line) {
    for (int k = 0; k < MODS; k++) {
        hmod_t* m = &g_m[k];
        if (!m->used || m->dead) continue;
        for (int i = 0; i < m->nirq; i++)
            if (m->irq[i].line == line && !m->irq[i].pending) {
                irq_hold(line, 1);                     /* (until its handlers ran in the host) */
                m->irq[i].pending = 1;
                io_wake(&m->irq[i].w);
            }
    }
}
#define TR(n) static void irq_tr_##n(void) { irq_line_fired(n); }
TR(0) TR(1) TR(2) TR(3) TR(4) TR(5) TR(6) TR(7) TR(8) TR(9) TR(10) TR(11) TR(12) TR(13) TR(14) TR(15)
static void (*const IRQ_TR[16])(void) = { irq_tr_0, irq_tr_1, irq_tr_2, irq_tr_3, irq_tr_4, irq_tr_5, irq_tr_6, irq_tr_7,
                                          irq_tr_8, irq_tr_9, irq_tr_10, irq_tr_11, irq_tr_12, irq_tr_13, irq_tr_14, irq_tr_15 };
static int irq_pending_fn(void* ctx) { return *(volatile int*)ctx; }

/* ── the host's system call ──────────────────────────────────────── */
static int user_ok(const void* p, size_t n, int write) { return p && app_driver_user_ok(p, n, write); }
static int user_str(const char* s, char* out, int cap) {
    if (!s) return -1;
    for (int i = 0; i < cap; i++) {
        if (!user_ok(s + i, 1, 0)) return -1;
        out[i] = s[i];
        if (!out[i]) return 0;
    }
    return -1;
}
static int get_pci(const void* u, bdrv_pci_t* b) {
    if (!user_ok(u, sizeof(*b), 0)) return -1;
    memcpy(b, u, sizeof(*b));
    return 0;
}

static long ext_call(hmod_t* m, int mod, int op, uint64_t* a);

typedef struct { int index, want; bdrv_pci_t out; int found; } get_ctx_t;
static int get_cb(const pci_dev_t* dv, void* ctx) {
    get_ctx_t* x = ctx;
    if (x->index++ == x->want) { from_dev(dv, &x->out); x->found = 1; return 1; }
    return 0;
}
static int any_queued(void* ctx) {
    hmod_t* x = ctx;
    for (int i = 0; i < DH_SLOTS; i++) if (x->slot[i].state == S_QUEUED) return 1;
    return x->dead;
}

long drvhost_syscall(int mod, int op, long a, long b, long c, long d, long e) {
    hmod_t* m = mod_of(mod);
    if (!m || m->dead) return -1;
    switch (op) {
    case DH_LOAD: {
        char path[FS_PATH_LEN];
        if (m->started || user_str((const char*)a, path, sizeof(path)) < 0 || !user_ok((void*)b, sizeof(uintptr_t), 1)) return -1;
        char err[96];
        uintptr_t entry = 0;
        if (app_driver_load_image(path, &entry, err, sizeof(err)) < 0) { klog("driver %s: %s\n", m->name, err); return -1; }
        *(uintptr_t*)b = entry;
        m->started = 1;
        return 0;
    }
    case DH_LOG: {
        char t[240];
        if (user_str((const char*)a, t, sizeof(t)) < 0) return -1;
        size_t n = strlen(t);
        klog("%s: %s%s", m->name, t, n && t[n - 1] == '\n' ? "" : "\n");
        return 0;
    }
    case DH_PCI_GET: {
        if (!user_ok((void*)b, sizeof(bdrv_pci_t), 1) || a < 0) return -1;
        get_ctx_t g = { 0, (int)a, {0}, 0 };
        pci_scan(get_cb, &g);
        if (!g.found) return -1;
        memcpy((void*)b, &g.out, sizeof(g.out));
        return 0;
    }
    case DH_PCI_READ: {
        bdrv_pci_t pb; pci_dev_t dv;
        int off = (int)b, w = (int)c;
        if (get_pci((void*)a, &pb) < 0 || !real_dev(&pb, &dv) || (w != 1 && w != 2 && w != 4) || off < 0 || off > 256 - w || (off & (w - 1)))
            return 0xFFFFFFFFl;
        uint32_t v = pci_read32(dv.bus, dv.dev, dv.fn, (uint8_t)(off & ~3)) >> ((off & 3) * 8);
        return (long)(w == 1 ? v & 0xFF : w == 2 ? v & 0xFFFF : v);
    }
    case DH_PCI_WRITE: {
        bdrv_pci_t pb; pci_dev_t dv;
        int off = (int)b, w = (int)c;
        if (get_pci((void*)a, &pb) < 0 || !mine(m, &pb, &dv) || (w != 1 && w != 2 && w != 4) || off < 0 || off > 256 - w || (off & (w - 1)))
            return -1;
        uint32_t fl = irq_save();
        outl(0xCF8, 0x80000000u | ((uint32_t)dv.bus << 16) | ((uint32_t)dv.dev << 11) | ((uint32_t)dv.fn << 8) | ((uint32_t)off & ~3u));
        if (w == 1) outb((uint16_t)(0xCFC + (off & 3)), (uint8_t)d);
        else if (w == 2) outw((uint16_t)(0xCFC + (off & 3)), (uint16_t)d);
        else outl(0xCFC, (uint32_t)d);
        irq_restore(fl);
        return 0;
    }
    case DH_PCI_BAR: {
        bdrv_pci_t pb; pci_dev_t dv;
        if (get_pci((void*)a, &pb) < 0 || !mine(m, &pb, &dv) || b < 0 || b > 5) return 0;
        if (c && !user_ok((void*)c, sizeof(int), 1)) return 0;
        int io = 0;
        uint64_t base = pci_bar(&dv, (int)b, &io);
        if (c) *(int*)c = io;
        if (!base || io) return (long)base;
        uint64_t size = pci_bar_size(&dv, (int)b);
        if (!size) return 0;
        if (size > (256ull << 20)) size = 256ull << 20;        /* (a big VRAM BAR: its first 256 MiB) */
        return (long)map_phys(m, base, size);
    }
    case DH_PCI_ENABLE: {
        bdrv_pci_t pb; pci_dev_t dv;
        pdev_t* p;
        if (get_pci((void*)a, &pb) < 0 || !(p = mine(m, &pb, &dv))) return -1;
        pci_enable(&dv);
        pci_claim(&dv, m->name);
        p->taken = 1;
        return 0;
    }
    case DH_PCI_IDS: {
        if (b <= 0 || b > IDS || !user_ok((void*)a, (size_t)b * sizeof(bdrv_pci_id_t), 0)) return -1;
        int n = (int)b;
        if (m->nids + n > IDS) return -1;
        memcpy(&m->ids[m->nids], (void*)a, (size_t)n * sizeof(bdrv_pci_id_t));
        m->nids += n;
        return 0;
    }
    case DH_PCI_OFFER: {
        bdrv_pci_t pb; pci_dev_t dv;
        if (get_pci((void*)a, &pb) < 0 || !real_dev(&pb, &dv) || !id_match(m, &dv)) return -1;
        if (has_dev(m, &dv)) return 0;
        const char* other = pci_driver_of(dv.bus, dv.dev, dv.fn);
        if (dv.class_code != 0x03 && other && strcmp(other, m->name)) return -1;   /* (only a display replaces a driver) */
        for (int k = 0; k < MODS; k++)                                            /* (nor another module's) */
            if (k != mod && g_m[k].used && !g_m[k].dead && has_dev(&g_m[k], &dv)) return -1;
        if (m->ndev == DEVS) return -1;
        pdev_t* p = &m->dev[m->ndev++];
        p->bus = dv.bus; p->dev = dv.dev; p->fn = dv.fn; p->cls = dv.class_code; p->taken = 0;
        return 0;
    }
    case DH_PCI_PROBED: {
        bdrv_pci_t pb; pci_dev_t dv;
        pdev_t* p;
        if (get_pci((void*)a, &pb) < 0 || !(p = mine(m, &pb, &dv))) return -1;
        if (b == 0) {
            p->taken = 1;
            if (!pci_driver_of(dv.bus, dv.dev, dv.fn)) pci_claim(&dv, m->name);
            driver_r3_bound(mod, &dv);
        } else if (!p->taken) {                       /* (not its: forgotten, with what it mapped of it) */
            *p = m->dev[--m->ndev];
        }
        return 0;
    }
    case DH_PORT_IN:
        if (!port_ok(m, (uint32_t)a, (int)b)) return -1;
        return (long)(b == 1 ? inb((uint16_t)a) : b == 2 ? inw((uint16_t)a) : inl((uint16_t)a));
    case DH_PORT_OUT:
        if (!port_ok(m, (uint32_t)a, (int)b)) return -1;
        if (b == 1) outb((uint16_t)a, (uint8_t)c);
        else if (b == 2) outw((uint16_t)a, (uint16_t)c);
        else outl((uint16_t)a, (uint32_t)c);
        return 0;
    case DH_MMIO_MAP:
        if (!a || !b || (uint64_t)b > ~(uint64_t)0 - (uint64_t)a || !mem_ok(m, (uint64_t)a, (uint64_t)b)) return 0;
        return (long)map_phys(m, (uint64_t)a, (uint64_t)b);
    case DH_DMA_ALLOC: {
        uint64_t size = (uint64_t)a, align = (uint64_t)b;
        if (align < 4096) align = 4096;
        if ((align & (align - 1)) || !size || size > (64u << 20) || align > (2u << 20)) return 0;
        if (c && !user_ok((void*)c, sizeof(uint64_t), 1)) return 0;
        uint8_t* raw = app_driver_pages((size + align - 4096 + 4095) & ~4095ull);
        if (!raw) return 0;
        uint8_t* p = (uint8_t*)(((uintptr_t)raw + align - 1) & ~(uintptr_t)(align - 1));
        memset(p, 0, size);
        if (c) *(uint64_t*)c = (uint64_t)(uintptr_t)p;     /* (the host's memory is at its physical address) */
        return (long)(uintptr_t)p;
    }
    case DH_IRQ_INSTALL: {
        int line = (int)a;
        if (line < 1 || line > 15 || line == 2 || m->nirq == IRQS) return -1;
        int ok = 0;                                     /* (a line of one of its devices) */
        for (int i = 0; i < m->ndev; i++) {
            uint8_t l = (uint8_t)pci_read32(m->dev[i].bus, m->dev[i].dev, m->dev[i].fn, 0x3C);
            if (l == line) ok = 1;
        }
        if (!ok) return -1;
        for (int i = 0; i < m->nirq; i++) if (m->irq[i].line == line) return 0;
        m->irq[m->nirq].line = line; m->irq[m->nirq].pending = 0;
        m->irq[m->nirq].w.pid = -1; m->irq[m->nirq].w.busy = 0;
        m->nirq++;
        irq_install(line, IRQ_TR[line]);
        return 0;
    }
    case DH_IRQ_WAIT:
        for (int i = 0; i < m->nirq; i++)
            if (m->irq[i].line == (int)a) {
                if (!m->irq[i].pending) io_wait(&m->irq[i].w, irq_pending_fn, (void*)&m->irq[i].pending, 200, 1);
                return m->dead ? -1 : m->irq[i].pending ? 1 : 0;
            }
        return -1;
    case DH_IRQ_DONE:
        for (int i = 0; i < m->nirq; i++)
            if (m->irq[i].line == (int)a && m->irq[i].pending) {
                m->irq[i].pending = 0;
                irq_hold((int)a, 0);
                return 0;
            }
        return -1;
    case DH_SHARED:
        if (!m->shared) {
            m->shared = app_driver_pages(DH_SHARED_BYTES);
            if (!m->shared) return 0;
            memset(m->shared, 0, DH_SHARED_BYTES);
        }
        return (long)(uintptr_t)m->shared;
    case DH_CALL_WAIT: {
        int w = (int)a;
        if (w < 0 || w >= DH_WORKERS || !user_ok((void*)b, sizeof(dh_call_t), 1) || !m->shared) return -1;
        for (int round = 0; round < 2; round++) {
            uintptr_t f = spin_lock_irq(&m->lock);
            for (int i = 0; i < DH_SLOTS; i++)
                if (m->slot[i].state == S_QUEUED) {
                    m->slot[i].state = S_TAKEN;
                    dh_call_t c = m->slot[i].c;
                    spin_unlock_irq(&m->lock, f);
                    memcpy((void*)b, &c, sizeof(c));
                    return 1;
                }
            spin_unlock_irq(&m->lock, f);
            if (round == 0) io_wait(&m->worker[w], any_queued, m, 200, 1);
        }
        return m->dead ? -1 : 0;
    }
    case DH_CALL_DONE: {
        uintptr_t f = spin_lock_irq(&m->lock);
        for (int i = 0; i < DH_SLOTS; i++) {
            slot_t* s = &m->slot[i];
            if (s->state != S_TAKEN || s->id != (uint32_t)a) continue;
            s->result = (int)b;
            if (s->store) *s->store = (int)b;
            if (s->async) s->state = S_FREE;
            else { __sync_synchronize(); s->state = S_DONE; }
            spin_unlock_irq(&m->lock, f);
            io_wake(&s->w);
            return 0;
        }
        spin_unlock_irq(&m->lock, f);
        return -1;
    }
    case DH_STATUS:
        m->status = (int)a;
        m->started = 2;
        io_wake(&m->statusw);
        return 0;
    case DH_REG_DISPLAY: {
        bdrv_display_t dsp; bdrv_pci_t pb; pci_dev_t dv;
        if (!user_ok((void*)a, sizeof(dsp), 0)) return -1;
        memcpy(&dsp, (void*)a, sizeof(dsp));
        int have = b && get_pci((void*)b, &pb) == 0 && mine(m, &pb, &dv);
        if (b && !have) return -1;
        char name[48] = "display";
        if (dsp.name && user_str(dsp.name, name, sizeof(name)) < 0) return -1;
        return driver_r3_display(mod, (uintptr_t)a, &dsp, name, have ? &pb : NULL);
    }
    case DH_EXT: {
        uint64_t args[8];
        if (!user_ok((void*)b, sizeof(args), 0)) return -1;
        memcpy(args, (void*)b, sizeof(args));
        return ext_call(m, mod, (int)a, args);
    }
    case DH_VA_PHYS:
        return (long)host_phys(m, (uint64_t)a);
    }
    (void)e;
    return -1;
}

/* the physical address of a display's framebuffer the host gave (driver.c) */
uint64_t drvhost_fb_phys(int mod, uint64_t va) {
    hmod_t* m = mod_of(mod);
    if (!m) return 0;
    uint64_t p = host_phys(m, va);
    /* (only memory of its devices: never point the screen at the kernel's) */
    return p && mem_ok(m, p, 4096) ? p : 0;
}

/* ── the extension tables (banana_driver_ext.h) ──────────────────── */
static char* kstr_user(const char* u, int cap) {
    char* k = kmalloc((size_t)cap);
    if (!k) return NULL;
    if (user_str(u, k, cap) < 0) { kfree(k); return NULL; }
    return k;
}
static int fw_path_ok(const char* p) {
    if (strstr(p, "/../") || strstr(p, "/./")) return 0;
    return !strncmp(p, "/apps/", 6) || !strncmp(p, "/lib/firmware/", 14) || !strncmp(p, "/usr/lib/firmware/", 18);
}

static long ext_call(hmod_t* m, int mod, int op, uint64_t* a) {
    switch (op) {
    case DHX_NET_ADD: {
        bdrv_net_device_t dv;
        if (!user_ok((void*)a[0], sizeof(dv), 0)) return 0;
        memcpy(&dv, (void*)a[0], sizeof(dv));
        if (dv.size < sizeof(dv)) return 0;
        dv.name = kstr_user(dv.name, 32);
        dv.model = dv.model ? kstr_user(dv.model, 64) : NULL;
        if (!dv.name) return 0;
        return (long)driver_net_add(mod, &dv);
    }
    case DHX_NET_REMOVE: driver_net_remove(mod, (bdrv_handle_t)a[0]); return 0;
    case DHX_NET_RX: {
        uint32_t n = (uint32_t)a[2];
        if (n < 14 || n > 2048 || !user_ok((void*)a[1], n, 0)) return -1;
        uint8_t frame[2048];
        memcpy(frame, (void*)a[1], n);
        return driver_net_receive(mod, (bdrv_handle_t)a[0], frame, n);
    }
    case DHX_WIFI_ADD: {
        bdrv_wifi_radio_t dv;
        if (!user_ok((void*)a[0], sizeof(dv), 0)) return 0;
        memcpy(&dv, (void*)a[0], sizeof(dv));
        if (dv.size < sizeof(dv)) return 0;
        dv.name = kstr_user(dv.name, 32);
        dv.model = dv.model ? kstr_user(dv.model, 64) : NULL;
        if (!dv.name) return 0;
        return (long)driver_wifi_add(mod, &dv);
    }
    case DHX_WIFI_REMOVE: driver_wifi_remove(mod, (bdrv_handle_t)a[0]); return 0;
    case DHX_WIFI_RX: {
        uint32_t n = (uint32_t)a[2];
        if (n < 10 || n > 4096 || !user_ok((void*)a[1], n, 0)) return -1;
        uint8_t* frame = kmalloc(n);
        if (!frame) return -1;
        memcpy(frame, (void*)a[1], n);
        int r = driver_wifi_receive(mod, (bdrv_handle_t)a[0], frame, n, (int)a[3]);
        kfree(frame);
        return r;
    }
    case DHX_USB_ADD: {
        bdrv_usb_driver_t dv;
        if (!user_ok((void*)a[0], sizeof(dv), 0)) return -1;
        memcpy(&dv, (void*)a[0], sizeof(dv));
        if (dv.size < sizeof(dv) || !dv.nids || dv.nids > 64 || !user_ok(dv.ids, dv.nids * sizeof(bdrv_usb_id_t), 0)) return -1;
        bdrv_usb_id_t* ids = kmalloc(dv.nids * sizeof(*ids));
        if (!ids) return -1;
        memcpy(ids, dv.ids, dv.nids * sizeof(*ids));
        dv.ids = ids;
        dv.name = kstr_user(dv.name, 32);
        if (!dv.name) { kfree(ids); return -1; }
        return driver_usb_add(mod, &dv);
    }
    case DHX_USB_INFO: {
        bdrv_usb_info_t info;
        if (!user_ok((void*)a[1], sizeof(info), 1)) return -1;
        memcpy(&info, (void*)a[1], sizeof(uint32_t));
        int r = driver_usb_info(mod, (bdrv_handle_t)a[0], &info);
        if (r == 0) memcpy((void*)a[1], &info, sizeof(info));
        return r;
    }
    case DHX_USB_CONFIG: {
        unsigned cap = (unsigned)a[3];
        if (!a[2] && !cap) return driver_usb_config(mod, (bdrv_handle_t)a[0], (unsigned)a[1], NULL, 0);
        if (cap > 4096) cap = 4096;
        if (!user_ok((void*)a[2], cap, 1)) return -1;
        uint8_t buf[4096];
        int r = driver_usb_config(mod, (bdrv_handle_t)a[0], (unsigned)a[1], buf, cap);
        if (r > 0) memcpy((void*)a[2], buf, (size_t)r);
        return r;
    }
    case DHX_USB_CONTROL: {
        uint16_t n = (uint16_t)a[6];
        if (n > 4096 || (n && !user_ok((void*)a[5], n, (a[1] & 0x80) != 0))) return -1;
        uint8_t* buf = n ? kmalloc(n) : NULL;
        if (n && !buf) return -1;
        if (n && !(a[1] & 0x80)) memcpy(buf, (void*)a[5], n);
        int r = driver_usb_control(mod, (bdrv_handle_t)a[0], (uint8_t)a[1], (uint8_t)a[2], (uint16_t)a[3], (uint16_t)a[4], buf, n);
        if (n && (a[1] & 0x80) && r > 0) memcpy((void*)a[5], buf, (size_t)(r < n ? r : n));
        if (buf) kfree(buf);
        return r;
    }
    case DHX_USB_ENDPOINT: {
        bdrv_usb_endpoint_t ep;
        if (!user_ok((void*)a[1], sizeof(ep), 0)) return -1;
        memcpy(&ep, (void*)a[1], sizeof(ep));
        return driver_usb_endpoint(mod, (bdrv_handle_t)a[0], &ep);
    }
    case DHX_USB_DMA: {
        uint32_t n = (uint32_t)a[0];
        if (!n || n > 65536) return 0;
        void* p = app_driver_pages((n + 4095) & ~4095u);
        if (p) memset(p, 0, n);
        return (long)(uintptr_t)p;
    }
    case DHX_XFER_CREATE: {
        uint32_t n = (uint32_t)a[3];
        /* (the buffer: the host's DMA memory - the controller reads and writes it) */
        if (n && !app_driver_dma_ok((void*)a[2], n)) return 0;
        return (long)driver_xfer_create(mod, (bdrv_handle_t)a[0], (uint8_t)a[1], (void*)a[2], n);
    }
    case DHX_XFER_SUBMIT: return driver_xfer_submit(mod, (bdrv_handle_t)a[0]);
    case DHX_XFER_STATUS: {
        uint32_t act = 0;
        if (a[1] && !user_ok((void*)a[1], 4, 1)) return BDRV_USB_ERROR;
        int r = driver_xfer_status(mod, (bdrv_handle_t)a[0], &act);
        if (a[1]) *(uint32_t*)a[1] = act;
        return r;
    }
    case DHX_XFER_RELEASE: return driver_xfer_release(mod, (bdrv_handle_t)a[0]);
    case DHX_POWER_SNAPSHOT: {
        bdrv_power_sample_t s;
        if (!user_ok((void*)a[0], sizeof(s), 1)) return -1;
        memcpy(&s, (void*)a[0], sizeof(uint32_t));
        int r = driver_power_snapshot(&s);
        if (!r) memcpy((void*)a[0], &s, sizeof(s));
        return r;
    }
    case DHX_POWER_ADD: {
        bdrv_power_provider_t pv;
        if (!user_ok((void*)a[0], sizeof(pv), 0)) return 0;
        memcpy(&pv, (void*)a[0], sizeof(pv));
        if (pv.size < sizeof(pv)) return 0;
        pv.name = kstr_user(pv.name, 48);
        if (!pv.name) return 0;
        return (long)driver_power_add(mod, &pv);
    }
    case DHX_POWER_REMOVE: driver_power_remove(mod, (bdrv_handle_t)a[0]); return 0;
    case DHX_BRIGHTNESS: return gpu_backlight((int)a[0]);
    case DHX_POWER_ROLE: return laptop_usbc_role((unsigned)a[0], (int)a[1]);
    case DHX_USBC_STATUS: {
        bdrv_usbc_status_t s;
        if (!user_ok((void*)a[1], sizeof(s), 1)) return -1;
        memcpy(&s, (void*)a[1], sizeof(uint32_t));
        int r = driver_usbc_status((unsigned)a[0], &s);
        if (!r) memcpy((void*)a[1], &s, sizeof(s));
        return r;
    }
    case DHX_FW_READ: {
        char path[FS_PATH_LEN];
        if (user_str((const char*)a[0], path, sizeof(path)) < 0 || !fw_path_ok(path)) return -1;
        uint32_t off = (uint32_t)a[1], cap = (uint32_t)a[3];
        if (!a[2] && !cap) return driver_firmware_read(path, 0, NULL, 0);
        if (!user_ok((void*)a[2], cap, 1)) return -1;
        uint32_t chunk = 65536, done = 0;
        uint8_t* buf = kmalloc(chunk);
        if (!buf) return -1;
        while (done < cap) {
            uint32_t k = cap - done < chunk ? cap - done : chunk;
            int r = driver_firmware_read(path, off + done, buf, k);
            if (r < 0) { kfree(buf); return done ? (long)done : -1; }
            memcpy((uint8_t*)a[2] + done, buf, (size_t)r);
            done += (uint32_t)r;
            if ((uint32_t)r < k) break;
        }
        kfree(buf);
        return (long)done;
    }
    }
    (void)m;
    return -1;
}

/* ── starting and ending ─────────────────────────────────────────── */
static int status_set(void* ctx) { hmod_t* m = ctx; return m->started == 2 || m->dead; }

int drvhost_start(int mod, const char* path, const char* name, int* status, char* err, int ecap) {
    if (mod < 0 || mod >= MODS) { kstrlcpy(err, "too many driver modules", (size_t)ecap); return -1; }
    hmod_t* m = &g_m[mod];
    memset(m, 0, sizeof(*m));
    m->used = 1;                                        /* (zeroed: its lock free) */
    for (int i = 0; i < DH_WORKERS; i++) { m->worker[i].pid = -1; m->worker[i].busy = 0; }
    for (int i = 0; i < DH_SLOTS; i++) { m->slot[i].w.pid = -1; m->slot[i].state = S_FREE; }
    m->statusw.pid = -1;
    kstrlcpy(m->name, name, sizeof(m->name));
    m->app = app_spawn_driver("/apps/drvhost/app-x86_64", path, name, mod, err, ecap);
    if (m->app < 0) { m->used = 0; return -1; }
    /* its banana_driver_main: what it registers, its probes (up to 30 s) */
    uint32_t t0 = timer_ms();
    while (!status_set(m) && timer_ms() - t0 < 30000u) io_wait(&m->statusw, status_set, m, 200, 1);
    if (m->dead) { ksnprintf(err, (size_t)ecap, "its host stopped: %s", m->why[0] ? m->why : "?"); return -1; }
    if (m->started != 2) { kill_host(m, "its start took longer than 30 s"); kstrlcpy(err, "it did not start in 30 s", (size_t)ecap); return -1; }
    *status = m->status;
    return 0;
}

void drvhost_exited(int mod, int code, const char* why) {
    hmod_t* m = mod_of(mod);
    if (!m || m->dead) return;
    if (!m->why[0]) ksnprintf(m->why, sizeof(m->why), "%s", why && why[0] ? why : code ? "it ended" : "it exited");
    m->dead = 1;
    __sync_synchronize();
    klog("driver %s: its host ended (%s, code %d)\n", m->name, m->why, code);
    /* waiting callers and workers see it; its lines are let go; its
     * displays, network cards, USB drivers and power providers go */
    for (int i = 0; i < DH_SLOTS; i++) { if (m->slot[i].state != S_FREE) io_wake(&m->slot[i].w); }
    for (int i = 0; i < m->nirq; i++) {
        if (m->irq[i].pending) { m->irq[i].pending = 0; irq_hold(m->irq[i].line, 0); }
        io_wake(&m->irq[i].w);
    }
    io_wake(&m->statusw);
    driver_r3_gone(mod);
    /* its devices: bus mastering off, so they stop reaching memory that is the host's no more */
    for (int i = 0; i < m->ndev; i++) {
        pdev_t* p = &m->dev[i];
        uint16_t cmd = pci_read16(p->bus, p->dev, p->fn, 0x04);
        if (p->cls != 0x03) pci_write16(p->bus, p->dev, p->fn, 0x04, (uint16_t)(cmd & ~0x4));
    }
}

void drvhost_describe(int mod, char* buf, int cap) {
    hmod_t* m = mod_of(mod);
    if (!m) { ksnprintf(buf, (size_t)cap, "-"); return; }
    if (m->dead) ksnprintf(buf, (size_t)cap, "stopped: %s", m->why);
    else ksnprintf(buf, (size_t)cap, "ring 3, app %d, %u calls%s", m->app, m->calls, m->timeouts ? ", timed out" : "");
}
#endif
