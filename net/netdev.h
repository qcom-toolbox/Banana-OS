/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NETDEV_H
#define NETDEV_H

#include "types.h"

/* A network interface card driver, as seen by the network stack. Frames
 * are complete Ethernet frames without the FCS (the NIC appends/strips
 * the CRC). Received frames are handed to net_rx() from poll(). */

#define ETH_FRAME_MAX 1514

typedef struct netdev {
    const char* name;          /* driver name, e.g. "e1000" */
    const char* model;         /* human readable chip name */
    char        ifname[8];     /* "eth0", "usb0": assigned by net_register_device() */
    int         is_usb;
    int         present;       /* 0 once a USB adapter was unplugged */
    uint8_t     mac[6];
    uint8_t     irq;           /* legacy PCI IRQ line, 0xFF if none */

    int  (*send)(struct netdev* nd, const void* frame, uint32_t len); /* 0 = queued */
    int  (*poll)(struct netdev* nd);      /* delivers pending RX frames; returns count */
    int  (*link_up)(struct netdev* nd);

    uint32_t rx_packets, tx_packets, rx_bytes, tx_bytes, rx_errors, tx_errors, rx_dropped;
    void*    priv;
    /* every multicast frame in too (IPv6 neighbor discovery); NULL if the
     * card takes them anyway */
    void (*set_multicast)(struct netdev* nd, int all);
    int is_wifi; /* link_up requires successful association and authentication */
    /* send and poll only touch the card's registers and rings: any core may
     * call them under the network lock (net/netlock.h) - not USB adapters,
     * whose transfers are the boot core's */
    int any_core;
} netdev_t;

/* Drivers: each returns a ready-to-use device, or NULL if its hardware
 * isn't present. */
netdev_t* e1000_probe(void);
void ath9380_probe_all(void);   /* experimental AR9380 2.2 legacy 2.4 GHz */
void ath9280_probe_all(void);   /* experimental AR9280 2.0/2.1 legacy 2.4 GHz */
void bcm5720_probe_all(void);   /* experimental A0 copper, no active APE/BMC */
void aqc107_probe_all(void);    /* experimental Atlantic B0/B1, flash firmware 2.x/3.x */
void r8125_probe_all(void);     /* independent RTL8125/A/B/D contexts */
void igc_probe_all(void);       /* independent I225-V/I226-V contexts */
netdev_t* rtl8139_probe(void);
netdev_t* r8169_probe(void);      /* Realtek RTL8111/8168, RTL8169, RTL8101/8102 */
netdev_t* pcnet_probe(void);     /* AMD PCnet-PCI II / PCnet-FAST III (VirtualBox) */
netdev_t* virtio_net_probe(void); /* virtio-net, legacy or modern (VirtualBox, QEMU, clouds) */

/* Implemented by the stack (net/net.c): one received Ethernet frame. */
void net_rx(netdev_t* nd, const uint8_t* frame, uint32_t len);

/* Drivers found at runtime (USB adapters) announce/withdraw themselves.
 * Selection follows the saved media preference and carrier state. */
void net_register_device(netdev_t* nd);
void net_unregister_device(netdev_t* nd);

/* Implemented by the stack: a NIC interrupt arrived (wake whoever waits). */
void net_irq_notify(void);

#endif
