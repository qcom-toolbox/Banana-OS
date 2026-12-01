/* SPDX-License-Identifier: MIT
 * Banana OS: Mesa's radeonsi (here AMD Radeon RX 400 / 500: Polaris, GFX8 -
 * the RX 580 the kernel drives) behind OSMesa, through Mesa's amdgpu winsys
 * and libdrm_amdgpu (banana/libdrm_amdgpu). The GPU is the system's amdgpu
 * interface on /dev/dri/card0 (kernel/amdgpu_drm.c), there while a Polaris
 * card drives the screen; shaders are compiled by ACO (Mesa is built without
 * LLVM). The frames are read back for the window as with the other OSMesa
 * back ends.
 */
struct pipe_screen;
struct pipe_screen* banana_radeonsi_create_screen(int asked);
#if defined(GALLIUM_RADEONSI)    /* (the Linux reference build too: tools/tests/amdgpu_host) */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include "drm-uapi/drm.h"
#include "pipe/p_screen.h"
#include "frontend/drm_driver.h"
#include "util/driconf.h"
#include "util/xmlconfig.h"
#include "util/u_memory.h"
#include "radeonsi/si_public.h"

static const driOptionDescription banana_radeonsi_driconf[] = {
#include "pipe-loader/driinfo_gallium.h"
#include "radeonsi/driinfo_radeonsi.h"
};

struct pipe_screen* banana_radeonsi_create_screen(int asked) {
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        if (asked) fprintf(stderr, "Banana radeonsi: no GPU for apps (%s)\n", strerror(errno));
        return NULL;
    }
    /* the amdgpu interface (a Polaris card), not the radeon or Intel ones: its name */
    char name[16] = "";
    struct drm_version v;
    memset(&v, 0, sizeof(v));
    v.name = name; v.name_len = sizeof(name) - 1;
    int amdgpu = !ioctl(fd, DRM_IOCTL_VERSION, &v) && !strcmp(name, "amdgpu");
    if (!amdgpu) {
        if (asked) fprintf(stderr, "Banana radeonsi: the GPU for apps is not a Radeon RX 400 / 500\n");
        close(fd);
        return NULL;
    }
    static driOptionCache info, options;
    static int parsed;
    if (!parsed) {
        driParseOptionInfo(&info, banana_radeonsi_driconf, ARRAY_SIZE(banana_radeonsi_driconf));
        parsed = 1;
    }
    struct pipe_screen_config config = { .options = &options, .options_info = &info };
    struct pipe_screen* screen = radeonsi_screen_create(fd, &config);   /* (the winsys keeps a dup of fd) */
    close(fd);
    if (!screen) fprintf(stderr, "Banana radeonsi: the driver did not take this GPU\n");
    return screen;
}
#else
struct pipe_screen* banana_radeonsi_create_screen(int asked) { (void)asked; return 0; }
#endif
