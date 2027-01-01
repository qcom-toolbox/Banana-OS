/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FSHARE_H
#define FSHARE_H

#include "types.h"
#include "kshm.h"

/*
 * Files mapped shared (mmap MAP_SHARED, 64-bit): the file's pages are those
 * of a memory file (kernel/kshm.h) that every process mapping it has in its
 * tables, so each sees at once what another writes there. What was written
 * reaches the file itself when somebody reads it (read, a program's start),
 * at msync / fsync / sync, and when the last mapping goes; what is written
 * to the file (write, ftruncate) shows in the mappings at once. Past the
 * file's last page there is nothing: SIGBUS (kshm_past). The boot core's,
 * like the file tree.
 */

/* len bytes of file idx (fs/fs.c) from off into us, at `at` (0: anywhere):
 * the address, or -errno: -12 too big or no memory, -23 too many files.
 * ro: its descriptor may not write, nor will the mapping ever */
long fshare_map(uspace_t* us, int idx, uintptr_t at, uint64_t off, uint64_t len, int prot, int ro);
int  fshare_has(int idx);                  /* idx is mapped so now */
/* mappings went (munmap, exec, a program's end): the files nobody maps any
 * more are written and let go */
void fshare_idle(void);
int  fshare_sync(void);                    /* everything written so far into the files: 0, -5 */

/*
 * Shared memory by name (shm_open, sem_open: /dev/shm/NAME): a memory file
 * that stays until it is unlinked - RAM only, never on a disk.
 */
typedef struct { kshm_t* s; uint64_t size; uint32_t uid, gid, mode, mtime; } shmname_t;
/* open(2) of NAME with its O_ flags (Linux's: O_CREAT, O_EXCL, O_TRUNC) by
 * uid/gid; how 1 read, 2 write, 3 both: *out, a reference; 0 or -errno */
int  shmname_open(const char* name, int flags, uint32_t mode, uint32_t uid, uint32_t gid, int how, kshm_t** out);
int  shmname_unlink(const char* name, uint32_t uid);
int  shmname_stat(const char* name, shmname_t* st);
int  shmname_of(const kshm_t* s, shmname_t* st);               /* the one that is s: 1, 0 none (memfd_create's, or unlinked) */
const char* shmname_next(int* at, shmname_t* st);              /* each in turn from *at = 0; NULL at the end */
void shmname_chmod(kshm_t* s, uint32_t mode, uint32_t uid);    /* its owner's, or root's to say */

#endif
