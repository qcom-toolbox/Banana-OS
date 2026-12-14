/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ESPFAT_H
#define ESPFAT_H

#include "types.h"
#include "ata.h"

/* formats dst_secs sectors at dst_lba of d as FAT32 ("BANANA_EFI") and
 * copies every file and folder of the FAT volume at src_lba (the boot
 * image's ESP) into it; flushed. 0, or -1 with err (the source untouched) */
int esp_build(const ata_disk_t* d, uint32_t src_lba, uint32_t dst_lba, uint32_t dst_secs, char* err, int ecap);

#endif
