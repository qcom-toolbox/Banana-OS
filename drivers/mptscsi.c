/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scsi.h"
#include "pci.h"
#include "msi.h"
#include "idt.h"
#include "kstring.h"
#include "timer.h"
#include "serial.h"

/*
 * LSI's Fusion-MPT controllers: the 53C1030 ("LSI Logic" in VMware and
 * VirtualBox) and the SAS1064 / 1068 ("LSI Logic SAS", QEMU's mptsas1068),
 * both in servers of 2003-2010 too. Their firmware takes messages: started by
 * a few through the doorbell register, a word at a time, then a command of
 * drivers/scsi.c is a frame in memory whose address goes into the request
 * queue, and what comes out of the reply queue is the number of a command that
 * went well, or the address of a frame that says what did not.
 */

#define CTL_MAX 4

/* the registers */
#define DOORBELL   0x00
#define DIAG_SEQ   0x04
#define DIAG       0x08
#define INT_STATUS 0x30
#define INT_MASK   0x34
#define REQUESTS   0x40
#define REPLIES    0x44

#define ST_DOORBELL 0x00000001u         /* INT_STATUS: it wrote the doorbell */
#define ST_REPLY    0x00000008u         /* something in the reply queue */
#define ST_TAKING   0x80000000u         /* it has not taken what the doorbell got yet */
#define MASK_ALL    (ST_DOORBELL | ST_REPLY)

#define IOC_STATE(db)   ((db) >> 28)
#define IOC_READY       1
#define IOC_OPERATIONAL 2
#define IOC_FAULT       4

/* the messages */
#define F_SCSI_IO     0x00
#define F_IOC_INIT    0x02
#define F_IOC_FACTS   0x03
#define F_PORT_FACTS  0x05
#define F_PORT_ENABLE 0x06
#define F_UNIT_RESET  0x40
#define F_HANDSHAKE   0x42

/* the page of them: the request, the sense bytes, the frames it replies with */
#define AT_SENSE   0x400u
#define AT_REPLY   0x800u
#define REPLY_SIZE 128u
#define NREPLY     16u

typedef struct {
    scsi_host_t h;                      /* (first: scsi.c's view of it) */
    volatile uint8_t* regs;
    uint8_t*  page;
    uint32_t  seq;                      /* the last command's number */
    int       out;                      /* it has not come back */
    int       irq;
    volatile int rang;
    uint64_t  looked;
    pci_dev_t pd;
} mpt_t;

typedef struct { int frame; uint32_t context; uint8_t function, scsi_status, scsi_state; uint16_t status; uint32_t count, sense; } reply_t;

static mpt_t g_ctl[CTL_MAX];
static int   g_nctl;

static uint32_t rd(const mpt_t* m, uint32_t r) { return *(volatile uint32_t*)(m->regs + r); }
static void wr(const mpt_t* m, uint32_t r, uint32_t v) { *(volatile uint32_t*)(m->regs + r) = v; }
static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t* p) { return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16; }
static void put16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t* p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

/* until (register & bits) == want */
static int until(const mpt_t* m, uint32_t reg, uint32_t bits, uint32_t want, uint32_t ms) {
    uint32_t t0 = timer_ms();
    for (uint32_t i = 0; (rd(m, reg) & bits) != want; i++) {
        if (timer_ms() - t0 > ms) return -1;
        if (i > 200) io_wait_step();
    }
    return 0;
}

/* ── by the doorbell ── */
static int taken(const mpt_t* m) { return until(m, INT_STATUS, ST_TAKING, 0, 5000); }
static int told(const mpt_t* m, uint16_t* v) {
    if (until(m, INT_STATUS, ST_DOORBELL, ST_DOORBELL, 15000)) return -1;
    if (v) *v = (uint16_t)rd(m, DOORBELL);
    wr(m, INT_STATUS, 0);
    return 0;
}

/* a message of len bytes, its reply's first cap bytes in re: 0, or -1 */
static int handshake(const mpt_t* m, const uint8_t* msg, uint32_t len, uint8_t* re, uint32_t cap) {
    wr(m, INT_STATUS, 0);
    wr(m, DOORBELL, (uint32_t)F_HANDSHAKE << 24 | (len / 4) << 16);
    if (told(m, NULL) || taken(m)) return -1;
    for (uint32_t i = 0; i < len; i += 4) {
        wr(m, DOORBELL, le32(msg + i));
        if (taken(m)) return -1;
    }
    memset(re, 0, cap);
    uint32_t words = 2;
    for (uint32_t i = 0; i < words; i++) {
        uint16_t v;
        if (told(m, &v)) return -1;
        if (i * 2 + 2 <= cap) put16(re + i * 2, v);
        if (i == 1) words = (v & 0xFFu) * 2;            /* (its length, in 32-bit words) */
    }
    if (told(m, NULL)) return -1;
    return re[3] == msg[3] ? 0 : -1;
}

/* ready for its first message, whatever the firmware or the system before left it in */
static int reset(const mpt_t* m) {
    uint32_t st = IOC_STATE(rd(m, DOORBELL));
    if (st == IOC_READY) return 0;
    if (st == IOC_OPERATIONAL) {
        wr(m, INT_STATUS, 0);
        wr(m, DOORBELL, (uint32_t)F_UNIT_RESET << 24);
        if (taken(m) == 0 && until(m, DOORBELL, 0xF0000000u, (uint32_t)IOC_READY << 28, 15000) == 0) return 0;
    }
    klog("mptscsi: in state %x - reset\n", st);
    static const uint8_t magic[] = { 0xFF, 0x04, 0x0B, 0x02, 0x07, 0x0D };
    for (unsigned i = 0; i < sizeof(magic); i++) wr(m, DIAG_SEQ, magic[i]);
    if (!(rd(m, DIAG) & 0x80)) return -1;               /* (the diagnostic register does not open) */
    wr(m, DIAG, rd(m, DIAG) | 0x04);                    /* RESET_ADAPTER */
    timer_sleep_ms(50);
    return until(m, DOORBELL, 0xF0000000u, (uint32_t)IOC_READY << 28, 30000);
}

/* ── by the queues ── */

/* one thing that is finished, if there is */
static int finished(mpt_t* m, reply_t* r) {
    uint32_t v = rd(m, REPLIES);
    if (v == 0xFFFFFFFFu) return 0;
    memset(r, 0, sizeof(*r));
    if (!(v & 0x80000000u)) { r->context = v & 0x1FFFFFFFu; return 1; }
    uint32_t at = v << 1, off = at - ((uint32_t)(uintptr_t)m->page + AT_REPLY);
    if (off >= NREPLY * REPLY_SIZE || off % REPLY_SIZE) { klog("mptscsi: a reply at %x - not ours\n", at); return 0; }
    const uint8_t* f = m->page + AT_REPLY + off;
    r->frame = 1;
    r->function = f[3];
    r->context = le32(f + 8);
    r->scsi_status = f[12];
    r->scsi_state = f[13];
    r->status = le16(f + 14) & 0x7FFF;
    r->count = le32(f + 20);
    r->sense = le32(f + 24);
    wr(m, REPLIES, at);                                 /* (the frame is its to use again) */
    return 1;
}

static void mpt_irq(void) {
    for (int i = 0; i < CTL_MAX; i++) {
        mpt_t* m = &g_ctl[i];
        if (!m->regs || !m->irq || !(rd(m, INT_STATUS) & ST_REPLY)) continue;
        wr(m, INT_MASK, MASK_ALL);                      /* (quiet until the next command) */
        m->rang = 1;
        io_wake(&m->h.lock);
    }
}

/* (every look at a register of a virtual machine's card stops the machine:
 * not more often than every 10 microseconds, if its interrupt did not say so) */
static int rang(void* ctx) {
    mpt_t* m = (mpt_t*)ctx;
    if (m->rang) return 1;
    uint64_t now = timer_counter_near();
    if (now - m->looked < 10000u) return 0;
    m->looked = now;
    return (rd(m, INT_STATUS) & ST_REPLY) != 0;
}

/* the command sent last is back: 0 and what it says; -3 when it does not come */
static int back(mpt_t* m, reply_t* r, uint32_t ms) {
    uint32_t t0 = timer_ms();
    for (;;) {
        uint32_t gone = timer_ms() - t0;
        if (gone >= ms || io_wait(&m->h.lock, rang, m, ms - gone, m->irq) != 0) return -3;
        m->rang = 0;
        while (finished(m, r)) if (r->context == m->seq) { m->out = 0; return 0; }
        if (m->irq) wr(m, INT_MASK, ST_DOORBELL);
    }
}

static int send(mpt_t* m, uint32_t ms, reply_t* r) {
    m->seq = (m->seq + 1) & 0x00FFFFFFu;
    put32(m->page + 8, m->seq);
    m->out = 1;
    m->rang = 0;
    __asm__ volatile("" ::: "memory");
    if (m->irq) wr(m, INT_MASK, ST_DOORBELL);
    wr(m, REQUESTS, (uint32_t)(uintptr_t)m->page);
    return back(m, r, ms);
}

static int command(scsi_host_t* h, uint16_t target, uint16_t lun, const uint8_t* cdb, int cdb_len, uint32_t bytes, int write) {
    mpt_t* m = (mpt_t*)h;
    reply_t r;
    h->sense_len = 0;
    if (target > 255 || lun > 255) return -2;
    /* (one that timed out may still write into the buffer) */
    if (m->out && back(m, &r, 30000) != 0) return -3;
    uint8_t* q = m->page;
    uint64_t at = (uint64_t)(uintptr_t)h->data;
    memset(q, 0, 0x40);
    q[0] = (uint8_t)target;
    q[3] = F_SCSI_IO;
    q[4] = (uint8_t)cdb_len;
    q[5] = SCSI_SENSE;
    q[0x0D] = (uint8_t)lun;
    put32(q + 0x14, !bytes ? 0 : write ? 0x01000000u : 0x02000000u);
    memcpy(q + 0x18, cdb, (size_t)cdb_len);
    put32(q + 0x28, bytes);
    put32(q + 0x2C, (uint32_t)(uintptr_t)m->page + AT_SENSE);
    /* where the data is: one piece, the last; 64-bit address, out of memory or into it */
    put32(q + 0x30, (write ? 0xD7000000u : 0xD3000000u) | bytes);
    put32(q + 0x34, (uint32_t)at);
    put32(q + 0x38, (uint32_t)(at >> 32));
    if (send(m, 30000, &r) != 0) { klog("mptscsi: a command timed out (target %u lun %u)\n", target, lun); return -3; }
    if (!r.frame) return 0;
    if (r.status >= 0x41 && r.status <= 0x43) return -2;            /* no such bus, target, device */
    if (r.status == 0x45 && !r.scsi_status && bytes >= 512 && r.count < bytes) return -1;      /* (less than asked) */
    if (r.status != 0 && r.status != 0x40 && r.status != 0x45) return -1;
    if (r.scsi_state & 1) {
        h->sense_len = r.sense && r.sense < SCSI_SENSE ? r.sense : SCSI_SENSE;
        memcpy(h->sense, m->page + AT_SENSE, SCSI_SENSE);
    }
    return r.scsi_status;
}

static int start(mpt_t* m, const pci_dev_t* pd) {
    int io;
    uintptr_t bar = pci_bar(pd, 1, &io);
    if (io || !bar) return -1;
    pci_enable(pd);
    m->pd = *pd;
    m->h.name = "mptscsi";
    m->h.command = command;
    m->h.data = (uint8_t*)scsi_dma_alloc(SCSI_CHUNK);
    m->page = (uint8_t*)scsi_dma_alloc(4096);
    if (!m->h.data || !m->page) return -1;
    m->regs = (volatile uint8_t*)bar;
    wr(m, INT_MASK, MASK_ALL);
    if (reset(m) != 0) { klog("mptscsi: the controller does not get ready\n"); return -1; }
    wr(m, INT_MASK, MASK_ALL);

    uint8_t msg[44], facts[64], port[40], re[20];
    memset(msg, 0, sizeof(msg));
    msg[3] = F_IOC_FACTS;
    if (handshake(m, msg, 12, facts, sizeof(facts)) || (le16(facts + 14) & 0x7FFF)) { klog("mptscsi: no IOC facts\n"); return -1; }
    memset(msg, 0, sizeof(msg));
    msg[3] = F_PORT_FACTS;
    if (handshake(m, msg, 12, port, sizeof(port)) || (le16(port + 14) & 0x7FFF)) { klog("mptscsi: no port facts\n"); return -1; }
    uint32_t targets = le16(port + 0x16);
    if (!targets || targets > 128) targets = 128;
    memset(msg, 0, sizeof(msg));
    msg[0] = 4;                                         /* (who: the system's driver) */
    msg[3] = F_IOC_INIT;
    msg[5] = (uint8_t)targets;
    msg[6] = 1;                                         /* one bus */
    put16(msg + 0x0C, REPLY_SIZE);
    put32(msg + 0x10, (uint32_t)((uint64_t)(uintptr_t)m->page >> 32));     /* where the requests and replies are, */
    put32(msg + 0x14, (uint32_t)((uint64_t)(uintptr_t)m->page >> 32));     /* and the sense bytes */
    put16(msg + 0x28, 0x0105);
    put16(msg + 0x2A, 0x1300);
    if (handshake(m, msg, 44, re, sizeof(re)) || (le16(re + 14) & 0x7FFF) ||
        until(m, DOORBELL, 0xF0000000u, (uint32_t)IOC_OPERATIONAL << 28, 15000)) { klog("mptscsi: it does not start\n"); return -1; }
    for (uint32_t i = 0; i < NREPLY; i++) wr(m, REPLIES, (uint32_t)(uintptr_t)m->page + AT_REPLY + i * REPLY_SIZE);

    /* interrupts: its own, or the line of the slot; neither: looked at */
    int irq = msi_install(pd, mpt_irq, "mptscsi");
    if (irq < 0 && pd->irq_line > 0 && pd->irq_line < 16) irq_install(irq = pd->irq_line, mpt_irq);
    m->irq = irq > 0 ? irq : 0;

    reply_t r;
    memset(m->page, 0, 12);
    m->page[3] = F_PORT_ENABLE;
    if (send(m, 60000, &r) != 0) { klog("mptscsi: its port does not start\n"); return -1; }
    klog("mptscsi: %x:%x, firmware messages %u.%u, targets 0-%u, %s\n", pd->vendor, pd->device, facts[1], facts[0], targets - 1,
         m->irq ? "interrupts" : "polled");
    scsi_scan(&m->h, targets, 8);
    return 0;
}

static int scan_cb(const pci_dev_t* d, void* ctx) {
    (void)ctx;
    if (d->vendor != 0x1000 || g_nctl >= CTL_MAX) return 0;
    switch (d->device) {
    case 0x0030:                                        /* 53C1030, 53C1020 */
    case 0x0050: case 0x0056:                           /* SAS1064, SAS1064E */
    case 0x0054: case 0x0058:                           /* SAS1068, SAS1068E */
        break;
    default: return 0;
    }
    mpt_t* m = &g_ctl[g_nctl];
    memset(m, 0, sizeof(*m));
    m->h.lock = (iowait_t)IOWAIT_INIT;
    if (start(m, d) == 0) { g_nctl++; return 0; }
    if (m->regs) { wr(m, INT_MASK, MASK_ALL); m->irq = 0; m->regs = NULL; }
    return 0;
}

void mptscsi_init(void) { pci_scan(scan_cb, NULL); }
