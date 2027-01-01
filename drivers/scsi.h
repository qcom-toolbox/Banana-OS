/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SCSI_H
#define SCSI_H

#include "types.h"
#include "ata.h"
#include "iowait.h"

/*
 * The disks and CD drives behind SCSI controllers, whatever the controller
 * is: a driver (virtio_scsi.c, mptscsi.c, pvscsi.c) carries one command at a
 * time and gives its status; drivers/scsi.c asks who is there, sizes the
 * disks and reads and writes them, for install/sync and in /mnt/scsi.
 */

#define SCSI_MAX    12                  /* disks */
#define SCSI_CHUNK  (128u * 1024u)      /* the most one command carries */
#define SCSI_SENSE  96

struct blockdev;

typedef struct scsi_host {
    const char* name;                   /* the driver's: "virtio_scsi" */
    /* cdb to target / lun, waited for, with bytes of data into or (write) out
     * of data. The SCSI status (0 GOOD, 2 CHECK CONDITION: sense says why),
     * -1 it failed, -2 no such target, -3 no answer */
    int       (*command)(struct scsi_host* h, uint16_t target, uint16_t lun, const uint8_t* cdb, int cdb_len, uint32_t bytes, int write);
    uint8_t*  data;                     /* SCSI_CHUNK bytes the controller reaches */
    uint8_t   sense[SCSI_SENSE];
    uint32_t  sense_len;
    iowait_t  lock;
} scsi_host_t;

/* size bytes, zeroed, on a page of their own: what a controller reads and writes */
void* scsi_dma_alloc(uint32_t size);
/* asks every target and LUN below those who it is; its disks and CD drives are there from then on */
void  scsi_scan(scsi_host_t* h, uint32_t targets, uint32_t luns);

int   scsi_probe(ata_disk_t* out, int max);
int   scsi_read(int idx, uint32_t lba, uint32_t count, void* buf);
int   scsi_write(int idx, uint32_t lba, uint32_t count, const void* buf);
int   scsi_flush(int idx);
const char* scsi_driver(int idx);
struct blockdev* scsi_blockdev(int idx);

/* the controllers' drivers: each finds its own */
void  virtio_scsi_init(void);
void  mptscsi_init(void);
void  pvscsi_init(void);

#endif
