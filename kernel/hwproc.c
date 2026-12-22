/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What /proc/block, sensors, boottime and sysinfo hold (kernel/procfs.c;
 * /proc/usb: usb/usbcore.c): one thing a line, its fields apart by tabs.
 * apps/hwinfo - lsblk, sensors, boottime, lsusb, sysinfo... - shows them. */
#include "hwproc.h"

#ifdef __x86_64__
#include "kstring.h"
#include "kheap.h"
#include "boottime.h"
#include "sysinfo.h"
#include "meminfo.h"
#include "smp.h"
#include "timer.h"
#include "../drivers/rtc.h"
#include "usb.h"
#include "pkg.h"
#include "../gui/gui.h"
#include "../gpu/gpu.h"
#include "fb.h"
#include "../drivers/keyboard.h"
#include "../fs/fs.h"
#include "../fs/blockdev.h"
#include "../fs/volume.h"
#include "../fs/fsdisk.h"
#include "../drivers/disk.h"
#include "../drivers/sensors.h"
#include "../drivers/applesmc.h"

#define ADD(...) do { if (n < cap) n += ksnprintf(out + n, (size_t)(cap - n), __VA_ARGS__); } while (0)

/* the volume of bd that starts at base: its filesystem and mount point */
static const char* vol_at(blockdev_t* bd, uint32_t base, const char** fs) {
    *fs = "";
    for (int v = 0; v < bd->nvol; v++) if (bd->vol_base[v] == base) { *fs = volume_fs_name(bd->vol_mnt[v]); return fs_mount_point(bd->vol_mnt[v]); }
    return "";
}

/* name, bytes, disk / part / rom, filesystem, mount point, model or type */
void hwproc_block(char* out, int cap) {
    int n = 0;
    const char* fs;
    out[0] = 0;
    /* the disks that are no block device: the installed one (IDE / SATA) and CD drives */
    ata_disk_t all[DISK_MAX], inst;
    int nd = disk_probe(all, DISK_MAX);
    int have_inst = fsdisk_is_installed() && fsdisk_find_installed(&inst);
    for (int i = 0; i < nd; i++) {
        const ata_disk_t* d = &all[i];
        if (disk_blockdev(d) && !d->is_atapi) continue;
        if (d->is_atapi) { ADD("cd\t0\trom\tiso9660\t\t%s\n", d->model); continue; }
        char where[32];
        int sys = have_inst && disk_same(d, &inst);
        disk_describe(d, where, sizeof(where));
        ADD("%s\t%llu\tdisk\t%s\t%s\t%s (%s)\n", sys ? "system" : "disk", (unsigned long long)d->sectors * 512u, sys ? "banana" : "",
            sys ? "/" : "", d->model, where);
    }
    vol_part_t* parts = (vol_part_t*)kmalloc(sizeof(vol_part_t) * VOL_MAX_PARTS);
    for (int i = 0; i < BLOCKDEV_MAX; i++) {
        blockdev_t* bd = blockdev_get(i);
        if (!bd || !bd->present) continue;
        const char* at = vol_at(bd, 0, &fs);
        ADD("%s\t%llu\tdisk\t%s\t%s\t%s\n", bd->name, (unsigned long long)bd->sectors * bd->sector_size, fs, bd->system ? "(Banana OS)" : at, bd->model);
        int gpt = 0, np = parts ? volume_partitions(bd, parts, VOL_MAX_PARTS, &gpt) : 0;
        for (int k = 0; k < np; k++) {
            at = vol_at(bd, parts[k].base, &fs);
            ADD("%sp%d\t%llu\tpart\t%s\t%s\t%s%s%s\n", bd->name, parts[k].number, (unsigned long long)parts[k].sectors * bd->sector_size, fs, at,
                parts[k].type, parts[k].label[0] ? " - " : "", parts[k].label);
        }
    }
    kfree(parts);
}

/* smc NAME C KEY, fan NUMBER RPM (a Mac), cpu C THROTTLES-AT SOURCE */
void hwproc_sensors(char* out, int cap) {
    int n = 0;
    out[0] = 0;
    if (applesmc_present()) {
        static const struct { const char* key; const char* name; } T[] = {
            { "TC0P", "CPU proximity" }, { "TC0D", "CPU die" }, { "TC0E", "CPU" }, { "TC0F", "CPU" },
            { "TG0P", "GPU proximity" }, { "TG0D", "GPU die" }, { "Th0H", "heatsink" }, { "Ts0P", "palm rest" },
            { "TB0T", "battery" }, { "TM0P", "memory" },
        };
        for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
            int c = applesmc_temp(T[i].key);
            if (c != APPLESMC_NONE) ADD("smc\t%s\t%d\t%s\n", T[i].name, c, T[i].key);
        }
        int rpm[8], nf = applesmc_fans(rpm, 8);
        for (int i = 0; i < nf; i++) ADD("fan\t%d\t%d\n", i + 1, rpm[i]);
    }
    const char* src = sensors_cpu_source();
    int t = sensors_cpu_temp();
    if (src && t != SENSOR_NONE) ADD("cpu\t%d\t%d\t%s\n", t, sensors_cpu_tjmax(), src);
}

/* before NS, loader FIRMWARE MENU LOADING OTHER (ns), step NS NAME */
void hwproc_boottime(char* out, int cap) {
    int n = 0;
    out[0] = 0;
    boot_step_t* st = (boot_step_t*)kmalloc(sizeof(boot_step_t) * 64);
    if (!st) return;
    int k = boottime_steps(st, 64);
    uint64_t before = k ? boottime_before_ns() : 0, fw, menu, load, other;
    if (before) ADD("before\t%llu\n", (unsigned long long)before);
    if (before && boottime_loader(&fw, &menu, &load, &other))
        ADD("loader\t%llu\t%llu\t%llu\t%llu\n", (unsigned long long)fw, (unsigned long long)menu, (unsigned long long)load, (unsigned long long)other);
    for (int i = 0; i < k; i++) ADD("step\t%llu\t%s\n", (unsigned long long)st[i].ns, st[i].what);
    kfree(st);
}

/* "key: value" lines: what `sysinfo` prints, an empty line, then what
 * proc_info, ram_info, gpu_info and hw_info show besides */
void hwproc_sysinfo(char* out, int cap) {
    int n = 0;
    const sysinfo_t* si = sysinfo_get();
    const fb_info_t* fi = fb_available() ? fb_info() : NULL;
    gpu_t* g = gpu_active();
    meminfo_t m;
    rtc_datetime_t dt;
    out[0] = 0;
    meminfo_get(&m);
    ADD("os: Banana OS\nversion: 0.6\narch: x86_64\nboot: %s\n", si->uefi ? "UEFI" : "BIOS");
    ADD("cpu: %s\nthreads: %d\n", si->cpu_brand[0] ? si->cpu_brand : "unknown", cpu_count());
    ADD("memory_used_kb: %u\nmemory_total_kb: %u\n", m.used_kb, m.total_kb);
    if (g && g->name[0]) ADD("gpu: %s\n", g->name);
    if (fi) ADD("resolution: %ux%u\n", fi->width, fi->height);
    ADD("uptime_s: %u\n", (uint32_t)(timer_ms() / 1000u));
    pkg_info_t* pk = (pkg_info_t*)kmalloc(sizeof(pkg_info_t) * 256);
    if (pk) ADD("packages: %d\n", pkg_list(pk, 256));
    kfree(pk);
    ADD("desktop: %s\n\n", gui_is_enabled() ? "on" : "off");
    ADD("cpu_vendor: %s\ncpu_cores: %u\ncpu_threads: %u\ncpu_family: %u\ncpu_model: %u\ncpu_stepping: %u\ncpu_ht: %s\n",
        si->cpu_vendor[0] ? si->cpu_vendor : "Unknown", si->cpu_cores, si->cpu_threads, si->cpu_family, si->cpu_model, si->cpu_stepping,
        si->cpu_has_ht ? "yes" : "no");
    ADD("memory_free_kb: %u\nheap_used_kb: %u\nheap_total_kb: %u\nheap_files_kb: %u\nheap_largest_kb: %u\n", m.free_kb,
        kheap_used_bytes() / 1024u, kheap_total_bytes() / 1024u, fs_ram_used_bytes() / 1024u, kheap_largest_free() / 1024u);
    if (g) ADD("gpu_driver: %s\n", g->driver);
    if (fi) ADD("fb_bpp: %u\nfb_pitch: %u\nfb_addr: %u\n", fi->bpp, fi->pitch, (uint32_t)fi->addr);
    ADD("usb: %s\nkeyboard: %s\n", usb_status(), keyboard_layout_name());
    if (rtc_read_datetime(&dt) == 0) ADD("rtc: %02u:%02u:%02u\n", dt.hour, dt.minute, dt.second);
}
#endif
