/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _SYS_AUXV_H
#define _SYS_AUXV_H
#include <elf.h>
#ifdef __cplusplus
extern "C" {
#endif
/* the kernel passes no auxiliary vector: getauxval knows the page size, the
 * ids and AT_SECURE (0); for the rest (AT_HWCAP: ask cpuid; AT_SYSINFO_EHDR:
 * there is no vDSO) it returns 0 with errno ENOENT, as Linux does for an
 * entry it has not */
unsigned long getauxval(unsigned long type);
#ifdef __cplusplus
}
#endif
#endif
