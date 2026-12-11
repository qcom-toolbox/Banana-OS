/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _SYS_KLOG_H
#define _SYS_KLOG_H
#ifdef __cplusplus
extern "C" {
#endif
/* the kernel's log: type 3 (read all) and 10 (its size) are what it does */
int klogctl(int type, char* buf, int len);
#ifdef __cplusplus
}
#endif
#endif
