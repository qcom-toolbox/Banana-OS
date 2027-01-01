/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef AUDIO_H
#define AUDIO_H

#include "types.h"
#include "../kernel/textbuf.h"

/*
 * Sound. Drivers: Intel HD Audio (HDA: ICH6+ chipsets, QEMU
 * `-device intel-hda -device hda-output`, VirtualBox "Intel HD Audio"),
 * Intel AC'97 (ICH/ICH2-ICH7, QEMU `-device AC97`, VirtualBox's default
 * "ICH AC97"), Ensoniq AudioPCI (es137x.c: VMware's), USB audio devices (usb/uaudio.c: headsets, USB speakers and
 * DACs - they take over while plugged in), and the PC speaker for beeps.
 *
 * Whatever the source format, sound is converted to the card's 16-bit
 * stereo stream (48 kHz) and queued; the card plays from a ring by DMA.
 * audio_play() returns as soon as the data is queued. Every program has a
 * queue of its own, and what they play is heard together (audiomix.h).
 */

void        audio_init(void);                  /* PCI probe (kernel_main) */
void        audio_tick(void);                  /* the timer interrupt: keeps the card fed */
int         audio_available(void);             /* a sound card is driven */
const char* audio_device_name(void);           /* "Intel HD Audio (QEMU)", "none" */

/* queues PCM: 8-bit unsigned or 16-bit signed little endian, 1 or 2
 * channels, any rate (resampled); waits while the queue is full. 0, or -1
 * without a card. */
int  audio_play(const void* pcm, uint32_t bytes, int rate, int channels, int bits);
int  audio_busy(void);                        /* 1 while queued sound plays */
uint32_t audio_queued_ms(void);               /* queued sound not yet played */
void audio_stop(void);                        /* drop what is queued */
/* those of a program: who is its process number (0: the kernel's own, above);
 * on() says whether to go on waiting (is there a card? does it still run?) */
int  audio_play_for(uint32_t who, const char* name, const void* pcm, uint32_t bytes, int rate, int channels, int bits, int (*on)(void));
int  audio_busy_for(uint32_t who);
uint32_t audio_queued_ms_for(uint32_t who);
void audio_stop_for(uint32_t who);
void audio_beep_for(uint32_t who, const char* name, int hz, int ms, int (*on)(void));
/* it ended: what it queued is heard to its end, unless drop */
void audio_end(uint32_t who, int drop);

void audio_set_volume(int percent);           /* 0..100 */
int  audio_get_volume(void);

/* a tone: PC speaker (a square wave from the card if it is driven) */
void audio_beep(int hz, int ms);

/* plays a .wav file (PCM) from the filesystem; 0, or -1 with err */
int  audio_play_wav(const char* path, char* err, int ecap);

/* lsaudio */
void audio_print(textbuf_t* tb);

/* A sound card: it plays the ring (audio_ring(), audio_ring_bytes() long,
 * 48 kHz 16-bit stereo) round and round; position() is the byte it plays
 * now. tick() runs from the timer interrupt every 2 ms (it must not sleep). */
typedef struct {
    const char* name;
    int      (*start)(void);              /* the ring is ready (silence): go */
    uint32_t (*position)(void);           /* 0..audio_ring_bytes()-1 */
    void     (*tick)(void);               /* or NULL */
    void     (*stop)(void);               /* or NULL */
} audio_card_t;

uint8_t* audio_ring(void);
uint32_t audio_ring_bytes(void);
/* a card plugged in (USB): sound goes to it from now on (the computer's
 * own card stops) - and back to that one when it is unplugged */
void audio_card_plug(const audio_card_t* c, const char* name);
void audio_card_unplug(const audio_card_t* c);

#endif
