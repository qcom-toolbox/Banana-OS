/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "usbcore.h"
#include "kstring.h"
#include "kheap.h"
#include "timer.h"
#include "serial.h"
#include "blockdev.h"
#include "disk.h"
#include "iowait.h"

/*
 * USB mass storage (Bulk-Only Transport, SCSI): USB sticks and disks.
 * Each drive becomes a block device (fs/blockdev.h) with sector
 * reads and writes (SCSI READ(10) / WRITE(10)); fs/fat32.c mounts
 * the FAT32 volume on it under /mnt/usb.
 *
 * A card reader is one device with a "logical unit" for each slot, each a
 * drive of its own here, and a slot may be empty: a drive that can lose its
 * medium is asked every two seconds whether it has one (msc_poll).
 */

#define BOT_CBW_SIG 0x43425355u
#define BOT_CSW_SIG 0x53425355u
/* bytes per SCSI command: EHCI takes at most 16 KiB per transfer here */
#define MSC_CHUNK   16384u

#define MSC_LUNS    8
#define LOOK_MS     2000u

struct msc;
typedef struct {                /* one drive: a stick's only one, a slot of a reader */
    struct msc* m;
    uint8_t  lun;
    uint8_t  removable;         /* its medium may come and go */
    uint8_t  slot;              /* it was seen empty, or is one of several: a change is another card */
    uint8_t  changed;           /* the drive said so, in the answer to some command */
    uint8_t  tried;             /* the medium in it is no use here: said once */
    uint32_t block_size;
    blockdev_t* bd;
    int      cd;                /* a CD/DVD drive instead (disk_cd_add) */
    char     model[40];
} lun_t;

typedef struct msc {
    usb_device_t* dev;
    uint8_t  ep_in, ep_out;
    uint8_t  iface;
    uint8_t  atapi;            /* its commands are 12 bytes long */
    uint8_t* buf;              /* CBW at 0, CSW at 512, small data at 64 */
    uint8_t* data;             /* MSC_CHUNK bytes, DMA-able */
    uint32_t tag;
    lun_t    lun[MSC_LUNS];
    int      nlun;
    uint8_t  at;               /* the drive the commands below are for */
    uint8_t  sense[3];         /* why the last one failed: key, code, more of it */
    iowait_t lock;             /* one command at a time, and what is in `data` with it */
    uint32_t looked;           /* when the drives were last asked for their medium */
    uint8_t  look;             /* a command found it gone: they are asked at once */
    /* here, not on the stack: one that timed out is still the controller's, which writes
     * its end into it whenever the drive answers, or is unplugged */
    usb_xfer_t in, out;
    uint32_t patience;         /* ms for an answer: a disk that wakes up takes its time */
} msc_t;

typedef struct {
    usb_ep_desc_t in, out;
    int in_msc, have_in, have_out, atapi;
    uint8_t iface, msc_iface;
} msc_eps_t;

static int ep_cb(const uint8_t* d, void* ctx) {
    msc_eps_t* m = (msc_eps_t*)ctx;
    if (d[1] == USB_DT_INTERFACE) {
        const usb_iface_desc_t* id = (const usb_iface_desc_t*)d;
        /* SCSI commands (6); or ATAPI ones, of 12 bytes: many CD/DVD drives (2, 5) */
        int sub = id->bInterfaceSubClass;
        m->in_msc = id->bInterfaceClass == 0x08 && (sub == 6 || sub == 2 || sub == 5) &&
                    id->bInterfaceProtocol == 0x50 && id->bAlternateSetting == 0;
        if (m->in_msc) { m->msc_iface = id->bInterfaceNumber; m->atapi = sub != 6; }
    } else if (d[1] == USB_DT_ENDPOINT && m->in_msc) {
        const usb_ep_desc_t* ep = (const usb_ep_desc_t*)d;
        if ((ep->bmAttributes & 3) != USB_EP_BULK) return 0;
        if ((ep->bEndpointAddress & 0x80) && !m->have_in) { m->in = *ep; m->have_in = 1; }
        if (!(ep->bEndpointAddress & 0x80) && !m->have_out) { m->out = *ep; m->have_out = 1; }
    }
    return 0;
}

/* a transfer that timed out is still under way: nothing else until it ends */
static int busy(msc_t* m) {
    if (m->in.status != USB_XFER_PENDING && m->out.status != USB_XFER_PENDING) return 0;
    if (m->dev->present) m->dev->hc->ops->poll(m->dev->hc);
    return m->in.status == USB_XFER_PENDING || m->out.status == USB_XFER_PENDING;
}

static int bulk(msc_t* m, uint8_t ep, uint8_t* buf, uint32_t len) {
    usb_device_t* d = m->dev;
    usb_xfer_t* x = (ep & 0x80) ? &m->in : &m->out;
    if (x->status == USB_XFER_PENDING) return -1;
    memset(x, 0, sizeof(*x));
    x->dev = d;
    x->ep = ep;
    x->buf = buf;
    x->len = len;
    if (usb_submit(x) != 0) { x->status = USB_XFER_ERROR; return -1; }
    uint32_t start = timer_ms();
    while (x->status == USB_XFER_PENDING) {
        if (!d->present) return -1;
        if (timer_ms() - start > m->patience) { klog("usb-storage: no answer after %u s\n", m->patience / 1000); return -1; }
        /* the controller itself, not usb_poll(): this also runs from
         * inside usb_poll() (a stick plugged in), where that is a no-op */
        d->hc->ops->poll(d->hc);
        usb_wait();
    }
    return x->status == USB_XFER_OK ? (int)x->actual : -1;
}

static void clear_halt(usb_device_t* d, uint8_t ep) {
    usb_control(d, USB_TYPE_STANDARD | USB_RECIP_EP, USB_REQ_CLEAR_FEATURE, 0, ep, NULL, 0);
}

/* Bulk-Only Mass Storage Reset + clearing both endpoints (BOT 5.3.4) */
static void reset_recovery(msc_t* m) {
    usb_control(m->dev, USB_TYPE_CLASS | USB_RECIP_IFACE, 0xFF, 0, m->iface, NULL, 0);
    clear_halt(m->dev, m->ep_in);
    clear_halt(m->dev, m->ep_out);
}

/* One SCSI command: CBW out, optional data phase, CSW in. Returns the
 * data bytes moved, -1 on a transport error, -2 if the drive reported
 * the command failed (CSW status 1). */
static int scsi(msc_t* m, const uint8_t* cdb, uint8_t cdb_len, uint8_t* data, uint32_t data_len, int dir_in) {
    usb_device_t* d = m->dev;
    uint8_t* b = m->buf;
    if (!d->present || busy(m)) return -1;
    memset(b, 0, 31);
    uint32_t v;
    v = BOT_CBW_SIG; memcpy(b, &v, 4);
    v = ++m->tag;    memcpy(b + 4, &v, 4);
    memcpy(b + 8, &data_len, 4);
    b[12] = dir_in ? 0x80 : 0x00;
    b[13] = m->at;
    b[14] = m->atapi ? 12 : cdb_len;
    memcpy(b + 15, cdb, cdb_len);
    if (bulk(m, m->ep_out, b, 31) != 31) { reset_recovery(m); return -1; }
    int got = 0;
    if (data_len) {
        got = bulk(m, dir_in ? m->ep_in : m->ep_out, data, data_len);
        if (got < 0) {
            /* a stalled data phase: clear it, then the CSW still follows */
            clear_halt(d, dir_in ? m->ep_in : m->ep_out);
            got = 0;
        }
    }
    int n = bulk(m, m->ep_in, b + 512, 13);
    if (n < 0 && !busy(m)) {                         /* stalled CSW: clear and retry once */
        clear_halt(d, m->ep_in);
        n = bulk(m, m->ep_in, b + 512, 13);
    }
    if (n != 13) { reset_recovery(m); return -1; }
    memcpy(&v, b + 512, 4);
    uint32_t whose;
    memcpy(&whose, b + 516, 4);          /* (the answer to this command, not to one given up) */
    if (v != BOT_CSW_SIG || whose != m->tag) { reset_recovery(m); return -1; }
    if (b[512 + 12] == 1) return -2;
    if (b[512 + 12] != 0) { reset_recovery(m); return -1; }
    return got;
}

static int scsi_in(msc_t* m, const uint8_t* cdb, uint8_t cdb_len, uint32_t data_len) {
    return scsi(m, cdb, cdb_len, m->buf + 64, data_len, 1);
}

/* the drive's sense data after a failed command (clears a unit attention) */
static void request_sense(msc_t* m) {
    static const uint8_t cdb[6] = { 0x03, 0, 0, 0, 18, 0 };
    memset(m->sense, 0, sizeof(m->sense));
    if (scsi_in(m, cdb, 6, 18) < 14) return;
    m->sense[0] = m->buf[64 + 2] & 15;
    m->sense[1] = m->buf[64 + 12];
    m->sense[2] = m->buf[64 + 13];
    /* ("no such drive" from a slot that had a card: there is none now, or
     * another one. QEMU's readers say so, whatever it was, for every slot
     * but the first) */
    lun_t* l = &m->lun[m->at];
    if ((m->sense[0] == 6 && m->sense[1] == 0x28) || (m->sense[0] == 5 && m->sense[1] == 0x25 && l->removable)) l->changed = 1;
}
/* (the last command failed because there is no medium) */
static int no_medium(const msc_t* m) { return m->sense[0] == 2 && m->sense[1] == 0x3A; }

static int test_unit_ready(msc_t* m) {
    static const uint8_t cdb[6] = { 0, 0, 0, 0, 0, 0 };
    for (int i = 0; i < 10; i++) {
        int r = scsi(m, cdb, 6, NULL, 0, 0);
        if (r >= 0) return 0;
        if (r == -1) return -1;          /* no answer at all: waiting longer will not help */
        request_sense(m);
        if (no_medium(m)) return -1;
        usb_delay_ms(100);
    }
    return -1;
}

/* READ(10) / WRITE(10) of up to MSC_CHUNK bytes - past what those can say, READ(16) / WRITE(16) -,
 * retried once */
static int rw(lun_t* l, int write, lba_t lba, uint32_t count) {
    msc_t* m = l->m;
    uint8_t cdb[16], len = 10;
    memset(cdb, 0, sizeof(cdb));
    if (lba + count <= 0xFFFFFFFFu) {
        cdb[0] = write ? 0x2A : 0x28;
        for (int i = 0; i < 4; i++) cdb[2 + i] = (uint8_t)(lba >> (24 - 8 * i));
        cdb[7] = (uint8_t)(count >> 8); cdb[8] = (uint8_t)count;
    } else {
        cdb[0] = write ? 0x8A : 0x88;
        for (int i = 0; i < 8; i++) cdb[2 + i] = (uint8_t)(lba >> (56 - 8 * i));
        cdb[12] = (uint8_t)(count >> 8); cdb[13] = (uint8_t)count;
        len = 16;
    }
    uint32_t bytes = count * l->block_size;
    m->at = l->lun;
    for (int tries = 0; tries < 3; tries++) {
        int r = scsi(m, cdb, len, m->data, bytes, !write);
        if (r == (int)bytes) return 0;
        if (r != -2) continue;
        request_sense(m);
        if (!no_medium(m) && !(l->changed && l->slot)) continue;
        m->look = 1;
        return -1;                                   /* (no card, or another one: not what is mounted) */
    }
    return -1;
}

static int msc_read(blockdev_t* bd, lba_t lba, uint32_t count, void* buf) {
    lun_t* l = (lun_t*)bd->priv;
    msc_t* m = l->m;
    uint8_t* out = (uint8_t*)buf;
    uint32_t per = MSC_CHUNK / l->block_size;
    while (count) {
        uint32_t n = count < per ? count : per;
        io_lock(&m->lock);
        int ok = bd->present && rw(l, 0, lba, n) == 0;
        if (ok) memcpy(out, m->data, n * l->block_size);
        io_unlock(&m->lock);
        if (!ok) { if (bd->present) klog("usb-storage: read error at sector %llu\n", (unsigned long long)lba); return -1; }
        out += n * l->block_size;
        lba += n;
        count -= n;
    }
    return 0;
}

static int msc_write(blockdev_t* bd, lba_t lba, uint32_t count, const void* buf) {
    lun_t* l = (lun_t*)bd->priv;
    msc_t* m = l->m;
    const uint8_t* in = (const uint8_t*)buf;
    uint32_t per = MSC_CHUNK / l->block_size;
    while (count) {
        uint32_t n = count < per ? count : per;
        io_lock(&m->lock);
        int ok = bd->present && !busy(m);            /* (what a late read still brings goes to m->data too) */
        if (ok) {
            memcpy(m->data, in, n * l->block_size);
            ok = rw(l, 1, lba, n) == 0;
        }
        io_unlock(&m->lock);
        if (!ok) { if (bd->present) klog("usb-storage: write error at sector %llu\n", (unsigned long long)lba); return -1; }
        in += n * l->block_size;
        lba += n;
        count -= n;
    }
    return 0;
}

/* a CD/DVD drive: 2048-byte blocks (drivers/disk.c: one read at a time) */
static int msc_cd_read(void* ctx, uint32_t lba, uint32_t count, void* buf) {
    lun_t* l = (lun_t*)ctx;
    msc_t* m = l->m;
    uint8_t* out = (uint8_t*)buf;
    for (uint32_t n; count; count -= n, lba += n, out += n * 2048u) {
        n = count < MSC_CHUNK / 2048u ? count : MSC_CHUNK / 2048u;
        io_lock(&m->lock);
        int ok = m->dev->present && rw(l, 0, lba, n) == 0;
        if (ok) memcpy(out, m->data, n * 2048u);
        io_unlock(&m->lock);
        if (!ok) return -1;
    }
    return 0;
}

/* the medium that is in l now: a block device (m->at is l's; locked) */
static void medium_in(lun_t* l) {
    static const uint8_t capacity[10] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    msc_t* m = l->m;
    static const uint8_t capacity16[16] = { 0x9E, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 32, 0, 0 };
    lba_t last = 0;
    uint32_t bs = 0;
    for (int tries = 0; tries < 3 && !bs; tries++) {
        int r = scsi_in(m, capacity, 10, 8);
        if (r >= 8) {
            const uint8_t* c = m->buf + 64;
            last = ((uint32_t)c[0] << 24) | (c[1] << 16) | (c[2] << 8) | c[3];
            bs = ((uint32_t)c[4] << 24) | (c[5] << 16) | (c[6] << 8) | c[7];
            if (last == 0xFFFFFFFFu && scsi_in(m, capacity16, 16, 32) >= 12) {     /* more than that says: the long way */
                last = 0;
                for (int i = 0; i < 8; i++) last = last << 8 | c[i];
                bs = ((uint32_t)c[8] << 24) | (c[9] << 16) | (c[10] << 8) | c[11];
            }
        } else if (r == -1) {
            return;                      /* (no answer: no more waiting) */
        } else {
            request_sense(m);
            if (no_medium(m)) { l->slot = 1; return; }
        }
    }
    l->tried = 1;
    uint32_t mib = (uint32_t)(((last + 1) * bs) >> 20);
    if (m->nlun > 1) klog("usb-storage: %s, slot %d: %u MiB\n", l->model, l->lun + 1, mib);
    else klog("usb-storage: %s, %u MiB\n", l->model, mib);
    if (bs < 512 || bs > 4096 || (bs & (bs - 1)) || last >> 48) {
        klog("usb-storage: %u-byte sectors are not supported - not mounted\n", bs);
        return;
    }
    l->block_size = bs;
    l->changed = 0;
    l->bd = blockdev_register(l->model, last + 1, bs, msc_read, msc_write, l);
}

/* the drives whose medium may come and go: has it? (usbd, between everything
 * else. Also while it is read: whoever asked an empty slot again and again -
 * a list of the drives does - kept it from being looked at, and the card that
 * was gone stayed in that list) */
static void msc_poll(usb_device_t* d) {
    msc_t* m = (msc_t*)d->drvdata;
    if (!m || m->lock.busy || (!m->look && timer_ms() - m->looked < LOOK_MS) || busy(m)) return;
    static const uint8_t ready[6] = { 0, 0, 0, 0, 0, 0 };
    m->look = 0;
    for (int i = 0; i < m->nlun && d->present; i++) {
        lun_t* l = &m->lun[i];
        if (!l->removable) continue;
        blockdev_t* gone = NULL;
        io_lock(&m->lock);
        uint32_t patience = m->patience;
        m->patience = 5000;
        m->at = l->lun;
        memset(m->sense, 0, sizeof(m->sense));
        int r = scsi(m, ready, 6, NULL, 0, 0);
        if (r == -2) request_sense(m);
        if (no_medium(m)) {
            l->slot = 1;
            l->tried = 0;
            gone = l->bd;
        } else if (l->changed && l->bd && l->slot) {
            l->tried = 0;
            gone = l->bd;                /* (and what is in it now: the next time round) */
        } else if (r >= 0 && !l->bd && !l->tried) medium_in(l);
        if (!l->slot) l->changed = 0;    /* (a stick that says so and never was empty: itself) */
        m->patience = patience;
        if (gone) { l->bd = NULL; gone->present = 0; }
        io_unlock(&m->lock);
        if (gone) {
            klog("usb-storage: %s: the card was taken out\n", l->model);
            l->changed = 0;
            blockdev_unregister(gone);
        }
        if (r == -1) break;              /* (no answer: not now) */
    }
    m->looked = timer_ms();
}

static int msc_probe(usb_device_t* d) {
    msc_eps_t m;
    memset(&m, 0, sizeof(m));
    usb_walk_config(d, 0, ep_cb, &m);
    return (m.have_in && m.have_out) ? 0 : -1;
}

/* what is drive l? 1: a drive of use here; 0: not one (or nothing there);
 * -1: no answer - every retry would wait its timeout too (minutes), so the
 * device is left alone */
static int drive_attach(lun_t* l) {
    static const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
    msc_t* m = l->m;
    char vendor[9] = "", product[17] = "";
    m->at = l->lun;
    int r = scsi_in(m, inquiry, 6, 36);
    if (r == -1) return -1;
    int type = r >= 1 ? m->buf[64] : 0;
    if (l->lun && type >> 5) return 0;   /* (no drive has this number) */
    l->removable = r >= 2 && (m->buf[65] & 0x80);
    l->slot = m->nlun > 1;
    if (r >= 36) {
        memcpy(vendor, m->buf + 64 + 8, 8);
        memcpy(product, m->buf + 64 + 16, 16);
    }
    for (int i = 7; i >= 0 && vendor[i] == ' '; i--) vendor[i] = 0;
    for (int i = 15; i >= 0 && product[i] == ' '; i--) product[i] = 0;
    ksnprintf(l->model, sizeof(l->model), "%s %s", vendor, product);
    if ((type & 0x1F) == 5) {            /* (with a disc in it or not: who reads finds out) */
        klog("usb-storage: %s, a CD/DVD drive\n", l->model);
        test_unit_ready(m);
        l->block_size = 2048;
        l->removable = 0;                /* (drivers/disk.c looks for itself) */
        l->cd = disk_cd_add(l->model, "usb-storage", msc_cd_read, l);
        return 1;
    }
    if ((type & 0x1F) != 0 && (type & 0x1F) != 0x0E) return l->lun ? 0 : 1;      /* (an enclosure's lights...) */
    memset(m->sense, 0, sizeof(m->sense));
    test_unit_ready(m);
    if (no_medium(m)) {
        l->slot = 1;
        klog("usb-storage: %s, no card in it\n", l->model);
        return 1;
    }
    medium_in(l);
    return 1;
}

static int msc_attach(usb_device_t* d) {
    msc_eps_t e;
    memset(&e, 0, sizeof(e));
    usb_walk_config(d, d->active_config, ep_cb, &e);
    if (!e.have_in || !e.have_out) return -1;
    if (usb_open_endpoint(d, &e.in) != 0 || usb_open_endpoint(d, &e.out) != 0) return -1;
    msc_t* m = (msc_t*)kzalloc(sizeof(msc_t));
    if (!m) return -1;
    m->dev = d;
    m->ep_in = e.in.bEndpointAddress;
    m->ep_out = e.out.bEndpointAddress;
    m->iface = e.msc_iface;
    m->atapi = (uint8_t)e.atapi;
    m->buf = (uint8_t*)usb_dma_alloc(4096);
    m->data = (uint8_t*)usb_dma_alloc(MSC_CHUNK);
    if (!m->buf || !m->data) return -1;
    m->tag = 0xBA7A0000u;
    m->patience = 5000;                  /* (the other devices wait for this one meanwhile) */
    d->drvdata = m;

    /* how many drives it is (BOT 3.2): a device with one may refuse to say */
    m->nlun = 1;
    if (!m->atapi && usb_control(d, 0x80 | USB_TYPE_CLASS | USB_RECIP_IFACE, 0xFE, 0, m->iface, m->buf, 1) == 1 && m->buf[0] < 16)
        m->nlun = m->buf[0] + 1 < MSC_LUNS ? m->buf[0] + 1 : MSC_LUNS;
    io_lock(&m->lock);
    int found = 0;
    for (int i = 0; i < m->nlun; i++) {
        m->lun[i].m = m;
        m->lun[i].lun = (uint8_t)i;
        int r = drive_attach(&m->lun[i]);
        if (r == -1) break;
        found += r;
    }
    io_unlock(&m->lock);
    if (!found && m->dev->present) klog("usb-storage: the drive does not answer - not used\n");
    if (!found) {
        d->drvdata = NULL;
        if (!busy(m)) kfree(m);
        return -1;
    }
    m->patience = 30000;
    return 0;
}

static void msc_detach(usb_device_t* d) {
    msc_t* m = (msc_t*)d->drvdata;
    if (!m) return;
    for (int i = 0; i < m->nlun; i++) {
        lun_t* l = &m->lun[i];
        if (l->bd) blockdev_unregister(l->bd);
        l->bd = NULL;
        disk_cd_remove(l->cd);
        l->cd = 0;
    }
    /* m and its DMA buffers stay allocated: a transfer may still be
     * referencing them inside the host controller driver */
}

const usb_driver_t usb_storage_driver = {
    "usb-storage", msc_probe, msc_attach, msc_poll, msc_detach,
};
