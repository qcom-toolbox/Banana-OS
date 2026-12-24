/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef AUDIOMIX_H
#define AUDIOMIX_H

#include "types.h"
#include "../kernel/textbuf.h"

/*
 * The sound of several programs at once. Each program has a queue of its
 * own (48 kHz, 16-bit, stereo: whatever it plays is converted when it is
 * queued); the card's feeder (audio.c, in the timer interrupt) takes the
 * next frames of all of them, added up. So one program's pause or end
 * leaves the others' sound alone, and "how much is queued" is its own.
 *
 * who: the program (its process number), 0 the kernel itself.
 * Places in what the card plays are counted in frames since the start.
 */
#define MIX_RATE 48000

/* queues pcm; waits while 4 s are queued. on(): there is a card (without one
 * nobody takes the sound: -1). 0, or -1 */
int  mix_play(uint32_t who, const char* name, const void* pcm, uint32_t bytes, int rate, int channels, int bits, int (*on)(void));
/* the feeder: the next frames of every queue go to out (vol: 0..100), which
 * the card plays from place at on. How many are sound (the rest is silence) */
uint32_t mix_take(int16_t* out, uint32_t frames, uint64_t at, int vol);
/* frames of who's not played yet, the card being at place played */
uint64_t mix_left(uint32_t who, uint64_t played);
/* what who has queued is dropped */
void mix_stop(uint32_t who);
/* who ended: what it queued still plays, unless it is dropped too */
void mix_end(uint32_t who, int drop);
/* a line for each program that plays */
void mix_print(textbuf_t* tb, uint64_t played);

#endif
