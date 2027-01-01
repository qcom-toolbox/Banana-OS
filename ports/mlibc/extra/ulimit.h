/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _ULIMIT_H
#define _ULIMIT_H
#ifdef __cplusplus
extern "C" {
#endif
#define UL_GETFSIZE 1
#define UL_SETFSIZE 2
#define __UL_GETOPENMAX 4
long ulimit(int __cmd, ...);
#ifdef __cplusplus
}
#endif
#endif
