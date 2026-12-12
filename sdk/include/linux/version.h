/* SPDX-License-Identifier: BSD-2-Clause */
/* Banana OS is not Linux: code that asks which Linux this is learns a very
 * old one, and leaves out what needs a newer kernel's interfaces (AF_ALG
 * crypto sockets, io_uring...) */
#ifndef _LINUX_VERSION_H
#define _LINUX_VERSION_H
#define KERNEL_VERSION(a, b, c) (((a) << 16) + ((b) << 8) + ((c) > 255 ? 255 : (c)))
#define LINUX_VERSION_CODE KERNEL_VERSION(2, 6, 0)
#define LINUX_VERSION_MAJOR 2
#define LINUX_VERSION_PATCHLEVEL 6
#define LINUX_VERSION_SUBLEVEL 0
#endif
