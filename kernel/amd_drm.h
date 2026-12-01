/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef AMD_DRM_H
#define AMD_DRM_H
/* The amdgpu interface for apps on the Radeon RX 400 / 500 (kernel/amdgpu_drm.c,
 * GPU.md, section 9, step 5): /dev/dri/card0's requests, Linux's numbers and
 * structures (third_party/amdgpu/amdgpu_drm.h), as kernel/gpu_gem.c hands them
 * over. 64-bit Banana OS. */
#include "types.h"

int  amd_drm_active(void);                       /* a Polaris card is driven */
int  amd_drm_ioctl(int owner, unsigned long req, void* arg);   /* 0, or -errno */
void amd_drm_release(int owner);                 /* an app ended: what it had, back */
void amd_drm_stats(char* buf, int cap);          /* (lsgpu) */

#endif
