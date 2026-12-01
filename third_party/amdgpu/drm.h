/* SPDX-License-Identifier: MIT */
/* Banana OS: what amdgpu_drm.h (Linux include/uapi/drm, unchanged) takes
 * from <drm/drm.h> - its integer types and request macros - for the kernel,
 * which has no Linux headers (kernel/amdgpu_drm.c). The structures it uses
 * from drm.h itself (VERSION, GEM_CLOSE, syncobjs) are kernel/i915_uapi.h. */
#ifndef BANANA_AMDGPU_DRM_SHIM_H
#define BANANA_AMDGPU_DRM_SHIM_H
#include "../../kernel/types.h"
typedef uint8_t  __u8;
typedef uint16_t __u16;
typedef uint32_t __u32;
typedef uint64_t __u64;
typedef int32_t  __s32;
typedef int64_t  __s64;
#ifndef DRM_COMMAND_BASE
#define DRM_COMMAND_BASE 0x40
#endif
#define DRM_IOCTL_BASE 0x64
#define DRM_IOC_(dir, nr, size) (((unsigned long)(dir) << 30) | ((unsigned long)(size) << 16) | (DRM_IOCTL_BASE << 8) | (nr))
#define DRM_IOW(nr, type)  DRM_IOC_(1, nr, sizeof(type))
#define DRM_IOR(nr, type)  DRM_IOC_(2, nr, sizeof(type))
#define DRM_IOWR(nr, type) DRM_IOC_(3, nr, sizeof(type))
#endif
