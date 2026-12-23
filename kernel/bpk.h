/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef BPK_H
#define BPK_H
#include "pkg.h"

/* What is in a package (pkg.h has the format): its file table, its manifest,
 * its entry in a repository's index. No files, no state: the kernel's
 * installer (pkg.c) has it, and the program that reads the repositories
 * (apps/repod). */

#define BPK_ENT_SIZE   64u
#define BPK_ENT_NAME   56u
#define BPK_MAX_FILES  256u

static inline uint32_t bpk_rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int  bpk_valid_name(const char* n);
/* key=value from a manifest into out ("" if missing) */
void bpk_get(const char* mf, uint32_t len, const char* key, char* out, int cap);
void bpk_manifest(const char* mf, uint32_t len, pkg_info_t* p);
/* checks the archive; *count entries at data+8 */
int  bpk_check(const uint8_t* d, uint32_t size, uint32_t* count, char* err, int ecap);
const uint8_t* bpk_find(const uint8_t* d, uint32_t count, const char* name, uint32_t* len);

/* an index being made: text is kmalloc'd (NULL at first), NUL-terminated */
typedef struct { char* text; uint32_t len, cap; int count; } bpk_index_t;
/* the entry of a package: its manifest from pkg (the package, or a skeleton
 * of it with its file table and manifest), its size and SHA-256. 1, or 0
 * (not a package, or out of memory) */
int  bpk_index_add(bpk_index_t* x, const uint8_t* pkg, uint32_t pkg_len, uint32_t size, const uint8_t sha256[32], const char* file);

#endif
