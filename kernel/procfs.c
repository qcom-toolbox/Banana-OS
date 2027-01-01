/* SPDX-License-Identifier: GPL-3.0-or-later */
/* /proc as Linux has it, made at each read, and /sys/devices/system/cpu.
 *
 * Programs ported from Linux, and libraries in Java, ask the system the
 * Linux way: OSHI (Minecraft's F3 screen: "CPU: 8x Intel(R) Core(TM) ..."),
 * Java's OperatingSystemMXBean, top / htop / free / uptime / neofetch, ps.
 * /proc is made of text written when it is opened (kernel/app.c: a
 * descriptor of its own, KF_MEM), never a file of fs/fs.c - only the
 * empty folder is, so that `cd /proc` and Files find it - and so never on
 * the disk. /sys/devices/system/cpu is real files, written at the start
 * (what it says does not change while the system runs). */
#include "procfs.h"
#include "spec.h"
#include "random.h"
#include "app.h"
#include "fs.h"
#include "fsdisk.h"
#include "kstring.h"
#include "kheap.h"
#include "sysinfo.h"
#include "smp.h"
#include "timer.h"
#include "task.h"
#include "meminfo.h"
#include "zswap.h"
#include "hostname.h"
#include "volume.h"
#include "rtc.h"
#include "io.h"
#include "idt.h"
#include "kwork.h"
#include "../net/netlock.h"
#include "../net/net.h"
#include "../net/tcp.h"
#include "kunix.h"
void app_sock_here(uint64_t* rd, uint64_t* wrn);
#include "numa.h"
#include "msi.h"
#include "lockstat.h"
#include "sysload.h"
#include "devices.h"
#include "diskpart.h"
#include "filesinfo.h"
#include "sysconf.h"
#include "users.h"
#include "../gui/font.h"
#include "pci.h"
#include "passwd.h"
#include "hwproc.h"
#include "ipc.h"
#include "netctl.h"
#include "clockctl.h"
#include "diskctl.h"
#include "hwctl.h"
#include "setupctl.h"
#include "deskctl.h"
#include "powerctl.h"
#include "usb.h"
#include "../usb/uvc.h"
#include "../drivers/audio.h"
#include "../gpu/gpu.h"
#include "../usb/usbcore.h"
#include "sysinstall.h"
#include "browser.h"
#include "../build/build_info.h"

#define USER_HZ 100                 /* (Linux's clock ticks in /proc: 1/100 s) */
#define PROC_MAX 128

static void cpuid2(uint32_t leaf, uint32_t sub, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

/* ── a growing text ── */
typedef struct { char* b; uint32_t n, cap; int oom; } sb_t;
static void sb_add(sb_t* s, const char* t, uint32_t len) {
    if (s->oom) return;
    if (s->n + len + 1 > s->cap) {
        uint32_t nc = s->cap ? s->cap : 512;
        while (s->n + len + 1 > nc) nc *= 2;
        char* nb = (char*)kmalloc(nc);
        if (!nb) { s->oom = 1; return; }
        if (s->b) { memcpy(nb, s->b, s->n); kfree(s->b); }
        s->b = nb;
        s->cap = nc;
    }
    memcpy(s->b + s->n, t, len);
    s->n += len;
    s->b[s->n] = 0;
}
static void sb_puts(sb_t* s, const char* t) { sb_add(s, t, (uint32_t)strlen(t)); }
#define sb_printf(s, ...) do { char _l[512]; int _k = ksnprintf(_l, sizeof(_l), __VA_ARGS__); \
                                sb_add((s), _l, (uint32_t)(_k < 0 ? 0 : _k >= (int)sizeof(_l) ? (int)sizeof(_l) - 1 : _k)); } while (0)

/* ── the processor ── */
typedef struct { uint8_t reg, bit; const char* name; } flag_t;
enum { L1D, L1C, L7B, L7C, L7D, X1D, X1C };
static const flag_t g_flags[] = {
    { L1D, 0, "fpu" }, { L1D, 1, "vme" }, { L1D, 2, "de" }, { L1D, 3, "pse" }, { L1D, 4, "tsc" }, { L1D, 5, "msr" },
    { L1D, 6, "pae" }, { L1D, 7, "mce" }, { L1D, 8, "cx8" }, { L1D, 9, "apic" }, { L1D, 11, "sep" }, { L1D, 12, "mtrr" },
    { L1D, 13, "pge" }, { L1D, 14, "mca" }, { L1D, 15, "cmov" }, { L1D, 16, "pat" }, { L1D, 17, "pse36" },
    { L1D, 19, "clflush" }, { L1D, 23, "mmx" }, { L1D, 24, "fxsr" }, { L1D, 25, "sse" }, { L1D, 26, "sse2" },
    { L1D, 27, "ss" }, { L1D, 28, "ht" },
    { X1D, 11, "syscall" }, { X1D, 20, "nx" }, { X1D, 22, "mmxext" }, { X1D, 26, "pdpe1gb" }, { X1D, 27, "rdtscp" },
    { X1D, 29, "lm" },
    { L1C, 0, "pni" }, { L1C, 1, "pclmulqdq" }, { L1C, 3, "monitor" }, { L1C, 5, "vmx" }, { L1C, 9, "ssse3" },
    { L1C, 12, "fma" }, { L1C, 13, "cx16" }, { L1C, 19, "sse4_1" }, { L1C, 20, "sse4_2" }, { L1C, 21, "x2apic" },
    { L1C, 22, "movbe" }, { L1C, 23, "popcnt" }, { L1C, 25, "aes" }, { L1C, 26, "xsave" }, { L1C, 28, "avx" },
    { L1C, 29, "f16c" }, { L1C, 30, "rdrand" }, { L1C, 31, "hypervisor" },
    { X1C, 0, "lahf_lm" }, { X1C, 2, "svm" }, { X1C, 5, "abm" }, { X1C, 6, "sse4a" }, { X1C, 8, "3dnowprefetch" },
    { X1C, 16, "fma4" },
    { L7B, 0, "fsgsbase" }, { L7B, 3, "bmi1" }, { L7B, 5, "avx2" }, { L7B, 7, "smep" }, { L7B, 8, "bmi2" },
    { L7B, 9, "erms" }, { L7B, 10, "invpcid" }, { L7B, 16, "avx512f" }, { L7B, 17, "avx512dq" }, { L7B, 18, "rdseed" },
    { L7B, 19, "adx" }, { L7B, 20, "smap" }, { L7B, 23, "clflushopt" }, { L7B, 24, "clwb" }, { L7B, 28, "avx512cd" },
    { L7B, 29, "sha_ni" }, { L7B, 30, "avx512bw" }, { L7B, 31, "avx512vl" },
    { L7C, 1, "avx512vbmi" }, { L7C, 8, "gfni" }, { L7C, 9, "vaes" }, { L7C, 10, "vpclmulqdq" }, { L7C, 22, "rdpid" },
    { L7D, 4, "fsrm" },
};

static char g_cpu_flags[900];
static uint32_t g_max_basic, g_mhz;

/* the speed in MHz: as the name says ("@ 3.20GHz"), as cpuid leaf 0x16 says,
 * or measured (to 100 MHz) */
static uint32_t cpu_mhz(const char* brand) {
    const char* at = strstr(brand, "@ ");
    if (at) {
        const char* s = at + 2;
        uint32_t whole = 0, frac = 0, div = 1;
        while (*s >= '0' && *s <= '9') whole = whole * 10 + (uint32_t)(*s++ - '0');
        if (*s == '.') for (s++; *s >= '0' && *s <= '9' && div < 1000; s++) { frac = frac * 10 + (uint32_t)(*s - '0'); div *= 10; }
        if (!strncmp(s, "GHz", 3) && whole < 20) return whole * 1000 + frac * 1000 / div;
        if (!strncmp(s, "MHz", 3) && whole) return whole;
    }
    if (g_max_basic >= 0x16) {
        uint32_t r[4];
        cpuid2(0x16, 0, r);
        if ((r[0] & 0xFFFF) >= 100) return r[0] & 0xFFFF;
    }
    uint32_t t0 = timer_ms();
    while (timer_ms() == t0) __asm__ volatile("pause");
    uint64_t c0 = rdtsc();
    uint32_t t1 = timer_ms();
    while (timer_ms() - t1 < 50) __asm__ volatile("pause");
    uint64_t mhz = (rdtsc() - c0) / 50000u;
    return (uint32_t)((mhz + 50) / 100 * 100);
}

static int ncpu(void) { int n = cpu_count(); return n < 1 ? 1 : n > SMP_MAX_CPUS ? SMP_MAX_CPUS : n; }
static const char* cpu_name(void) { const sysinfo_t* si = sysinfo_get(); return si->cpu_brand[0] ? si->cpu_brand : si->cpu_vendor; }

/* the processors that share cpu i's core (what 0) or package (what 1): "0,1" */
static void cpu_list(int i, int what, char* out, int cap) {
    const cpu_topo_t* t = cpu_topo(i);
    out[0] = 0;
    for (int k = 0; k < ncpu(); k++) {
        const cpu_topo_t* o = cpu_topo(k);
        if (what == 0 ? o->phys != t->phys || o->pkg != t->pkg : o->pkg != t->pkg) continue;
        char n[8];
        ksnprintf(n, sizeof(n), out[0] ? ",%d" : "%d", k);
        kstrlcat(out, n, (size_t)cap);
    }
    if (!out[0]) ksnprintf(out, (size_t)cap, "%d", i);
}
/* the same, as Linux's hex mask: 32 CPUs a group, the highest first
 * ("00000003"; lscpu builds its topology from these) */
static void cpu_mask(int i, int what, char* out, int cap) {
    const cpu_topo_t* t = cpu_topo(i);
    int n = ncpu(), groups = (n + 31) / 32;
    out[0] = 0;
    for (int g = groups - 1; g >= 0; g--) {
        uint32_t m = 0;
        for (int k = g * 32; k < n && k < g * 32 + 32; k++) {
            const cpu_topo_t* o = cpu_topo(k);
            if (what == 0 ? o->phys != t->phys || o->pkg != t->pkg : o->pkg != t->pkg) continue;
            m |= 1u << (k - g * 32);
        }
        if (!g && !m && i < 32) m = 1u << i;
        char w[12];
        ksnprintf(w, sizeof(w), out[0] ? ",%08x" : "%08x", m);
        kstrlcat(out, w, (size_t)cap);
    }
}
/* threads in cpu i's package, and its cores */
static void pkg_counts(int i, int* threads, int* cores) {
    const cpu_topo_t* t = cpu_topo(i);
    int th = 0, co = 0;
    for (int k = 0; k < ncpu(); k++) {
        const cpu_topo_t* o = cpu_topo(k);
        if (o->pkg != t->pkg) continue;
        th++;
        int first = 1;
        for (int j = 0; j < k; j++) if (cpu_topo(j)->pkg == t->pkg && cpu_topo(j)->phys == o->phys) { first = 0; break; }
        co += first;
    }
    *threads = th ? th : 1;
    *cores = co ? co : 1;
}

static void gen_cpuinfo(sb_t* s) {
    const sysinfo_t* si = sysinfo_get();
    for (int i = 0; i < ncpu(); i++) {
        const cpu_topo_t* t = cpu_topo(i);
        int th, co;
        pkg_counts(i, &th, &co);
        sb_printf(s, "processor\t: %d\nvendor_id\t: %s\ncpu family\t: %u\nmodel\t\t: %u\nmodel name\t: %s\nstepping\t: %u\n",
                  i, si->cpu_vendor, si->cpu_family, si->cpu_model, cpu_name(), si->cpu_stepping);
        sb_printf(s, "cpu MHz\t\t: %u.000\nphysical id\t: %u\nsiblings\t: %d\ncore id\t\t: %u\ncpu cores\t: %d\napicid\t\t: %u\n",
                  g_mhz, t->pkg, th, t->core, co, t->apic);
        sb_printf(s, "fpu\t\t: yes\nfpu_exception\t: yes\ncpuid level\t: %u\nwp\t\t: yes\n", g_max_basic);
        sb_puts(s, "flags\t\t: ");
        sb_puts(s, g_cpu_flags);
        sb_printf(s, "\nbogomips\t: %u.00\nclflush size\t: 64\ncache_alignment\t: 64\naddress sizes\t: 39 bits physical, 48 bits virtual\n\n",
                  g_mhz * 2);
    }
}

/* ── memory, time, load ── */
static void gen_meminfo(sb_t* s) {
    meminfo_t m;
    meminfo_get(&m);
    uint32_t avail = m.avail_kb > m.total_kb ? m.total_kb : m.avail_kb;
    sb_printf(s, "MemTotal:       %8u kB\nMemFree:        %8u kB\nMemAvailable:   %8u kB\n", m.total_kb, m.free_kb, avail);
    sb_printf(s, "Buffers:        %8u kB\nCached:         %8u kB\nSwapCached:     %8u kB\n", 0u, m.cached_kb, 0u);
    sb_printf(s, "Active:         %8u kB\nInactive:       %8u kB\n", m.used_kb - m.cached_kb, m.cached_kb);
    sb_printf(s, "SwapTotal:      %8u kB\nSwapFree:       %8u kB\nShmem:          %8u kB\n", 0u, 0u, 0u);
    sb_printf(s, "Slab:           %8u kB\nSReclaimable:   %8u kB\nKernelStack:    %8u kB\n", m.kernel_kb, 0u, 0u);
    sb_printf(s, "CommitLimit:    %8u kB\nCommitted_AS:   %8u kB\n", m.total_kb, m.used_kb);
    /* Banana OS's own, for free (apps/procps): the file data, the machine's
     * RAM, the largest free block, and the compressed swap (kernel/zswap.c) */
    sb_printf(s, "Files:          %8u kB\nInstalled:      %8u kB\nLargestFree:    %8u kB\n",
              m.files_kb, m.installed_kb, m.largest_kb);
    zswap_stats_t z;
    zswap_stats(&z);
    sb_printf(s, "Zswapped:       %8llu kB\nZswap:          %8llu kB\nSwapDisk:       %8llu kB\nSwapDiskTotal:  %8llu kB\nZswapOn:        %8d\n",
              (unsigned long long)z.pages * 4u, (unsigned long long)(z.bytes >> 10),
              (unsigned long long)z.disk_pages * 4u, (unsigned long long)(zswap_disk_bytes() >> 10), zswap_enabled() ? 1 : 0);
}

/* processor time in ticks: each core's busy time, the rest idle */
static void core_ticks(int c, uint64_t* busy, uint64_t* idle) {
    uint64_t up = timer_ms();
    uint64_t b = task_core_busy_ms(c);
    if (b > up) b = up;
    *busy = b / (1000 / USER_HZ);
    *idle = (up - b) / (1000 / USER_HZ);
}

static void gen_stat(sb_t* s, const procfs_proc_t* ps, int np) {
    uint64_t tb = 0, ti = 0;
    for (int c = 0; c < ncpu(); c++) { uint64_t b, i; core_ticks(c, &b, &i); tb += b; ti += i; }
    sb_printf(s, "cpu  %llu 0 0 %llu 0 0 0 0 0 0\n", (unsigned long long)tb, (unsigned long long)ti);
    for (int c = 0; c < ncpu(); c++) {
        uint64_t b, i;
        core_ticks(c, &b, &i);
        sb_printf(s, "cpu%d %llu 0 0 %llu 0 0 0 0 0 0\n", c, (unsigned long long)b, (unsigned long long)i);
    }
    int running = 0, last = 0;
    for (int k = 0; k < np; k++) { if (ps[k].i.state == 'R') running++; if (ps[k].i.pid > last) last = ps[k].i.pid; }
    uint64_t intr = 0;
    for (int c = 0; c < ncpu(); c++)
        for (int l = 0; l < IRQ_STAT_N; l++) { uint32_t n; uint64_t ns; irq_stat(c, l, &n, &ns); intr += n; }
    sb_printf(s, "intr %llu\nctxt %llu\nbtime %u\nprocesses %d\nprocs_running %d\nprocs_blocked 0\nap_home %llu\n",
              (unsigned long long)intr, (unsigned long long)task_ctxt_switches(),
              rtc_now_utc() - timer_ms() / 1000u, last, running ? running : 1,
              (unsigned long long)task_ap_home_count());
    /* kernel work shared out (kernel/kwork.c): jobs, items on the caller's
     * core, items on the others */
    uint64_t kj, kh, ka;
    kwork_counts(&kj, &kh, &ka);
    sb_printf(s, "kwork %llu %llu %llu\n", (unsigned long long)kj, (unsigned long long)kh, (unsigned long long)ka);
    /* the network stack off the boot core (net/netlock.h): the boot core
     * waited for its lock, another core found it taken (went home); socket
     * reads and writes done on the app's core; frames queued for netd */
    {
        uint64_t w0, busy, yl, sr, sw, tq, td;
        net_lock_stats(&w0, &busy, &yl);
        net_txq_stats(&tq, &td);
#ifdef __x86_64__
        app_sock_here(&sr, &sw);
#else
        sr = sw = 0;
#endif
        {
            uint64_t hr = 0, hf = 0, hb = 0, hs = 0;
            net_here_stats(&hr, &hf, &hb, &hs);
            /* the network's bottom halves on other cores: runs, frames, lock busy (netd did it), frames sent there */
            sb_printf(s, "netrx %llu %llu %llu %llu\n", (unsigned long long)hr, (unsigned long long)hf,
                      (unsigned long long)hb, (unsigned long long)hs);
        }
        sb_printf(s, "netlock %llu %llu %llu %llu %llu %llu %llu\n", (unsigned long long)w0, (unsigned long long)busy, (unsigned long long)yl,
                  (unsigned long long)sr, (unsigned long long)sw, (unsigned long long)tq, (unsigned long long)td);
    }
}

/* as Linux's: a column per core; the time in handlers (us) after the name */
static void gen_interrupts(sb_t* s) {
    sb_printf(s, "    ");
    for (int c = 0; c < ncpu(); c++) sb_printf(s, "       CPU%-3d", c);
    sb_printf(s, "\n");
    for (int l = 0; l < IRQ_STAT_N; l++) {
        uint32_t n[SMP_MAX_CPUS];
        uint64_t ns = 0, any = 0;
        for (int c = 0; c < ncpu(); c++) { uint64_t x; irq_stat(c, l, &n[c], &x); ns += x; any += n[c]; }
        if (l < 16 && !any && !irq_line_used(l)) continue;
        if (l >= IRQ_STAT_MSI) {
            uint8_t b, d, f;
            const char* nm = msi_info(MSI_IRQ_BASE + l - IRQ_STAT_MSI, &b, &d, &f);
            if (!nm) continue;
            sb_printf(s, "%3d:", MSI_IRQ_BASE + l - IRQ_STAT_MSI);
            for (int c = 0; c < ncpu(); c++) sb_printf(s, " %13u", n[c]);
            sb_printf(s, "   %s %02x:%02x.%x %s, to core %d  (%llu us in handlers)\n",
                      msi_is_msix(MSI_IRQ_BASE + l - IRQ_STAT_MSI) ? "PCI-MSIX" : "PCI-MSI", b, d, f, nm,
                      irq_get_affinity(MSI_IRQ_BASE + l - IRQ_STAT_MSI), (unsigned long long)(ns / 1000u));
            continue;
        }
        if (l < 16) sb_printf(s, "%3d:", l);
        else sb_printf(s, "%s:", l == IRQ_STAT_LOC ? "LOC" : "RES");
        for (int c = 0; c < ncpu(); c++) sb_printf(s, " %13u", n[c]);
        sb_printf(s, "   %s  (%llu us in handlers)\n",
                  l < 16 ? "XT-PIC" : l == IRQ_STAT_LOC ? "Local timer interrupts" : "Rescheduling interrupts",
                  (unsigned long long)(ns / 1000u));
    }
}

static void gen_uptime(sb_t* s) {
    uint32_t ms = timer_ms();
    uint64_t idle = 0;
    for (int c = 0; c < ncpu(); c++) { uint64_t b, i; core_ticks(c, &b, &i); idle += i; }
    sb_printf(s, "%u.%02u %llu.%02llu\n", ms / 1000u, ms / 10u % 100u,
              (unsigned long long)(idle / USER_HZ), (unsigned long long)(idle % USER_HZ));
}

static void gen_loadavg(sb_t* s, const procfs_proc_t* ps, int np) {
    uint32_t la[3];
    task_loadavg(la);
    int running = 0, last = 0;
    for (int k = 0; k < np; k++) { if (ps[k].i.state == 'R') running++; if (ps[k].i.pid > last) last = ps[k].i.pid; }
    sb_printf(s, "%u.%02u %u.%02u %u.%02u %d/%d %d\n", la[0] / 100, la[0] % 100, la[1] / 100, la[1] % 100,
              la[2] / 100, la[2] % 100, running ? running : 1, np, last);
}

static void gen_mounts(sb_t* s) {
    if (fsdisk_is_installed()) sb_printf(s, "/dev/sda2 / %s rw,relatime 0 0\n", fsdisk_fs_type());
    else sb_puts(s, "rootfs / ramfs rw 0 0\n");
    sb_puts(s, "proc /proc proc rw,nosuid,nodev,noexec 0 0\n");
    int disk = 1;
    for (int m = 1; m < 64; m++) {
        const char* p = fs_mount_point(m);
        if (!p || !p[0]) continue;
        if (fsdisk_image_mount(m)) {                    /* (the apps that come with the system: tools/mk_sysapps.py) */
            sb_printf(s, "%s %s iso9660 ro,relatime 0 0\n", fsdisk_is_installed() ? "/dev/sda1" : "/dev/sr0", p);
            continue;
        }
        const char* t = volume_fs_name(m);
        sb_printf(s, "/dev/sd%c1 %s %s rw,relatime 0 0\n", 'a' + (disk++ % 26), p, t[0] ? t : "vfat");
    }
}

/* ── a process ── */
static const procfs_proc_t* find_proc(const procfs_proc_t* ps, int np, int pid) {
    for (int k = 0; k < np; k++) if (ps[k].i.pid == pid) return &ps[k];
    return NULL;
}
static char state_of(const banana_procinfo_t* i) {
    if (i->state == 'Z') return 'Z';
    if (i->state == 'T') return 'T';
    return i->sched == 'R' || i->sched == 'r' || i->sched == 'A' ? 'R' : 'S';
}
static const char* state_name(char c) {
    return c == 'R' ? "R (running)" : c == 'Z' ? "Z (zombie)" : c == 'T' ? "T (stopped)" : "S (sleeping)";
}
static int tty_nr(const banana_procinfo_t* i) { return i->tty >= 0 && i->tty < 0x100 ? (136 << 8) | i->tty : 0; }

static void gen_pid_stat(sb_t* s, const procfs_proc_t* p) {
    const banana_procinfo_t* i = &p->i;
    unsigned long long ut = i->cpu_ms / (1000 / USER_HZ), st = i->start_ms / (1000 / USER_HZ);
    unsigned long long kt = p->kids_us / (1000000 / USER_HZ);
    sb_printf(s, "%d (%s) %c %d %d %d %d %d 4194304 0 0 0 0 %llu 0 %llu 0 %d %d %u 0 %llu %llu %llu ",
              i->pid, i->name, state_of(i), i->ppid, i->pgid, i->sid, tty_nr(i), i->tpgid,
              ut, kt, 20 + p->nice, p->nice, i->threads, st, i->mem, i->mem / 4096);
    sb_puts(s, "18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n");
}
static void gen_pid_limits(sb_t* s, int pid) {
    static const char* const name[][2] = {
        { "cpu time", "seconds" }, { "file size", "bytes" }, { "data size", "bytes" }, { "stack size", "bytes" },
        { "core file size", "bytes" }, { "resident set", "bytes" }, { "processes", "processes" }, { "open files", "files" },
        { "locked memory", "bytes" }, { "address space", "bytes" }, { "file locks", "locks" }, { "pending signals", "signals" },
        { "msgqueue size", "bytes" }, { "nice priority", "" }, { "realtime priority", "" }, { "realtime timeout", "us" } };
    sb_puts(s, "Limit                     Soft Limit           Hard Limit           Units     \n");
    for (int i = 0; i < (int)(sizeof(name) / sizeof(name[0])); i++) {
        uint64_t v[2];
        char c[2][24];
        if (!app_proc_limit(pid, i, v)) return;
        for (int k = 0; k < 2; k++) {
            if (v[k] == ~0ull) kstrlcpy(c[k], "unlimited", sizeof(c[k]));
            else ksnprintf(c[k], sizeof(c[k]), "%llu", (unsigned long long)v[k]);
        }
        sb_printf(s, "Max %-21s %-20s %-20s %-10s\n", name[i][0], c[0], c[1], name[i][1]);
    }
}
static void gen_pid_status(sb_t* s, const procfs_proc_t* p) {
    const banana_procinfo_t* i = &p->i;
    sb_printf(s, "Name:\t%s\nUmask:\t0%u%u%u\nState:\t%s\nTgid:\t%d\nNgid:\t0\nPid:\t%d\nPPid:\t%d\nTracerPid:\t0\n",
              i->name, p->umask >> 6 & 7, p->umask >> 3 & 7, p->umask & 7, state_name(state_of(i)), i->pid, i->pid, i->ppid);
    sb_printf(s, "Uid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\nFDSize:\t256\n",
              p->ruid, p->euid, p->euid, p->euid, p->rgid, p->egid, p->egid, p->egid);
    sb_printf(s, "VmPeak:\t%8llu kB\nVmSize:\t%8llu kB\nVmRSS:\t%8llu kB\nThreads:\t%u\nSigPnd:\t%016llx\n",
              i->mem / 1024, i->mem / 1024, i->mem / 1024, i->threads, i->sigpending);
    sb_printf(s, "SigBlk:\t%016llx\nSigIgn:\t%016llx\nSigCgt:\t%016llx\n",
              (unsigned long long)p->sigblk, (unsigned long long)p->sigign, (unsigned long long)p->sigcgt);
    sb_printf(s, "Confined:\t%d\nCpus_allowed_list:\t0-%d\nvoluntary_ctxt_switches:\t0\nnonvoluntary_ctxt_switches:\t0\n", p->confined, ncpu() - 1);
}

/* ── the paths ── */
static int parse_pid(const char* c, int len) {
    if (len <= 0 || len > 9) return -1;
    int v = 0;
    for (int k = 0; k < len; k++) { if (c[k] < '0' || c[k] > '9') return -1; v = v * 10 + (c[k] - '0'); }
    return v;
}

int procfs_path(const char* path, char* out, int cap) {
    if (!path || !path[0] || cap < 8) return 0;
    char full[FS_PATH_LEN * 2];
    if (path[0] == '/') kstrlcpy(full, path, sizeof(full));
    else {
        fs_cwd_path(full, FS_PATH_LEN);
        if (strncmp(full, "/proc", 5) && strncmp(path, "proc", 4) && strncmp(path, "..", 2)) return 0;   /* (quick: nowhere near) */
        kstrlcat(full, "/", sizeof(full));
        kstrlcat(full, path, sizeof(full));
    }
    /* "." and ".." taken out, "//" made one */
    char res[FS_PATH_LEN];
    int n = 0;
    res[0] = 0;
    const char* c = full;
    while (*c) {
        while (*c == '/') c++;
        const char* e = c;
        while (*e && *e != '/') e++;
        int len = (int)(e - c);
        if (len == 0) break;
        if (len == 1 && c[0] == '.') { c = e; continue; }
        if (len == 2 && c[0] == '.' && c[1] == '.') {
            while (n > 0 && res[n - 1] != '/') n--;
            if (n > 0) n--;
            res[n] = 0;
            c = e;
            continue;
        }
        if (n + len + 2 >= (int)sizeof(res)) return 0;
        res[n++] = '/';
        memcpy(res + n, c, (size_t)len);
        n += len;
        res[n] = 0;
        c = e;
    }
    if (strcmp(res, "/proc") && strncmp(res, "/proc/", 6)) return 0;
    /* /proc/P/task/P[/...]: the process's main thread - the process's own
     * files (Linux lists each thread there; here the main one) */
    if (n > 6) {
        const char* p0 = res + 6;
        const char* e0 = p0;
        while (*e0 && *e0 != '/') e0++;
        if (!strncmp(e0, "/task/", 6)) {
            const char* t = e0 + 6;
            const char* te = t;
            while (*te && *te != '/') te++;
            int pid = parse_pid(p0, (int)(e0 - p0));
            if (pid > 0 && parse_pid(t, (int)(te - t)) == pid) memmove((char*)e0, te, strlen(te) + 1);
        }
    }
    kstrlcpy(out, res, (size_t)cap);
    return 1;
}

static const char* const g_root_files[] = { "cpuinfo", "meminfo", "stat", "uptime", "loadavg", "version", "interrupts", "syscalls",
                                            "mounts", "filesystems", "cmdline", "swaps", "lockstat", "numa", "sysload", "devscan", "devgen", "diskscan", "volumes", "fsgen", "fileclip", "sysconf", "sysapps", "wpthumbs", "nettray", "browserreq", "sysinstall", "session",
#ifdef __x86_64__
                                            "usb", "block", "sensors", "boottime", "sysinfo",
                                            "graphics", "sound", "camera", "pointers", "disks", "schedstat", "timezones",
                                            "clock",        /* (root writes orders: clockctl.h) */
                                            "diskctl", "drives", "zswap",   /* (diskctl.h) */
                                            "power",        /* (powerctl.h) */
                                            "setup",        /* (setupctl.h) */
                                            "deskctl",                      /* (deskctl.h) */
#endif
                                            NULL };
static const char* const g_pid_files[] = { "stat", "status", "cmdline", "comm", "statm", "mounts", "cputime", "limits",
#ifdef __x86_64__
                                           "environ", "maps",
#endif
                                           NULL };
static const char* const g_kernel_files[] = { "hostname", "ostype", "osrelease", "pid_max", "banana_abi",
#ifdef __x86_64__
                                              "randomize_va_space",
#endif
                                              NULL };

/* /proc/net, as Linux has it: addresses as the hex of their bytes in memory
 * (pnp: the name server, as its boot-time DHCP leaves it) */
static const char* const g_net_files[] = {
#ifdef __x86_64__
    "tcp", "tcp6", "udp", "arp", "dev", "route", "pnp", "if_inet6", "unix",
    "interfaces", "ipv6", "firewall", "wifi",             /* (Banana OS's own; root writes orders: netctl.h) */
#endif
    NULL };

static void gen_net(sb_t* s, const char* name) {
#ifdef __x86_64__
    netif_t* nif = net_if();
    const char* dev = nif->dev ? nif->dev->ifname : "eth0";
    int k = 0, r;
    if (!strncmp(name, "tcp", 3)) {
        static const uint8_t ST[] = { [TCP_CLOSED] = 7, [TCP_SYN_SENT] = 2, [TCP_ESTABLISHED] = 1, [TCP_FIN_WAIT1] = 4, [TCP_FIN_WAIT2] = 5,
                                      [TCP_CLOSE_WAIT] = 8, [TCP_CLOSING] = 11, [TCP_LAST_ACK] = 9, [TCP_TIME_WAIT] = 6, [TCP_SYN_RCVD] = 3 };
        tcp_row_t c;
        sb_puts(s, "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n");
        for (int i = 0; (r = tcp_row(i, &c)) >= 0; i++) {
            if (!r || c.ipv6 != (name[3] == '6')) continue;
            char l[40], m[40];
            uint32_t w[8];
            memcpy(w, &c.lip6, 16);
            memcpy(w + 4, &c.rip6, 16);
            if (c.ipv6) {
                ksnprintf(l, sizeof(l), "%08X%08X%08X%08X", w[0], w[1], w[2], w[3]);
                ksnprintf(m, sizeof(m), "%08X%08X%08X%08X", w[4], w[5], w[6], w[7]);
            } else {
                ksnprintf(l, sizeof(l), "%08X", htonl(c.lip));
                ksnprintf(m, sizeof(m), "%08X", htonl(c.rip));
            }
            sb_printf(s, "%4d: %s:%04X %s:%04X %02X %08X:%08X 00:00000000 00000000     0        0 0\n", k++, l, c.lport, m, c.rport,
                      c.listening ? 10 : ST[c.state], c.txq, c.rxq);
        }
    } else if (!strcmp(name, "udp")) {
        sb_puts(s, "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode ref pointer drops\n");
        for (int i = 0; (r = udp_row(i)) >= 0; i++)
            if (r) sb_printf(s, "%4d: 00000000:%04X 00000000:0000 07 00000000:00000000 00:00000000 00000000     0        0 0 2 0 0\n", k++, r);
    } else if (!strcmp(name, "if_inet6")) {             /* address, interface, prefix, scope, flags (lasting) */
        ip6_t a;
        int plen = 64;
        if (!ipv6_enabled()) return;
        for (int i = 0; i < 3; i++) {
            if (i == 0) { memset(&a, 0, sizeof(a)); a.b[15] = 1; plen = 128; }
            else if (i == 1 ? !ipv6_global(&a, &plen) : !ipv6_link_local(&a)) continue;
            if (i == 2) plen = 64;
            for (int k6 = 0; k6 < 16; k6++) sb_printf(s, "%02x", a.b[k6]);
            sb_printf(s, " %02x %02x %02x 80 %8s\n", i ? 2 : 1, plen, i == 0 ? 0x10 : i == 2 ? 0x20 : (a.b[0] == 0xFE && (a.b[1] & 0xC0) == 0xC0) ? 0x40 : 0,
                      i ? dev : "lo");
        }
    } else if (!strcmp(name, "arp")) {
        ip4_t ip;
        uint8_t m[6];
        sb_puts(s, "IP address       HW type     Flags       HW address            Mask     Device\n");
        for (int i = 0; (r = arp_row(i, &ip, m)) >= 0; i++) {
            if (!r) continue;
            char a[16];
            ip4_to_str(ip, a);
            sb_printf(s, "%-16s 0x1         0x2         %02x:%02x:%02x:%02x:%02x:%02x     *        %s\n", a, m[0], m[1], m[2], m[3], m[4], m[5], dev);
        }
    } else if (!strcmp(name, "dev")) {
        sb_puts(s, "Inter-|   Receive                                                |  Transmit\n"
                   " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n");
        for (int i = 0; i < net_device_count(); i++) {
            const netdev_t* d = net_device_at(i);
            if (d) sb_printf(s, "%6s: %7u %7u %4u %4u    0     0          0         0 %8u %7u %4u    0    0     0       0          0\n", d->ifname,
                             d->rx_bytes, d->rx_packets, d->rx_errors, d->rx_dropped, d->tx_bytes, d->tx_packets, d->tx_errors);
        }
    } else if (!strcmp(name, "unix")) {              /* (those with a name: who listens where) */
        char path[KUNIX_PATH + 1];
        const void* f;
        sb_puts(s, "Num       RefCount Protocol Flags    Type St Inode Path\n");
        for (int i = 0, listens, type; (f = kunix_named(i, &listens, &type, path)) != NULL; i++)
            sb_printf(s, "0000000000000000: 00000002 00000000 %08X %04X 01 %5u %s\n", listens ? 0x10000u : 0u, type, app_file_number(f), path);
    } else if (!strcmp(name, "route")) {
        sb_puts(s, "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n");
        if (nif->configured) {
            if (nif->gateway) sb_printf(s, "%s\t00000000\t%08X\t0003\t0\t0\t0\t00000000\t0\t0\t0\n", dev, htonl(nif->gateway));
            sb_printf(s, "%s\t%08X\t00000000\t0001\t0\t0\t0\t%08X\t0\t0\t0\n", dev, htonl(nif->ip & nif->netmask), htonl(nif->netmask));
        }
    } else {                                            /* pnp */
        char a[48];
        ip6_t d6;
        if (nif->configured && nif->dns) { ip4_to_str(nif->dns, a); sb_printf(s, "nameserver %s\n", a); }
        if (ipv6_dns(&d6)) { ip6_format(&d6, a, sizeof(a)); sb_printf(s, "nameserver %s\n", a); }
    }
#else
    (void)s; (void)name;
#endif
}

static int is_net(const char* part, int len) { return g_net_files[0] && len == 3 && !strncmp(part, "net", 3); }

/* /proc/hw: the hardware's state, and ctl for its orders (hwctl.h) */
#ifdef __x86_64__
static const char* const* const g_hw_files = hwctl_files;
#else
static const char* const g_hw_files[] = { NULL };
#endif
static int is_hw(const char* part, int len) { return g_hw_files[0] && len == 2 && !strncmp(part, "hw", 2); }

static int in_list(const char* const* l, const char* name, int len) {
    for (int k = 0; l[k]; k++) if ((int)strlen(l[k]) == len && !strncmp(l[k], name, (size_t)len)) return 1;
    return 0;
}

/* the parts after /proc: up to 3 (pointers into apath, lengths) */
static int split(const char* apath, const char* part[3], int len[3]) {
    const char* c = apath + 5;
    int n = 0;
    while (*c) {
        while (*c == '/') c++;
        if (!*c) break;
        const char* e = c;
        while (*e && *e != '/') e++;
        if (n == 3) return 4;
        part[n] = c;
        len[n] = (int)(e - c);
        n++;
        c = e;
    }
    return n;
}

/* a process folder's pid ("self": the caller's); -1 if not one */
static int pid_of(const char* part, int len) {
    if (len == 4 && !strncmp(part, "self", 4)) return app_current_pid();
    if (len == 11 && !strncmp(part, "thread-self", 11)) return app_current_pid();
    return parse_pid(part, len);
}

int procfs_fd(const char* apath, int* fd) {
    const char* part[3];
    int len[3];
    if (strncmp(apath, "/proc/", 6)) return 0;
    int n = split(apath, part, len);
    if (n < 2 || n > 3 || len[1] != 2 || strncmp(part[1], "fd", 2)) return 0;
    int v = -1;
    if (n == 3) {
        if (len[2] > 5) return 0;
        v = 0;
        for (int i = 0; i < len[2]; i++) {
            if (part[2][i] < '0' || part[2][i] > '9') return 0;
            v = v * 10 + part[2][i] - '0';
        }
    }
    if (fd) *fd = v;
    int pid = pid_of(part[0], len[0]);
    return pid > 0 ? pid : 0;
}

int procfs_maps(const char* apath) {
    const char* part[3];
    int len[3];
    if (strncmp(apath, "/proc/", 6) || split(apath, part, len) != 2 || len[1] != 4 || strncmp(part[1], "maps", 4)) return 0;
    int pid = pid_of(part[0], len[0]);
    return pid > 0 ? pid : 0;
}

int procfs_environ(const char* apath) {
    const char* part[3];
    int len[3];
    if (strncmp(apath, "/proc/", 6) || split(apath, part, len) != 2 || len[1] != 7 || strncmp(part[1], "environ", 7)) return 0;
    int pid = pid_of(part[0], len[0]);
    return pid > 0 ? pid : 0;
}

/* ── /proc/sys/kernel/random, as Linux has it: uuid (another with every
 * read: scripts make names of it), boot_id (this start's) ── */
static const char* const g_random_files[] = { "boot_id", "entropy_avail", "poolsize", "uuid", NULL };

/* its file's name, "" the folder itself, NULL: another path */
static const char* random_path(const char* apath) {
    const char* dir = "/proc/sys/kernel/random";
    size_t n = strlen(dir);
    if (strncmp(apath, dir, n) || (apath[n] && apath[n] != '/')) return NULL;
    return apath[n] ? apath + n + 1 : "";
}

static char* random_read(const char* name, uint32_t* len) {
    static uint8_t boot[16];
    static int have;
    if (!in_list(g_random_files, name, (int)strlen(name))) return NULL;
    char* b = (char*)kmalloc(40);
    if (!b) return NULL;
    if (name[0] == 'e' || name[0] == 'p') { *len = (uint32_t)ksnprintf(b, 40, "256\n"); return b; }
    uint8_t u[16];
    if (name[0] == 'u' || !have) {
        random_bytes(u, sizeof(u));
        u[6] = (uint8_t)((u[6] & 0x0F) | 0x40);         /* (version 4: random) */
        u[8] = (uint8_t)((u[8] & 0x3F) | 0x80);
    }
    if (name[0] == 'b') {
        if (!have) { memcpy(boot, u, sizeof(boot)); have = 1; }
        memcpy(u, boot, sizeof(u));
    }
    uint32_t n = 0;
    for (int i = 0; i < 16; i++) n += (uint32_t)ksnprintf(b + n, 40 - n, "%s%02x", i == 4 || i == 6 || i == 8 || i == 10 ? "-" : "", u[i]);
    b[n++] = '\n';
    *len = n;
    return b;
}

/* ── /proc/fonts (Banana OS's own): the files of the fonts the system draws
 * with, for programs that put them in a file (a PDF): what sans, mono and their
 * bold ones are now, then each that is loaded, 0, 1, 2 ... ── */
static const char* const g_font_files[] = { "sans", "sans-bold", "mono", "mono-bold", NULL };

/* its file's name, "" the folder itself, NULL: another path */
static const char* fonts_path(const char* apath) {
    if (strncmp(apath, "/proc/fonts", 11) || (apath[11] && apath[11] != '/')) return NULL;
    return apath[11] ? apath + 12 : "";
}
static const uint8_t* font_of(const char* name, uint32_t* len) {
    for (int k = 0; g_font_files[k]; k++) if (!strcmp(name, g_font_files[k])) return font_file(FONT_SANS + k, 0, len);
    int n = 0;
    for (const char* c = name; *c; c++) { if (*c < '0' || *c > '9' || n > 99) return NULL; n = n * 10 + *c - '0'; }
    return *name ? font_file(n, 1, len) : NULL;
}
static char* fonts_read(const char* name, uint32_t* len) {
    uint32_t n = 0;
    char* b = font_of(name, &n) ? (char*)kmalloc(n ? n : 1) : NULL;
    const uint8_t* d = b ? font_of(name, len) : NULL;       /* (asked again: one the user added may be gone by now) */
    if (!d || *len != n) { kfree(b); return NULL; }
    memcpy(b, d, n);
    return b;
}

/* ── /proc/sysvipc, as Linux has it: the queues, semaphores and memories
 * programs share by a key (kernel/ipc.c; the ipcs command) ── */
#ifdef __x86_64__
static const char* const g_sysv_files[] = { "msg", "sem", "shm", NULL };
#else
static const char* const g_sysv_files[] = { NULL };
#endif

/* its file's number, -1 the folder itself, -2 no such file, -3 another path */
static int sysv_path(const char* apath) {
    const char* dir = "/proc/sysvipc";
    size_t n = strlen(dir);
    if (!g_sysv_files[0] || strncmp(apath, dir, n) || (apath[n] && apath[n] != '/')) return -3;
    if (!apath[n]) return -1;
    for (int k = 0; g_sysv_files[k]; k++) if (!strcmp(apath + n + 1, g_sysv_files[k])) return k;
    return -2;
}

/* ── /proc/bus/pci, as Linux has it: pciutils' lspci reads it (its "linux-proc" way) ──
 * /proc/bus/pci/devices: a line per function - bus and devfn, vendor and
 * device, the interrupt, the six BARs and the ROM (their address with the
 * BAR's low bits, as Linux writes them), their sizes (0 here: sizing a BAR
 * turns the device's decoding off for a moment, which a running driver would
 * not like) and the driver that took it. /proc/bus/pci/BB/DD.F: the
 * function's configuration space, 256 bytes for root and the first 64 for
 * other users (as Linux: some registers change what the device does when read). */
typedef struct { int want_bus, n; uint8_t buses[256]; } pci_buses_t;
static int pci_bus_cb(const pci_dev_t* d, void* ctx) {
    pci_buses_t* b = (pci_buses_t*)ctx;
    for (int i = 0; i < b->n; i++) if (b->buses[i] == d->bus) return 0;
    if (b->n < 256) b->buses[b->n++] = d->bus;
    return 0;
}

typedef struct { int bus, dev, fn, found; } pci_find_t;
static int pci_find_cb(const pci_dev_t* d, void* ctx) {
    pci_find_t* f = (pci_find_t*)ctx;
    if (d->bus == f->bus && d->dev == f->dev && d->fn == f->fn) { f->found = 1; return 1; }
    return 0;
}

static int hexn(const char* c, int len, int* out) {
    if (len <= 0 || len > 2) return 0;
    int v = 0;
    for (int k = 0; k < len; k++) {
        char h = c[k];
        int x = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : -1;
        if (x < 0) return 0;
        v = v * 16 + x;
    }
    *out = v;
    return 1;
}

/* what a /proc/bus... path is: -1 not one; 0 none such; 1 a file; 2 a folder
 * (*bus, *dev, *fn: the function's, for BB/DD.F; *bus for BB) */
static int pci_proc(const char* apath, int* bus, int* dev, int* fn) {
    if (strncmp(apath, "/proc/bus", 9) || (apath[9] && apath[9] != '/')) return -1;
    const char* part[5];
    int len[5], n = 0;
    const char* c = apath + 9;
    while (*c) {
        while (*c == '/') c++;
        if (!*c) break;
        const char* e = c;
        while (*e && *e != '/') e++;
        if (n == 5) return 0;
        part[n] = c;
        len[n] = (int)(e - c);
        n++;
        c = e;
    }
    if (n == 0) return 2;
    if (len[0] != 3 || strncmp(part[0], "pci", 3)) return 0;
    if (n == 1) return 2;
    if (n == 2 && len[1] == 7 && !strncmp(part[1], "devices", 7)) return 1;
    int b;
    if (n > 3 || !hexn(part[1], len[1], &b) || len[1] != 2) return 0;
    pci_buses_t bs;
    bs.n = 0;
    pci_scan(pci_bus_cb, &bs);
    int there = 0;
    for (int i = 0; i < bs.n; i++) there |= bs.buses[i] == b;
    if (!there) return 0;
    if (bus) *bus = b;
    if (n == 2) return 2;
    /* DD.F */
    if (len[2] != 4 || part[2][2] != '.') return 0;
    int d, f;
    if (!hexn(part[2], 2, &d) || !hexn(part[2] + 3, 1, &f) || d > 31 || f > 7) return 0;
    pci_find_t pf = { b, d, f, 0 };
    pci_scan(pci_find_cb, &pf);
    if (!pf.found) return 0;
    if (dev) *dev = d;
    if (fn) *fn = f;
    return 1;
}

static int pci_devices_cb(const pci_dev_t* d, void* ctx) {
    sb_t* s = (sb_t*)ctx;
    uint8_t hdr = (uint8_t)((pci_read32(d->bus, d->dev, d->fn, 0x0C) >> 16) & 0x7F);
    int nbars = hdr == 0 ? 6 : hdr == 1 ? 2 : hdr == 2 ? 1 : 0;
    uint64_t base[7] = { 0 };
    for (int i = 0; i < nbars; i++) {
        uint32_t raw = pci_read32(d->bus, d->dev, d->fn, (uint8_t)(0x10 + i * 4));
        if (raw & 1) { base[i] = raw & 0xFFFFFFFDu; continue; }               /* (I/O: the address, bit 0 set) */
        base[i] = raw;
        if ((raw & 6) == 4 && i + 1 < nbars) {                                  /* (64-bit: the high half, the next one 0) */
            base[i] |= (uint64_t)pci_read32(d->bus, d->dev, d->fn, (uint8_t)(0x14 + i * 4)) << 32;
            i++;
        }
    }
    if (hdr == 0 || hdr == 1) base[6] = pci_read32(d->bus, d->dev, d->fn, hdr == 0 ? 0x30 : 0x38) & 0xFFFFF800u;
    sb_printf(s, "%02x%02x\t%04x%04x\t%x", d->bus, (d->dev << 3) | d->fn, d->vendor, d->device,
              d->irq_line == 0xFF ? 0 : d->irq_line);
    for (int i = 0; i < 7; i++) sb_printf(s, "\t%16llx", (unsigned long long)base[i]);
    for (int i = 0; i < 7; i++) sb_printf(s, "\t%16llx", 0ull);
    const char* drv = pci_driver_of(d->bus, d->dev, d->fn);
    sb_printf(s, "\t%s\n", drv ? drv : "");
    return 0;
}

static char* pci_proc_read(const char* apath, uint32_t* len) {
    int bus = 0, dev = 0, fn = 0;
    if (pci_proc(apath, &bus, &dev, &fn) != 1) return NULL;
    sb_t s = { 0 };
    if (!strcmp(apath, "/proc/bus/pci/devices")) pci_scan(pci_devices_cb, &s);
    else {
        const fs_cred_t* c = fs_cred_current();
        int n = !c || c->uid == 0 ? 256 : 64;
        uint8_t cfg[256];
        for (int o = 0; o < n; o += 4) {
            uint32_t v = pci_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, (uint8_t)o);
            memcpy(cfg + o, &v, 4);
        }
        sb_add(&s, (const char*)cfg, (uint32_t)n);
    }
    if (s.oom) { kfree(s.b); return NULL; }
    if (!s.b) { s.b = (char*)kmalloc(1); if (!s.b) return NULL; s.b[0] = 0; }
    *len = s.n;
    return s.b;
}

typedef struct { int bus, index, k; char* name; int cap; } pci_nth_t;
static int pci_nth_cb(const pci_dev_t* d, void* ctx) {
    pci_nth_t* t = (pci_nth_t*)ctx;
    if (d->bus != t->bus) return 0;
    if (t->k++ != t->index) return 0;
    ksnprintf(t->name, (size_t)t->cap, "%02x.%x", d->dev, d->fn);
    return 1;
}

/* a /proc/bus folder's entries: -1 not one of them, else 1 / 0 as procfs_entry */
static int pci_proc_entry(const char* apath, int index, char* name, int cap, int* is_dir) {
    int bus = -1;
    int k = pci_proc(apath, &bus, NULL, NULL);
    if (k < 0) return -1;
    if (k != 2) return 0;
    if (!strcmp(apath, "/proc/bus")) {
        if (index) return 0;
        kstrlcpy(name, "pci", (size_t)cap);
        *is_dir = 1;
        return 1;
    }
    if (!strcmp(apath, "/proc/bus/pci")) {
        if (index == 0) { kstrlcpy(name, "devices", (size_t)cap); *is_dir = 0; return 1; }
        pci_buses_t bs;
        bs.n = 0;
        pci_scan(pci_bus_cb, &bs);
        if (index - 1 >= bs.n) return 0;
        ksnprintf(name, (size_t)cap, "%02x", bs.buses[index - 1]);
        *is_dir = 1;
        return 1;
    }
    pci_nth_t t = { bus, index, 0, name, cap };
    *is_dir = 0;
    return pci_scan(pci_nth_cb, &t) ? 1 : 0;
}

int procfs_kind(const char* apath) {
    {   /* /proc/bus/pci */
        int pk = pci_proc(apath, NULL, NULL, NULL);
        if (pk >= 0) return pk;
    }
    int sysv = sysv_path(apath);
    if (sysv > -3) return sysv == -1 ? 2 : sysv >= 0;
    const char* fnt = fonts_path(apath);
    uint32_t font_len;
    if (fnt) return !*fnt ? 2 : font_of(fnt, &font_len) ? 1 : 0;
    const char* rnd = random_path(apath);
    if (rnd) return !*rnd ? 2 : in_list(g_random_files, rnd, (int)strlen(rnd)) ? 1 : 0;
    {   /* /proc/PID/fd, /proc/PID/fd/N */
        int fd, pid = procfs_fd(apath, &fd);
        if (pid) return !app_pid_alive(pid) ? 0 : fd < 0 ? 2 : app_fd_next(pid, fd, NULL, 0) == fd ? 3 : 0;
    }
    const char* part[3];
    int len[3];
    int n = split(apath, part, len);
    if (n == 0) return 2;
    if (n > 3) return 0;
    if (n == 1) {
        if (in_list(g_root_files, part[0], len[0])) return 1;
        if (len[0] == 3 && !strncmp(part[0], "sys", 3)) return 2;
        if ((len[0] == 4 && !strncmp(part[0], "self", 4)) || (len[0] == 11 && !strncmp(part[0], "thread-self", 11)))
            return app_current_pid() > 0 ? 3 : 0;
    }
    if (is_net(part[0], len[0])) return n == 1 ? 2 : n == 2 && in_list(g_net_files, part[1], len[1]) ? 1 : 0;
    if (is_hw(part[0], len[0])) return n == 1 ? 2 : n == 2 && in_list(g_hw_files, part[1], len[1]) ? 1 : 0;
    if (!strncmp(part[0], "sys", 3) && len[0] == 3) {
        if (n == 2) return len[1] == 6 && !strncmp(part[1], "kernel", 6) ? 2 : 0;
        return len[1] == 6 && !strncmp(part[1], "kernel", 6) && in_list(g_kernel_files, part[2], len[2]) ? 1 : 0;
    }
    int pid = pid_of(part[0], len[0]);
    if (pid <= 0 || n == 3) return 0;
    procfs_proc_t* ps = (procfs_proc_t*)kmalloc(sizeof(procfs_proc_t) * PROC_MAX);
    if (!ps) return 0;
    int np = app_proc_snapshot(ps, PROC_MAX);
    int there = find_proc(ps, np, pid) != NULL;
    kfree(ps);
    if (!there) return 0;
    if (n == 1) return 2;
    if (in_list(g_pid_files, part[1], len[1])) return 1;
    if (len[1] == 4 && !strncmp(part[1], "task", 4)) return 2;
    if ((len[1] == 3 && !strncmp(part[1], "exe", 3)) || (len[1] == 3 && !strncmp(part[1], "cwd", 3))) return 3;
    return 0;
}

/* the network's settings (kernel/netctl.c) */
static void (*net_text(const char* apath))(textbuf_t*) {
#ifdef __x86_64__
    if (!strcmp(apath, "/proc/net/interfaces")) return netctl_interfaces;
    if (!strcmp(apath, "/proc/net/ipv6")) return netctl_ipv6;
    if (!strcmp(apath, "/proc/net/firewall")) return netctl_firewall;
    if (!strcmp(apath, "/proc/net/wifi")) return netctl_wifi;
#endif
    (void)apath;
    return NULL;
}

static int is_clock(const char* apath) {
#ifdef __x86_64__
    return !strcmp(apath, "/proc/clock");
#else
    (void)apath;
    return 0;
#endif
}

static int is_diskctl(const char* apath) {
#ifdef __x86_64__
    return !strcmp(apath, "/proc/diskctl");
#else
    (void)apath;
    return 0;
#endif
}

static int is_deskctl(const char* apath) {
#ifdef __x86_64__
    return !strcmp(apath, "/proc/deskctl");
#else
    (void)apath;
    return 0;
#endif
}

static int is_power(const char* apath) {
#ifdef __x86_64__
    return !strcmp(apath, "/proc/power");
#else
    (void)apath;
    return 0;
#endif
}

static int is_setup(const char* apath) {
#ifdef __x86_64__
    return !strcmp(apath, "/proc/setup");
#else
    (void)apath;
    return 0;
#endif
}

static int is_hwctl(const char* apath) {
#ifdef __x86_64__
    return !strcmp(apath, "/proc/hw/ctl");
#else
    (void)apath;
    return 0;
#endif
}

int procfs_writable(const char* apath) { return is_diskctl(apath) || is_deskctl(apath) || is_power(apath) || is_hwctl(apath) || is_setup(apath) ? 2 : net_text(apath) != NULL || is_clock(apath); }

long procfs_write(const char* apath, const char* buf, uint32_t n) {
    if (!procfs_writable(apath)) return -13;
    if (!n || n > (is_deskctl(apath) || is_setup(apath) ? PROCFS_ORDER : 255u)) return -22;
    char* b = (char*)kmalloc(n + 1);
    if (!b) return -12;
    memcpy(b, buf, n);
    uint32_t len = b[n - 1] == '\n' ? n - 1 : n;
    b[len] = 0;
    for (uint32_t i = 0; i < len; i++) if ((uint8_t)b[i] < ' ') { kfree(b); return -22; }    /* (one order a write) */
#ifdef __x86_64__
    if (is_deskctl(apath) || is_power(apath) || is_hwctl(apath)) {    /* (with the caller's own rights) */
        int d = is_power(apath) ? powerctl_write(b) : is_hwctl(apath) ? hwctl_write(b) : deskctl_write(b);
        kfree(b);
        return d < 0 ? d : (long)n;
    }
#endif
    const fs_cred_t* old = fs_cred_swap(NULL);     /* (/etc's files are the system's to write) */
    int r = is_clock(apath) ? clockctl_write(b) : is_diskctl(apath) ? diskctl_write(b) : is_setup(apath) ? setupctl_write(b) : netctl_write(strrchr(apath, '/') + 1, b);
    fs_cred_swap(old);
    memset(b, 0, n);                               /* (a Wi-Fi password) */
    kfree(b);
    return r < 0 ? r : (long)n;
}

#ifdef __x86_64__
/* the ones made of lines, as they are shown (Banana OS's own: apps/hwinfo) */
static void (*text_file(const char* name))(textbuf_t*) {
    static const struct { const char* name; void (*print)(textbuf_t*); } F[] = {
        { "graphics", gpu_print }, { "sound", audio_print }, { "camera", camera_print }, { "pointers", input_print },
        { "disks", hwproc_disks }, { "schedstat", hwproc_sched }, { "clock", clockctl_clock }, { "timezones", clockctl_zones },
        { "deskctl", deskctl_answer }, { "diskctl", diskctl_answer }, { "drives", diskctl_drives }, { "zswap", diskctl_zswap }, { "power", powerctl_text }, { "setup", setupctl_text },
    };
    for (unsigned i = 0; i < sizeof(F) / sizeof(F[0]); i++) if (!strcmp(name, F[i].name)) return F[i].print;
    return NULL;
}
#endif

char* procfs_read(const char* apath, uint32_t* len) {
    if (!strncmp(apath, "/proc/bus", 9) && (!apath[9] || apath[9] == '/')) return pci_proc_read(apath, len);
    if (random_path(apath)) return random_read(random_path(apath), len);
    if (fonts_path(apath)) return fonts_read(fonts_path(apath), len);
#ifdef __x86_64__
    if (sysv_path(apath) >= 0) {
        char* b = (char*)kmalloc(65536);
        if (b) *len = (uint32_t)sv_text(sysv_path(apath), b, 65536);
        return b;
    }
#endif
    const char* part[3];
    int pl[3];
    int n = split(apath, part, pl);
    if (n < 1 || n > 3) return NULL;
    char name[32];
    if (n == 2 && pl[1] == 7 && !strncmp(part[1], "cputime", 7)) {     /* (clock() reads it: without a look at every process) */
        uint64_t own, kids, thread;
        char* b = (char*)kmalloc(128);
        if (!b || !app_cpu_times(pid_of(part[0], pl[0]), &own, &kids, &thread)) { kfree(b); return NULL; }
        *len = (uint32_t)ksnprintf(b, 128, "process %llu\nchildren %llu\nthread %llu\n",
                                   (unsigned long long)own, (unsigned long long)kids, (unsigned long long)thread);
        return b;
    }
    if (procfs_maps(apath)) {
        int l;
        char* b = app_proc_maps(procfs_maps(apath), &l);
        *len = (uint32_t)(l > 0 ? l : 0);
        return b;
    }
    int env = procfs_environ(apath) > 0;
    if (env || (n == 2 && pl[1] == 7 && !strncmp(part[1], "cmdline", 7))) {
        int l, pid = pid_of(part[0], pl[0]);
        char* b = app_proc_strings(pid, env, &l);
        if (b) { *len = (uint32_t)l; return b; }
        if (env && l < 0) return NULL;
        if (env && app_pid_alive(pid)) { *len = 0; return (char*)kzalloc(1); }
    }
    procfs_proc_t* ps = (procfs_proc_t*)kmalloc(sizeof(procfs_proc_t) * PROC_MAX);
    if (!ps) return NULL;
    int np = app_proc_snapshot(ps, PROC_MAX);
    sb_t s = { 0 };
    int ok = 1;
    if (n == 1) {
        kstrlcpy(name, part[0], (size_t)(pl[0] + 1 < (int)sizeof(name) ? pl[0] + 1 : (int)sizeof(name)));
        if (!strcmp(name, "cpuinfo")) gen_cpuinfo(&s);
        else if (!strcmp(name, "meminfo")) gen_meminfo(&s);
        else if (!strcmp(name, "stat")) gen_stat(&s, ps, np);
        else if (!strcmp(name, "uptime")) gen_uptime(&s);
        else if (!strcmp(name, "interrupts")) gen_interrupts(&s);
        else if (!strcmp(name, "syscalls")) {          /* (Banana OS's own: where apps' calls ran) */
            char* t = (char*)kmalloc(32768);
#ifdef __x86_64__
            if (t) { app_syscall_stats(t, 32768); sb_puts(&s, t); }
#endif
            kfree(t);
        }
        else if (!strcmp(name, "lockstat")) {          /* (Banana OS's own: lock contention, kernel/lockstat.c) */
            char* t = (char*)kmalloc(8192);
            if (t) { lockstat_print(t, 8192); sb_puts(&s, t); }
            kfree(t);
        }
        else if (!strcmp(name, "numa")) {              /* (Banana OS's own: nodes, kernel/numa.c) */
            char* t = (char*)kmalloc(2048);
            if (t) { numa_print(t, 2048); sb_puts(&s, t); }
            kfree(t);
        }
        else if (!strcmp(name, "devscan")) {           /* (Banana OS's own: Device Manager's list, drivers/devices.c) */
            char* t = (char*)kmalloc(131072);
            if (t) { devices_print(t, 131072, 1); sb_puts(&s, t); }
            kfree(t);
        }
#ifdef __x86_64__
        else if (text_file(name)) {
            char* t = (char*)kmalloc(32768);
            if (t) {
                textbuf_t tb = { t, 0, 32768 };
                t[0] = 0;
                text_file(name)(&tb);
                sb_puts(&s, t);
            }
            kfree(t);
        }
        else if (!strcmp(name, "usb") || !strcmp(name, "block") || !strcmp(name, "sensors") || !strcmp(name, "boottime") || !strcmp(name, "sysinfo")) {
            char* t = (char*)kmalloc(32768);           /* (Banana OS's own: apps/hwinfo's, kernel/hwproc.c) */
            if (t) {
                (*name == 'u' ? usb_print : name[1] == 'l' ? hwproc_block : name[1] == 'e' ? hwproc_sensors : name[1] == 'y' ? hwproc_sysinfo : hwproc_boottime)(t, 32768);
                sb_puts(&s, t);
            }
            kfree(t);
        }
#endif
        else if (!strcmp(name, "diskscan")) {          /* (Banana OS's own: Disk Management's disks, fs/diskpart.c) */
            char* t = (char*)kmalloc(65536);
            if (t) { dp_print(t, 65536); sb_puts(&s, t); }
            kfree(t);
        }
        else if (!strcmp(name, "volumes") || !strcmp(name, "fsgen") || !strcmp(name, "fileclip")) {   /* (Banana OS's own: Files', fs/filesinfo.c) */
            uint32_t cap = name[0] == 'f' && name[1] == 's' ? 32 : 16384;
            char* t = (char*)kmalloc(cap);
            if (t) {
                if (name[0] == 'v') files_volumes_print(t, cap);
                else if (name[1] == 's') files_gen_print(t, cap);
                else files_clip_print(t, cap);
                sb_puts(&s, t);
            }
            kfree(t);
        }
        else if (!strcmp(name, "session")) {           /* (Banana OS's own: the desktop's user - rdpd lets only them in) */
            const user_t* u = session_user();
            sb_printf(&s, "%s\n", u ? u->name : PASSWD_USER);
        }
        else if (!strcmp(name, "nettray")) {                  /* (the network panel's, kernel/sysconf.c) */
            char* t = (char*)kmalloc(16384);
            if (t) { sysconf_net_print(t, 16384); sb_puts(&s, t); }
            kfree(t);
        }
        else if (!strcmp(name, "sysconf") || !strcmp(name, "sysapps") || !strcmp(name, "wpthumbs")) {   /* (Settings', kernel/sysconf.c) */
            uint32_t cap = name[1] == 'p' ? 1048576 : 65536;
            char* t = (char*)kmalloc(cap);
            if (t) {
                if (name[3] == 'c') sysconf_print(t, cap);
                else if (name[3] == 'a') sysconf_apps_print(t, cap);
                else sysconf_thumbs_print(t, cap);
                sb_puts(&s, t);
            }
            kfree(t);
        }
        else if (!strcmp(name, "sysinstall")) {        /* (the installer's, kernel/sysinstall.c) */
            char* t = (char*)kmalloc(8192);
            if (t) { sysinstall_print(t, 8192); sb_puts(&s, t); }
            kfree(t);
        }
        else if (!strcmp(name, "browserreq")) {        /* (the Browser's, web/browser.c) */
            char* t = (char*)kmalloc(65536);
            if (t) { browser_req_print(t, 65536); sb_puts(&s, t); }
            kfree(t);
        }
        else if (!strcmp(name, "devgen")) {
            char t[32];
            devices_print(t, sizeof(t), 0);
            sb_puts(&s, t);
        }
        else if (!strcmp(name, "sysload")) {           /* (Banana OS's own: the Task Manager's numbers, kernel/sysload.c) */
            char* t = (char*)kmalloc(65536);
            if (t) { sysload_print(t, 65536); sb_puts(&s, t); }
            kfree(t);
        }
        else if (!strcmp(name, "loadavg")) gen_loadavg(&s, ps, np);
        else if (!strcmp(name, "version"))
            sb_printf(&s, "Banana OS version 0.6 (banana@banana-os) (build %s, %s) #1 SMP %s\n", BANANA_BUILD, BANANA_COMMIT,
#ifdef __x86_64__
                      "x86_64"
#else
                      "i686"
#endif
            );
        else if (!strcmp(name, "mounts")) gen_mounts(&s);
        else if (!strcmp(name, "filesystems")) sb_puts(&s, "nodev\tproc\nnodev\tramfs\n\text4\n\tvfat\n\texfat\n");
        else if (!strcmp(name, "cmdline")) { sb_puts(&s, sysinfo_get()->cmdline); sb_puts(&s, "\n"); }
        else if (!strcmp(name, "swaps")) sb_puts(&s, "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n");
        else ok = 0;
    } else if (n == 3 && pl[0] == 3 && !strncmp(part[0], "sys", 3)) {
        kstrlcpy(name, part[2], (size_t)(pl[2] + 1 < (int)sizeof(name) ? pl[2] + 1 : (int)sizeof(name)));
        if (!strcmp(name, "hostname")) { sb_puts(&s, hostname_get()); sb_puts(&s, "\n"); }
        else if (!strcmp(name, "ostype")) sb_puts(&s, "Banana OS\n");
        else if (!strcmp(name, "osrelease")) sb_puts(&s, "0.6\n");
        else if (!strcmp(name, "banana_abi")) sb_puts(&s, "4\n");      /* (docs/ABI.md: numbered calls, the System V start, PT_INTERP, WNOWAIT) */
        else if (!strcmp(name, "pid_max")) sb_puts(&s, "32768\n");
#ifdef __x86_64__
        else if (!strcmp(name, "randomize_va_space")) sb_puts(&s, app_aslr() ? "2\n" : "0\n");     /* (any_place, kernel/app.c) */
#endif
        else ok = 0;
    } else if (n == 2 && is_net(part[0], pl[0])) {
        kstrlcpy(name, part[1], (size_t)(pl[1] + 1 < (int)sizeof(name) ? pl[1] + 1 : (int)sizeof(name)));
        if (net_text(apath)) {
            char* t = (char*)kmalloc(8192);
            if (t) {
                textbuf_t tb = { t, 0, 8192 };
                t[0] = 0;
                net_text(apath)(&tb);
                sb_puts(&s, t);
            }
            kfree(t);
        }
        else if (in_list(g_net_files, part[1], pl[1])) gen_net(&s, name);
        else ok = 0;
    } else if (n == 2 && is_hw(part[0], pl[0])) {
#ifdef __x86_64__
        kstrlcpy(name, part[1], (size_t)(pl[1] + 1 < (int)sizeof(name) ? pl[1] + 1 : (int)sizeof(name)));
        uint32_t cap = strcmp(name, "ctl") ? 16384 : 66000;
        char* t = in_list(g_hw_files, part[1], pl[1]) ? (char*)kmalloc(cap) : NULL;
        if (t) {
            textbuf_t tb = { t, 0, (int)cap };
            t[0] = 0;
            hwctl_text(name, &tb);
            sb_puts(&s, t);
        } else ok = 0;
        kfree(t);
#endif
    } else if (n == 2) {
        const procfs_proc_t* p = find_proc(ps, np, pid_of(part[0], pl[0]));
        kstrlcpy(name, part[1], (size_t)(pl[1] + 1 < (int)sizeof(name) ? pl[1] + 1 : (int)sizeof(name)));
        if (!p) ok = 0;
        else if (!strcmp(name, "stat")) gen_pid_stat(&s, p);
        else if (!strcmp(name, "status")) gen_pid_status(&s, p);
        else if (!strcmp(name, "comm")) { sb_puts(&s, p->i.name); sb_puts(&s, "\n"); }
        else if (!strcmp(name, "limits")) gen_pid_limits(&s, p->i.pid);
        else if (!strcmp(name, "statm"))
            sb_printf(&s, "%llu %llu 0 0 0 %llu 0\n", p->i.mem / 4096, p->i.mem / 4096, p->i.mem / 4096);
        else if (!strcmp(name, "mounts")) gen_mounts(&s);
        else if (!strcmp(name, "cmdline")) {
            /* its arguments, each ended by a NUL (as the kernel keeps them: with spaces between) */
            const char* c = p->i.cmdline;
            uint32_t at = 0;
            char z = 0;
            for (; c[at]; at++) sb_add(&s, c[at] == ' ' ? &z : &c[at], 1);
            sb_add(&s, &z, 1);
        } else ok = 0;
    } else ok = 0;
    kfree(ps);
    if (!ok || s.oom) { kfree(s.b); return NULL; }
    if (!s.b) { s.b = (char*)kmalloc(1); if (!s.b) return NULL; s.b[0] = 0; }
    *len = s.n;
    return s.b;
}

int procfs_entry(const char* apath, int index, char* name, int cap, int* is_dir) {
    const char* part[3];
    int pl[3];
    int n = split(apath, part, pl);
    if (index < 0) return 0;
    {
        int r = pci_proc_entry(apath, index, name, cap, is_dir);
        if (r >= 0) return r;
    }
    if (sysv_path(apath) == -1) {
        for (int k = 0; g_sysv_files[k]; k++) if (index == k) { kstrlcpy(name, g_sysv_files[k], (size_t)cap); *is_dir = 0; return 1; }
        return 0;
    }
    if (fonts_path(apath)) {
        int k = 0;
        if (*fonts_path(apath)) return 0;
        *is_dir = 0;
        for (; g_font_files[k]; k++) if (index == k) { kstrlcpy(name, g_font_files[k], (size_t)cap); return 1; }
        ksnprintf(name, (size_t)cap, "%d", index - k);
        return index >= k && font_file(index - k, 1, NULL) != NULL;
    }
    if (random_path(apath)) {
        for (int k = 0; g_random_files[k]; k++) if (index == k && !*random_path(apath)) { kstrlcpy(name, g_random_files[k], (size_t)cap); *is_dir = 0; return 1; }
        return 0;
    }
    if (n == 0) {
        int k = 0;
        for (; g_root_files[k]; k++) if (index == k) { kstrlcpy(name, g_root_files[k], (size_t)cap); *is_dir = 0; return 1; }
        if (index == k) { kstrlcpy(name, "sys", (size_t)cap); *is_dir = 1; return 1; }
        if (index == k + 1) { kstrlcpy(name, "self", (size_t)cap); *is_dir = 1; return app_current_pid() > 0; }
        if (index == k + 2) { kstrlcpy(name, "bus", (size_t)cap); *is_dir = 1; return 1; }
        if (index == k + 3) { kstrlcpy(name, "fonts", (size_t)cap); *is_dir = 1; return 1; }
        k += 4;
        if (g_net_files[0]) { if (index == k) { kstrlcpy(name, "net", (size_t)cap); *is_dir = 1; return 1; } k++; }
        if (g_hw_files[0]) { if (index == k) { kstrlcpy(name, "hw", (size_t)cap); *is_dir = 1; return 1; } k++; }
        if (g_sysv_files[0]) { if (index == k) { kstrlcpy(name, "sysvipc", (size_t)cap); *is_dir = 1; return 1; } k++; }
        index -= k;
        procfs_proc_t* ps = (procfs_proc_t*)kmalloc(sizeof(procfs_proc_t) * PROC_MAX);
        if (!ps) return 0;
        int np = app_proc_snapshot(ps, PROC_MAX), r = 0;
        if (index < np) { ksnprintf(name, (size_t)cap, "%d", ps[index].i.pid); *is_dir = 1; r = 1; }
        kfree(ps);
        return r;
    }
    if (n == 1 && is_net(part[0], pl[0])) {
        for (int k = 0; g_net_files[k]; k++) if (index == k) { kstrlcpy(name, g_net_files[k], (size_t)cap); *is_dir = 0; return 1; }
        return 0;
    }
    if (n == 1 && is_hw(part[0], pl[0])) {
        for (int k = 0; g_hw_files[k]; k++) if (index == k) { kstrlcpy(name, g_hw_files[k], (size_t)cap); *is_dir = 0; return 1; }
        return 0;
    }
    if (n == 1 && pl[0] == 3 && !strncmp(part[0], "sys", 3)) {
        if (index) return 0;
        kstrlcpy(name, "kernel", (size_t)cap);
        *is_dir = 1;
        return 1;
    }
    if (n == 2 && pl[0] == 3 && !strncmp(part[0], "sys", 3)) {
        int k = 0;
        for (; g_kernel_files[k]; k++) if (index == k) { kstrlcpy(name, g_kernel_files[k], (size_t)cap); *is_dir = 0; return 1; }
        if (index == k) { kstrlcpy(name, "random", (size_t)cap); *is_dir = 1; return 1; }
        return 0;
    }
    if (n == 1 && pid_of(part[0], pl[0]) > 0) {
        int k = 0;
        for (; g_pid_files[k]; k++) if (index == k) { kstrlcpy(name, g_pid_files[k], (size_t)cap); *is_dir = 0; return 1; }
        if (index == k) { kstrlcpy(name, "exe", (size_t)cap); *is_dir = 0; return 1; }
        if (index == k + 1) { kstrlcpy(name, "task", (size_t)cap); *is_dir = 1; return 1; }
        if (index == k + 2) { kstrlcpy(name, "fd", (size_t)cap); *is_dir = 1; return 1; }
        if (index == k + 3) { kstrlcpy(name, "cwd", (size_t)cap); *is_dir = 0; return 1; }
        return 0;
    }
    if (n == 2) {
        int fd, pid = procfs_fd(apath, &fd);
        if (pid) {
            fd = app_fd_next(pid, 0, NULL, 0);
            for (; index && fd >= 0; index--) fd = app_fd_next(pid, fd + 1, NULL, 0);
            if (fd < 0) return fd == -13 ? -13 : 0;
            ksnprintf(name, (size_t)cap, "%d", fd);
            *is_dir = 0;
            return 1;
        }
    }
    if (n == 2 && pl[1] == 4 && !strncmp(part[1], "task", 4)) {
        int pid = pid_of(part[0], pl[0]);
        if (index || pid <= 0) return 0;
        ksnprintf(name, (size_t)cap, "%d", pid);
        *is_dir = 1;
        return 1;
    }
    return 0;
}

/* who owns /proc/P and what is in it: the process's (effective) user and
 * group, as on Linux - ps and htop read the user from there; 0 (root) for
 * the rest of /proc */
void procfs_owner(const char* apath, uint32_t* uid, uint32_t* gid) {
    const char* part[3];
    int pl[3];
    *uid = *gid = 0;
    if (strncmp(apath, "/proc", 5)) return;
    int n = split(apath, part, pl);
    if (n < 1 || n > 3) return;
    int pid = pid_of(part[0], pl[0]);
    if (pid <= 0) return;
    procfs_proc_t* ps = (procfs_proc_t*)kmalloc(sizeof(procfs_proc_t) * PROC_MAX);
    if (!ps) return;
    int np = app_proc_snapshot(ps, PROC_MAX);
    const procfs_proc_t* p = find_proc(ps, np, pid);
    if (p) { *uid = p->euid; *gid = p->egid; }
    kfree(ps);
}

int procfs_link(const char* apath, char* out, int cap) {
    {
        int fd, pid = procfs_fd(apath, &fd);
        if (pid) return fd >= 0 && app_fd_next(pid, fd, out, cap) == fd ? (int)strlen(out) : -1;
    }
    const char* part[3];
    int pl[3];
    int n = split(apath, part, pl);
    if (n == 1 && ((pl[0] == 4 && !strncmp(part[0], "self", 4)) || (pl[0] == 11 && !strncmp(part[0], "thread-self", 11)))) {
        int pid = app_current_pid();
        if (pid <= 0) return -1;
        return ksnprintf(out, (size_t)cap, "%d", pid);
    }
    if (n == 2 && pl[1] == 3 && (!strncmp(part[1], "exe", 3) || !strncmp(part[1], "cwd", 3))) {
        int pid = pid_of(part[0], pl[0]);
        if (!strncmp(part[1], "cwd", 3)) {
            if (pid != app_current_pid()) return app_proc_cwd(pid, out, cap) == 0 ? (int)strlen(out) : -1;
            fs_cwd_path(out, cap);
            return (int)strlen(out);
        }
        procfs_proc_t* ps = (procfs_proc_t*)kmalloc(sizeof(procfs_proc_t) * PROC_MAX);
        if (!ps) return -1;
        int np = app_proc_snapshot(ps, PROC_MAX), r = -1;
        const procfs_proc_t* p = find_proc(ps, np, pid);
        if (p && p->exe[0]) { kstrlcpy(out, p->exe, (size_t)cap); r = (int)strlen(out); }
        kfree(ps);
        return r;
    }
    return -1;
}

/* ── at the start: the processor's flags and speed, /sys/devices/system/cpu ── */

/* the text, written only if it is not there already (an installed disk is
 * not written at every start) */
static void put(const char* path, const char* text) {
    uint32_t n = (uint32_t)strlen(text);
    int idx = fs_find_file(path);
    if (idx >= 0) {
        const fs_file_t* f = fs_file_info(idx);
        if (f && f->size == n) {
            char* old = (char*)kmalloc(n + 1);
            int same = old && fs_read(idx, 0, old, n) == (int)n && memcmp(old, text, n) == 0;
            kfree(old);
            if (same) return;
        }
    }
    fs_write_path_sys(path, text, n);
}

void procfs_boot(void) {
    uint32_t r[4], max_ext, regs[7] = { 0 };
    cpuid2(0, 0, r);
    g_max_basic = r[0];
    cpuid2(0x80000000u, 0, r);
    max_ext = r[0];
    if (g_max_basic >= 1) { cpuid2(1, 0, r); regs[L1D] = r[3]; regs[L1C] = r[2]; }
    if (g_max_basic >= 7) { cpuid2(7, 0, r); regs[L7B] = r[1]; regs[L7C] = r[2]; regs[L7D] = r[3]; }
    if (max_ext >= 0x80000001u) { cpuid2(0x80000001u, 0, r); regs[X1D] = r[3]; regs[X1C] = r[2]; }
    g_cpu_flags[0] = 0;
    for (unsigned i = 0; i < sizeof(g_flags) / sizeof(g_flags[0]); i++) {
        if (!(regs[g_flags[i].reg] & (1u << g_flags[i].bit))) continue;
        if (g_cpu_flags[0]) kstrlcat(g_cpu_flags, " ", sizeof(g_cpu_flags));
        kstrlcat(g_cpu_flags, g_flags[i].name, sizeof(g_cpu_flags));
    }
    g_mhz = cpu_mhz(cpu_name());

    /* /proc: the folder only (what a build before wrote in it goes) */
    const fs_cred_t* oc = fs_cred_swap(NULL);
    if (fs_find_dir("/proc") >= 0 && (fs_list_files("/proc", NULL, 0) > 0 || fs_list_dirs("/proc", NULL, 0) > 0)) fs_delete("/proc", 1);
    if (fs_find_dir("/proc") < 0) fs_mkdir_p("/proc");
    fs_chmod("/proc", 0555);
    fs_cred_swap(oc);

    /* /sys/devices/system/cpu: which cores there are, each one's place */
    int n = ncpu();
    char path[96], line[256], p2[128];
    ksnprintf(line, sizeof(line), n > 1 ? "0-%d\n" : "0\n", n - 1);
    fs_mkdir_p_sys("/sys/devices/system/cpu");
    put("/sys/devices/system/cpu/online", line);
    put("/sys/devices/system/cpu/possible", line);
    put("/sys/devices/system/cpu/present", line);
    const char *vn, *vt;
    if (spec_report(0, &vn, &vt)) fs_mkdir_p_sys("/sys/devices/system/cpu/vulnerabilities");
    for (int i = 0; spec_report(i, &vn, &vt); i++) {
        ksnprintf(path, sizeof(path), "/sys/devices/system/cpu/vulnerabilities/%s", vn);
        ksnprintf(line, sizeof(line), "%s\n", vt);
        put(path, line);
    }
    for (int i = 0; i < n; i++) {
        const cpu_topo_t* t = cpu_topo(i);
        ksnprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology", i);
        fs_mkdir_p_sys(path);
        char core[128], pkg[128];
        cpu_list(i, 0, core, sizeof(core));
        cpu_list(i, 1, pkg, sizeof(pkg));
        kstrlcat(core, "\n", sizeof(core));
        kstrlcat(pkg, "\n", sizeof(pkg));
        ksnprintf(line, sizeof(line), "%u\n", t->pkg);
        ksnprintf(p2, sizeof(p2), "%s/physical_package_id", path); put(p2, line);
        ksnprintf(p2, sizeof(p2), "%s/die_id", path); put(p2, "0\n");
        ksnprintf(line, sizeof(line), "%u\n", t->core);
        ksnprintf(p2, sizeof(p2), "%s/core_id", path); put(p2, line);
        ksnprintf(p2, sizeof(p2), "%s/thread_siblings_list", path); put(p2, core);
        ksnprintf(p2, sizeof(p2), "%s/core_cpus_list", path); put(p2, core);
        ksnprintf(p2, sizeof(p2), "%s/core_siblings_list", path); put(p2, pkg);
        ksnprintf(p2, sizeof(p2), "%s/package_cpus_list", path); put(p2, pkg);
        cpu_mask(i, 0, core, sizeof(core));
        cpu_mask(i, 1, pkg, sizeof(pkg));
        kstrlcat(core, "\n", sizeof(core));
        kstrlcat(pkg, "\n", sizeof(pkg));
        ksnprintf(p2, sizeof(p2), "%s/thread_siblings", path); put(p2, core);
        ksnprintf(p2, sizeof(p2), "%s/core_cpus", path); put(p2, core);
        ksnprintf(p2, sizeof(p2), "%s/core_siblings", path); put(p2, pkg);
        ksnprintf(p2, sizeof(p2), "%s/package_cpus", path); put(p2, pkg);
        ksnprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq", i);
        fs_mkdir_p_sys(path);
        ksnprintf(line, sizeof(line), "%u\n", g_mhz * 1000u);
        ksnprintf(p2, sizeof(p2), "%s/cpuinfo_max_freq", path); put(p2, line);
        ksnprintf(p2, sizeof(p2), "%s/scaling_cur_freq", path); put(p2, line);
        ksnprintf(p2, sizeof(p2), "%s/cpuinfo_min_freq", path); put(p2, line);
    }
    /* (a start with more cores before: theirs go, or they would be counted) */
    for (int i = n; i < SMP_MAX_CPUS; i++) {
        ksnprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d", i);
        if (fs_find_dir(path) < 0) break;
        oc = fs_cred_swap(NULL);
        fs_delete(path, 1);
        fs_cred_swap(oc);
    }
}
