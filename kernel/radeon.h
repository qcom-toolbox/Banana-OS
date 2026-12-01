/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RADEON_H
#define RADEON_H
/* AMD Radeon HD 5000 - 7000 TeraScale 2 (Evergreen, Northern Islands:
 * Cedar ... Cayman - the HD 7450 is a Caicos), the parts of the driver
 * that share the card:
 *   radeon_atom.c   the video BIOS: found, its AtomBIOS tables run by the
 *                   interpreter (third_party/radeon/atom.c), the display
 *                   paths and clocks it describes, EDID through its I2C
 *   radeon_kms.c    mode setting: PLLs, CRTC timings, encoders
 *   radeon_gfx.c    the 3D engine: GART, command processor, ring, fences
 *                   (Caicos; the microcode in firmware/amd)
 *   gpu_radeon.c    the display driver (gpu_t) on top of them
 * After Linux's radeon driver (MIT licensed), written without the card at
 * hand: experimental, off unless asked for (gpu experimental on). */
#include "types.h"
#include "pci.h"
#include "../third_party/radeon/radeon_family.h"
#include "edid.h"

struct atom_context;

/* a display output the video BIOS lists (its display path) */
typedef struct {
    uint16_t device;          /* ATOM_DEVICE_*_SUPPORT: what it drives (CRT1, DFP1...) */
    uint16_t conn_obj;        /* the connector's object id (type | enum) */
    uint8_t  conn_type;       /* CONNECTOR_OBJECT_ID_* (DVI_I, HDMI_TYPE_A, VGA, DISPLAYPORT...) */
    uint8_t  i2c_id;          /* the DDC line (ProcessI2cChannelTransaction's line number); 0: none */
    uint8_t  nenc;
    uint16_t enc_obj[2];      /* its encoders' object ids (DVI-I: the DAC and the UNIPHY) */
    uint16_t hpd_reg;         /* its hot-plug pin (HPD record -> GPIO_Pin_LUT): the GPIO register, 0: none */
    uint32_t hpd_mask;        /* ... and its bit */
} rad_path_t;

/* the pixel clock PLLs' limits (FirmwareInfo), in 10 kHz units */
typedef struct {
    uint32_t ref_freq, pll_out_min, pll_out_max, pll_in_min, pll_in_max;
    uint32_t max_pixel_clock, default_dispclk, dp_extclk;
    uint32_t default_sclk, default_mclk;      /* the engine's and the memory's clocks (the display watermarks) */
} rad_clocks_t;

#define RAD_PATHS 8

/* Polaris (RX 400 / 500, GCN 4, DCE 11.2): Linux's amdgpu, not radeon, so
 * not in radeon_family.h - numbered after it. Only the video BIOS and the
 * display engine are driven so far (GPU.md, "Polaris"). */
#define CHIP_POLARIS10 (CHIP_LAST + 1)
#define CHIP_POLARIS11 (CHIP_LAST + 2)
#define CHIP_POLARIS12 (CHIP_LAST + 3)
#define RAD_IS_POLARIS(f) ((f) >= CHIP_POLARIS10 && (f) <= CHIP_POLARIS12)

typedef struct radeon {
    pci_dev_t pci;
    int       family;          /* CHIP_* (third_party/radeon/radeon_family.h), or CHIP_POLARIS* */
    const char* name;
    volatile uint8_t* mmio;    /* the registers (BAR 2; BAR 5 on Polaris) */
    uint32_t  mmio_size;
    uint16_t  io_base;         /* the I/O BAR: the BIOS's indirect register access (0: none) */
    uint8_t*  bios;            /* the video BIOS image (kmalloc'd) */
    uint32_t  bios_size;
    const char* bios_from;     /* "ACPI VFCT", "PCI ROM", "legacy shadow" */
    struct atom_context* atom;
    rad_path_t paths[RAD_PATHS];
    int       npaths;
    rad_clocks_t clk;
} radeon_t;

uint32_t rad_rd(radeon_t* r, uint32_t reg);
uint64_t rad_drm_vram_used(void) __attribute__((weak));   /* bytes of video memory apps hold (radeon_drm.c; NULL in the 32-bit kernel) */
void     rad_wr(radeon_t* r, uint32_t reg, uint32_t v);

/* the family of a TeraScale 2 device id (CHIP_*), -1 if not one */
int  rad_family(uint16_t device);
const char* rad_family_name(int family);

/* radeon_atom.c: the video BIOS found and parsed (0), or -1 (why) */
int  rad_atom_init(radeon_t* r, char* why, int cap);
/* a command table run: 0, or -1 (not in this BIOS, or it failed) */
int  rad_atom_exec(radeon_t* r, int index, void* params, int size);
/* a command table's version: 0 (frev / crev set), or -1 if the BIOS has none */
int  rad_atom_cmd_rev(radeon_t* r, int index, uint8_t* frev, uint8_t* crev);
/* a 128-byte EDID block from the DDC line i2c_id: 0, or -1 */
int  rad_atom_read_edid(radeon_t* r, uint8_t i2c_id, uint8_t* edid);
/* the video BIOS's own description, for lsgpu */
void rad_atom_info(radeon_t* r, char* buf, int cap);
/* a data table of the video BIOS (GetIndexIntoMasterTable(DATA, ...)): its
 * bytes (size of them, its revisions), NULL if it has none */
const uint8_t* rad_atom_data(radeon_t* r, int index, uint16_t* size, uint8_t* frev, uint8_t* crev);
/* Polaris: the SMC's indirect registers (SMC_IND_INDEX_11 / _DATA_11) */
uint32_t rad_smc_rd(radeon_t* r, uint32_t ix);
void     rad_smc_wr(radeon_t* r, uint32_t ix, uint32_t v);
/* a DisplayPort AUX transaction through ProcessAuxChannelTransaction (Linux's
 * amdgpu_atombios_dp_process_aux_ch): send[0..n) (its 4-byte header first)
 * on the DDC/AUX line i2c_id; up to cap reply bytes into recv. The bytes
 * received (>= 0), -1 a timeout, -2 an error; *ack the reply status byte */
int  rad_atom_aux(radeon_t* r, uint8_t i2c_id, uint8_t hpd, const uint8_t* send, int n, uint8_t* recv, int cap, uint8_t* ack);

/* radeon_kms.c: what an output is driven as (digital: the monitor's EDID
 * says it is a digital one - DVI-I carries both) */
enum { RAD_OUT_NONE = 0, RAD_OUT_TMDS, RAD_OUT_VGA, RAD_OUT_DP };
int      rad_kms_path_kind(const rad_path_t* p, int digital);
uint32_t rad_kms_max_clock(radeon_t* r, const rad_path_t* p, int kind);   /* kHz */
/* polaris_kms.c: the same on DCE 11.2 (Polaris), DisplayPort included -
 * pol_kms_probe() first: the output's monitor (EDID through the DDC line,
 * or I2C over AUX on DisplayPort: 0, or -1) and, on DisplayPort, what its
 * link takes; then pol_kms_max_clock() and pol_kms_set() */
int      pol_kms_probe(radeon_t* r, int path, uint8_t* edid);
int      pol_kms_path_kind(radeon_t* r, int path, int digital);
uint32_t pol_kms_max_clock(radeon_t* r, int path, int kind);              /* kHz */
int      pol_kms_set(radeon_t* r, int crtc, int path, int digital, const edid_mode_t* m,
                     uint64_t fb_mc, int w, int h, int pitch_px, char* why, int cap);
void     pol_kms_info(radeon_t* r, char* buf, int cap);                    /* (lsgpu: the last mode set, its link) */
/* power management's clocks (10 kHz; 0: the BIOS's): the watermarks again for the mode set
 * here - set A for the highest, set B for the lowest (1), or 0 if no mode was set here */
int      pol_kms_dpm_clocks(radeon_t* r, uint32_t lo_mclk, uint32_t lo_sclk, uint32_t hi_mclk, uint32_t hi_sclk);
void     pol_kms_watermarks(uint32_t* line_ns, uint32_t* a_ns, uint32_t* b_ns);
/* mode m on CRTC crtc through output path, scanning out the w x h XRGB
 * surface at fb_mc (the memory controller's address), pitch_px pixels a
 * row: 0, or -1 (why) */
int      rad_kms_set(radeon_t* r, int crtc, int path, int digital, const edid_mode_t* m,
                     uint64_t fb_mc, int w, int h, int pitch_px, char* why, int cap);

/* radeon_gfx.c: the 3D engine brought up and tested (0), or -1 (why).
 * vram_cpu: the video memory BAR (the CPU's address); vram_mc: the memory
 * controller's address of the video memory; visible: the BAR's size (the
 * engine's area goes in its last MiB) */
int  rad_gfx_init(radeon_t* r, uintptr_t vram_cpu, uint64_t vram_mc, uint64_t visible, char* why, int cap);
int  rad_gfx_ready(void);
const char* rad_gfx_status(void);
/* n pages of system memory (physical addresses phys[]) at GTT page first:
 * their GPU address, or 0 */
uint64_t rad_gart_bind(uint32_t first, const uint64_t* phys, uint32_t n);
void     rad_gart_unbind(uint32_t first, uint32_t n);
uint64_t rad_gtt_base(void);
uint32_t rad_gtt_pages(void);
/* the video memory really there (MiB: probed by the engine), 0 before it runs */
uint32_t rad_vram_mb(void);
/* for the radeon DRM interface (kernel/radeon_drm.c) */
struct radeon_device* rad_gfx_rdev(void);         /* NULL until the engine is up */
uint8_t* rad_gfx_vram_cpu(void);                  /* the video memory window, as the CPU writes it */
uint64_t rad_gfx_area_off(void);                  /* the engine's own area (its last MiB) */
uint32_t rad_gfx_reserved_gtt_pages(void);        /* GTT pages 0 .. n-1 are the kernel's */
uint32_t rad_gfx_completed(void);                 /* the last fence written back */
int      rad_gfx_seq_done(uint32_t seq);
uint32_t rad_gfx_submit_ib(uint64_t gpu_addr, uint32_t ndw);   /* its fence, or 0 */
int      rad_gfx_wait(uint32_t seq, int timeout_ms);
/* kernel/radeon_drm.c: the radeon DRM interface for apps (gpu_gem.c hands
 * /dev/dri/card0's requests over while a Radeon is driven) */
int  rad_drm_active(void);
int  rad_drm_ioctl(int owner, unsigned long req, void* arg);
void rad_drm_release(int owner);
void rad_drm_stats(char* buf, int cap);
/* the microcode's licence (shown with the other notices) */
const char* rad_fw_notice(uint32_t* len);

#endif
