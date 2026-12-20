/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FSDISK_H
#define FSDISK_H

#include "types.h"
#include "ata.h"

/* Installs Banana OS onto a dedicated ATA hard disk: raw-copies the
 * already directly-BIOS-bootable boot image (the same GRUB "hybrid" MBR
 * that lets Banana_OS.iso be dd'd straight to a USB stick or disk) from
 * the ATAPI CD Banana OS itself booted from, then writes the current
 * in-memory filesystem into a reserved region right after it. The result
 * is a disk that boots Banana OS on its own, no CD required, with your
 * files persisted. */

/* fsdisk_install() failure reasons. */
#define FSDISK_OK              0
#define FSDISK_ERR_NO_TARGET   -1 /* no ATA hard disk found */
#define FSDISK_ERR_AMBIGUOUS   -2 /* more than one ATA hard disk found */
#define FSDISK_ERR_NO_SOURCE   -3 /* no ATAPI boot CD found to copy from */
#define FSDISK_ERR_TOO_SMALL   -4 /* target disk too small for the boot area + filesystem */
#define FSDISK_ERR_ISO_TOO_BIG -5 /* boot image exceeds the reserved region or checksum format */
#define FSDISK_ERR_IO          -6 /* a read or write failed */
#define FSDISK_ERR_FULL        -7 /* the files are past what a slot on this disk holds */
#define FSDISK_ERR_FROZEN      -9 /* durable sync cannot complete during a backup freeze */
#define FSDISK_ERR_NO_INSTALL  -8 /* no disk holds an installed Banana OS */
#define FSDISK_ERR_BAD_SOURCE -10 /* the CD / USB stick does not read back as built (fsdisk_medium_why) */
#define FSDISK_ERR_NEEDS_LIVE -11 /* the installed system cannot update itself (old layout): use the live stick */
#define FSDISK_ERR_SOURCE_READ -12 /* the stick / CD / file stopped reading (unplugged?) before anything was written */
/* the all-in-one image's packages (/EXTRAS): fn(name "JAVA.BPK", data,
 * size, its BANANA.SUM line) installs one - 0 done; with data NULL first:
 * 0 if it is installed already (then it is not read). The live system's: at
 * the start (how many); the installed one's: after it updated itself */
typedef int (*fsdisk_extra_fn)(const char* name, const uint8_t* data, uint32_t size, const char* sumline);
void fsdisk_set_extras_fn(fsdisk_extra_fn fn);
/* folder dir of the image this system started from (the live CD or stick, or
 * the installed disk's boot area) mounted read-only at where: the mount, or -1 */
int fsdisk_mount_image_dir(const char* dir, const char* where);
/* the same, any folder of the image ("system/apps/vim"): shared - its
 * programs' code shared between processes (kernel/app.c: Ladybird's);
 * quiet - no line in the log. The mount, or -1 */
int fsdisk_mount_image_dir_ex(const char* dir, const char* where, int shared, int quiet);
/* the image folder mounted at where unmounted: 0, or -1 (none there) */
int fsdisk_image_unmount_at(const char* where);
/* 1 if mount mnt is that folder of the image: read-only, its files never
 * change while it is mounted (kernel/app.c shares their programs' code) */
int fsdisk_image_mount(int mnt);
/* 1 if mnt is such a folder whose programs' code is shared (Ladybird) */
/* a file of the image this system runs from (the live medium, or the
 * installed disk's boot area): a kmalloc'd copy, or NULL */
void* fsdisk_own_image_read(const char* path, uint32_t* size, uint32_t max);
int fsdisk_image_mount_shared(int mnt);
int  fsdisk_live_extras(void);
int  fsdisk_installed_extras(void);   /* the installed system's: from the image in its boot area */
#define FSDISK_ERR_WRONG_ARCH -13 /* the image has no kernel of the kind this computer runs (Banana_OS-32.iso on a 64-bit system, or the reverse) */

/* Looks for exactly one non-ATAPI ATA disk attached (any bus/position).
 * Returns 1 and fills *out if exactly one was found, 0 if none, -1 if
 * more than one (ambiguous - caller should ask the user to detach extras). */
int fsdisk_find_target(ata_disk_t* out);

/* Copies the boot image from the ATAPI CD Banana OS booted from onto the
 * target ATA disk (found via fsdisk_find_target()), then writes the
 * current in-memory filesystem into the reserved region after it.
 * Destroys any prior disk contents. Returns FSDISK_OK on success, or one
 * of the FSDISK_ERR_* codes above on failure. */
int fsdisk_install(void);
/* the same onto the disk chosen (several disks: the installer asks which) */
int fsdisk_install_to(const ata_disk_t* target);
/* the hard disks one could install on (not CD/DVD drives): how many */
int fsdisk_targets(ata_disk_t* out, int max);
/* 1 if d holds a Banana OS install (any layout) */
int fsdisk_holds_banana(const ata_disk_t* d);
/* 1 if d has a Banana OS boot area but its files could not be read */
int fsdisk_banana_unreadable(const ata_disk_t* d);
/* the disks holding Banana OS: how many; *out the first (the one used) */
int fsdisk_find_installed(ata_disk_t* out);

/* Re-writes the current in-memory filesystem to the disk this session
 * installed to or booted from (leaves the boot image alone). Returns
 * FSDISK_ERR_NO_TARGET if this session isn't associated with an
 * installed disk yet (call fsdisk_install() first). */
int fsdisk_sync(void);
/* Same flush, but never reports deferred writes as completed. */
int fsdisk_sync_durable(void);

/* Called once at boot, before fs_init() would otherwise seed the default
 * hierarchy: if exactly one ATA disk is present and holds a valid Banana
 * OS filesystem image, loads it and returns 1 (skip fs_init()). Returns 0
 * if there's nothing to load (caller should fall back to fs_init()). */
int fsdisk_try_load(void);   /* (-1: a Banana OS disk, but no copy of it could be read) */

/* Whether this session has a remembered installed/loaded target disk
 * (used to decide whether shutdown/reboot/halt should auto-sync). */
int fsdisk_is_installed(void);
/* a file of the boot image (the CD, or the USB stick holding it) - where it
 * is in the image and its size; bytes of the image read */
int fsdisk_boot_file(const char* path, uint64_t* offset, uint32_t* size);
int fsdisk_boot_read(uint64_t offset, uint32_t len, void* buf);

/* Saves by itself: a background task writes the filesystem to the
 * installed disk ~2 s after the last change (files, folders, settings). */
void fsdisk_start_autosave(void);
/* 1 while there are changes not on disk yet */
int  fsdisk_pending(void);
/* the last sync's result (FSDISK_OK or an FSDISK_ERR_*) */
int  fsdisk_last_error(void);

/* Updating from a newer CD: the one hard disk holding Banana OS (1, *out),
 * whether its system matches this CD's (1 same, 0 differs, <0 error), and
 * rewriting its system from the CD - the files and settings stay. */
int  fsdisk_find_install(ata_disk_t* out);
int  fsdisk_compare_boot(void);
/* 1: the last fsdisk_compare_boot found the image bigger than the disk's
 * boot area - the update grows it, moving the files after it (the live
 * stick only: from the installed system it is FSDISK_ERR_NEEDS_LIVE) */
int  fsdisk_update_grows(void);
int  fsdisk_update(void);
/* the same on the disk chosen (several disks holding Banana OS) */
int  fsdisk_update_on(const ata_disk_t* target);
/* from the live system: the installed system on dp installs every built-in
 * app again at its next start (repair); FSDISK_OK or an FSDISK_ERR_* */
int  fsdisk_request_repair(const ata_disk_t* dp);
/* the installed disk's layout: 4 (128 MB boot area, slots over the whole
 * disk), 3 (before: 32 MB, fixed slots - `update` moves it), 0 none */
int  fsdisk_install_layout(void);
/* The boot loader's screen size on the installed disk ("1920x1080" or
 * "auto"): rewritten in place in its boot image; how many copies of the
 * line were changed (BIOS loader, UEFI medium.cfg), or -1. install /
 * update carry the setting (boot_resolution in the settings) over. */
int  fsdisk_set_boot_video(const char* value);
/* the space the saved files take on the disk, and the space for them */
void fsdisk_space(uint64_t* used_bytes, uint64_t* capacity_bytes);
/* the installed disk's name ("SATA port 0") and model, for df ("" if none) */
void fsdisk_describe(char* out, int cap);
/* freezes (1: everything written, then no writes) or thaws (0) the installed
 * disk, for a hypervisor's backup; FSDISK_OK or an error */
int  fsdisk_freeze(int on);
int  fsdisk_frozen(void);
/* fsck: checks the installed disk - both metadata slots, the extents, the
 * saved records; full: reads every file back against its checksum. Writes
 * a line per finding with out(); the number of problems. */
int  fsdisk_check(int full, void (*out)(const char* line));
/* how far an install / update / comparison is (done of total) */
void fsdisk_progress(uint32_t* done, uint32_t* total);
/* how the last install / update / comparison spent its time (ms): reading
 * the CD or stick, writing or comparing the disk, saving the files; the
 * boot image's size and how much of it was written */
typedef struct {
    uint32_t total_ms, read_ms, disk_ms, files_ms;
    uint32_t image_bytes, written_bytes;
} fsdisk_timing_t;
void fsdisk_timing(fsdisk_timing_t* out);
/* the swap area (kernel/zswap.c): up to want sectors (at least min) at the
 * top of the installed disk's free space, not saved - 0 and where, or -1;
 * and its sectors read (0) or written (1) */
int  fsdisk_swap_area(uint32_t want, uint32_t min, uint32_t* lba, uint32_t* sectors);
int  fsdisk_swap_io(int write, uint32_t lba, uint32_t n, void* buf);
/* the installed disk's filesystem: "ext4", or "bananafs" (layouts 3-5); "ramfs": none */
const char* fsdisk_fs_type(void);

/* the CD / USB stick update and install copy from, read back whole against
 * its checksum list: 0 as built, 1 an older image without one, -1 damaged
 * (why: which file), -2 none found */
int fsdisk_check_medium(char* why, int cap);
const char* fsdisk_medium_why(void);         /* what the last check found */
/* the installed system's start: its files' blocks found marked free (marked used now) and cross-linked */
void fsdisk_scrub_result(uint32_t* freed, uint32_t* xlinks);
/* updating from an ISO file (Settings > Update, `update FILE.iso`), also on
 * the installed system itself: path NULL / "" goes back to a CD / USB stick.
 * 0 when the file holds a Banana OS image, else FSDISK_ERR_NO_SOURCE */
int  fsdisk_set_update_file(const char* path);
const char* fsdisk_update_file(void);
/* what update would read (where) and its build (BUILD.TXT: "357 abc1234",
 * "" from images before it): 1 found, 0 none */
int  fsdisk_source_info(char* where, int wcap, char* build, int bcap);

#endif
