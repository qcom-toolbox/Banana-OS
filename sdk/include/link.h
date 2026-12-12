/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _LINK_H
#define _LINK_H
#ifdef __cplusplus
extern "C" {
#endif
/* the loaded libraries, one by one (dl_iterate_phdr), as on Linux */
#include <stddef.h>
#include <stdint.h>

#include <elf.h>

/* ElfW(Sym): Elf64_Sym (Elf32_Sym on the 32-bit system), as glibc has it */
#ifdef __x86_64__
#define ElfW(t) Elf64_##t
#else
#define ElfW(t) Elf32_##t
#endif
typedef ElfW(Phdr) ElfW_Phdr;
typedef ElfW(Addr) ElfW_Addr;
typedef ElfW(Nhdr) ElfW_Nhdr;
#ifndef VERSYM_HIDDEN
#define VERSYM_HIDDEN  0x8000
#define VERSYM_VERSION 0x7fff
#endif
#ifndef PT_LOAD
#define PT_NULL    0
#define PT_LOAD    1
#define PT_DYNAMIC 2
#define PT_NOTE    4
#define PT_TLS     7
#define NT_GNU_BUILD_ID 3
#endif

struct dl_phdr_info {
    ElfW_Addr        dlpi_addr;    /* the load base */
    const char*      dlpi_name;
    const ElfW_Phdr* dlpi_phdr;
    uint16_t         dlpi_phnum;
};

int dl_iterate_phdr(int (*cb)(struct dl_phdr_info* info, size_t size, void* data), void* data);

/* a loaded object (dlinfo RTLD_DI_LINKMAP): where it is and its file */
struct link_map { ElfW_Addr l_addr; char* l_name; void* l_ld; struct link_map* l_next; struct link_map* l_prev; };
#ifdef __cplusplus
}
#endif
#endif
