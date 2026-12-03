/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NUMA_H
#define NUMA_H

#include "types.h"

/*
 * NUMA nodes, from the ACPI SRAT (the System Resource Affinity Table): which
 * node each core and each range of memory belongs to. No SRAT (one socket,
 * most machines): one node, 0, with everything.
 *
 * Nothing is placed by node yet: the kernel heap - all kernel and app
 * memory - lies below 4 GiB, which on a two-socket machine is normally the
 * first node's. /proc/numa shows the nodes and how much of the heap lies in
 * each, so a machine where it matters can be told apart.
 */
#define NUMA_MAX_NODES  8
#define NUMA_MAX_RANGES 16

void numa_init(void);                 /* after smp_init (the cores' APIC ids) */
int  numa_nodes(void);                /* 1 without an SRAT */
int  numa_node_of_cpu(int cpu);       /* 0 when not listed */
int  numa_node_of_addr(uint64_t a);   /* -1 when in no listed range (or 0 without an SRAT) */
int  numa_print(char* out, int cap);  /* /proc/numa */

#endif
