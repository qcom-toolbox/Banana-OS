/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Speculative execution: what this processor needs (spec.h). */
#ifdef __x86_64__
#include "spec.h"
#include "kpti.h"
#include "smp.h"
#include "serial.h"
#include "kstring.h"

#define MSR_SPEC_CTRL  0x48u
#define MSR_PRED_CMD   0x49u
#define MSR_ARCH_CAPS  0x10Au
#define MSR_EFER       0xC0000080u
#define MSR_DE_CFG     0xC0011029u      /* (AMD) */
#define CTRL_IBRS      (1ull << 0)
#define CTRL_STIBP     (1ull << 1)
#define CTRL_BHI_DIS_S (1ull << 10)
#define EFER_AIBRSE    (1ull << 21)
#define CFG_LFENCE     (1ull << 1)      /* lfence waits for everything before it */
#define CFG_ZEN2_FP    (1ull << 9)      /* (Zenbleed) */
/* IA32_ARCH_CAPABILITIES */
#define CAP_RDCL_NO    (1ull << 0)      /* no Meltdown, no L1TF */
#define CAP_IBRS_ALL   (1ull << 1)
#define CAP_MDS_NO     (1ull << 5)
#define CAP_TAA_NO     (1ull << 8)
#define CAP_MMIO_NO    (7ull << 13)     /* SBDR_SSDP_NO, FBSDP_NO, PSDP_NO */
#define CAP_FB_CLEAR   (1ull << 17)
#define CAP_BHI_NO     (1ull << 20)
#define CAP_RFDS_CLEAR (1ull << 28)

extern uint8_t spec_thunks[], spec_thunks_end[], spec_rd_at[], spec_wr_at[], spec_msr_none[];
void spec_fill_returns(void);

static uint64_t g_ctrl;                 /* what each core's SPEC_CTRL is set to (0: left alone) */
static uint64_t g_cfg;                  /* (AMD) bits to set in DE_CFG */
static uint8_t  g_auto_ibrs, g_ibpb, g_fill;
static char     g_line[6][112];
static const char* const g_name[6] = { "meltdown", "spectre_v1", "spectre_v2", "mds", "l1tf", "spec_store_bypass" };

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

uintptr_t spec_msr_fault(uintptr_t ip) {
    return ip == (uintptr_t)spec_rd_at || ip == (uintptr_t)spec_wr_at ? (uintptr_t)spec_msr_none : 0;
}

/* a plain jump (jmp *reg) over each thunk: the boot core alone runs, the
 * kernel's code is still written */
static void plain_thunks(void) {
    int n = (int)((spec_thunks_end - spec_thunks) / 32);
    for (int r = 0; r < n; r++) {
        if (r == 4) continue;
        uint8_t* t = spec_thunks + r * 32;
        int k = 0;
        if (r >= 8) t[k++] = 0x41;
        t[k++] = 0xFF;
        t[k++] = (uint8_t)(0xE0 | (r & 7));
        while (k < 8) t[k++] = 0xCC;
    }
    uint32_t r[4];
    cpuid(0, 0, r);                     /* (what was read ahead of the old code goes) */
}

static void set_bits(uint32_t msr, uint64_t bits) {
    uint64_t v;
    if (bits && spec_rdmsr(msr, &v) == 0 && (v & bits) != bits) spec_wrmsr(msr, v | bits);
}

void spec_core(void) {
    set_bits(MSR_DE_CFG, g_cfg);
    if (g_auto_ibrs) set_bits(MSR_EFER, EFER_AIBRSE);
    if (g_ctrl) spec_wrmsr(MSR_SPEC_CTRL, g_ctrl);
}

void spec_switch(void) {
    if (g_ibpb) spec_wrmsr(MSR_PRED_CMD, 1);
    if (g_fill) spec_fill_returns();
}

int spec_report(int k, const char** name, const char** text) {
    if (k < 0 || k >= 6) return 0;
    *name = g_name[k];
    *text = g_line[k];
    return 1;
}

static void say(int k, const char* text) { kstrlcpy(g_line[k], text, sizeof(g_line[k])); }

void spec_boot(const char* cmdline) {
    uint32_t r[4], l1[4], l7[4] = { 0, 0, 0, 0 }, l72[4] = { 0, 0, 0, 0 }, x8[4] = { 0, 0, 0, 0 }, x21[4] = { 0, 0, 0, 0 };
    cpuid(0, 0, r);
    uint32_t top = r[0];
    char v[13];
    memcpy(v, &r[1], 4); memcpy(v + 4, &r[3], 4); memcpy(v + 8, &r[2], 4); v[12] = 0;
    int intel = !strcmp(v, "GenuineIntel"), amd = !strcmp(v, "AuthenticAMD") || !strcmp(v, "HygonGenuine");
    cpuid(1, 0, l1);
    int family = (int)(l1[0] >> 8 & 15), model = (int)(l1[0] >> 4 & 15);
    if (family == 15) family += (int)(l1[0] >> 20 & 255);
    if (family >= 15 || family == 6) model |= (int)(l1[0] >> 12 & 0xF0);
    int vm = (int)(l1[2] >> 31);
    if (top >= 7) {
        cpuid(7, 0, l7);
        if (l7[0] >= 2) cpuid(7, 2, l72);
    }
    cpuid(0x80000000u, 0, r);
    if (r[0] >= 0x80000008u) cpuid(0x80000008u, 0, x8);
    if (r[0] >= 0x80000021u) cpuid(0x80000021u, 0, x21);
    uint64_t caps = 0;
    if (l7[3] >> 29 & 1) spec_rdmsr(MSR_ARCH_CAPS, &caps);

    /* the first Atoms (Bonnell, Saltwell) run nothing ahead of time */
    int in_order = intel && family == 6 && (model == 0x1C || model == 0x26 || model == 0x27 || model == 0x35 || model == 0x36);
    /* (QEMU without KVM runs nothing ahead at all: it says so, unless told not to - tcg-cpuid=off) */
    int emulated = 0;
    if (vm) { cpuid(0x40000000u, 0, r); emulated = r[1] == 0x54474354u && r[2] == 0x43544743u; }    /* "TCGTCGTCGTCG" */
    int meltdown = !amd && !emulated && !in_order && !(caps & CAP_RDCL_NO);
    int off = strstr(cmdline, "mitigations=off") != NULL;
    int pti = strstr(cmdline, "pti=on") ? 1 : strstr(cmdline, "pti=off") ? 0 : meltdown && !off;

    /* ── indirect jumps ── */
    int has_ctrl = (l7[3] >> 26 & 1) || (x8[1] >> 14 & 1);                 /* SPEC_CTRL is there (IBRS) */
    int ibrs_all = has_ctrl && (caps & CAP_IBRS_ALL);
    int auto_ibrs = amd && (x21[0] >> 8 & 1);
    int thunks = !off && !in_order && !ibrs_all && !auto_ibrs;
    if (!thunks) plain_thunks();
    if (!off) {
        g_ibpb = (uint8_t)((l7[3] >> 26 & 1) || (x8[1] >> 12 & 1));
        g_fill = (uint8_t)!in_order;
        g_auto_ibrs = (uint8_t)auto_ibrs;
        if (ibrs_all) g_ctrl |= CTRL_IBRS;
        if (ibrs_all && !(caps & CAP_BHI_NO) && (l72[3] >> 4 & 1)) g_ctrl |= CTRL_BHI_DIS_S;
        /* the other thread of the core: kept apart where that costs little */
        if ((ibrs_all && (l7[3] >> 27 & 1)) || (amd && (x8[1] >> 15 & 1) && (x8[1] >> 17 & 1))) g_ctrl |= CTRL_STIBP;
        if (amd && family >= 0x10 && !(x21[0] >> 2 & 1)) g_cfg |= CFG_LFENCE;
        if (amd && family == 0x17 && !vm && ((model >= 0x30 && model <= 0x4F) || (model >= 0x60 && model <= 0x7F) ||
                                             model == 0x90 || model == 0x91 || (model >= 0xA0 && model <= 0xAF))) g_cfg |= CFG_ZEN2_FP;
    }

    /* ── the processor's buffers ── */
    int rtm = (int)(l7[1] >> 11 & 1);
    int clear_i = intel && (l7[3] >> 10 & 1);                               /* MD_CLEAR: VERW empties them */
    int stale_i = intel && !in_order && !emulated && (!(caps & CAP_MDS_NO) || (rtm && !(caps & CAP_TAA_NO)) || (caps & CAP_RFDS_CLEAR) ||
                                         ((caps & CAP_FB_CLEAR) && (caps & CAP_MMIO_NO) != CAP_MMIO_NO));
    int clear_a = amd && (x21[0] >> 5 & 1);                                 /* (AMD: TSA) */
    int stale_a = clear_a && !((x21[2] >> 1 & 1) && (x21[2] >> 2 & 1));
    int verw = !off && ((stale_i && clear_i) || stale_a);

    kpti_init(pti, verw);
    pti = kpti_on();
    spec_core();

    int smt = (l1[3] >> 28 & 1) && (l1[1] >> 16 & 255) > 1;
    say(0, pti ? "Mitigation: PTI" : meltdown ? "Vulnerable" : "Not affected");
    say(1, in_order ? "Not affected" : "Mitigation: usercopy barriers and masked indexes");
    if (in_order) say(2, "Not affected");
    else if (off) say(2, "Vulnerable");
    else ksnprintf(g_line[2], sizeof(g_line[2]), "Mitigation: %s%s%s; RSB filling", ibrs_all ? "Enhanced IBRS" : auto_ibrs ? "Automatic IBRS" : "Retpolines",
                   g_ibpb ? "; IBPB: conditional" : "; no IBPB", g_ctrl & CTRL_STIBP ? "; STIBP: always-on" : "");
    if (!stale_i && !stale_a) say(3, "Not affected");
    else if (!verw) say(3, off || clear_i ? "Vulnerable" : "Vulnerable: no microcode");
    else ksnprintf(g_line[3], sizeof(g_line[3]), "Mitigation: Clear CPU buffers; SMT %s", smt ? "vulnerable" : "disabled");
    say(4, meltdown ? "Mitigation: PTE Inversion" : "Not affected");
    say(5, in_order ? "Not affected" : "Vulnerable");
    klog("spec: kernel out of programs' page tables: %s; indirect jumps: %s%s; buffers emptied: %s\n", pti ? "yes" : meltdown ? "NO" : "not needed",
         off ? "as they are" : ibrs_all || auto_ibrs ? "IBRS" : thunks ? "thunks" : "not predicted", g_ibpb ? " + IBPB" : "",
         verw ? "yes" : stale_i || stale_a ? "NO" : "not needed");
}

#else
typedef int spec_is_64_bit_only;
#endif
