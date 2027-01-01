/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scsi.h"
#include "kheap.h"
#include "kstring.h"
#include "timer.h"
#include "task.h"
#include "serial.h"
#include "blockdev.h"
#include "disk.h"

/*
 * SCSI disks and CD drives: each target and LUN behind a controller is one.
 * Every one is asked (INQUIRY), and every disk found (sectors of 512 to 4096 bytes) is
 * sized (READ CAPACITY) and read and written with READ(10) / WRITE(10), its
 * cache flushed with SYNCHRONIZE CACHE. One command at a time per controller,
 * through a 128 KiB buffer of the controller's. FAT32 partitions on these
 * disks are mounted under /mnt/scsi; Banana OS installs on them too. CD drives
 * are read the same way (2048-byte blocks): the live CD starts from one.
 */

typedef struct {
    scsi_host_t* h;
    uint16_t target, lun;
    lba_t    sectors;               /* its own, */
    uint32_t bs;                    /* ... of so many bytes */
    char     model[40];
    blockdev_t* bd;
} sdisk_t;

static sdisk_t g_disk[SCSI_MAX];
static int     g_count;

void* scsi_dma_alloc(uint32_t size) {
    uint8_t* raw = (uint8_t*)kmalloc(size + 4096);
    if (!raw) return NULL;
    uint8_t* p = (uint8_t*)(((uintptr_t)raw + 4095) & ~(uintptr_t)4095);
    memset(p, 0, size);
    return p;
}

static uint8_t sense_key(const scsi_host_t* h) {
    if (h->sense_len < 3) return 0;
    const uint8_t* s = h->sense;
    return (s[0] & 0x7F) >= 0x72 ? s[1] & 0x0F : s[2] & 0x0F;   /* (descriptor / fixed format) */
}

/* a command, again a few times while the disk reports a UNIT ATTENTION (just
 * reset or changed), NOT READY (spinning up) or that it is busy; 0 = done */
static int command_retry(scsi_host_t* h, uint16_t target, uint16_t lun, const uint8_t* cdb, int cdb_len, uint32_t bytes, int write) {
    for (int tries = 0; tries < 8; tries++) {
        int st = h->command(h, target, lun, cdb, cdb_len, bytes, write);
        if (st == 0) return 0;
        if (st == 0x08 || st == 0x28) { task_sleep_ms(100); continue; }      /* BUSY, TASK SET FULL */
        if (st != 2) return -1;
        uint8_t k = sense_key(h);
        if (k != 6 && k != 2) return -1;
        if (k == 2) task_sleep_ms(100);
    }
    return -1;
}

static void be32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t rd_be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int rw(sdisk_t* d, lba_t lba, uint32_t count, uint8_t* buf, int write) {
    if (lba >= d->sectors || count > d->sectors - lba) return -1;
    const uint32_t bs = d->bs;
    scsi_host_t* h = d->h;
    int rc = 0;
    io_lock(&h->lock);
    while (count && rc == 0) {
        uint32_t n = count > SCSI_CHUNK / bs ? SCSI_CHUNK / bs : count;
        uint8_t cdb[16] = { (uint8_t)(write ? 0x2A : 0x28) };
        int len = 10;
        if (lba + n <= 0xFFFFFFFFu) {                          /* READ(10), WRITE(10) */
            be32(cdb + 2, (uint32_t)lba);
            cdb[7] = (uint8_t)(n >> 8);
            cdb[8] = (uint8_t)n;
        } else {                                               /* past what those can say: the (16) ones */
            cdb[0] = write ? 0x8A : 0x88;
            be32(cdb + 2, (uint32_t)(lba >> 32));
            be32(cdb + 6, (uint32_t)lba);
            be32(cdb + 10, n);
            len = 16;
        }
        if (write) memcpy(h->data, buf, n * bs);
        rc = command_retry(h, d->target, d->lun, cdb, len, n * bs, write);
        if (rc != 0) klog("%s: %s error at %llu (target %u lun %u)\n", h->name, write ? "write" : "read", (unsigned long long)lba, d->target, d->lun);
        else if (!write) memcpy(buf, h->data, n * bs);
        lba += n;
        count -= n;
        buf += n * bs;
    }
    io_unlock(&h->lock);
    return rc;
}

int scsi_read(int idx, lba_t lba, uint32_t count, void* buf) {
    if (idx < 0 || idx >= g_count) return -1;
    return rw(&g_disk[idx], lba, count, (uint8_t*)buf, 0);
}

int scsi_write(int idx, lba_t lba, uint32_t count, const void* buf) {
    if (idx < 0 || idx >= g_count) return -1;
    return rw(&g_disk[idx], lba, count, (uint8_t*)buf, 1);
}

int scsi_flush(int idx) {
    if (idx < 0 || idx >= g_count) return -1;
    sdisk_t* d = &g_disk[idx];
    scsi_host_t* h = d->h;
    uint8_t cdb[10] = { 0x35 };
    io_lock(&h->lock);
    int st = command_retry(h, d->target, d->lun, cdb, 10, 0, 0);
    if (st != 0 && sense_key(h) == 5) st = 0;                  /* (ILLEGAL REQUEST: no cache to flush) */
    io_unlock(&h->lock);
    return st == 0 ? 0 : -1;
}

int scsi_probe(ata_disk_t* out, int max) {
    int n = 0;
    for (int i = 0; i < g_count && n < max; i++) {
        ata_disk_t* d = &out[n++];
        memset(d, 0, sizeof(*d));
        d->present = 1;
        d->ahci_port = -1;
        d->scsi = i + 1;
        disk_set_size(d, g_disk[i].sectors, g_disk[i].bs);
        kstrlcpy(d->model, g_disk[i].model, sizeof(d->model));
    }
    return n;
}

blockdev_t* scsi_blockdev(int idx) { return idx >= 0 && idx < g_count ? g_disk[idx].bd : NULL; }
const char* scsi_driver(int idx) { return idx >= 0 && idx < g_count ? g_disk[idx].h->name : ""; }

static int bd_read(blockdev_t* bd, lba_t lba, uint32_t count, void* buf) {
    return scsi_read((int)(uintptr_t)bd->priv, lba, count, buf);
}
static int bd_write(blockdev_t* bd, lba_t lba, uint32_t count, const void* buf) {
    int i = (int)(uintptr_t)bd->priv;
    return scsi_write(i, lba, count, buf) == 0 ? scsi_flush(i) : -1;
}

static void trim(char* s) {
    int n = (int)strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = 0;
}

/* CD drives: any disc may be in one, so nothing but the drive's own answer bounds a read */
static sdisk_t g_cdrom[4];
static int     g_ncdrom;
static int cd_read(void* ctx, uint32_t lba, uint32_t count, void* buf) { return rw((sdisk_t*)ctx, lba, count, (uint8_t*)buf, 0); }

/* target / lun: a disk? then it is added. -2: no such target */
static int look_at(scsi_host_t* h, uint16_t target, uint16_t lun) {
    uint8_t inq[6] = { 0x12, 0, 0, 0, 36, 0 };
    uint8_t* b = h->data;
    memset(b, 0xFF, 36);
    int st = h->command(h, target, lun, inq, 6, 36, 0);
    if (st == 2 && sense_key(h) == 6) st = h->command(h, target, lun, inq, 6, 36, 0);
    if (st < 0) return st;
    if (st != 0) return 0;
    uint8_t qual = b[0] >> 5, type = b[0] & 0x1F;
    if (qual != 0) return 0;                                   /* (no unit at this LUN) */
    char vendor[9], product[17];
    memcpy(vendor, b + 8, 8); vendor[8] = 0; trim(vendor);
    memcpy(product, b + 16, 16); product[16] = 0; trim(product);
    if (type == 0x05 && g_ncdrom < 4) {
        sdisk_t* d = &g_cdrom[g_ncdrom++];
        *d = (sdisk_t){ .h = h, .target = target, .lun = lun, .sectors = 0xFFFFFFFFu, .bs = 2048 };
        ksnprintf(d->model, sizeof(d->model), "%s %s", vendor, product);
        klog("%s: target %u lun %u: %s, a CD/DVD drive\n", h->name, target, lun, d->model);
        disk_cd_add(d->model, h->name, cd_read, d);
        return 0;
    }
    if (type != 0x00 && type != 0x0E) {                        /* (only disks: no tapes) */
        klog("%s: target %u lun %u: %s %s, type %u - not a disk, left alone\n", h->name, target, lun, vendor, product, type);
        return 0;
    }
    uint8_t tur[6] = { 0 };
    command_retry(h, target, lun, tur, 6, 0, 0);
    uint8_t cap[10] = { 0x25 };
    if (command_retry(h, target, lun, cap, 10, 8, 0) != 0) return 0;
    uint64_t last = rd_be32(b), bs = rd_be32(b + 4);
    if (last == 0xFFFFFFFFu) {                                 /* 2 TiB or more: READ CAPACITY(16) */
        uint8_t cap16[16] = { 0x9E, 0x10 };
        cap16[13] = 32;
        if (command_retry(h, target, lun, cap16, 16, 32, 0) != 0) return 0;
        last = (uint64_t)rd_be32(b) << 32 | rd_be32(b + 4);
        bs = rd_be32(b + 8);
    }
    if (bs < 512 || bs > 4096 || (bs & (bs - 1))) {
        klog("%s: target %u lun %u: %u-byte sectors - not handled\n", h->name, target, lun, (uint32_t)bs);
        return 0;
    }
    if (g_count >= SCSI_MAX) return 0;
    sdisk_t* d = &g_disk[g_count];
    memset(d, 0, sizeof(*d));
    d->h = h;
    d->target = target;
    d->lun = lun;
    d->bs = (uint32_t)bs;
    d->sectors = last + 1;
    uint32_t mb = (uint32_t)((d->sectors << sect_shift(d->bs)) >> 11);
    ksnprintf(d->model, sizeof(d->model), "%s %s, %u %s", vendor, product,
              mb >= 10240 ? mb / 1024 : mb, mb >= 10240 ? "GiB" : "MiB");
    klog("%s: target %u lun %u: %s %s, %llu sectors of %u bytes\n", h->name, target, lun, vendor, product, (unsigned long long)d->sectors, d->bs);
    d->bd = blockdev_register_kind("scsi", d->model, d->sectors, d->bs, bd_read, bd_write, (void*)(uintptr_t)g_count);
    g_count++;
    return 0;
}

void scsi_scan(scsi_host_t* h, uint32_t targets, uint32_t luns) {
    for (uint32_t t = 0; t < targets; t++)
        for (uint32_t l = 0; l < luns; l++) {
            int rc = look_at(h, (uint16_t)t, (uint16_t)l);
            if (rc == -2) break;
            if (rc == -3) { klog("%s: it does not answer - left alone\n", h->name); return; }
        }
}
