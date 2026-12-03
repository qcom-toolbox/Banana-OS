/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "numa.h"
#include "smp.h"
#include "kheap.h"
#include "kstring.h"

const void* acpi_find_table(const char* sig);   /* (kernel/smp.c) */

static int      g_nodes = 1, g_srat;
static int8_t   g_cpu_node[SMP_MAX_CPUS];
static struct { uint64_t base, len; int node; } g_mem[NUMA_MAX_RANGES];
static int      g_nmem;
static uint32_t g_dropped;            /* entries past the tables' room */

static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t* p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

/* proximity domains are any 32-bit numbers: made 0, 1, 2... in the order seen */
static uint32_t g_dom[NUMA_MAX_NODES];
static int node_for(uint32_t dom) {
    for (int i = 0; i < g_nodes; i++) if (g_dom[i] == dom) return i;
    if (g_nodes >= NUMA_MAX_NODES) { g_dropped++; return -1; }
    g_dom[g_nodes] = dom;
    return g_nodes++;
}

static void cpu_node(uint32_t apic, int node) {
    if (node < 0) return;
    for (int c = 0; c < cpu_count() && c < SMP_MAX_CPUS; c++)
        if (smp_apic_id(c) == apic) g_cpu_node[c] = (int8_t)node;
}

void numa_init(void) {
    const uint8_t* t = (const uint8_t*)acpi_find_table("SRAT");
    if (!t) return;
    uint32_t len = rd32(t + 4);
    if (len < 48 || len > (1u << 20)) return;
    g_nodes = 0;
    for (uint32_t o = 48; o + 2 <= len; ) {
        const uint8_t* e = t + o;
        uint8_t type = e[0], el = e[1];
        if (el < 2 || o + el > len) break;
        if (type == 0 && el >= 16 && (rd32(e + 4) & 1)) {          /* a core (local APIC) */
            uint32_t dom = e[2] | (uint32_t)e[9] << 8 | (uint32_t)e[10] << 16 | (uint32_t)e[11] << 24;
            cpu_node(e[3], node_for(dom));
        } else if (type == 1 && el >= 40 && (rd32(e + 28) & 1)) {  /* memory */
            int n = node_for(rd32(e + 2));
            if (n >= 0 && rd64(e + 16)) {
                if (g_nmem < NUMA_MAX_RANGES) { g_mem[g_nmem].base = rd64(e + 8); g_mem[g_nmem].len = rd64(e + 16); g_mem[g_nmem].node = n; g_nmem++; }
                else g_dropped++;
            }
        } else if (type == 2 && el >= 24 && (rd32(e + 12) & 1)) {  /* a core (x2APIC) */
            cpu_node(rd32(e + 8), node_for(rd32(e + 4)));
        }
        o += el;
    }
    if (g_nodes == 0) { g_nodes = 1; return; }
    g_srat = 1;
}

int numa_nodes(void) { return g_nodes; }
int numa_node_of_cpu(int cpu) { return cpu >= 0 && cpu < SMP_MAX_CPUS ? g_cpu_node[cpu] : 0; }
int numa_node_of_addr(uint64_t a) {
    if (!g_srat) return 0;
    for (int i = 0; i < g_nmem; i++) if (a >= g_mem[i].base && a - g_mem[i].base < g_mem[i].len) return g_mem[i].node;
    return -1;
}

/* bytes of [lo, hi) in node n's ranges */
static uint64_t in_node(uint64_t lo, uint64_t hi, int n) {
    if (!g_srat) return n == 0 ? hi - lo : 0;
    uint64_t sum = 0;
    for (int i = 0; i < g_nmem; i++) {
        if (g_mem[i].node != n) continue;
        uint64_t a = g_mem[i].base > lo ? g_mem[i].base : lo;
        uint64_t e = g_mem[i].base + g_mem[i].len < hi ? g_mem[i].base + g_mem[i].len : hi;
        if (e > a) sum += e - a;
    }
    return sum;
}

int numa_print(char* out, int cap) {
    int k = 0;
    if (cap <= 0) return 0;
    out[0] = 0;
#define P(...) do { if (k < cap) { int w = ksnprintf(out + k, (size_t)(cap - k), __VA_ARGS__); if (w > 0) k += w; } } while (0)
    P("nodes %d (%s)\n", g_nodes, g_srat ? "ACPI SRAT" : "no ACPI SRAT: one node");
    uintptr_t hlo[8], hhi[8];
    int nh = kheap_regions(hlo, hhi, 8);
    for (int n = 0; n < g_nodes; n++) {
        uint64_t mem = 0, heap = 0;
        for (int i = 0; i < g_nmem; i++) if (g_mem[i].node == n) mem += g_mem[i].len;
        for (int i = 0; i < nh; i++) heap += in_node(hlo[i], hhi[i], n);
        P("node %d: cpus", n);
        for (int c = 0; c < cpu_count() && c < SMP_MAX_CPUS; c++) if (g_cpu_node[c] == n) P(" %d", c);
        if (g_srat) P(", memory %llu MiB", (unsigned long long)(mem >> 20));
        P(", kernel heap %llu MiB\n", (unsigned long long)(heap >> 20));
    }
    if (g_dropped) P("(%u SRAT entries past this kernel's room)\n", (unsigned)g_dropped);
#undef P
    return k < cap ? k : cap - 1;
}
