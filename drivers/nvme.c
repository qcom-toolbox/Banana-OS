/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nvme.h"
#include "iowait.h"
#include "pci.h"
#include "kheap.h"
#include "kstring.h"
#include "timer.h"
#include "serial.h"
#include "blockdev.h"
#include "idt.h"
#include "msi.h"

/*
 * NVMe: one admin queue pair and one I/O queue pair per controller, both
 * polled. Transfers go through a 64 KiB bounce buffer (16 pages: PRP1 +
 * a PRP list), so any caller buffer works.
 */

#define QDEPTH   32
#define CHUNK    65536u
#define PAGE     4096u

typedef struct {
    volatile uint8_t* regs;
    uint32_t dstrd;               /* doorbell stride: 4 << CAP.DSTRD */
    uint8_t* asq; uint8_t* acq;   /* admin queues */
    uint8_t* iosq; uint8_t* iocq; /* I/O queues */
    uint16_t asq_tail, acq_head, iosq_tail, iocq_head;
    int      aphase, iophase;
    uint16_t cid;                 /* (one counter for every queue: Apple's "shared tags") */
    uint32_t io_sqe;              /* I/O submission entry size: 64, Apple's 128 */
    uint8_t* bounce;              /* CHUNK bytes */
    uint64_t* prps;               /* the PRP list for the bounce buffer */
    lba_t    sectors;             /* namespace 1, in its own sectors */
    uint32_t shift;               /* ... of 1 << shift bytes */
    uint32_t max_sect;            /* sectors a command takes (MDTS; 2 MiB at most: one PRP list page) */
    uint8_t  irq;                 /* its INTx line or MSI IRQ (0: none - polled) */
    uint8_t  msix;                /* MSI-X: INTMS / INTMC not used (the table masks) */
    char     model[41];
    blockdev_t* bd;
    iowait_t w;                   /* one command at a time (one bounce buffer, one PRP list); who waits */
} nvme_t;

static nvme_t g_nv[NVME_MAX];
static int    g_count;

static uint32_t r32(nvme_t* n, uint32_t o) { return *(volatile uint32_t*)(n->regs + o); }
static void w32(nvme_t* n, uint32_t o, uint32_t v) { *(volatile uint32_t*)(n->regs + o) = v; }
static uint64_t r64(nvme_t* n, uint32_t o) { return (uint64_t)r32(n, o) | ((uint64_t)r32(n, o + 4) << 32); }
static void w64(nvme_t* n, uint32_t o, uint64_t v) { w32(n, o, (uint32_t)v); w32(n, o + 4, (uint32_t)(v >> 32)); }

static void* page_alloc(uint32_t size) {
    uint8_t* raw = (uint8_t*)kmalloc(size + PAGE);
    if (!raw) return NULL;
    uint8_t* p = (uint8_t*)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    memset(p, 0, size);
    return p;
}

/* the completion queue has an entry for us */
typedef struct { uint8_t* cq; uint16_t* head; int* phase; } cqwait_t;
static int cq_ready(void* ctx) {
    cqwait_t* c = (cqwait_t*)ctx;
    volatile uint32_t* e = (volatile uint32_t*)(c->cq + (uint32_t)*c->head * 16);
    return (int)((e[3] >> 16) & 1) == *c->phase;
}

/* submits a 64-byte command on queue qid (0 admin, 1 I/O) and waits for
 * its completion - the other tasks run meanwhile, the task asleep until
 * the completion interrupt where there is a line (kernel/iowait.c);
 * returns the status field (0 = success), -1 on a timeout */
static int submit(nvme_t* n, int qid, uint32_t* cmd) {
    uint8_t* sq = qid ? n->iosq : n->asq;
    uint8_t* cq = qid ? n->iocq : n->acq;
    uint16_t* tail = qid ? &n->iosq_tail : &n->asq_tail;
    uint16_t* head = qid ? &n->iocq_head : &n->acq_head;
    int* phase = qid ? &n->iophase : &n->aphase;
    uint16_t cid = ++n->cid;
    cmd[0] = (cmd[0] & 0xFFFF) | ((uint32_t)cid << 16);
    uint32_t sqe = qid ? n->io_sqe : 64;
    memcpy(sq + (uint32_t)*tail * sqe, cmd, 64);
    if (sqe > 64) memset(sq + (uint32_t)*tail * sqe + 64, 0, sqe - 64);
    *tail = (uint16_t)((*tail + 1) % QDEPTH);
    if (n->irq && !n->msix) w32(n, 0x10, 1u);                       /* INTMC: vector 0 on (the handler masks it) */
    w32(n, 0x1000 + (uint32_t)(2 * qid) * n->dstrd, *tail);          /* SQ tail doorbell */
    cqwait_t cw = { cq, head, phase };
    for (;;) {
        if (io_wait(&n->w, cq_ready, &cw, 5000, n->irq) != 0) return -1;   /* (asleep until nvme_irq, with a line) */
        volatile uint32_t* e = (volatile uint32_t*)(cq + (uint32_t)*head * 16);
        uint32_t dw3 = e[3];
        *head = (uint16_t)((*head + 1) % QDEPTH);
        if (*head == 0) *phase ^= 1;
        w32(n, 0x1000 + (uint32_t)(2 * qid + 1) * n->dstrd, *head);       /* CQ head doorbell */
        if ((dw3 & 0xFFFF) == cid) return (int)((dw3 >> 17) & 0x7FFF);
        klog("nvme: stray completion %x (want cid %x)\n", dw3, cid);
    }
}

static int admin(nvme_t* n, uint8_t opc, uint32_t nsid, void* prp1, uint32_t c10, uint32_t c11) {
    uint32_t cmd[16];
    memset(cmd, 0, sizeof(cmd));
    cmd[0] = opc;
    cmd[1] = nsid;
    uint64_t p = (uint64_t)(uintptr_t)prp1;
    cmd[6] = (uint32_t)p;
    cmd[7] = (uint32_t)(p >> 32);
    cmd[10] = c10;
    cmd[11] = c11;
    return submit(n, 0, cmd);
}

static void nvme_irq(void);

static int start_controller(nvme_t* n, const pci_dev_t* pd) {
    int io;
    uintptr_t bar = pci_bar(pd, 0, &io);
    if (io || !bar) return -1;
    pci_enable(pd);
    n->regs = (volatile uint8_t*)(uintptr_t)bar;
    uint64_t cap = r64(n, 0x00);
    n->dstrd = 4u << ((cap >> 32) & 0xF);
    uint32_t timeout = (uint32_t)((cap >> 24) & 0xFF) * 500 + 500;
    if (((cap >> 37) & 1) == 0) { klog("nvme: no NVM command set\n"); return -1; }
    if ((cap & 0xFFFF) + 1 < QDEPTH) { klog("nvme: queues too small\n"); return -1; }

    /* disable, set up the admin queues, enable */
    w32(n, 0x14, r32(n, 0x14) & ~1u);
    uint32_t t0 = timer_ms();
    while (r32(n, 0x1C) & 1) { if (timer_ms() - t0 > timeout) return -1; timer_sleep_ms(1); }
    n->asq = (uint8_t*)page_alloc(PAGE);
    n->acq = (uint8_t*)page_alloc(PAGE);
    /* Apple's SSDs (MacBook / MacBook Pro / iMac 2015-2017 and the T2 Macs)
     * take 128-byte I/O commands, as Linux's nvme quirks say */
    n->io_sqe = pd->vendor == 0x106B ? 128 : 64;
    n->iosq = (uint8_t*)page_alloc(PAGE * 2);
    n->iocq = (uint8_t*)page_alloc(PAGE);
    n->bounce = (uint8_t*)page_alloc(CHUNK);
    n->prps = (uint64_t*)page_alloc(PAGE);
    if (!n->asq || !n->acq || !n->iosq || !n->iocq || !n->bounce || !n->prps) return -1;
    for (uint32_t i = 1; i < CHUNK / PAGE; i++) n->prps[i - 1] = (uint64_t)(uintptr_t)(n->bounce + i * PAGE);
    w32(n, 0x24, ((uint32_t)(QDEPTH - 1) << 16) | (QDEPTH - 1));
    w64(n, 0x28, (uint64_t)(uintptr_t)n->asq);
    w64(n, 0x30, (uint64_t)(uintptr_t)n->acq);
    n->aphase = n->iophase = 1;
    /* polled: no interrupts at all (a level-triggered INTx nobody acks
     * would keep the CPU in the interrupt handler of whoever shares it) */
    w32(n, 0x0C, 0xFFFFFFFFu);                         /* INTMS: every vector masked (submit unmasks 0) */
    uint16_t pcmd = pci_read16(pd->bus, pd->dev, pd->fn, 0x04);
    n->irq = pd->irq_line > 0 && pd->irq_line < 16 ? pd->irq_line : 0;
    /* INTx on when there is a line (the handler masks the vector: no storm on a
     * shared level-triggered line), off - polled - when there is none */
    pci_write16(pd->bus, pd->dev, pd->fn, 0x04, (uint16_t)(n->irq ? pcmd & ~(1u << 10) : pcmd | (1u << 10)));
    int mirq = msi_install(pd, nvme_irq, "nvme");      /* (MSI-X on QEMU's and most real ones) */
    n->msix = 0;
    if (mirq >= 0) { n->irq = (uint8_t)mirq; n->msix = (uint8_t)msi_is_msix(mirq); }
    else if (n->irq) irq_install(n->irq, nvme_irq);
    w32(n, 0x14, (4u << 20) | ((n->io_sqe == 128 ? 7u : 6u) << 16) | 1u);   /* CQ entry 16 B, SQ entry 64 (128) B, 4 KiB pages, enable */
    t0 = timer_ms();
    while (!(r32(n, 0x1C) & 1)) {
        if (r32(n, 0x1C) & 2) { klog("nvme: controller fatal status\n"); return -1; }
        if (timer_ms() - t0 > timeout) { klog("nvme: controller does not become ready\n"); return -1; }
        timer_sleep_ms(1);
    }

    uint8_t* id = (uint8_t*)page_alloc(PAGE);
    if (!id) return -1;
    if (admin(n, 0x06, 0, id, 1, 0) != 0) { klog("nvme: identify controller failed\n"); return -1; }
    /* the largest transfer (MDTS: 2^n pages, 0 none), 2 MiB at most - a PRP list page */
    uint32_t mdts = id[77], maxb = 2u << 20;
    if (mdts && mdts < 9 && (PAGE << mdts) < maxb) maxb = PAGE << mdts;
    memcpy(n->model, id + 24, 40);
    n->model[40] = 0;
    for (int i = 39; i >= 0 && n->model[i] == ' '; i--) n->model[i] = 0;
    memset(id, 0, PAGE);
    if (admin(n, 0x06, 1, id, 0, 0) != 0) { klog("nvme: identify namespace failed\n"); return -1; }
    uint64_t nsze;
    memcpy(&nsze, id, 8);
    uint8_t flbas = id[26] & 0xF;
    uint32_t lbaf;
    memcpy(&lbaf, id + 128 + flbas * 4, 4);
    uint32_t lbads = (lbaf >> 16) & 0xFF;
    if (lbads < 9 || lbads > 12) { klog("nvme: sectors of 2^%u bytes are not supported\n", lbads); return -1; }
    if ((id[26] & 0x10) && (lbaf & 0xFFFF)) { klog("nvme: its sectors have metadata in them: not supported\n"); return -1; }
    n->shift = lbads;
    n->max_sect = maxb >> lbads;
    n->sectors = nsze;

    /* the I/O queue pair (id 1), polled */
    if (admin(n, 0x05, 0, n->iocq, ((uint32_t)(QDEPTH - 1) << 16) | 1, n->irq ? 3u : 1u) != 0) { klog("nvme: cannot create the I/O CQ\n"); return -1; }
    if (admin(n, 0x01, 0, n->iosq, ((uint32_t)(QDEPTH - 1) << 16) | 1, (1u << 16) | 1) != 0) { klog("nvme: cannot create the I/O SQ\n"); return -1; }
    klog("nvme: %s, %u MiB%s\n", n->model, (uint32_t)(n->sectors >> (20 - n->shift)), n->shift == 12 ? ", sectors of 4096 bytes" : "");
    return 0;
}

/* one read / write of count sectors at addr: PRP1 the first page (from addr's
 * offset in it), PRP2 the second page, or the PRP list of all the others */
static int rw(nvme_t* n, int write, lba_t lba, uint32_t count, uint8_t* addr) {
    uint32_t cmd[16];
    memset(cmd, 0, sizeof(cmd));
    cmd[0] = write ? 0x01 : 0x02;
    cmd[1] = 1;                                   /* namespace 1 */
    uint64_t p1 = (uint64_t)(uintptr_t)addr;
    cmd[6] = (uint32_t)p1;
    cmd[7] = (uint32_t)(p1 >> 32);
    uint32_t bytes = count << n->shift, first = PAGE - (uint32_t)(p1 & (PAGE - 1));
    if (bytes > first) {
        uint64_t next = p1 + first, p2;
        if (bytes - first <= PAGE) p2 = next;                  /* two pages: the second one */
        else {
            uint32_t k = 0;
            for (uint64_t a = next; a < p1 + bytes; a += PAGE) n->prps[k++] = a;
            p2 = (uint64_t)(uintptr_t)n->prps;
        }
        cmd[8] = (uint32_t)p2;
        cmd[9] = (uint32_t)(p2 >> 32);
    }
    cmd[10] = (uint32_t)lba;
    cmd[11] = (uint32_t)(lba >> 32);
    cmd[12] = count - 1;
    return submit(n, 1, cmd) == 0 ? 0 : -1;
}

/* straight into / out of the caller's buffer (drivers/disk.c sends only ones
 * the controller reaches) when it is 4-byte aligned; else through bounce */
static int xfer(int idx, lba_t lba, uint32_t count, uint8_t* b, int write) {
    if (idx < 0 || idx >= g_count) return -1;
    nvme_t* n = &g_nv[idx];
    io_lock(&n->w);
    int direct = !((uintptr_t)b & 3), rc = 0;
    while (count && rc == 0) {
        uint32_t c = direct ? (count > n->max_sect ? n->max_sect : count)
                            : (count > CHUNK >> n->shift ? CHUNK >> n->shift : count);
        if (direct) rc = rw(n, write, lba, c, b);
        else {
            if (write) memcpy(n->bounce, b, c << n->shift);
            rc = rw(n, write, lba, c, n->bounce);
            if (!write && rc == 0) memcpy(b, n->bounce, c << n->shift);
        }
        if (rc) klog("nvme: %s error at %llu\n", write ? "write" : "read", (unsigned long long)lba);
        b += c << n->shift;
        lba += c;
        count -= c;
    }
    io_unlock(&n->w);
    return rc;
}

int nvme_read(int idx, lba_t lba, uint32_t count, void* buf) { return xfer(idx, lba, count, (uint8_t*)buf, 0); }
int nvme_write(int idx, lba_t lba, uint32_t count, const void* buf) { return xfer(idx, lba, count, (uint8_t*)buf, 1); }

/* INTx (level-triggered, maybe shared): vector 0 masked at once - the
 * waiting command finds its completion, the next one unmasks it */
static void nvme_irq(void) {
    for (int i = 0; i < NVME_MAX; i++)
        if (g_nv[i].irq && g_nv[i].regs) {
            if (!g_nv[i].msix) w32(&g_nv[i], 0x0C, 1u);   /* INTMS (one being started too) */
            io_wake(&g_nv[i].w);
        }
}

int nvme_flush(int idx) {
    if (idx < 0 || idx >= g_count) return -1;
    uint32_t cmd[16];
    memset(cmd, 0, sizeof(cmd));
    cmd[0] = 0x00;
    cmd[1] = 1;
    io_lock(&g_nv[idx].w);                        /* (the I/O queue is shared with reads / writes) */
    int rc = submit(&g_nv[idx], 1, cmd) == 0 ? 0 : -1;
    io_unlock(&g_nv[idx].w);
    return rc;
}

int nvme_probe(ata_disk_t* out, int max) {
    int n = 0;
    for (int i = 0; i < g_count && n < max; i++) {
        ata_disk_t* d = &out[n++];
        memset(d, 0, sizeof(*d));
        d->present = 1;
        d->ahci_port = -1;
        d->nvme = i + 1;
        disk_set_size(d, g_nv[i].sectors, 1u << g_nv[i].shift);
        kstrlcpy(d->model, g_nv[i].model, sizeof(d->model));
    }
    return n;
}

/* blockdev glue: FAT32 partitions on the SSD get mounted at /mnt/nvme */
static int bd_read(blockdev_t* bd, lba_t lba, uint32_t count, void* buf) {
    return nvme_read((int)(uintptr_t)bd->priv, lba, count, buf);
}
static int bd_write(blockdev_t* bd, lba_t lba, uint32_t count, const void* buf) {
    int i = (int)(uintptr_t)bd->priv;
    return nvme_write(i, lba, count, buf) == 0 ? nvme_flush(i) : -1;
}

static int scan_cb(const pci_dev_t* d, void* ctx) {
    (void)ctx;
    /* Apple's (106b:2001 / 2003 / 2005) do not all say NVMe in their class */
    int apple = d->vendor == 0x106B && (d->device == 0x2001 || d->device == 0x2003 || d->device == 0x2005);
    if ((!apple && (d->class_code != 0x01 || d->subclass != 0x08 || d->prog_if != 0x02)) || g_count >= NVME_MAX) return 0;
    nvme_t* n = &g_nv[g_count];
    memset(n, 0, sizeof(*n));
    n->w.pid = -1;
    if (start_controller(n, d) == 0) {
        n->bd = blockdev_register_kind("nvme", n->model, n->sectors, 1u << n->shift, bd_read, bd_write, (void*)(uintptr_t)g_count);
        g_count++;
    }
    return 0;
}

void nvme_init(void) {
    pci_scan(scan_cb, NULL);
}
