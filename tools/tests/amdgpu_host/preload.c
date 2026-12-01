/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Mesa's radeonsi, built for Linux (the reference build of ports/mesa with
 * RADEONSI=1: ACO, libdrm_amdgpu from banana/libdrm_amdgpu), driven on the
 * hosted kernel amdgpu interface (kernel/amdgpu_drm.c, with
 * kernel/polaris_gfx.c's ring and kernel/polaris_vm.c's address spaces) and
 * the model RX 580 of tools/tests/polaris_gfx.c - as an LD_PRELOAD library:
 * /dev/dri/card0 and its ioctls are answered here. Every job the driver
 * submits goes through the kernel's checks and is run by the model's command
 * processor through the app's own address space (the page tables walked as
 * the card would): fences, CP DMA copies and fills, memory writes are done,
 * draws only counted. The whole path from glClear to the read-back, but not
 * the pixels.
 *   see tools/tests/amdgpu_host/run.sh
 * Built with hidden visibility: only the interposed calls below are seen
 * by the rest of the process (not the kernel's own memcpy and others). */
#define POLARIS_PRELOAD 1
#define POLARIS_PRELOAD_ARENA (1536ull << 20)   /* (the kernel's memory: video memory, the GTT's pages, its own) */
#define M_VRAM_BYTES (256u << 20)               /* (an RX 580 with 256 MiB, all of it CPU-visible) */
#define MODEL_KHEAP (1u << 30)                  /* (GTT: half of it) */
#include "../polaris_gfx.c"

#define EXPORT __attribute__((visibility("default")))
typedef unsigned long ulong;
extern char* getenv(const char*);
extern void* dlsym(void*, const char*);
extern void* calloc(size_t, size_t);
#define RTLD_NEXT ((void*)-1l)
extern int* __errno_location(void);
extern int pthread_mutex_lock(void*);
extern int pthread_mutex_unlock(void*);
static uint64_t g_mx[8];                    /* (a pthread_mutex_t: 40 bytes on x86_64) */

#define ARENA_AT 0x100000000ull             /* (below 2^40: the page tables' addresses) */
static int g_ready;
static char g_drm[1024];                     /* fds that are /dev/dri/card0 */
static int (*real_open)(const char*, int, ...);
static int (*real_close)(int);
static int (*real_ioctl)(int, ulong, ...);
static int (*real_fcntl)(int, int, ...);
static void* (*real_mmap)(void*, size_t, int, int, int, long);
static int (*real_munmap)(void*, size_t);
static int (*real_node_type)(int);
static int (*real_get_device2)(int, uint32_t, void**);
static ulong g_ioctls, g_cs, g_cs_refused, g_refused;
static radeon_t g_card;

static void boot(void) {
    if (g_ready) return;
    g_ready = 1;
    real_open = dlsym(RTLD_NEXT, "open");
    real_close = dlsym(RTLD_NEXT, "close");
    real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    real_fcntl = dlsym(RTLD_NEXT, "fcntl");
    real_mmap = dlsym(RTLD_NEXT, "mmap");
    real_munmap = dlsym(RTLD_NEXT, "munmap");
    real_node_type = dlsym(RTLD_NEXT, "drmGetNodeTypeFromFd");
    real_get_device2 = dlsym(RTLD_NEXT, "drmGetDevice2");
    /* PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE */
    g_arena = real_mmap((void*)ARENA_AT, ARENA_BYTES, 3, 0x02 | 0x20 | 0x4000 | 0x100000, -1, 0);
    if (g_arena != (uint8_t*)ARENA_AT) { printf("preload: no room for the model's memory at %llx\n", ARENA_AT); exit(2); }
    g_lenient = 1;
    char why[200] = "";
    int ok = ucode(pol_fw_pfp, pol_fw_pfp_end, &M_PFP) == 0 && ucode(pol_fw_me, pol_fw_me_end, &M_ME) == 0 &&
             ucode(pol_fw_ce, pol_fw_ce_end, &M_CE) == 0 && ucode(pol_fw_rlc, pol_fw_rlc_end, &M_RLC) == 0 &&
             ucode(pol_fw_mec, pol_fw_mec_end, &M_MEC) == 0 && ucode_sdma(pol_fw_sdma0, pol_fw_sdma0_end, &M_SDMA[0]) == 0 &&
             ucode_sdma(pol_fw_sdma1, pol_fw_sdma1_end, &M_SDMA[1]) == 0;
    g_card.family = CHIP_POLARIS10;
    g_card.mmio = (volatile uint8_t*)g_regs;
    g_card.mmio_size = sizeof(g_regs);
    g_card.pci.device = 0x67DF;                                           /* (an RX 580) */
    g_card.clk.ref_freq = 10000; g_card.clk.default_sclk = 134000; g_card.clk.default_mclk = 200000;
    g_regs[mmMC_VM_FB_LOCATION] = (M_VRAM_BYTES / (16u << 20) - 1) << MC_VM_FB_LOCATION__FB_TOP__SHIFT;
    g_regs[mmCONFIG_MEMSIZE] = M_VRAM_BYTES >> 20;
    g_regs[0xfc3] = 1u << 28;                                          /* (PCIE_EFUSE4: revision 1) */
    g_regs[mmMC_SHARED_CHMAP] = 3u << 12;                              /* (256-bit memory) */
    g_vram = kmalloc_aligned(M_VRAM_BYTES, 4096);
    if (ok) ok = g_vram && pol_gmc_init(&g_card, (uintptr_t)g_vram, M_VRAM_BYTES, 1u << 20, why, sizeof(why)) == 0;
    if (ok) ok = pol_gfx_init(&g_card, why, sizeof(why)) == 0;
    if (ok) ok = pol_vm_init(1536u << 10, 6u << 20, why, sizeof(why)) == 0;
    char rw[240] = "";
    if (ok) ok = pol_rings_init(&g_card, NULL, 0, rw, sizeof(rw)) == 0;      /* (the compute queue and the SDMA engines) */
    if (ok) printf("preload: %s\n", rw);
    g_card_p = &g_card;
    printf("preload: a Polaris model (RX 580, %u MiB) on /dev/dri/card0: %s\n", M_VRAM_BYTES >> 20, why);
    if (!ok || !amd_drm_active()) exit(2);
}

static int is_drm(int fd) { return fd >= 0 && fd < 1024 && g_drm[fd]; }

EXPORT int open(const char* path, int flags, ...) {
    boot();
    __builtin_va_list ap; __builtin_va_start(ap, flags); int mode = __builtin_va_arg(ap, int); __builtin_va_end(ap);
    if (path && (!strcmp(path, "/dev/dri/card0") || !strcmp(path, "/dev/dri/renderD128"))) {
        int fd = real_open("/dev/null", 2);
        if (fd >= 0 && fd < 1024) g_drm[fd] = 1;
        return fd;
    }
    return real_open(path, flags, mode);
}
EXPORT int open64(const char* path, int flags, ...) {
    __builtin_va_list ap; __builtin_va_start(ap, flags); int mode = __builtin_va_arg(ap, int); __builtin_va_end(ap);
    return open(path, flags, mode);
}
EXPORT int close(int fd) {
    boot();
    if (is_drm(fd)) g_drm[fd] = 0;
    return real_close(fd);
}
EXPORT int fcntl(int fd, int cmd, ...) {
    boot();
    __builtin_va_list ap; __builtin_va_start(ap, cmd); long arg = __builtin_va_arg(ap, long); __builtin_va_end(ap);
    int r = real_fcntl(fd, cmd, arg);
    if ((cmd == 0 || cmd == 1030) && r >= 0 && r < 1024 && is_drm(fd)) g_drm[r] = 1;   /* F_DUPFD(_CLOEXEC) */
    return r;
}
EXPORT int fcntl64(int fd, int cmd, ...) {
    __builtin_va_list ap; __builtin_va_start(ap, cmd); long arg = __builtin_va_arg(ap, long); __builtin_va_end(ap);
    return fcntl(fd, cmd, arg);
}
EXPORT int ioctl(int fd, ulong req, ...) {
    boot();
    __builtin_va_list ap; __builtin_va_start(ap, req); void* arg = __builtin_va_arg(ap, void*); __builtin_va_end(ap);
    if (!is_drm(fd)) return real_ioctl(fd, req, arg);
    pthread_mutex_lock(g_mx);
    g_ioctls++;
    int cs = ((req >> 8) & 0xFF) == 'd' && (req & 0xFF) == 0x40 + DRM_AMDGPU_CS;
    g_app = 1;
    int r = amd_drm_ioctl(1, req, arg);
    if (cs && r < 0 && getenv("MODEL_VERBOSE")) {          /* (what was refused) */
        union drm_amdgpu_cs* c = arg;
        const uint64_t* ptrs = (const uint64_t*)(uintptr_t)c->in.chunks;
        printf("preload: job refused: ctx %u, %u chunks, bo_list %u\n", c->in.ctx_id, c->in.num_chunks, c->in.bo_list_handle);
        for (uint32_t i = 0; i < c->in.num_chunks; i++) {
            const struct drm_amdgpu_cs_chunk* k = (const void*)(uintptr_t)ptrs[i];
            printf("preload:   chunk %u: id %u, %u dwords", i, k->chunk_id, k->length_dw);
            if (k->chunk_id == AMDGPU_CHUNK_ID_IB) {
                const struct drm_amdgpu_cs_chunk_ib* ib = (const void*)(uintptr_t)k->chunk_data;
                printf(" (IB: flags %#x, va %#llx, %u bytes, ip %u, ring %u)", ib->flags, (unsigned long long)ib->va_start, ib->ib_bytes, ib->ip_type, ib->ring);
            }
            printf("\n");
        }
    }
    if (cs) { g_cs++; if (r < 0) g_cs_refused++; }
    if (r < 0 && r != -11 && r != -62 && !cs) g_refused++;          /* (EAGAIN, ETIME: waits) */
    if (r < 0 && getenv("MODEL_VERBOSE")) printf("preload: request %08lx refused (%d)\n", req, r);
    pthread_mutex_unlock(g_mx);
    if (r < 0) { *__errno_location() = -r; return -1; }
    return r;
}
/* (libdrm_amdgpu maps nothing itself - GEM_MMAP's address - but a map of the device: the same) */
EXPORT void* mmap(void* a, size_t n, int prot, int flags, int fd, long off) {
    boot();
    if (is_drm(fd)) return (void*)off;
    return real_mmap(a, n, prot, flags, fd, off);
}
EXPORT void* mmap64(void* a, size_t n, int prot, int flags, int fd, long off) { return mmap(a, n, prot, flags, fd, off); }
EXPORT int munmap(void* p, size_t n) {
    boot();
    if ((uint8_t*)p >= g_arena && (uint8_t*)p < g_arena + ARENA_BYTES) return 0;
    return real_munmap(p, n);
}

/* libdrm's own look at the device (a /dev/null here): answered as Banana OS's
 * banana/drm_shim.c does - a render node, the card at 01:00.0 */
EXPORT int drmGetNodeTypeFromFd(int fd) {
    boot();
    return is_drm(fd) ? 2 : real_node_type(fd);           /* (DRM_NODE_RENDER) */
}
typedef struct { uint16_t domain; uint8_t bus, dev, func; } drm_pci_bus_t;
typedef struct { uint16_t vendor_id, device_id, subvendor_id, subdevice_id; uint8_t revision_id; } drm_pci_dev_t;
typedef struct { char** nodes; int available_nodes; int bustype; drm_pci_bus_t* bus; drm_pci_dev_t* dev; } drm_device_t;
EXPORT int drmGetDevice2(int fd, uint32_t flags, void** device) {
    boot();
    if (!is_drm(fd)) return real_get_device2(fd, flags, device);
    struct whole { drm_device_t d; char* nodes[3]; char primary[32], render[32]; drm_pci_bus_t bus; drm_pci_dev_t info; }* w = calloc(1, sizeof(*w));
    if (!w) return -12;
    memcpy(w->primary, "/dev/dri/card0", 15);
    memcpy(w->render, "/dev/dri/renderD128", 20);
    w->nodes[0] = w->primary;
    w->nodes[2] = w->render;
    w->d.nodes = w->nodes;
    w->d.available_nodes = 1 | 4;
    w->d.bustype = 0;                                     /* (DRM_BUS_PCI) */
    w->bus.bus = 1;
    w->info.vendor_id = w->info.subvendor_id = 0x1002;
    w->info.device_id = 0x67DF;
    w->info.revision_id = 0xC7;
    w->d.bus = &w->bus;
    w->d.dev = &w->info;
    *device = w;
    return 0;
}

__attribute__((destructor)) static void bye(void) {
    if (!g_ready) return;
    char b[240];
    amd_drm_stats(b, sizeof b);
    uint32_t other = 0;
    for (int i = 0; i < 256; i++) other += g_ops[i];
    printf("preload: %lu requests (%lu refused), %lu jobs (%lu refused); %s; the CP: %u packets, %u draws, %u fences, "
           "%u CP DMA (%u KiB), %u waits, %u other; compute queue %u runs, SDMA %u runs; %u bad addresses, %u faults in the apps' spaces, %u unknown packets\n",
           g_ioctls, g_refused, g_cs, g_cs_refused, b, g_packets, g_draws, g_eops, g_cp_dma, g_cp_dma_bytes >> 10, g_ib_waits,
           other, g_cp_runs, g_dma_runs, g_fault, g_vm_faults, g_unknown);
}
