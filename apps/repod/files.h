/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REPOD_FILES_H
#define REPOD_FILES_H
#include <stdint.h>
#include <sys/types.h>
#include "fs.h"
#include "pkg.h"

/* Files and links as the programs that put apps in place handle them: repod
 * (inst.c, image.c) and init (apps/init/image.c). Paths are the system's;
 * inst_root goes before them all ("": a test's folder). */

#define PATHN    (FS_PATH_LEN + 64)
#define LICENSES "/usr/share/licenses/"
#define PIECE    (256u << 10)
#define MF_MAX   (256u << 10)

extern const char* inst_root;

typedef struct { char s[PATHN + 256]; } real_t;
/* a path made of its pieces ("" when it is too long: every call fails) */
char* put(char* out, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
/* the system's path p, where it really is */
const char* at(const char* p, real_t* r);
#define AT(p) at(p, &(real_t){ "" })
/* 'd', 'f', 'l' (a link itself), '?'; 0: nothing there */
int   kind(const char* p);
/* where link goes: 1; 0: it is no link */
int   goes_to(const char* link, char to[PATHN]);
int   make_dirs(const char* path);
int   parent_dirs(const char* path);
/* path and all that is in it: 0, or -1 */
int   wipe(const char* path);
int   move(const char* from, const char* to);
/* a file of text, NUL at its end: malloc'd, or NULL (vim's .files is 340 KB) */
#define TEXT_MAX (16 << 20)
char* slurp(const char* path, uint32_t* len);
/* a small file in one step: 0, or -1 */
int   write_file(const char* path, const void* d, uint32_t len);
int   read_at(int fd, uint64_t off, void* b, uint32_t n);
int   write_all(int fd, const uint8_t* d, uint32_t n);
/* the folder beside dest: /usr/x/.LEAF<ext> */
char* beside(char out[PATHN], const char* dest, const char* ext);
/* a manifest's unpack=: 1 (file, dest), 0 (none), -1 (not allowed) */
int   unpack_spec(const char* mf, uint32_t len, char file[56], char dest[PATHN]);
/* the unpack= folder of the app that is (or was) in dir: 1, 0 */
int   unpacked_of(const char* dir, char dest[PATHN]);
/* link -> target, in one step whatever was there (/bin/bash is never missing) */
void  link_to(const char* app, const char* link, const char* target);

/* a list of names in a file, one a line */
int   names_have(const char* list, const char* name);
/* name put in the list of file path, or taken out of it: 0, or -1 */
int   names_set(const char* path, const char* name, int in);

/* ── the apps that come with the system: the image's /system
 * (tools/mk_sysapps.py), mounted read-only there ── */
#define SYS_TREES   "/system/trees"
#define SYS_LINKS   "/system/links"
#define SYS_APPS    "/system/apps"
#define SYS_UNPACK  "/system/unpack"
#define SYS_EXTRAS  "/system/extras"
/* the same of the image that starts next: an update just wrote it over this
 * one's (fs/fsdisk.c mounts it there until its apps are copied) */
#define SYS_NEXT    "/run/next-system"
/* those the user removed: they stay out, whatever image comes */
#define IMAGE_SKIPS "/etc/builtin-apps-skip"

typedef struct {
    char     name[PKG_NAME_MAX], id[12], version[16];
    char     folder[FS_PATH_LEN];                 /* of its unpack= ("": none) */
    uint32_t kb;                                  /* what it takes on a disk */
    int      opt;                                 /* only when it is asked for */
} tree_t;

/* the apps of a list (SYS_TREES' text, which is changed): malloc'd */
tree_t* trees_of(char* text, int* n);
tree_t* trees_now(int* n);                        /* (NULL, 0: /system cannot be read) */
tree_t* trees_next(int* n);                       /* SYS_NEXT's */
/* is /apps/NAME a link to the image's? */
int     tree_linked(const char* name);
/* /apps/NAME is the image's app t (linked to it, or copied): 1; another
 * version of it: 0; none: -1 */
int     tree_here(const tree_t* t);
/* ... and that other one is newer than t (from a repository): it stays */
int     tree_newer(const tree_t* t);
/* an app t that is not there stays out: the user removed it, or it is only there when asked for */
int     tree_out(const tree_t* t, const char* skips);
/* t is there already for the next start, beside (/apps/.NAME.next, its unpack=
 * folder's too): an update copied it (image.c). tree_take_next: in its place,
 * what was there beside as .was: 0, or -1 */
int     tree_next(const tree_t* t);
int     tree_take_next(const tree_t* t);
/* the links (commands, libraries, licences) of the apps in t that are here,
 * and of the system itself ("-"): made; those to their files that they no
 * longer have, or no longer are there for: gone. only: that app's alone */
void    tree_links(const tree_t* t, int n, const char* only);
/* neu takes the place of path; a folder there (or one that comes) - what
 * was there is .LEAF.was beside it then, to be deleted: 0, or -1 */
int     take_place(const char* neu, const char* path);
/* /apps/NAME is a link to the image's app t, its unpack= folder too: 0, or
 * -1. Folders there were are .NAME.was, as above */
int     tree_link(const tree_t* t);

/* what the program has: neu -> at_ -> old, with something at at_ all the
 * time (repod: the kernel does it; init: nothing else runs yet) */
int  sys_swap(const char* neu, const char* at_, const char* old);
/* a line in its log */
void sys_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
