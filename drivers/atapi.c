/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "atapi.h"
#include "ata.h"
#include "iowait.h"
#include "serial.h"
#include "timer.h"

/* ── I/O helpers (each kernel .c file keeps its own copy - see usb.c) ── */
static inline uint8_t  inb(uint16_t p) { uint8_t  v; __asm__ volatile("inb  %1,%0":"=a"(v):"Nd"(p)); return v; }
static inline void     outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p)); }
static inline uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw  %1,%0":"=a"(v):"Nd"(p)); return v; }
static inline void     outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1"::"a"(v),"Nd"(p)); }
/* n 16-bit words from port p into buf, in one instruction: a hypervisor
 * takes a string read in batches (KVM: up to a page per exit), where a loop
 * of inw exits once per word - under KVM, nested, a 2 KiB sector cost
 * 1,024 exits and reading the CD crawled (as ata.c does) */
static inline void     insw_n(uint16_t p, void* buf, uint32_t n) {
    __asm__ volatile("cld; rep insw" : "+D"(buf), "+c"(n) : "d"(p) : "memory");
}

#define ATA_REG_DATA      0
#define ATA_REG_FEATURES  1
#define ATA_REG_LBA1      4 /* "byte count limit" (low) once PACKET is issued */
#define ATA_REG_LBA2      5 /* "byte count limit" (high) once PACKET is issued */
#define ATA_REG_HDDEVSEL  6
#define ATA_REG_STATUS    7
#define ATA_REG_COMMAND   7

#define ATA_SR_ERR  0x01
#define ATA_SR_DRQ  0x08
#define ATA_SR_BSY  0x80

#define ATA_CMD_DEVICE_RESET 0x08   /* (packet devices only; taken while BSY is set too) */
#define ATA_CMD_PACKET 0xA0
#define ATA_CMD_IDENTIFY_PACKET 0xA1

static uint16_t bus_io(int bus)   { return (bus == 0) ? 0x1F0 : 0x170; }
static uint16_t bus_ctrl(int bus) { return (bus == 0) ? 0x3F6 : 0x376; }

static void settle_400ns(uint16_t ctrl) { inb(ctrl); inb(ctrl); inb(ctrl); inb(ctrl); }

/* How long a drive may take, in real time (a CD that stopped spins up for
 * seconds; a busy virtual machine host answers late): see drivers/ata.c. The
 * caller holds the channel (ata_lock), so the other tasks may run meanwhile. */
#define CD_WAIT_MS  30000u
#define CD_RESET_MS 5000u           /* (a drive that does not come back from a reset is broken) */
#define CD_SPINS    20000u
#define CD_TIMEOUT  (-2)            /* the drive did not answer (-1: it did, with an error) */

static int wait_not_busy_for(uint16_t io, uint32_t ms) {
    uint32_t t0 = timer_ms();
    for (uint32_t n = 0; inb(io + ATA_REG_STATUS) & ATA_SR_BSY; n++) {
        if (n < CD_SPINS) continue;
        if (timer_ms() - t0 > ms) return CD_TIMEOUT;
        io_wait_step();
    }
    return 0;
}
static int wait_not_busy(uint16_t io) { return wait_not_busy_for(io, CD_WAIT_MS); }

/* Waits for either DRQ (more data/command ready to transfer) or a clean
 * "finished" state (BSY and DRQ both clear). Returns -1 on error, CD_TIMEOUT,
 * 0 otherwise with *done set to indicate which case happened. */
static int wait_drq_or_done(uint16_t io, int* done) {
    *done = 0;
    if (wait_not_busy(io) < 0) return CD_TIMEOUT;
    uint8_t st = inb(io + ATA_REG_STATUS);
    if (st & ATA_SR_ERR) return -1;
    *done = !(st & ATA_SR_DRQ);
    return 0;
}

static void select_drive(int bus, int is_slave) {
    uint16_t io = bus_io(bus), ctrl = bus_ctrl(bus);
    outb(io + ATA_REG_HDDEVSEL, (uint8_t)(0xA0 | (is_slave ? 0x10 : 0x00)));
    settle_400ns(ctrl);
}

/* The drive forgets the command it hangs in. DEVICE RESET is for this drive
 * alone: a reset of the channel would take the disk on the same cable along. */
static int reset_drive(int bus, int is_slave) {
    select_drive(bus, is_slave);
    outb(bus_io(bus) + ATA_REG_COMMAND, ATA_CMD_DEVICE_RESET);
    settle_400ns(bus_ctrl(bus));
    return wait_not_busy_for(bus_io(bus), CD_RESET_MS);
}

/* the drive gets a command's 12 bytes: features 0 for PIO; 0, -1, CD_TIMEOUT */
static int send_packet(int bus, const uint8_t packet[12], uint8_t features) {
    uint16_t io = bus_io(bus);

    outb(io + ATA_REG_FEATURES, features);
    outb(io + ATA_REG_LBA1, 0xFE);    /* PIO's byte count limit ~64KB - the drive */
    outb(io + ATA_REG_LBA2, 0xFF);    /* may still transfer smaller chunks, handled below */
    outb(io + ATA_REG_COMMAND, ATA_CMD_PACKET);

    if (wait_not_busy(io) < 0) return CD_TIMEOUT;
    int done = 0, rc = wait_drq_or_done(io, &done);
    if (rc < 0 || done) return rc < 0 ? rc : -1;

    for (int i = 0; i < 12; i += 2) outw(io + ATA_REG_DATA, (uint16_t)(packet[i] | packet[i + 1] << 8));
    return 0;
}

static int send_read(int bus, uint32_t lba, uint32_t count, uint8_t features) {
    uint8_t packet[12] = {0};
    packet[0] = 0xA8; /* READ(12) */
    packet[2] = (uint8_t)((lba >> 24) & 0xFF);
    packet[3] = (uint8_t)((lba >> 16) & 0xFF);
    packet[4] = (uint8_t)((lba >> 8) & 0xFF);
    packet[5] = (uint8_t)(lba & 0xFF);
    packet[6] = (uint8_t)((count >> 24) & 0xFF);
    packet[7] = (uint8_t)((count >> 16) & 0xFF);
    packet[8] = (uint8_t)((count >> 8) & 0xFF);
    packet[9] = (uint8_t)(count & 0xFF);
    return send_packet(bus, packet, features);
}

/* what the drive sends for a command, by PIO: how many bytes (at most
 * total), or -1, CD_TIMEOUT */
static int pio_in(int bus, uint8_t* out, uint32_t total) {
    uint16_t io = bus_io(bus);
    uint32_t got = 0;
    while (got < total) {
        if (wait_not_busy(io) < 0) return CD_TIMEOUT;
        int d = 0, rc;
        if ((rc = wait_drq_or_done(io, &d)) < 0) return rc;
        if (d) break; /* device signalled finished */

        uint32_t chunk = ((uint32_t)inb(io + ATA_REG_LBA2) << 8) | inb(io + ATA_REG_LBA1);
        if (chunk == 0) break;
        if (chunk > total - got) chunk = total - got;

        uint32_t words = chunk / 2;
        insw_n(io + ATA_REG_DATA, out + got, words);
        got += words * 2;
    }
    return (int)got;
}

static int read_once(int bus, int is_slave, uint32_t lba, uint32_t count, void* buf) {
    uint16_t io = bus_io(bus);
    select_drive(bus, is_slave);
    if (wait_not_busy(io) < 0) return CD_TIMEOUT;
    int rc = send_read(bus, lba, count, 0);
    if (rc < 0) return rc;
    rc = pio_in(bus, (uint8_t*)buf, count * 2048u);
    return rc < 0 ? rc : (uint32_t)rc == count * 2048u ? 0 : -1;
}

/* What the drive has against the last command: REQUEST SENSE. Key << 16 |
 * code << 8 | qualifier, or -1. Some drives (and QEMU's) refuse every read
 * until they were asked. */
static int request_sense(int bus, int is_slave) {
    uint8_t s[18] = {0};
    static const uint8_t packet[12] = { 0x03, 0, 0, 0, sizeof(s) };
    select_drive(bus, is_slave);
    if (wait_not_busy(bus_io(bus)) < 0 || send_packet(bus, packet, 0) < 0 || pio_in(bus, s, sizeof(s)) < 14) return -1;
    return (s[2] & 15) << 16 | s[12] << 8 | s[13];
}

/* The drive refused a read. It says "I was reset" or "the disc was changed"
 * (unit attention) once, and is "becoming ready" while the disc spins up:
 * neither is the disc's fault, and the read is made again. */
#define CD_SPINUP_MS 20000u
static int read_refused(int bus, int is_slave, uint32_t lba, uint32_t count, void* buf) {
    uint32_t t0 = timer_ms();
    int said = -1, rc = -1;
    for (int attention = 0; rc == -1; ) {
        int why = request_sense(bus, is_slave), key = why >> 16;
        if (why != said) klog("cd: read of block %u refused: sense %x/%x/%x\n", lba, why < 0 ? 0 : key, why >> 8 & 255, why & 255);
        said = why;
        if (why < 0) return -1;
        if (key == 2 && (why >> 8 & 255) == 4) {            /* not ready: becoming so */
            if (timer_ms() - t0 > CD_SPINUP_MS) return -1;
            for (uint32_t t = timer_ms(); timer_ms() - t < 250; ) io_wait_step();
        } else if (key != 6 || ++attention > 3) {
            return -1;
        }
        rc = read_once(bus, is_slave, lba, count, buf);
    }
    return rc == 0 ? 0 : -1;
}

/* the drive did not answer a read: once more, from a reset on */
static int read_after_reset(int bus, int is_slave, uint32_t lba, uint32_t count, void* buf) {
    int back = reset_drive(bus, is_slave) == 0;
    klog("cd: no answer to a read of block %u for %u s: drive reset, %s\n", lba, CD_WAIT_MS / 1000u,
         back ? "read again" : "it stays busy");
    if (!back) return -1;
    int rc = read_once(bus, is_slave, lba, count, buf);
    return rc == -1 ? read_refused(bus, is_slave, lba, count, buf) : rc == 0 ? 0 : -1;
}

int atapi_read_blocks(int bus, int is_slave, uint32_t lba, uint32_t count, void* buf) {
    if (count == 0 || !buf) return -1;
    int rc = read_once(bus, is_slave, lba, count, buf);
    if (rc == CD_TIMEOUT) return read_after_reset(bus, is_slave, lba, count, buf);
    return rc == 0 ? 0 : read_refused(bus, is_slave, lba, count, buf);
}

/* ── by DMA ───────────────────────────────────────────────────────────
 * PIO has the processor fetch every word: a virtual machine's CD came at
 * 7 MB a second, and nothing else ran meanwhile. The controller's DMA is the
 * disks' (drivers/ata.c): a drive that can do it, in a mode the firmware (or
 * the hypervisor) has chosen. */
enum { DMA_UNKNOWN, DMA_YES, DMA_NO };
static uint8_t g_dma[2][2], g_dmadir[2][2], g_dma_fails[2][2], g_dma_ok[2][2];

int atapi_dma(int bus, int is_slave) {
    if (!ata_dma_available()) return 0;
    uint8_t* st = &g_dma[bus & 1][is_slave & 1];
    if (*st != DMA_UNKNOWN) return *st == DMA_YES;
    *st = DMA_NO;
    uint16_t io = bus_io(bus);
    int done;
    select_drive(bus, is_slave);
    if (wait_not_busy(io) < 0) return 0;
    outb(io + ATA_REG_COMMAND, ATA_CMD_IDENTIFY_PACKET);
    settle_400ns(bus_ctrl(bus));
    if (wait_drq_or_done(io, &done) < 0 || done) return 0;
    uint16_t id[256];
    insw_n(io + ATA_REG_DATA, id, 256);
    int modes = (id[63] & 0x0700) || ((id[53] & 4) && (id[88] & 0x7F00));   /* (one is selected) */
    /* (word 0, bits 5-6 = 1: it interrupts for the packet too, which would
     * look like the end of the transfer) */
    if (!(id[49] & 0x0100) || !modes || ((id[0] >> 5) & 3) == 1) return 0;
    g_dmadir[bus & 1][is_slave & 1] = (id[62] & 0x8000) != 0;               /* (SATA bridges: they want the direction) */
    *st = DMA_YES;
    return 1;
}

static int read_dma_once(int bus, int is_slave, uint32_t lba, uint32_t count, void* buf) {
    select_drive(bus, is_slave);
    if (wait_not_busy(bus_io(bus)) < 0) return CD_TIMEOUT;
    if (ata_bm_arm(bus, buf, count * 2048u) != 0) return -1;
    int rc = send_read(bus, lba, count, g_dmadir[bus & 1][is_slave & 1] ? 5 : 1);
    if (rc < 0) return rc;
    return ata_bm_run(bus, 0, CD_WAIT_MS);                   /* (-2: CD_TIMEOUT) */
}

int atapi_read_blocks_dma(int bus, int is_slave, uint32_t lba, uint32_t count, void* buf) {
    if (count == 0 || !buf) return -1;
    uint8_t *fails = &g_dma_fails[bus & 1][is_slave & 1], *worked = &g_dma_ok[bus & 1][is_slave & 1];
    int rc = read_dma_once(bus, is_slave, lba, count, buf);
    if (rc == 0) { *fails = 0; *worked = 1; return 0; }
    /* (a slow drive, a scratch, a disc just changed - or its DMA: what PIO reads says) */
    int pio = rc == CD_TIMEOUT ? read_after_reset(bus, is_slave, lba, count, buf)
                               : atapi_read_blocks(bus, is_slave, lba, count, buf);
    if ((rc == CD_TIMEOUT && !*worked) || (pio == 0 && ++*fails >= 3)) {
        g_dma[bus & 1][is_slave & 1] = DMA_NO;
        klog("cd: DMA %s at block %u - PIO from now on\n", rc == CD_TIMEOUT ? "gets no answer" : "failed", lba);
    }
    return pio;
}

int atapi_iso_size(int bus, int is_slave, uint32_t* out_bytes) {
    uint8_t pvd[2048];
    if (atapi_read_blocks(bus, is_slave, 16, 1, pvd) != 0) return -1;
    if (pvd[0] != 1) return -1; /* not a Primary Volume Descriptor */
    if (pvd[1] != 'C' || pvd[2] != 'D' || pvd[3] != '0' || pvd[4] != '0' || pvd[5] != '1') return -1;

    /* "Volume Space Size" (both-byte-order field, offset 80): total number
     * of logical blocks (2048 bytes each) in the volume - little-endian
     * copy comes first. */
    uint32_t blocks = (uint32_t)pvd[80] | ((uint32_t)pvd[81] << 8) |
                       ((uint32_t)pvd[82] << 16) | ((uint32_t)pvd[83] << 24);
    *out_bytes = blocks * 2048u;
    return 0;
}
