/* SPDX-License-Identifier: BSD-2-Clause */
/* Socket filters (classic BPF), as Linux names them. Banana OS takes a
 * filter (SO_ATTACH_FILTER) and does nothing with it: an echo socket is
 * only given its own replies anyway. */
#ifndef BANANA_COMPAT_LINUX_FILTER_H
#define BANANA_COMPAT_LINUX_FILTER_H
#include <stdint.h>
struct sock_filter { uint16_t code; uint8_t jt, jf; uint32_t k; };
struct sock_fprog { unsigned short len; struct sock_filter* filter; };
#define BPF_LD   0x00
#define BPF_LDX  0x01
#define BPF_JMP  0x05
#define BPF_RET  0x06
#define BPF_W    0x00
#define BPF_H    0x08
#define BPF_B    0x10
#define BPF_ABS  0x20
#define BPF_IND  0x40
#define BPF_MSH  0xa0
#define BPF_JEQ  0x10
#define BPF_K    0x00
#define BPF_STMT(code, k) { (unsigned short)(code), 0, 0, k }
#define BPF_JUMP(code, k, jt, jf) { (unsigned short)(code), jt, jf, k }
#endif
