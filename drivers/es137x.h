/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ES137X_H
#define ES137X_H

#include "pci.h"
#include "audio.h"
#include "audioin.h"

/*
 * Ensoniq AudioPCI: the ES1370, the ES1371, ES1373 and Creative's CT5880 (Sound
 * Blaster PCI 64 and 128, sound on mainboards around 2000) - and the card
 * VMware gives a computer by default, and QEMU's `-device ES1370`.
 */
#define ES137X_VENDOR 0x1274
int es137x_is(const pci_dev_t* d);
/* 0: *card plays audio_ring(), *in (or NULL) records into audio_in_ring(); name says what it is */
int es137x_init(const pci_dev_t* d, const audio_card_t** card, const audio_in_t** in, char* name, uint32_t cap);

#endif
