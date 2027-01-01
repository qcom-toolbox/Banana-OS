/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "es137x.h"
#include "io.h"
#include "idt.h"
#include "kstring.h"
#include "serial.h"
#include "spinlock.h"
#include "timer.h"

/* The registers (64 I/O ports). Of the card's three streams, DAC2 plays and the ADC records;
 * each goes round a buffer of at most 64 K double words: our rings are just that long. */
#define CONTROL   0x00
#define   C70_SERR_OFF 0x01u                /* ES1370: no PCI errors */
#define   C70_CODEC    0x02u                /* ES1370: its codec is on */
#define   ADC_ON       0x10u
#define   DAC2_ON      0x20u
#define   C71_SYNC     0x4000u              /* ES1371: the AC'97 link's warm reset */
#define STATUS    0x04
#define   ST_ADC       0x01u
#define   ST_DAC2      0x02u
#define   ST70_CODEC   0x400u               /* ES1370: the codec takes no register now */
#define   ST71_AC97    0x20000000u          /* CT5880: the codec out of reset */
#define   ST_IRQ       0x80000000u
#define PAGE      0x0C                      /* which registers 0x30-0x3F are */
#define   PAGE_DAC     0x0Cu
#define   PAGE_ADC     0x0Du
#define CODEC70   0x10
#define SRC       0x10                      /* ES1371: the rate converter */
#define   SRC_WRITE    0x01000000u
#define   SRC_BUSY     0x00800000u
#define   SRC_OFF      0x00400000u
#define   SRC_HOLD_P2  0x00100000u
#define   SRC_HOLD_R   0x00080000u
#define   SRC_KEEP     0x00780000u          /* (what a visit to its memory leaves alone) */
#define   SRC_PHASE    0x00870000u
#define CODEC71   0x14
#define   CODEC_BUSY   0x40000000u
#define LEGACY71  0x18
#define SERIAL    0x20
#define   S_DAC2_16ST  0x0Cu                /* 16 bits, two channels */
#define   S_ADC_16ST   0x30u
#define   S_DAC2_IRQ   0x200u
#define   S_ADC_IRQ    0x400u
#define   S_DAC2_STEP  (2u << 19)           /* (2 bytes from sample to sample) */
#define DAC2_IRQS 0x28                      /* samples between two interrupts, less one */
#define ADC_IRQS  0x2C
/* in their pages */
#define DAC2_AT   0x38
#define DAC2_SIZE 0x3C                      /* double words less one; above: the one it is at */
#define ADC_AT    0x30
#define ADC_SIZE  0x34

#define RATE     48000u
#define IRQ_EVERY 2048u                     /* samples: 43 ms */

static uint16_t   g_io;
static int        g_71;                     /* an ES1371 or a later one */
static uint32_t   g_ctl, g_ser;             /* what CONTROL and SERIAL are to hold */
static spinlock_t g_lock;                   /* the page register, and those two */

static uint32_t rd(uint32_t r) { return inl((uint16_t)(g_io + r)); }
static void wr(uint32_t r, uint32_t v) { outl((uint16_t)(g_io + r), v); }

/* ── the ES1371's rate converter: 128 words of its memory say the rates ── */

static uint32_t src_ready(void) {
    uint32_t v = rd(SRC);
    for (int i = 0; i < 2000 && (v & SRC_BUSY); i++) v = rd(SRC);
    return v;
}
static void src_write(uint32_t reg, uint16_t v) { wr(SRC, (src_ready() & SRC_KEEP) | reg << 25 | SRC_WRITE | v); }
static uint16_t src_read(uint32_t reg) {
    uint32_t keep = src_ready() & SRC_KEEP, v;
    wr(SRC, keep | reg << 25 | 0x10000u);
    v = src_ready();
    for (int i = 0; i < 2000 && (v & SRC_PHASE) != 0x10000u; i++) v = rd(SRC);      /* (its data comes at this phase) */
    wr(SRC, (src_ready() & SRC_KEEP) | reg << 25);
    return (uint16_t)v;
}

/* a converter that turns RATE into the codec's 48000: one to one */
static void src_init(void) {
    enum { DAC1 = 0x70, DAC2 = 0x74, ADC = 0x78, VOL_ADC = 0x6C, VOL_DAC1 = 0x7C, VOL_DAC2 = 0x7E };
    src_ready();
    wr(SRC, SRC_OFF);
    for (uint32_t i = 0; i < 128; i++) src_write(i, 0);
    static const uint8_t BOTH[2] = { DAC1, DAC2 };
    for (int i = 0; i < 2; i++) { src_write(BOTH[i], 16 << 4); src_write(BOTH[i] + 1u, 16 << 10); }
    for (uint32_t i = 0; i < 2; i++) { src_write(VOL_DAC1 + i, 1 << 12); src_write(VOL_DAC2 + i, 1 << 12); src_write(VOL_ADC + i, 16 << 8); }

    const uint32_t freq = (RATE << 15) / 3000u, n = RATE / 3000u;        /* (n: the filter's steps) */
    wr(SRC, (src_ready() & SRC_KEEP) | SRC_HOLD_P2);
    src_write(DAC2 + 1, (uint16_t)((src_read(DAC2 + 1) & 0xFF) | ((freq >> 5) & 0xFC00)));
    src_write(DAC2 + 3, freq & 0x7FFF);
    wr(SRC, src_ready() & SRC_KEEP & ~SRC_HOLD_P2);

    uint32_t cut = (21 * n - 1) | 1;
    if (cut > 239) cut = 239;
    wr(SRC, (src_ready() & SRC_KEEP) | SRC_HOLD_R);
    src_write(ADC, (uint16_t)(((239 - cut) >> 1) << 9 | n << 4));
    src_write(ADC + 1, (uint16_t)((src_read(ADC + 1) & 0xFF) | ((n << 15) >> 5 & 0xFC00)));
    src_write(ADC + 3, 0);
    src_ready();
    wr(SRC, 0);                                                           /* all of it on */
}

/* ── the codecs ── */

/* AC'97 (ES1371): a register is written only at the right phase of the converter, or both lose */
static void codec71(uint8_t reg, uint16_t v) {
    for (int i = 0; i < 2000 && (rd(CODEC71) & CODEC_BUSY); i++) {}
    uint32_t was = src_ready();
    wr(SRC, (was & SRC_KEEP) | 0x10000u);
    for (int i = 0; i < 2000 && (rd(SRC) & SRC_PHASE); i++) {}
    for (int i = 0; i < 2000 && (rd(SRC) & SRC_PHASE) != 0x10000u; i++) {}
    wr(CODEC71, (uint32_t)reg << 16 | v);
    src_ready();
    wr(SRC, was & SRC_KEEP);
    for (int i = 0; i < 2000 && (rd(CODEC71) & CODEC_BUSY); i++) {}
}
/* AK4531 (ES1370) */
static void codec70(uint8_t reg, uint8_t v) {
    for (int i = 0; i < 50 && (rd(STATUS) & ST70_CODEC); i++) timer_sleep_ms(1);
    outw((uint16_t)(g_io + CODEC70), (uint16_t)(reg << 8 | v));
}

static void chip71(const pci_dev_t* d) {
    wr(LEGACY71, 0);
    wr(STATUS, d->device == 0x5880 || (pci_read32(d->bus, d->dev, d->fn, 0x08) & 0xFF) >= 7 ? ST71_AC97 : 0);      /* (its revision) */
    timer_sleep_ms(20);
    wr(CONTROL, g_ctl | C71_SYNC);                                        /* the link's clock starts */
    rd(CONTROL);
    timer_sleep_ms(1);
    wr(CONTROL, g_ctl);
    timer_sleep_ms(1);
    src_init();
    codec71(0x00, 0);                                                     /* reset */
    timer_sleep_ms(50);                                                   /* (its analog part wakes up) */
    codec71(0x02, 0x0000);                                                /* master and headphones: 0 dB */
    codec71(0x04, 0x0000);
    codec71(0x18, 0x0808);                                                /* what we play: 0 dB */
    codec71(0x0E, 0x8008);                                                /* the microphone: not into the speakers... */
    codec71(0x1A, 0x0000);                                                /* ...but recorded, 12 dB louder */
    codec71(0x1C, 0x0808);
}

static void chip70(void) {
    codec70(0x16, 3);                                                     /* out of reset, powered */
    timer_sleep_ms(1);
    codec70(0x17, 0);                                                     /* its clock: the card's */
    /* muted: all but the master volumes and DAC2 ("voice") */
    for (uint8_t r = 0; r <= 0x0F; r++) codec70(r, r < 4 ? 0 : r == 0x0E ? 0x06 : 0x80 | 0x06);
    for (uint8_t r = 0x10; r <= 0x15; r++) codec70(r, r == 0x12 || r == 0x13 ? 1 : 0);      /* the microphone into the recording */
    codec70(0x18, 0);
    codec70(0x19, 1);                                                     /* and louder */
}

/* ── the streams ── */

static uint32_t at(uint32_t page, uint32_t size_reg) {
    uintptr_t f = spin_lock_irq(&g_lock);
    wr(PAGE, page);
    uint32_t v = rd(size_reg);
    spin_unlock_irq(&g_lock, f);
    return (v >> 16) * 4;
}
static void stream(uint32_t page, uint32_t at_reg, uint32_t size_reg, const uint8_t* ring, uint32_t bytes, uint32_t irqs, uint32_t form, uint32_t on) {
    uintptr_t f = spin_lock_irq(&g_lock);
    wr(CONTROL, g_ctl &= ~on);                                            /* (off and on: it starts at the ring's first byte) */
    wr(PAGE, page);
    wr(at_reg, (uint32_t)(uintptr_t)ring);
    wr(size_reg, bytes / 4 - 1);
    wr(SERIAL, g_ser |= form);
    wr(irqs, IRQ_EVERY - 1);
    wr(CONTROL, g_ctl |= on);
    spin_unlock_irq(&g_lock, f);
}
static void off(uint32_t on, uint32_t irq) {
    uintptr_t f = spin_lock_irq(&g_lock);
    wr(CONTROL, g_ctl &= ~on);
    wr(SERIAL, g_ser &= ~irq);
    spin_unlock_irq(&g_lock, f);
}

static int play(void) {
    stream(PAGE_DAC, DAC2_AT, DAC2_SIZE, audio_ring(), audio_ring_bytes(), DAC2_IRQS, S_DAC2_16ST | S_DAC2_STEP | S_DAC2_IRQ, DAC2_ON);
    return 0;
}
static uint32_t played(void) { return at(PAGE_DAC, DAC2_SIZE); }
static void play_end(void) { off(DAC2_ON, S_DAC2_IRQ); }
static int record(void) {
    if (!audio_in_ring()) return -1;
    stream(PAGE_ADC, ADC_AT, ADC_SIZE, audio_in_ring(), audio_in_ring_bytes(), ADC_IRQS, S_ADC_16ST, ADC_ON);
    return 0;
}
static uint32_t recorded(void) { return at(PAGE_ADC, ADC_SIZE); }
static void record_end(void) { off(ADC_ON, S_ADC_IRQ); }

static const audio_card_t CARD = { "AudioPCI", play, played, NULL, play_end };
static const audio_in_t MIC = { "AudioPCI mic", record, recorded, NULL, record_end };

/* every 43 ms: the card went on (the timer's look at it stays) */
static void irq(void) {
    uint32_t st = rd(STATUS);
    if (!(st & ST_IRQ)) return;                                           /* (another device's, on the same line) */
    uintptr_t f = spin_lock_irq(&g_lock);
    wr(SERIAL, g_ser & ~(S_DAC2_IRQ | S_ADC_IRQ));                        /* seen: off and on again */
    wr(SERIAL, g_ser);
    spin_unlock_irq(&g_lock, f);
    if (st & ST_DAC2) audio_tick();
}

int es137x_is(const pci_dev_t* d) { return d->vendor == ES137X_VENDOR && (d->device == 0x5000 || d->device == 0x1371 || d->device == 0x5880); }

int es137x_init(const pci_dev_t* d, const audio_card_t** card, const audio_in_t** in, char* name, uint32_t cap) {
    int io;
    uintptr_t bar = pci_bar(d, 0, &io);
    if (!io || !bar || !es137x_is(d) || audio_ring_bytes() > 0x40000u || audio_in_ring_bytes() > 0x40000u) return -1;
    pci_enable(d);
    g_io = (uint16_t)bar;
    g_71 = d->device != 0x5000;
    g_ser = 0;
    /* ES1370: 1411200 Hz through a divider: 48662 is the nearest it has */
    g_ctl = g_71 ? 0 : C70_SERR_OFF | C70_CODEC | (1411200u / RATE - 2) << 16;
    wr(CONTROL, g_ctl);
    wr(SERIAL, 0);
    if (rd(CONTROL) == 0xFFFFFFFFu) { klog("es137x: no answer\n"); return -1; }
    if (g_71) chip71(d); else chip70();
    ksnprintf(name, cap, "%s (%04x:%04x)", d->device == 0x5000 ? "Ensoniq AudioPCI ES1370" : d->device == 0x5880 ? "Creative CT5880" : "Ensoniq AudioPCI ES1371", d->vendor, d->device);
    if (d->irq_line > 0 && d->irq_line < 16) irq_install(d->irq_line, irq);
    *card = &CARD;
    *in = audio_in_ring() ? &MIC : NULL;
    return 0;
}
