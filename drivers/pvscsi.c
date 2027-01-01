/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scsi.h"
#include "pci.h"
#include "msi.h"
#include "idt.h"
#include "kstring.h"
#include "timer.h"
#include "serial.h"

/*
 * VMware's paravirtual SCSI controller ("Paravirtual" / PVSCSI in ESXi and
 * Workstation, QEMU's pvscsi): two rings in memory, one of commands and one of
 * their completions, and a few registers to say where they are and that there
 * is something in the first. It carries the commands of drivers/scsi.c.
 */

#define CTL_MAX 4

/* the registers */
#define COMMAND      0x0000
#define COMMAND_DATA 0x0004
#define INTR_STATUS  0x100C
#define INTR_MASK    0x2010
#define KICK_OTHER   0x3014
#define KICK_RW      0x4018

#define CMD_RESET    1
#define CMD_RINGS    3
#define INTR_DONE    0x3u               /* completion ring 0, 1 */

typedef struct {                        /* the page both look at */
    volatile uint32_t req_prod, req_cons, req_log2;
    volatile uint32_t cmp_prod, cmp_cons, cmp_log2;
} state_t;

typedef struct __attribute__((packed)) {
    uint64_t context, data, data_len, sense;
    uint32_t sense_len, flags;
    uint8_t  cdb[16], cdb_len, lun[8], tag, bus, target, cpu, rest[59];
} req_t;
typedef struct __attribute__((packed)) {
    uint64_t context, data_len;
    uint32_t sense_len;
    uint16_t host_status, scsi_status;
    uint32_t pad[2];
} cmp_t;
_Static_assert(sizeof(req_t) == 128 && sizeof(cmp_t) == 32, "what the controller reads and writes");

#define TO_NOTHING 0x04u
#define TO_MEMORY  0x08u
#define TO_DEVICE  0x10u

typedef struct {
    scsi_host_t h;                      /* (first: scsi.c's view of it) */
    volatile uint8_t* regs;
    state_t* state;
    req_t*   req;
    cmp_t*   cmp;
    uint8_t* sense;
    uint64_t seq;
    int      irq;
} pvs_t;

static pvs_t g_ctl[CTL_MAX];
static int   g_nctl;

static void wr(const pvs_t* p, uint32_t r, uint32_t v) { *(volatile uint32_t*)(p->regs + r) = v; }
static uint32_t rd(const pvs_t* p, uint32_t r) { return *(volatile uint32_t*)(p->regs + r); }

static void pvs_irq(void) {
    for (int i = 0; i < CTL_MAX; i++) {
        pvs_t* p = &g_ctl[i];
        if (!p->regs || !p->irq) continue;
        uint32_t s = rd(p, INTR_STATUS);
        if (!(s & INTR_DONE)) continue;
        wr(p, INTR_STATUS, s);                          /* (its line falls) */
        io_wake(&p->h.lock);
    }
}

static int done(void* ctx) {
    const pvs_t* p = (const pvs_t*)ctx;
    return p->state->cmp_prod != p->state->cmp_cons;
}

/* every command sent is back, the last one's completion in c: 0; -3 when it does not come */
static int back(pvs_t* p, cmp_t* c, uint32_t ms) {
    state_t* s = p->state;
    while (s->cmp_cons != s->req_prod) {
        if (io_wait(&p->h.lock, done, p, ms, p->irq) != 0) return -3;
        __asm__ volatile("" ::: "memory");
        memcpy(c, &p->cmp[s->cmp_cons & ((1u << s->cmp_log2) - 1)], sizeof(*c));
        __asm__ volatile("" ::: "memory");
        s->cmp_cons++;
    }
    return 0;
}

static int command(scsi_host_t* h, uint16_t target, uint16_t lun, const uint8_t* cdb, int cdb_len, uint32_t bytes, int write) {
    pvs_t* p = (pvs_t*)h;
    state_t* s = p->state;
    cmp_t c;
    h->sense_len = 0;
    if (target > 255 || lun > 255) return -2;
    /* (one that timed out may still write into the buffer) */
    if (back(p, &c, 30000) != 0) return -3;
    req_t* r = &p->req[s->req_prod & ((1u << s->req_log2) - 1)];
    memset(r, 0, sizeof(*r));
    r->context = ++p->seq;
    r->data = (uint64_t)(uintptr_t)h->data;
    r->data_len = bytes;
    r->sense = (uint64_t)(uintptr_t)p->sense;
    r->sense_len = SCSI_SENSE;
    r->flags = !bytes ? TO_NOTHING : write ? TO_DEVICE : TO_MEMORY;
    memcpy(r->cdb, cdb, (size_t)cdb_len);
    r->cdb_len = (uint8_t)cdb_len;
    r->lun[1] = (uint8_t)lun;
    r->tag = 0x20;                                      /* (a simple one) */
    r->target = (uint8_t)target;
    __asm__ volatile("" ::: "memory");
    s->req_prod++;
    __asm__ volatile("" ::: "memory");
    wr(p, cdb[0] == 0x28 || cdb[0] == 0x2A ? KICK_RW : KICK_OTHER, 0);
    memset(&c, 0, sizeof(c));
    if (back(p, &c, 30000) != 0) { klog("pvscsi: a command timed out (target %u lun %u)\n", target, lun); return -3; }
    if (c.context != p->seq) return -1;
    if (c.host_status == 0x11) return -2;               /* (nobody there: "selection timeout") */
    if (c.host_status == 0x0C || c.host_status == 0x12) {           /* (another length than asked) */
        if (!c.scsi_status && bytes >= 512 && c.data_len < bytes) return -1;
    } else if (c.host_status != 0 && c.host_status != 0x0A && c.host_status != 0x0B && !c.scsi_status) return -1;
    if (c.scsi_status == 2) {
        h->sense_len = c.sense_len && c.sense_len < SCSI_SENSE ? c.sense_len : SCSI_SENSE;
        memcpy(h->sense, p->sense, SCSI_SENSE);
    }
    return c.scsi_status;
}

static int start(pvs_t* p, const pci_dev_t* pd) {
    uintptr_t bar = 0;
    for (int b = 0, io; b < 6 && !bar; b++) {
        uintptr_t at = pci_bar(pd, b, &io);
        if (!io && at && pci_bar_size(pd, b) >= 0x5000) bar = at;
    }
    if (!bar) return -1;
    pci_enable(pd);
    p->h.name = "pvscsi";
    p->h.command = command;
    p->h.data = (uint8_t*)scsi_dma_alloc(SCSI_CHUNK);
    uint8_t* pages = (uint8_t*)scsi_dma_alloc(4 * 4096);
    if (!p->h.data || !pages) return -1;
    p->state = (state_t*)pages;
    p->req = (req_t*)(pages + 4096);
    p->cmp = (cmp_t*)(pages + 2 * 4096);
    p->sense = pages + 3 * 4096;
    p->regs = (volatile uint8_t*)bar;
    wr(p, COMMAND, CMD_RESET);
    wr(p, INTR_MASK, 0);

    /* where the rings are: a page each, by their page numbers */
    uint32_t rings[2 + 2 + 64 + 64];
    memset(rings, 0, sizeof(rings));
    rings[0] = rings[1] = 1;
    const void* at[3] = { p->state, p->req, p->cmp };
    for (int i = 0; i < 3; i++) {
        uint64_t n = (uint64_t)(uintptr_t)at[i] >> 12;
        uint32_t* w = &rings[i == 0 ? 2 : i == 1 ? 4 : 4 + 64];
        w[0] = (uint32_t)n;
        w[1] = (uint32_t)(n >> 32);
    }
    wr(p, COMMAND, CMD_RINGS);
    for (unsigned i = 0; i < sizeof(rings) / 4; i++) wr(p, COMMAND_DATA, rings[i]);
    if (p->state->req_log2 > 5 || p->state->cmp_log2 > 7 || !p->state->cmp_log2) {
        klog("pvscsi: its rings are not as asked (%u, %u)\n", p->state->req_log2, p->state->cmp_log2);
        return -1;
    }

    int irq = msi_install(pd, pvs_irq, "pvscsi");
    if (irq < 0 && pd->irq_line > 0 && pd->irq_line < 16) irq_install(irq = pd->irq_line, pvs_irq);
    p->irq = irq > 0 ? irq : 0;
    if (p->irq) wr(p, INTR_MASK, INTR_DONE);
    klog("pvscsi: %s\n", p->irq ? "interrupts" : "polled");
    scsi_scan(&p->h, 64, 8);
    return 0;
}

static int scan_cb(const pci_dev_t* d, void* ctx) {
    (void)ctx;
    if (d->vendor != 0x15AD || d->device != 0x07C0 || g_nctl >= CTL_MAX) return 0;
    pvs_t* p = &g_ctl[g_nctl];
    memset(p, 0, sizeof(*p));
    p->h.lock = (iowait_t)IOWAIT_INIT;
    if (start(p, d) == 0) { g_nctl++; return 0; }
    if (p->regs) { p->irq = 0; wr(p, INTR_MASK, 0); wr(p, COMMAND, CMD_RESET); p->regs = NULL; }
    return 0;
}

void pvscsi_init(void) { pci_scan(scan_cb, NULL); }
