/* SPDX-License-Identifier: MIT
 * Banana OS: what libdrm_amdgpu (the files beside this one, libdrm 2.4.124's,
 * unchanged) takes from libdrm's libdrm_macros.h. Its symbols stay inside
 * libOSMesa.so (hidden), and a buffer's map is the address GEM_MMAP gave:
 * Banana OS's amdgpu interface (kernel/amdgpu_drm.c) maps the buffer into the
 * app itself and keeps it until the buffer is closed, where Linux returns an
 * offset for mmap() on the device. (The Linux reference build does the same,
 * for the host test: tools/tests/amdgpu_host answers GEM_MMAP with an address.)
 */
#ifndef LIBDRM_LIBDRM_H
#define LIBDRM_LIBDRM_H
#include <stdint.h>
#include <sys/mman.h>

#define drm_private __attribute__((visibility("hidden")))
#define drm_public __attribute__((visibility("hidden")))

static inline void* drm_mmap(void* addr, size_t length, int prot, int flags, int fd, uint64_t offset) {
    (void)addr; (void)length; (void)prot; (void)flags; (void)fd;
    return offset ? (void*)(uintptr_t)offset : MAP_FAILED;
}
static inline int drm_munmap(void* addr, size_t length) {
    (void)addr; (void)length;          /* (the kernel unmaps it with the buffer) */
    return 0;
}
#endif
