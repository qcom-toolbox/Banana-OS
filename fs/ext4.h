/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EXT4_H
#define EXT4_H

#include "types.h"

/*
 * ext4 (fs/ext4.c): the installed disk's filesystem, in ext4's own
 * on-disk format - Linux mounts it, its e2fsck checks it. 4 KiB blocks in
 * groups of 32768 (flex_bg: the bitmaps and inode tables together at the
 * start), 256-byte inodes, files as extent trees, directories as lists of
 * entries, symbolic links up to 59 bytes in the inode itself. Every block
 * goes through a cache: a read or a write touches only the blocks it
 * needs, and changed blocks go to the disk within a second (ext4_flush).
 *
 * Features: filetype, extents, flex_bg (incompat); sparse_super, large_file,
 * dir_nlink, extra_isize, uninit_bg (ro_compat); sparse_super2 with no
 * backup superblock (compat); an internal JBD2 journal in ordered mode.
 * See docs/ext4-format.md for geometry and mount acceptance. Not (yet): htree directories,
 * metadata checksums, inline data, extended attributes.
 */

#define EXT4_ROOT_INO   2u
#define EXT4_LPF_INO    11u                 /* lost+found, the first ordinary inode */

#define EXT4_FT_REG     1u
#define EXT4_FT_DIR     2u
#define EXT4_FT_FIFO    5u
#define EXT4_FT_LNK     7u

#define EXT4_S_IFMT     0170000u
#define EXT4_S_IFREG    0100000u
#define EXT4_S_IFDIR    0040000u
#define EXT4_S_IFLNK    0120000u
#define EXT4_S_IFIFO    0010000u

/* the device: whole 512-byte sectors from the start of the filesystem */
typedef struct {
    int  (*read)(void* ctx, uint32_t sector, uint32_t n, void* buf);
    int  (*write)(void* ctx, uint32_t sector, uint32_t n, const void* buf);
    int  (*flush)(void* ctx);
    void* ctx;
    uint32_t sectors;                       /* the filesystem's size */
} ext4_dev_t;

typedef struct {
    uint32_t ino;
    uint32_t mode;                          /* EXT4_S_IF* | permissions */
    uint32_t uid, gid;
    uint64_t size;
    uint32_t atime, mtime, ctime, crtime;   /* UTC, seconds since 1970 */
    uint32_t ans, mns, cns;                 /* ... and nanoseconds */
    uint32_t links;
    uint64_t blocks;                        /* 512-byte sectors in use (data and tree) */
} ext4_stat_t;

/* the filesystem on dev, if there is one: 0, or -1 (not ext4, or features
 * this driver does not have) */
int  ext4_mount(const ext4_dev_t* dev);
int  ext4_mounted(void);
int  ext4_unmount(void);            /* flushed, then let go */
/* makes an empty ext4 filesystem over all of dev, named label, and mounts
 * it. keep: nkeep runs of 4 KiB blocks {first, count} holding data already
 * (moving an older Banana OS disk over: ext4_adopt gives them to files) -
 * marked in use, its own structures put around them. 0, or -1 (a kept run
 * lies where ext4 must have its superblock or group descriptors) */
int  ext4_mkfs(const ext4_dev_t* dev, const char* label, const uint32_t (*keep)[2], int nkeep);
/* file ino (empty) gets the nblocks blocks from pblk - a kept run - as its
 * data, size bytes of it: 0, or -1 */
int  ext4_adopt(uint32_t ino, uint64_t size, uint32_t pblk, uint32_t nblocks);
/* a file's data as runs: logical block, physical block, length, unw (not
 * written: reads as zeros) */
typedef struct { uint32_t lblk, pblk, len, unw; } ext4_run_t;
/* file ino (empty) gets these runs - kept ones, in order of lblk - and size: 0, or -1 */
int  ext4_adopt_runs(uint32_t ino, uint64_t size, const ext4_run_t* r, uint32_t n);
/* file ino's runs: *out kmalloc'd (kfree it), *n of them; 0, or -1 */
int  ext4_runs(uint32_t ino, ext4_run_t** out, uint32_t* n);
/* every run of blocks marked used, in order (fn's non-zero return stops it): 0, or that / -1 */
int  ext4_used_runs(int (*fn)(void* arg, uint32_t blk, uint32_t n), void* arg);
/* every inode's data and tree blocks (but the journal's) moved into blocks
 * [lo, hi) - copied, the inode pointed there, the old ones freed, in
 * transactions; *moved: the blocks copied. 0, -2 (no room there), -1 */
int  ext4_move_into(uint32_t lo, uint32_t hi, uint32_t* moved);
/* the blocks ext4_mkfs gives a filesystem of `sectors` */
uint32_t ext4_mkfs_blocks(uint32_t sectors);
/* making a filesystem in place of an older one: until ext4_activate, its
 * superblock goes to the disk without the ext4 magic (a cut meanwhile:
 * the disk is still what it was); and blocks given back (the old one's) */
void ext4_set_hidden(int on);
int  ext4_activate(void);
void ext4_free_run(uint32_t blk, uint32_t n);
/* the blocks ext4 must have at fixed places on a disk of `sectors`: block 0
 * up to this one (the superblock and the group descriptors) */
uint32_t ext4_fixed_blocks(uint32_t sectors);
/* the volume's name, "" if none */
const char* ext4_label(void);

/* name in folder dir: its inode (and *type, EXT4_FT_*), or 0 */
uint32_t ext4_lookup(uint32_t dir, const char* name, uint32_t* type);
/* every entry of folder dir but . and ..: fn(arg, name, ino, type); fn
 * returning non-zero stops it. 0, or -1 */
int  ext4_readdir(uint32_t dir, int (*fn)(void* arg, const char* name, uint32_t ino, uint32_t type), void* arg);
int  ext4_stat(uint32_t ino, ext4_stat_t* st);

/* a new file / folder / link in dir: its inode, or 0 (*err: why).
 * ext4_create: a named pipe if mode has EXT4_S_IFIFO's type */
uint32_t ext4_create(uint32_t dir, const char* name, uint32_t mode, uint32_t uid, uint32_t gid);
uint32_t ext4_mkdir(uint32_t dir, const char* name, uint32_t mode, uint32_t uid, uint32_t gid);
uint32_t ext4_symlink(uint32_t dir, const char* name, const char* target, uint32_t uid, uint32_t gid);
/* removes name from dir (a folder: only an empty one); the inode goes with
 * its last link. 0, or -1 */
int  ext4_unlink(uint32_t dir, const char* name);
int  ext4_rmdir(uint32_t dir, const char* name);
/* the same for a file that may be open: 1 if that was its last name - its
 * inode and data stay, on ext4's list of such files, until ext4_forget
 * (or the next mount). ext4_forget_all: the machine goes off */
int  ext4_unlink_keep(uint32_t dir, const char* name);
int  ext4_forget(uint32_t ino);
void ext4_forget_all(void);
/* name in dir: another (hard) link to file ino. 0, or -1 */
int  ext4_link(uint32_t dir, const char* name, uint32_t ino);
/* moves / renames; a file of the new name is replaced. 0, or -1 */
int  ext4_rename(uint32_t odir, const char* oname, uint32_t ndir, const char* nname);
/* the same; 1: the file replaced lost its last name, kept as ext4_unlink_keep does */
int  ext4_rename_keep(uint32_t odir, const char* oname, uint32_t ndir, const char* nname);

/* len bytes at off: the bytes read (0 past the end), or -1 */
long ext4_read(uint32_t ino, uint64_t off, void* buf, uint32_t len);
/* writes len bytes at off (the file grows as needed): 0, or -1 (full) */
int  ext4_write(uint32_t ino, uint64_t off, const void* buf, uint32_t len);
int  ext4_truncate(uint32_t ino, uint64_t size);
/* sets what is not ~0u: mode's permission bits, uid, gid, the dates (seconds,
 * and above their 32 bits nanoseconds: fs/fs.h's FS_TIME) */
int  ext4_setattr(uint32_t ino, uint32_t perms, uint32_t uid, uint32_t gid,
                  uint64_t atime, uint64_t mtime, uint64_t ctime);
/* blocks for a file of size bytes, not written (read as zeros), in ONE run:
 * the longest free one if none is that long (the file is then that size).
 * For the swap file; ext4_first_run: where it is, in sectors */
int  ext4_fallocate(uint32_t ino, uint64_t size);
int  ext4_first_run(uint32_t ino, uint32_t* sector, uint32_t* nsectors);

/* the changed blocks to the disk, the disk's cache flushed: 0, or -1 */
int  ext4_flush(void);
/* blocks waiting to be written */
uint32_t ext4_dirty_blocks(void);
/* gives cached blocks back (RAM low): bytes freed */
uint32_t ext4_cache_trim(uint32_t want);
uint32_t ext4_cache_bytes(void);

/* blocks / inodes in all and free, the block size */
void ext4_statfs(uint64_t* blocks, uint64_t* free_blocks, uint32_t* inodes, uint32_t* free_inodes);

/* fsck: the groups' counts against the bitmaps, the folders' links; lines
 * through out(): the number of problems */
int  ext4_check(void (*out)(const char* line));
/* every file's blocks against the block bitmaps: a file's block marked free
 * (the next write would go over it) is marked used again with fix; blocks
 * in two files (cross-linked: damaged) are counted. The number of problems,
 * -1 if it could not run */
int  ext4_scrub(int fix, void (*out)(const char* line), uint32_t* xlinks, uint32_t* freed);

#endif
