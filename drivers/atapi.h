/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ATAPI_H
#define ATAPI_H

#include "types.h"

/* Minimal read-only ATAPI packet driver - just enough to read the CD
 * Banana OS itself booted from (2048-byte logical blocks), so `install`
 * can raw-copy the already directly-BIOS-bootable (GRUB "hybrid" MBR)
 * ISO image onto a target ATA hard disk without needing any of our own
 * bootloader/protected-mode/VBE code - GRUB's own boot record does the
 * same job on the hard disk it already does on the CD. */

/* Reads `count` consecutive 2048-byte logical blocks starting at `lba`
 * (ISO9660 block units, NOT ATA 512-byte sectors) into buf (buf must be
 * count*2048 bytes). Returns 0 on success, -1 on error/timeout. */
int atapi_read_blocks(int bus, int is_slave, uint32_t lba, uint32_t count, void* buf);

/* The same by the IDE controller's DMA, while the processor does other work:
 * for a drive that atapi_dma says 1 of, at most ATAPI_DMA_BLOCKS at a time,
 * buf below 4 GiB. By PIO if that fails (and from then on, if it keeps to). */
#define ATAPI_DMA_BLOCKS 256u
int atapi_dma(int bus, int is_slave);
int atapi_read_blocks_dma(int bus, int is_slave, uint32_t lba, uint32_t count, void* buf);

/* Reads the ISO9660 Primary Volume Descriptor (fixed at block 16) and
 * returns the total image size in bytes via *out_bytes. Returns 0 on
 * success (valid "CD001" PVD found), -1 otherwise. */
int atapi_iso_size(int bus, int is_slave, uint32_t* out_bytes);

#endif
