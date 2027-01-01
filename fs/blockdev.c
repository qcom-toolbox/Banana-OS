/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "blockdev.h"
#include "volume.h"
#include "fs.h"
#include "task.h"
#include "kstring.h"
#include "kheap.h"
#include "iowait.h"
#include "serial.h"

static blockdev_t g_bd[BLOCKDEV_MAX];
static volatile int g_go;           /* the disks were looked at (the system disk known): mounting may start */

void blockdev_start_mounting(void) { g_go = 1; }

/* ── drives with bigger sectors ──
 * One of the drive's own at a time is kept here: a piece of it is read from
 * it, or changed in it and the whole written back (kept after the device is
 * gone - somebody may be reading still - for the next one in its place). */
typedef struct {
    iowait_t lock;
    uint8_t* buf;
    lba_t    at;                    /* which one is in buf; ~0: none */
} big_t;
static big_t g_big[BLOCKDEV_MAX];

static int big_rw(blockdev_t* bd, lba_t lba, uint32_t count, uint8_t* b, int write) {
    big_t* g = &g_big[bd - g_bd];
    const uint32_t sh = sect_shift(bd->native), per = 1u << sh;
    int rc = 0;
    io_lock(&g->lock);
    while (count && !rc) {
        uint32_t in = (uint32_t)lba & (per - 1), n;
        lba_t own = lba >> sh;
        if (!in && count >= per) {                       /* whole ones: straight to / from the caller's */
            n = count & ~(per - 1);
            if (write && g->at >= own && g->at < own + (n >> sh)) g->at = ~(lba_t)0;
            rc = write ? bd->raw_write(bd, own, n >> sh, b) : bd->raw_read(bd, own, n >> sh, b);
        } else {
            n = per - in < count ? per - in : count;
            if (g->at != own) {
                g->at = ~(lba_t)0;
                rc = bd->raw_read(bd, own, 1, g->buf);
                if (!rc) g->at = own;
            }
            if (!rc && write) {
                memcpy(g->buf + in * 512u, b, n * 512u);
                rc = bd->raw_write(bd, own, 1, g->buf);
                if (rc) g->at = ~(lba_t)0;
            } else if (!rc) memcpy(b, g->buf + in * 512u, n * 512u);
        }
        lba += n;
        count -= n;
        b += n * 512u;
    }
    io_unlock(&g->lock);
    return rc ? -1 : 0;
}
static int big_read(blockdev_t* bd, lba_t lba, uint32_t count, void* buf) { return big_rw(bd, lba, count, (uint8_t*)buf, 0); }
static int big_write(blockdev_t* bd, lba_t lba, uint32_t count, const void* buf) { return big_rw(bd, lba, count, (uint8_t*)buf, 1); }

blockdev_t* blockdev_register(const char* model, lba_t sectors, uint32_t sector_size,
                              int (*read)(blockdev_t*, lba_t, uint32_t, void*),
                              int (*write)(blockdev_t*, lba_t, uint32_t, const void*),
                              void* priv) {
    return blockdev_register_kind("usb", model, sectors, sector_size, read, write, priv);
}

blockdev_t* blockdev_register_kind(const char* kind, const char* model, lba_t sectors, uint32_t sector_size,
                                   int (*read)(blockdev_t*, lba_t, uint32_t, void*),
                                   int (*write)(blockdev_t*, lba_t, uint32_t, const void*),
                                   void* priv) {
    if (sector_size < 512 || sector_size > 4096 || (sector_size & (sector_size - 1))) {
        klog("blockdev: %s: sectors of %u bytes are not supported\n", model, sector_size);
        return NULL;
    }
    /* the first number no other has (not how many there are: usb0 may be gone, and usb1 still there) */
    char name[16];
    int k = 0;
    do ksnprintf(name, sizeof(name), "%s%d", kind, k++); while (blockdev_find(name));
    for (int i = 0; i < BLOCKDEV_MAX; i++) {
        blockdev_t* bd = &g_bd[i];
        if (bd->used) continue;
        if (sector_size > 512) {
            big_t* g = &g_big[i];
            if (!g->buf) { g->lock.pid = -1; g->buf = (uint8_t*)kmalloc(4096); }
            if (!g->buf) return NULL;
            g->at = ~(lba_t)0;
        }
        memset(bd, 0, sizeof(*bd));
        bd->used = 1;
        bd->present = 1;
        kstrlcpy(bd->kind, kind, sizeof(bd->kind));
        kstrlcpy(bd->name, name, sizeof(bd->name));
        kstrlcpy(bd->model, model, sizeof(bd->model));
        bd->sectors = sectors << sect_shift(sector_size);
        bd->sector_size = 512;
        bd->native = sector_size;
        bd->raw_read = read;
        bd->raw_write = write;
        bd->read = sector_size > 512 ? big_read : read;
        bd->write = !write ? NULL : sector_size > 512 ? big_write : write;
        bd->priv = priv;
        return bd;
    }
    return NULL;
}

static void drop_volumes(blockdev_t* bd) {
    for (int v = 0; v < bd->nvol; v++) fs_unmount(bd->vol_mnt[v]);     /* (each volume's unmount() forgets it) */
    bd->nvol = 0;
    bd->mnt = 0;
}

void blockdev_unregister(blockdev_t* bd) {
    if (!bd || !bd->used) return;
    bd->present = 0;
    if (bd->nvol) {
        klog("blockdev: %s removed while mounted at %s\n", bd->name, fs_mount_point(bd->mnt));
        drop_volumes(bd);
    }
    bd->used = 0;
}

blockdev_t* blockdev_get(int i) {
    return (i >= 0 && i < BLOCKDEV_MAX && g_bd[i].used) ? &g_bd[i] : NULL;
}

blockdev_t* blockdev_find(const char* name) {
    for (int i = 0; i < BLOCKDEV_MAX; i++) if (g_bd[i].used && strcmp(g_bd[i].name, name) == 0) return &g_bd[i];
    return NULL;
}

void blockdev_add_volume(blockdev_t* bd, int mnt, lba_t base) {
    if (bd->nvol >= BD_MAX_VOLS) return;
    bd->vol_mnt[bd->nvol] = mnt;
    bd->vol_base[bd->nvol] = base;
    bd->nvol++;
    bd->mnt = bd->vol_mnt[0];
    bd->mount_state = 1;
}

blockdev_t* blockdev_of_mount(int mnt, lba_t* base) {
    for (int i = 0; i < BLOCKDEV_MAX; i++) {
        blockdev_t* bd = &g_bd[i];
        if (!bd->used) continue;
        for (int v = 0; v < bd->nvol; v++)
            if (bd->vol_mnt[v] == mnt) { if (base) *base = bd->vol_base[v]; return bd; }
    }
    return NULL;
}

/* Mounting reads the whole directory tree, which takes many transfers: that
 * happens here, in a task of its own, rather than inside a driver (the USB
 * stack's enumeration runs from usb_poll()). */
static void automount_task(void) {
    task_set_background();
    for (;;) {
        for (int i = 0; i < BLOCKDEV_MAX; i++) {
            blockdev_t* bd = &g_bd[i];
            if (!g_go || !fs_is_ready() || !bd->used || !bd->present || bd->system || bd->mount_state != 0) continue;
            char err[96];
            int n = volume_mount_all(bd, err, sizeof(err));
            if (n <= 0) {
                bd->mount_state = -1;
                klog("blockdev: %s not mounted: %s\n", bd->name, err);
            }
        }
        task_sleep_ms(250);
    }
}

void blockdev_init(void) {
    task_create("automount", automount_task);
}

int blockdev_eject(int mnt) {
    for (int i = 0; i < BLOCKDEV_MAX; i++) {
        blockdev_t* bd = &g_bd[i];
        if (!bd->used) continue;
        for (int v = 0; v < bd->nvol; v++) {
            if (bd->vol_mnt[v] != mnt) continue;
            fs_unmount(mnt);
            for (int k = v; k + 1 < bd->nvol; k++) { bd->vol_mnt[k] = bd->vol_mnt[k + 1]; bd->vol_base[k] = bd->vol_base[k + 1]; }
            bd->nvol--;
            bd->mnt = bd->nvol ? bd->vol_mnt[0] : 0;
            if (!bd->nvol) bd->mount_state = 2;
            return 1;
        }
    }
    return 0;
}

void blockdev_eject_all(blockdev_t* bd) {
    if (!bd || !bd->used) return;
    drop_volumes(bd);
    bd->mount_state = 2;
}

void blockdev_retry_all(void) {
    for (int i = 0; i < BLOCKDEV_MAX; i++)
        if (g_bd[i].used && g_bd[i].present && !g_bd[i].system && g_bd[i].nvol == 0) g_bd[i].mount_state = 0;
}

void blockdev_set_system(blockdev_t* bd) {
    if (!bd || !bd->used) return;
    if (bd->nvol) drop_volumes(bd);
    bd->system = 1;
    bd->mount_state = 2;
}
