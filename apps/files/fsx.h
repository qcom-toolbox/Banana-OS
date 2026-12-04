/* SPDX-License-Identifier: GPL-3.0-or-later */
/* fsx: what Files did through the kernel's file calls, here in the app
 * through the C library, with the rights of the user who runs it - moving,
 * copying, the Recycle Bin (the same folders and .trashinfo files the
 * desktop uses, kernel/fileops.c), the desktop's file clipboard and drives
 * (/proc/fileclip, /proc/volumes), and the desktop's actions (deskctl). */
#ifndef FSX_H
#define FSX_H
#include <stdint.h>
#include "fs.h"                       /* FS_PATH_LEN, FS_NAME_LEN */

const char* fs_home_path(void);
const char* fs_home_join(const char* rel);
#define DESKTOP_DIR  fs_home_join("/Desktop")
#define TRASH_DIR    fs_home_join("/.Trash")
#define TRASH_FILES  fs_home_join("/.Trash/files")
#define TRASH_INFO   fs_home_join("/.Trash/info")
#define CLIP_MAX 64

/* one entry of a folder */
typedef struct {
    int      is_dir;
    char     name[FS_NAME_LEN];
    uint32_t size, mtime, ctime;
} fx_entry_t;
/* the folder's entries (not . and ..): how many (up to max), -1 if it cannot be read */
int  fx_list(const char* dir, fx_entry_t* out, int max);
int  fx_count(const char* dir);            /* entries, -1 */
int  fx_is_dir(const char* path);
int  fx_exists(const char* path);
uint32_t fx_mtime(const char* path);

/* each 0, -1 (fx_perm_error: the last refused for the rights) */
int  fx_mkdir(const char* path);
int  fx_mkdir_p(const char* path);
int  fx_write_empty(const char* path);
int  fx_rename(const char* from, const char* to);
int  fx_perm_error(void);
int  fx_io_error(void);

/* kernel/fileops.h's calls, the same meanings */
const char* fileops_base(const char* path);
void fileops_parent(const char* path, char* out, int cap);
int  fileops_unique(const char* dir, const char* base, char* out, int cap);
int  fileops_transfer(const char* src, const char* dstdir, int copy, char* out, int cap, char* err, int ecap);
int  fileops_delete(const char* path);
int  fileops_failed_stage(void);
int  fileops_failed_perm(void);
int  fileops_on_usb(const char* path);
typedef void (*fileops_fail_fn)(const char* src, const char* dstdir, int copy, int stage, int perm);
void fileops_on_fail(fileops_fail_fn fn);
/* the desktop's file clipboard (shared with the desktop's icons) */
void fileops_clip_set(const char* const* paths, int n, int cut);
int  fileops_clip_count(void);             /* (read again each time) */
int  fileops_paste(const char* dir, char* status, int cap);
int  trash_put(const char* path);
int  trash_restore(const char* trashed_path);
int  trash_empty(void);
int  in_trash(const char* path);

/* drives: [0] the system's ("/"), then each one mounted */
typedef struct {
    int      mnt, usb;
    uint32_t total_kb, free_kb;
    char     point[FS_PATH_LEN], label[64], fs[16];
} fx_vol_t;
int  fx_volumes(fx_vol_t* out, int max);
int  fx_path_mount(const char* path);      /* the mount a path is on (0: the system's) */
uint32_t fx_fsgen(void);                   /* changes with the files (/proc/fsgen) */

/* the desktop: a command of the system's for path (quoted) - its status */
int  fx_cmd_path(const char* cmd, const char* path, const char* after);
/* a list of paths (a line each) in a file of the app's, for deskctl / fileop */
int  fx_write_list(char* out_path, int cap, const char* tag, const char* const* lines, int n);
int  fx_app_installed(const char* name);
int  fx_app_run(const char* name, const char* path, char* err, int ecap);

/* the kernel's helpers the explorer used */
int  keyboard_mods(void);                   /* 1 Shift, 2 Ctrl */
void rtc_format(uint32_t t, char* out, int cap);
int  wallpaper_is_image_name(const char* name);
int  shortcut_is(const char* name);
int  zip_is_zip_name(const char* name);

#endif
