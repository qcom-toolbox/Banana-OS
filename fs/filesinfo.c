/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What Files (apps/files, a ring-3 app) reads of the kernel (filesinfo.h):
 * the mounted drives, a number that changes with the files, and the files
 * on the desktop's clipboard (fs/fileops.c). */
#include "filesinfo.h"
#include "fs.h"
#include "volume.h"
#include "blockdev.h"
#include "fsdisk.h"
#include "meminfo.h"
#include "fileops.h"
#include "kstring.h"

/* "USB stick", "SATA disk"... for a drive without a volume label */
static const char* kind_name(const char* kind) {
    if (!strcmp(kind, "usb")) return "USB stick";
    if (!strcmp(kind, "sd")) return "SD card";
    if (!strcmp(kind, "mmc")) return "eMMC storage";
    if (!strcmp(kind, "scsi")) return "SCSI disk";
    if (!strcmp(kind, "nvme")) return "NVMe disk";
    if (!strcmp(kind, "virtio")) return "Virtual disk";
    if (!strcmp(kind, "sata")) return "SATA disk";
    if (!strcmp(kind, "ide")) return "IDE disk";
    return "Drive";
}

/* "DATA (sata2)": the volume's label (else what the drive is), then its folder */
static void drive_label(int mnt, char* out, int cap, int* usb) {
    char line[160], label[40] = "";
    if (volume_describe(mnt, line, sizeof(line))) {
        const char* q = strchr(line, '"');
        const char* e = q ? strchr(q + 1, '"') : NULL;
        if (q && e && e > q + 1) {
            int n = (int)(e - q - 1);
            if (n >= (int)sizeof(label)) n = (int)sizeof(label) - 1;
            memcpy(label, q + 1, (size_t)n);
            label[n] = 0;
            while (n && label[n - 1] == ' ') label[--n] = 0;
        }
    }
    blockdev_t* bd = blockdev_of_mount(mnt, NULL);
    *usb = bd && (!strcmp(bd->kind, "usb") || !strcmp(bd->kind, "sd"));
    const char* point = fs_mount_point(mnt);
    const char* base = strrchr(point, '/');
    base = base ? base + 1 : point;
    for (char* t = label; *t; t++) if (*t == '\t' || *t == '\n') *t = ' ';
    ksnprintf(out, (size_t)cap, "%s (%s)", label[0] ? label : kind_name(bd ? bd->kind : ""), base);
}

static uint32_t kib(uint64_t b) { b >>= 10; return b > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)b; }

uint32_t files_volumes_print(char* out, uint32_t cap) {
    if (!out || cap < 64) return 0;
    uint32_t n = 0;
    uint64_t size = 0, avail = 0;
    const char* fs;
    const char* name;
    if (fsdisk_is_installed()) {
        uint64_t used = 0;
        fsdisk_space(&used, &size);
        avail = size > used ? size - used : 0;
        fs = fsdisk_fs_type();
        name = "Local Disk (/)";
    } else {
        meminfo_t m;
        meminfo_get(&m);
        size = (uint64_t)m.total_kb << 10;               /* the live CD: the files live in RAM */
        avail = (uint64_t)m.free_kb << 10;
        fs = "ramfs";
        name = "System (/, in memory)";
    }
    int w = ksnprintf(out, cap, "root 0 disk %u %u\t/\t%s\t%s\n", kib(size), kib(avail), name, fs);
    if (w > 0 && (uint32_t)w < cap) n = (uint32_t)w;
    for (int mnt = 1; mnt <= FS_MAX_MOUNTS && n < cap; mnt++) {
        const char* point = fs_mount_point(mnt);
        if (!point[0]) continue;
        if (fsdisk_image_mount(mnt)) continue;   /* (the image's own folder, /opt/ladybird: part of the system, not a drive) */
        char label[64];
        int usb = 0;
        uint64_t t = 0, f = 0;
        drive_label(mnt, label, sizeof(label), &usb);
        if (!volume_space(mnt, &t, &f)) t = f = 0;
        w = ksnprintf(out + n, cap - n, "vol %d %s %u %u\t%s\t%s\t%s\n", mnt, usb ? "usb" : "disk", kib(t), kib(f),
                      point, label, volume_fs_name(mnt));
        if (w < 0 || (uint32_t)w >= cap - n) break;
        n += (uint32_t)w;
    }
    out[n < cap ? n : cap - 1] = 0;
    return n;
}

uint32_t files_gen_print(char* out, uint32_t cap) {
    if (!out || cap < 24) return 0;
    uint32_t s = fs_used_files() * 40503u ^ fs_used_dirs() * 977u ^ fs_ram_used_bytes();
    for (int mnt = 1; mnt <= FS_MAX_MOUNTS; mnt++) if (fs_mount_point(mnt)[0]) s = s * 16777619u ^ (uint32_t)mnt;
    return (uint32_t)ksnprintf(out, cap, "gen %x\n", s);
}

uint32_t files_clip_print(char* out, uint32_t cap) {
    if (!out || cap < 24) return 0;
    int k = fileops_clip_count();
    int w = ksnprintf(out, cap, "clip %d %d\n", fileops_clip_cut(), k);
    uint32_t n = w > 0 && (uint32_t)w < cap ? (uint32_t)w : 0;
    for (int i = 0; i < k && n < cap; i++) {
        w = ksnprintf(out + n, cap - n, "%s\n", fileops_clip_path(i));
        if (w < 0 || (uint32_t)w >= cap - n) break;
        n += (uint32_t)w;
    }
    out[n < cap ? n : cap - 1] = 0;
    return n;
}
