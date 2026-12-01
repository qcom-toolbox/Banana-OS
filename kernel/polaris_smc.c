/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris (RX 400 / 500): the SMC, the card's power management controller -
 * power management stage 2b (GPU.md section 9, item 8). After Linux 4.19's
 * smu7_smumgr.c and polaris10_smumgr.c (MIT):
 *   - its RAM (256 KiB, big-endian dwords) and its indirect registers,
 *     through SMC_IND_INDEX_11 / _DATA_11;
 *   - its messages (SMC_MESSAGE_0, SMC_MSG_ARG_0, the answer in SMC_RESP_0);
 *   - its firmware (firmware/amd/polaris10_smc.bin, polaris10_k_smc.bin for
 *     "kicker" parts, polaris10_smc_sk.bin when the chip has no hard key:
 *     linux-firmware's amdgpu/, AMD's licence) loaded at 0x20000 and started
 *     in the mode SMU_FIRMWARE says (protected: the boot ROM checks it first),
 *     then its header read - where its soft registers and tables are.
 * The engines' microcode is loaded by this driver (polaris_gfx.c,
 * polaris_rings.c), so the SMC is not asked to load it (Linux's
 * smu7_request_smu_load_fw is left out). */
#include "polaris_smc.h"
#include "kstring.h"
#include "timer.h"
#include "spinlock.h"
#include "../third_party/amdgpu/smu74_discrete.h"
#include "../third_party/amdgpu/smu7_ppsmc.h"
#ifndef offsetof
#define offsetof(t, m) __builtin_offsetof(t, m)
#endif

#define mmSMC_IND_INDEX_11     0x06B0u           /* (bytes; smu_7_1_3_d.h's 0x1ac) */
#define mmSMC_IND_DATA_11      0x06B4u
#define mmSMC_IND_ACCESS_CNTL  (0x92u * 4)
#define AUTO_INCREMENT_IND_11  0x800u
#define mmSMC_MESSAGE_0        (0x94u * 4)
#define mmSMC_RESP_0           (0x95u * 4)
#define mmSMC_MSG_ARG_0        (0xa4u * 4)
#define ixSMC_SYSCON_RESET_CNTL   0x80000000u
#define ixSMC_SYSCON_CLOCK_CNTL_0 0x80000004u
#define ixSMC_PC_C                0x80000370u
#define ixRCU_UC_EVENTS           0xc0000004u
#define ixSMU_STATUS              0xe0003088u
#define ixFIRMWARE_FLAGS          0x0003f000u
#define ixSMU_FIRMWARE            0xe00030a4u
#define RST_REG                0x1u
#define CK_DISABLE             0x1u
#define BOOT_SEQ_DONE          0x80u
#define RCU_INTERRUPTS_ENABLED 0x10000u
#define SMU_DONE               0x1u
#define SMU_PASS               0x2u
#define FW_INTERRUPTS_ENABLED  0x1u
#define SMU_MODE               0x10000u
#define SMU_SEL                0x20000u
#define SMC_SIZE               0x20000u           /* (SMU7_SMC_SIZE: the image's room) */
#define TIMEOUT_US             200000u            /* (AMD_MAX_USEC_TIMEOUT) */

/* the images (firmware/amd, AMD's licence: firmware/amd/LICENSE.amdgpu) */
#define FW(name, file)                                                        \
    __asm__(".section .rodata\n.balign 4\n"                                   \
            ".global " #name "\n" #name ":\n"                                 \
            ".incbin \"firmware/amd/" file "\"\n"                             \
            ".global " #name "_end\n" #name "_end:\n.byte 0\n.previous\n");
FW(pol_fw_smc,    "polaris10_smc.bin")
FW(pol_fw_smc_k,  "polaris10_k_smc.bin")
FW(pol_fw_smc_sk, "polaris10_smc_sk.bin")
extern const uint8_t pol_fw_smc[], pol_fw_smc_end[], pol_fw_smc_k[], pol_fw_smc_k_end[], pol_fw_smc_sk[], pol_fw_smc_sk_end[];

static radeon_t* g_r;
static uint32_t g_msgs;
/* (SMC_IND_INDEX_11 / _DATA_11 and the message registers: one user at a time - lsgpu, a mode
 *  change and a command may all reach the SMC; as Linux's smu_lock) */
static spinlock_t g_lock = SPINLOCK_INIT;

void pol_smc_bind(radeon_t* r) { g_r = r; }

static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void auto_inc(int on) {   /* (callers hold g_lock, or have the SMC to themselves: the image's upload) */
    uint32_t v = rad_rd(g_r, mmSMC_IND_ACCESS_CNTL);
    rad_wr(g_r, mmSMC_IND_ACCESS_CNTL, on ? v | AUTO_INCREMENT_IND_11 : v & ~AUTO_INCREMENT_IND_11);
}
uint32_t pol_smc_rd(uint32_t ix) {
    spin_lock(&g_lock);
    rad_wr(g_r, mmSMC_IND_INDEX_11, ix);
    uint32_t v = rad_rd(g_r, mmSMC_IND_DATA_11);
    spin_unlock(&g_lock);
    return v;
}
void pol_smc_wr(uint32_t ix, uint32_t v) {
    spin_lock(&g_lock);
    rad_wr(g_r, mmSMC_IND_INDEX_11, ix);
    rad_wr(g_r, mmSMC_IND_DATA_11, v);
    spin_unlock(&g_lock);
}
void pol_smc_field(uint32_t ix, uint32_t mask, uint32_t v) { pol_smc_wr(ix, (pol_smc_rd(ix) & ~mask) | (v & mask)); }

/* smu7_set_smc_sram_address */
static int ram_at(uint32_t addr) {
    if ((addr & 3) || addr + 3 >= POL_SMC_RAM_END) return -1;
    rad_wr(g_r, mmSMC_IND_INDEX_11, addr);
    auto_inc(0);
    return 0;
}
int pol_smc_ram_rd(uint32_t addr, uint32_t* v) {
    *v = 0;
    spin_lock(&g_lock);
    int rc = ram_at(addr);
    if (rc == 0) *v = rad_rd(g_r, mmSMC_IND_DATA_11);
    spin_unlock(&g_lock);
    return rc;
}
int pol_smc_ram_wr(uint32_t addr, uint32_t v) {
    spin_lock(&g_lock);
    int rc = ram_at(addr);
    if (rc == 0) rad_wr(g_r, mmSMC_IND_DATA_11, v);
    spin_unlock(&g_lock);
    return rc;
}
/* smu7_copy_bytes_to_smc: the SMC is big-endian - a dword's first byte its most significant */
int pol_smc_copy(uint32_t addr, const void* src, uint32_t n) {
    const uint8_t* s = (const uint8_t*)src;
    if ((addr & 3) || addr + n >= POL_SMC_RAM_END) return -1;
    for (; n >= 4; n -= 4, s += 4, addr += 4)
        if (pol_smc_ram_wr(addr, (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | s[3]) != 0) return -1;
    if (n) {                                    /* (the rest: into the dword's top bytes, the others kept) */
        uint32_t old, d = 0, shift = 8 * (4 - n);
        if (pol_smc_ram_rd(addr, &old) != 0) return -1;
        for (uint32_t i = 0; i < n; i++) d = d << 8 | s[i];
        d = d << shift | (old & ((1u << shift) - 1));
        return pol_smc_ram_wr(addr, d);
    }
    return 0;
}

int pol_smc_running(void) {
    return !(pol_smc_rd(ixSMC_SYSCON_CLOCK_CNTL_0) & CK_DISABLE) && pol_smc_rd(ixSMC_PC_C) >= 0x20100;
}

/* PHM_WAIT_*: 0 once (reg & mask) == want (or != want), -1 after 200 ms */
static int wait_mmio(uint32_t reg, uint32_t mask, uint32_t want, int unequal) {
    uint64_t end = timer_counter() + (uint64_t)TIMEOUT_US * 1000u;
    for (;;) {
        uint32_t v = rad_rd(g_r, reg) & mask;
        if (unequal ? v != want : v == want) return 0;
        if (timer_counter() >= end) return -1;
        __asm__ volatile("pause");
    }
}
int pol_smc_wait(uint32_t ix, uint32_t mask, uint32_t want, int unequal) {
    uint64_t end = timer_counter() + (uint64_t)TIMEOUT_US * 1000u;
    for (;;) {
        uint32_t v = pol_smc_rd(ix) & mask;
        if (unequal ? v != want : v == want) return 0;
        if (timer_counter() >= end) return -1;
        __asm__ volatile("pause");
    }
}

/* smu7_send_msg_to_smc: the last answer awaited, then this one */
static int send(uint16_t msg, int with_arg, uint32_t arg, uint32_t* out) {
    if (wait_mmio(mmSMC_RESP_0, 0xFFFF, 0, 1) != 0) return -1;
    if (with_arg) rad_wr(g_r, mmSMC_MSG_ARG_0, arg);
    rad_wr(g_r, mmSMC_RESP_0, 0);
    rad_wr(g_r, mmSMC_MESSAGE_0, msg);
    g_msgs++;
    if (wait_mmio(mmSMC_RESP_0, 0xFFFF, 0, 1) != 0) return -1;
    uint32_t resp = rad_rd(g_r, mmSMC_RESP_0) & 0xFFFF;
    if (out) *out = rad_rd(g_r, mmSMC_MSG_ARG_0);
    return resp == 1 ? 0 : (int)resp;
}
int pol_smc_msg(uint16_t msg) {
    spin_lock(&g_lock);
    int r = send(msg, 0, 0, NULL);
    spin_unlock(&g_lock);
    return r;
}
int pol_smc_msg_arg(uint16_t msg, uint32_t arg) {
    spin_lock(&g_lock);
    int r = send(msg, 1, arg, NULL);
    spin_unlock(&g_lock);
    return r;
}
int pol_smc_query(uint16_t msg, int with_arg, uint32_t arg, uint32_t* out) {
    spin_lock(&g_lock);
    int r = send(msg, with_arg, arg, out);
    spin_unlock(&g_lock);
    return r;
}
uint32_t pol_smc_msgs(void) { return g_msgs; }

/* the image to load (smu7_upload_smu_firmware_image, amdgpu_cgs_get_firmware_info):
 * its microcode and size, or NULL if its header is not an SMC one */
static const uint8_t* image(int hard_key, int kicker, uint32_t* size, uint32_t* ver, const char** file) {
    const uint8_t *b, *e;
    if (!hard_key) { b = pol_fw_smc_sk; e = pol_fw_smc_sk_end; *file = "polaris10_smc_sk.bin"; }
    else if (kicker) { b = pol_fw_smc_k; e = pol_fw_smc_k_end; *file = "polaris10_k_smc.bin"; }
    else { b = pol_fw_smc; e = pol_fw_smc_end; *file = "polaris10_smc.bin"; }
    uint32_t len = (uint32_t)(e - b);
    if (len < 36) return NULL;
    /* (common_firmware_header: size, header size, version, IP version, ucode version, size, offset; smc_firmware_header_v1_0: the start) */
    uint32_t n = le32(b + 20), off = le32(b + 24), start = le32(b + 32);
    if (le32(b) != len || b[8] != 1 || off > len || n > len - off || (n & 3) || n > SMC_SIZE || start != 0x20000) return NULL;
    *size = n;
    *ver = le32(b + 16);
    return b + off;
}
/* smu7_upload_smc_firmware_data: at 0x20000, the index auto-incrementing */
static void upload(const uint8_t* src, uint32_t n) {
    rad_wr(g_r, mmSMC_IND_INDEX_11, 0x20000);
    auto_inc(1);
    for (uint32_t i = 0; i < n; i += 4) rad_wr(g_r, mmSMC_IND_DATA_11, le32(src + i));
    auto_inc(0);
}

static int fail(char* why, int cap, const char* m) { kstrlcpy(why, m, (size_t)cap); return -1; }

int pol_smc_start(int kicker, pol_smc_t* s, char* why, int cap) {
    memset(s, 0, sizeof(*s));
    if (!pol_smc_running()) {
        uint32_t fw = pol_smc_rd(ixSMU_FIRMWARE);
        s->protected_mode = (fw & SMU_MODE) != 0;
        s->hard_key = (fw & SMU_SEL) != 0;
        s->kicker = s->hard_key && kicker;
        uint32_t n, ver;
        const uint8_t* img = image(s->hard_key, kicker, &n, &ver, &s->file);
        if (!img) return fail(why, cap, "the SMC firmware image's header is broken");
        if (!s->protected_mode) {
            /* polaris10_start_smu_in_non_protection_mode */
            if (pol_smc_wait(ixRCU_UC_EVENTS, BOOT_SEQ_DONE, 0, 1) != 0) return fail(why, cap, "the SMC's boot sequence did not finish");
            pol_smc_wr(ixFIRMWARE_FLAGS, 0);
            pol_smc_field(ixSMC_SYSCON_RESET_CNTL, RST_REG, RST_REG);
            upload(img, n);
            static const uint8_t jump[4] = { 0xE0, 0x00, 0x80, 0x40 };   /* (smu7_program_jump_on_start) */
            pol_smc_copy(0, jump, 4);
            pol_smc_field(ixSMC_SYSCON_CLOCK_CNTL_0, CK_DISABLE, 0);
            pol_smc_field(ixSMC_SYSCON_RESET_CNTL, RST_REG, 0);
            if (pol_smc_wait(ixFIRMWARE_FLAGS, FW_INTERRUPTS_ENABLED, FW_INTERRUPTS_ENABLED, 0) != 0)
                return fail(why, cap, "the SMC firmware did not start (non-protected mode)");
        } else {
            /* polaris10_start_smu_in_protection_mode: the boot ROM checks the image, then it is restarted */
            pol_smc_field(ixSMC_SYSCON_RESET_CNTL, RST_REG, RST_REG);
            upload(img, n);
            pol_smc_wr(ixSMU_STATUS, 0);
            pol_smc_field(ixSMC_SYSCON_CLOCK_CNTL_0, CK_DISABLE, 0);
            pol_smc_field(ixSMC_SYSCON_RESET_CNTL, RST_REG, 0);
            if (pol_smc_wait(ixRCU_UC_EVENTS, RCU_INTERRUPTS_ENABLED, RCU_INTERRUPTS_ENABLED, 0) != 0)
                return fail(why, cap, "the SMC's boot ROM did not come up (protected mode)");
            rad_wr(g_r, mmSMC_MSG_ARG_0, 0x20000);              /* (smu7_send_msg_to_smc_offset) */
            rad_wr(g_r, mmSMC_MESSAGE_0, PPSMC_MSG_Test);
            g_msgs++;
            wait_mmio(mmSMC_RESP_0, 0xFFFF, 0, 1);
            if (pol_smc_wait(ixSMU_STATUS, SMU_DONE, 0, 1) != 0) return fail(why, cap, "the SMC's boot ROM did not finish checking the firmware");
            if (!(pol_smc_rd(ixSMU_STATUS) & SMU_PASS)) return fail(why, cap, "the SMC's boot ROM refused the firmware");
            pol_smc_wr(ixFIRMWARE_FLAGS, 0);
            pol_smc_field(ixSMC_SYSCON_RESET_CNTL, RST_REG, RST_REG);
            pol_smc_field(ixSMC_SYSCON_RESET_CNTL, RST_REG, 0);
            if (pol_smc_wait(ixFIRMWARE_FLAGS, FW_INTERRUPTS_ENABLED, FW_INTERRUPTS_ENABLED, 0) != 0)
                return fail(why, cap, "the SMC firmware did not start (protected mode)");
        }
        s->loaded = 1;
    }
    /* the header (polaris10_process_firmware_header) */
    uint32_t h = SMU7_FIRMWARE_HEADER_LOCATION, v;
#define HDR(field, dst) do { if (pol_smc_ram_rd(h + offsetof(SMU74_Firmware_Header, field), &v) != 0) return fail(why, cap, "the SMC firmware's header is unreadable"); dst = v; } while (0)
    HDR(Version, s->version);
    HDR(SoftRegisters, s->soft_regs);
    HDR(DpmTable, s->dpm_table);
    HDR(FanTable, s->fan_table);
    HDR(mcArbDramTimingTable, s->arb_table);
    HDR(PmFuseTable, s->pm_fuses);
    HDR(AvfsMeanNSigma, s->avfs_mean_n_sigma);
    HDR(AvfsSclkOffsetTable, s->avfs_sclk_offset);
#undef HDR
    if (s->soft_regs < 0x20000 || s->soft_regs >= POL_SMC_RAM_END || s->dpm_table < 0x20000 ||
        s->dpm_table + sizeof(SMU74_Discrete_DpmTable) >= POL_SMC_RAM_END || s->arb_table < 0x20000 || s->arb_table >= POL_SMC_RAM_END)
        return fail(why, cap, "the SMC firmware's header has its tables out of its RAM");
    kstrlcpy(why, "the SMC firmware is running", (size_t)cap);
    return 0;
}
