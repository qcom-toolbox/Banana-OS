/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scsi.h"
#include "pci.h"
#include "virtio_pci.h"
#include "kstring.h"
#include "timer.h"
#include "serial.h"

/*
 * virtio-scsi: the SCSI controller of QEMU / KVM and Proxmox ("VirtIO SCSI"
 * and "VirtIO SCSI single", Proxmox's default for new VMs), legacy or modern
 * (drivers/virtio_pci.c): it carries the commands of drivers/scsi.c, one at a
 * time on its request queue.
 */

#define CTL_MAX   4
#define Q_REQUEST 2                 /* (0: control, 1: events - left unused) */
#define D_NEXT    1
#define D_WRITE   2
#define CDB_SIZE  32

#define S_OK         0              /* the response byte */
#define S_BAD_TARGET 3

typedef struct __attribute__((packed)) {
    uint8_t  lun[8];
    uint64_t id;
    uint8_t  task_attr, prio, crn;
    uint8_t  cdb[CDB_SIZE];
} vs_req_t;

typedef struct __attribute__((packed)) {
    uint32_t sense_len, resid;
    uint16_t status_qualifier;
    uint8_t  status, response;
    uint8_t  sense[SCSI_SENSE];
} vs_resp_t;

typedef struct {
    scsi_host_t h;                  /* (first: scsi.c's view of it) */
    vio_t    vio;
    vio_desc_t* desc;
    volatile uint16_t* avail;
    volatile uint8_t* used;
    uint16_t size, avail_idx;
    vs_req_t*  req;
    vs_resp_t* resp;
    uint64_t next_id;
} vsc_t;

static vsc_t    g_ctl[CTL_MAX];
static int      g_nctl;

static uint16_t used_idx(vsc_t* c) { return *(volatile uint16_t*)(c->used + 2); }

/* every command sent was answered */
static int idle(vsc_t* c, uint32_t ms) {
    uint32_t t0 = timer_ms();
    while (used_idx(c) != c->avail_idx) {
        if (timer_ms() - t0 > ms) return 0;
        io_wait_step();
    }
    return 1;
}

static int command(scsi_host_t* h, uint16_t target, uint16_t lun, const uint8_t* cdb, int cdb_len, uint32_t bytes, int write) {
    vsc_t* c = (vsc_t*)h;
    h->sense_len = 0;
    /* (one that timed out may still write into the buffer) */
    if (!idle(c, 30000)) return -3;
    memset(c->req, 0, sizeof(*c->req));
    c->req->lun[0] = 1;
    c->req->lun[1] = (uint8_t)target;
    c->req->lun[2] = (uint8_t)(0x40 | (lun >> 8 & 0x3F));
    c->req->lun[3] = (uint8_t)lun;
    c->req->id = ++c->next_id;
    memcpy(c->req->cdb, cdb, (size_t)cdb_len);
    memset(c->resp, 0, sizeof(*c->resp));
    c->resp->response = 0xFF;

    int n = 0;
    c->desc[n].addr = (uint64_t)(uintptr_t)c->req;          /* (what the device reads first, then what it writes) */
    c->desc[n].len = sizeof(vs_req_t);
    c->desc[n].flags = D_NEXT;
    c->desc[n].next = (uint16_t)(n + 1);
    n++;
    if (bytes && write) {
        c->desc[n].addr = (uint64_t)(uintptr_t)h->data;
        c->desc[n].len = bytes;
        c->desc[n].flags = D_NEXT;
        c->desc[n].next = (uint16_t)(n + 1);
        n++;
    }
    c->desc[n].addr = (uint64_t)(uintptr_t)c->resp;
    c->desc[n].len = sizeof(vs_resp_t);
    c->desc[n].flags = D_WRITE;
    c->desc[n].next = 0;
    if (bytes && !write) {
        c->desc[n].flags |= D_NEXT;
        c->desc[n].next = (uint16_t)(n + 1);
        n++;
        c->desc[n].addr = (uint64_t)(uintptr_t)h->data;
        c->desc[n].len = bytes;
        c->desc[n].flags = D_WRITE;
        c->desc[n].next = 0;
    }
    c->avail[2 + (c->avail_idx % c->size)] = 0;
    __asm__ volatile("" ::: "memory");
    c->avail_idx++;
    c->avail[1] = c->avail_idx;
    __asm__ volatile("" ::: "memory");
    vio_notify(&c->vio, Q_REQUEST);
    if (!idle(c, 30000)) { klog("virtio_scsi: a command timed out\n"); return -3; }
    (void)vio_isr(&c->vio);
    if (c->resp->response == S_BAD_TARGET) return -2;
    if (c->resp->response != S_OK) return -1;
    h->sense_len = c->resp->sense_len < SCSI_SENSE ? c->resp->sense_len : SCSI_SENSE;
    memcpy(h->sense, c->resp->sense, SCSI_SENSE);
    return c->resp->status;
}

static int start(vsc_t* c, const pci_dev_t* pd) {
    if (vio_open(&c->vio, pd) != 0) return -1;
    (void)vio_features(&c->vio);
    if (vio_set_features(&c->vio, 0) != 0) { vio_failed(&c->vio); return -1; }
    uint8_t* ring = (uint8_t*)scsi_dma_alloc(VIO_QBYTES);
    c->h.name = "virtio_scsi";
    c->h.command = command;
    c->h.data = (uint8_t*)scsi_dma_alloc(SCSI_CHUNK);
    c->req = (vs_req_t*)scsi_dma_alloc(512);
    if (!ring || !c->h.data || !c->req) { vio_failed(&c->vio); return -1; }
    c->resp = (vs_resp_t*)((uint8_t*)c->req + 256);
    volatile uint8_t* used;
    uint16_t size = vio_queue(&c->vio, Q_REQUEST, ring, 128, &c->desc, &c->avail, &used);
    if (size < 4) { vio_failed(&c->vio); return -1; }
    c->used = used;
    c->size = size;
    c->avail[0] = 1;                                           /* no interrupts: the wait looks */
    vio_driver_ok(&c->vio);
    /* the configuration: max_channel / max_target (offset 28), max_lun (32) */
    uint32_t ct = vio_cfg32(&c->vio, 28), max_lun = vio_cfg32(&c->vio, 32);
    uint32_t max_target = ct >> 16;
    if (max_target > 63) max_target = 63;
    if (max_lun > 15) max_lun = 15;
    klog("virtio_scsi: %s, queue %u, targets 0-%u, luns 0-%u\n", c->vio.modern ? "modern" : "legacy",
         size, max_target, max_lun);
    scsi_scan(&c->h, max_target + 1, max_lun + 1);
    return 0;
}

static int scan_cb(const pci_dev_t* d, void* ctx) {
    (void)ctx;
    if (d->vendor != 0x1AF4 || (d->device != 0x1004 && d->device != 0x1048) || g_nctl >= CTL_MAX) return 0;
    vsc_t* c = &g_ctl[g_nctl];
    memset(c, 0, sizeof(*c));
    c->h.lock = (iowait_t)IOWAIT_INIT;
    if (start(c, d) == 0) g_nctl++;
    return 0;
}

void virtio_scsi_init(void) {
    pci_scan(scan_cb, NULL);
}
