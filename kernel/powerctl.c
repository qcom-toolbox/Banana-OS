/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Off, restart, stop (powerctl.h) */
#include "powerctl.h"
#include "../drivers/acpi.h"
#include "../drivers/acpi_sleep.h"
#include "../fs/fsdisk.h"
#include "../gui/terminal.h"
#include "app.h"
#include "idt.h"
#include "kstring.h"
#include "smp.h"
#include "svc.h"
#include "timer.h"
#include "users.h"

/* ── ACPI power off ──────────────────────────────────────────────── */
static void acpi_poweroff(void) {
    /* the firmware's own registers (FADT + the DSDT's \_S5_): VMware, real PCs... */
    acpi_s5_poweroff();
    /* still on: the well-known ports (VirtualBox 0x4004, QEMU PIIX4 and
     * Bochs 0xB004, QEMU q35 0x604) */
    __asm__ volatile("outw %0, %1"::"a"((uint16_t)0x3400),"Nd"((uint16_t)0x4004));
    __asm__ volatile("outw %0, %1"::"a"((uint16_t)0x2000),"Nd"((uint16_t)0xB004));
    __asm__ volatile("outw %0, %1"::"a"((uint16_t)0x2000),"Nd"((uint16_t)0x0604));
    /* nothing worked: stop the CPU quietly (no triple fault: VMware takes
     * that for a crash) */
    for (;;) __asm__ volatile("cli; hlt");
}

/* ── reboot: three ways, each tried if the one before did nothing ──── */
static void do_reboot(void) {
    __asm__ volatile("cli");
    lapic_before_reset();                    /* (VMs: the BIOS needs it after the reset) */
    /* 1. the keyboard controller's reset line (waiting for it a bounded
     *    time: some controllers - or none, behind USB - never get ready) */
    for (int i = 0; i < 100000; i++) {
        uint8_t v;
        __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"((uint16_t)0x64));
        if (!(v & 0x02)) break;
    }
    __asm__ volatile("outb %0,%1" :: "a"((uint8_t)0xFE), "Nd"((uint16_t)0x64));
    for (volatile int i = 0; i < 10000000; i++) { }
    /* 2. the chipset's reset control register (Intel PIIX/ICH and most others) */
    __asm__ volatile("outb %0,%1" :: "a"((uint8_t)0x02), "Nd"((uint16_t)0xCF9));
    __asm__ volatile("outb %0,%1" :: "a"((uint8_t)0x06), "Nd"((uint16_t)0xCF9));
    for (volatile int i = 0; i < 10000000; i++) { }
    /* 3. a triple fault: no interrupt table, then an interrupt */
    static const struct __attribute__((packed)) { uint16_t limit; uintptr_t base; } none = { 0, 0 };
    __asm__ volatile("lidt %0; int $3" :: "m"(none));
    for (;;) __asm__ volatile("hlt");
}

/* the files saved, whatever turns the machine off; the services stopped
 * first */
static void save_all(void) {
    fsdisk_power_wait();
#ifdef __x86_64__
    svc_shutdown();                          /* (by init) */
#endif
    if (!fsdisk_is_installed()) return;
    terminal_write_color("Syncing filesystem to disk...\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    fsdisk_last_sync();
}

void shell_power(int restart) {
    save_all();
    timer_sleep_ms(150);
    if (restart) do_reboot();
    else acpi_poweroff();
}

static volatile int      g_what;
static volatile uint32_t g_at;               /* timer_ms */

void power_schedule(int what, uint32_t seconds) {
    g_what = POWER_NONE;
    g_at = timer_ms() + seconds * 1000u;
    __sync_synchronize();
    g_what = what;
}

int power_cancel(void) {
    int was = g_what != POWER_NONE;
    g_what = POWER_NONE;
    return was;
}

void power_poll(void) {
    int what = g_what;
    if (what == POWER_NONE || (int32_t)(timer_ms() - g_at) < 0) return;
    g_what = POWER_NONE;
    if (what == POWER_HALT) {
        save_all();
        terminal_write_color("\nSystem halted.\n", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        for (;;) __asm__ volatile("cli; hlt");
    }
    terminal_write_color(what == POWER_RESTART ? "\nRebooting now...\n" : "\nShutting down now...\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    shell_power(what == POWER_RESTART);
}

#ifdef __x86_64__
static const char* const NAMES[] = { "none", "off", "restart", "halt" };

void powerctl_text(textbuf_t* tb) {
    char b[48];
    int what = g_what;
    int32_t left = (int32_t)(g_at - timer_ms());
    if (what == POWER_NONE) kstrlcpy(b, "none", sizeof(b));
    else ksnprintf(b, sizeof(b), "%s %u", NAMES[what], left > 0 ? ((uint32_t)left + 999u) / 1000u : 0u);
    tb_line(tb, b);
}

int powerctl_write(const char* order) {
    uint32_t uid = app_caller_uid(), secs = 0;
    int n = 0, what = -1;
    while (order[n] && order[n] != ' ') n++;
    for (int i = POWER_OFF; i <= POWER_HALT; i++) if (!strncmp(order, NAMES[i], (size_t)n) && !NAMES[i][n]) what = i;
    if (what < 0 && strcmp(order, "cancel")) return -22;
    if (order[n]) {
        int d = k_parse_u32(order + n + 1, &secs);
        if (!d || order[n + 1 + d] || secs > 7u * 86400u) return -22;
    }
    if (uid != UID_ROOT && uid != session_uid()) return -13;
    if (what < 0) power_cancel();
    else power_schedule(what, secs);
    return 0;
}
#endif
