/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "net.h"
#include "ipv6.h"
#include "netconf.h"
#include "tcp.h"
#include "kstring.h"
#include "serial.h"
#include "timer.h"
#include "task.h"
#include "terminal.h"
#include "keyboard.h"
#include "gui.h"
#include "random.h"
#include "netlock.h"
#include "msi.h"
#include "smp.h"
#include "kheap.h"
#include "../kernel/usock.h"
#include "../kernel/kfile.h"
#include "../kernel/app.h"

const uint8_t ETH_BROADCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static netif_t  g_if;
static int      g_netd_pid = -1;
static volatile uint64_t g_waiters[TASK_MAX / 64];   /* the tasks sleeping in net_wait() */
static uint32_t g_last_timer_ms;
static int      g_in_poll;

#define NET_MAX_DEVS 16
static netdev_t* g_devs[NET_MAX_DEVS];
static int       g_ndevs;

netif_t* net_if(void) { return &g_if; }

const char* net_strerror(int err) {
    switch (err) {
    case NET_OK:           return "success";
    case NET_ERR_TIMEOUT:  return "connection timed out";
    case NET_ERR_RESET:    return "connection reset by peer";
    case NET_ERR_REFUSED:  return "connection refused";
    case NET_ERR_NOROUTE:  return "no route to host";
    case NET_ERR_NOMEM:    return "out of memory";
    case NET_ERR_CLOSED:   return "connection closed";
    case NET_ERR_DNS:      return "could not resolve host";
    case NET_ERR_NOTREADY: return "network is not configured (no DHCP lease yet?)";
    case NET_ERR_NODEV:    return "no network card found";
    case NET_ERR_PROTO:    return "protocol error";
    case NET_ERR_INTR:     return "interrupted";
    case NET_ERR_FIREWALL: return "refused by this computer's firewall";
    default:               return "unknown error";
    }
}

/* ── checksums / formatting ─────────────────────────────────────── */

uint32_t net_csum_add(uint32_t sum, const void* data, uint32_t len) {
    const uint8_t* p = (const uint8_t*)data;
    while (len > 1) {
        sum += (uint32_t)((p[0] << 8) | p[1]);
        p += 2;
        len -= 2;
    }
    if (len) sum += (uint32_t)(p[0] << 8);
    return sum;
}

uint16_t net_csum_fold(uint32_t sum) {
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

uint16_t net_checksum(const void* data, uint32_t len) {
    return net_csum_fold(net_csum_add(0, data, len));
}

void ip4_to_str(ip4_t ip, char out[16]) {
    ksnprintf(out, 16, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);
}

int str_to_ip4(const char* s, ip4_t* out) {
    ip4_t v = 0;
    for (int part = 0; part < 4; part++) {
        uint32_t n;
        int used = k_parse_u32(s, &n);
        if (used == 0 || used > 3 || n > 255) return 0;
        v = (v << 8) | n;
        s += used;
        if (part < 3) {
            if (*s != '.') return 0;
            s++;
        }
    }
    if (*s) return 0;
    *out = v;
    return 1;
}

/* ── Ethernet ───────────────────────────────────────────────────── */

/* Frames sent on another core (a socket call there, netlock.h): the card
 * is the boot core's, so they wait here for netd (in order: a frame sent on
 * the boot core goes after them). Full: dropped, as a busy card would. */
#define TXQ_N 64
static uint8_t* g_txq[TXQ_N];
static uint16_t g_txq_len[TXQ_N];
static netdev_t* g_txq_dev[TXQ_N];
static uint32_t g_txq_head, g_txq_n;
static uint64_t g_txq_total, g_txq_dropped;
static uint64_t g_tx_here, g_rx_here_runs, g_rx_here_frames, g_rx_here_busy;

static void txq_drain(void) {
    while (g_txq_n) {
        uint32_t i = g_txq_head;
        if (g_txq_dev[i] == g_if.dev && g_if.dev) g_if.dev->send(g_if.dev, g_txq[i], g_txq_len[i]);
        g_txq_head = (i + 1) % TXQ_N;
        g_txq_n--;
    }
}

int eth_send(const uint8_t dst[6], uint16_t type, const void* payload, uint32_t len) {
    NET_GUARD;
    if (!g_if.dev) return NET_ERR_NODEV;
    if (len > ETH_FRAME_MAX - 14) return NET_ERR_PROTO;
    static uint8_t frame[ETH_FRAME_MAX];   /* stack is non-reentrant: see net.h */
    uint8_t* f = frame;
    /* the boot core sends; so does another one when the card allows it and
     * nothing queued is waiting to go first */
    int here = cpu_id() == 0 || (g_if.dev->any_core && !g_txq_n);
    if (here && cpu_id() != 0) g_tx_here++;
    if (!here) {
        if (g_txq_n >= TXQ_N) { g_txq_dropped++; return NET_ERR_NOMEM; }
        uint32_t i = (g_txq_head + g_txq_n) % TXQ_N;
        if (!g_txq[i]) g_txq[i] = (uint8_t*)kmalloc(ETH_FRAME_MAX);
        if (!g_txq[i]) { g_txq_dropped++; return NET_ERR_NOMEM; }
        f = g_txq[i];
    } else txq_drain();
    memcpy(f, dst, 6);
    memcpy(f + 6, g_if.dev->mac, 6);
    wr16(f + 12, type);
    memcpy(f + 14, payload, len);
    if (!here) {
        uint32_t i = (g_txq_head + g_txq_n) % TXQ_N;
        g_txq_len[i] = (uint16_t)(len + 14);
        g_txq_dev[i] = g_if.dev;
        g_txq_n++;
        g_txq_total++;
        net_kick();
        return NET_OK;
    }
    return g_if.dev->send(g_if.dev, f, len + 14) == 0 ? NET_OK : NET_ERR_NOMEM;
}

void net_txq_stats(uint64_t* queued, uint64_t* dropped) { *queued = g_txq_total; *dropped = g_txq_dropped; }
void net_here_stats(uint64_t* runs, uint64_t* frames, uint64_t* busy, uint64_t* sent) {
    *runs = g_rx_here_runs; *frames = g_rx_here_frames; *busy = g_rx_here_busy; *sent = g_tx_here;
}

void net_rx(netdev_t* nd, const uint8_t* frame, uint32_t len) {
    NET_GUARD;
    random_add_jitter();
    if (nd != g_if.dev) return;       /* only the active interface talks IP */
    if (len < 14) return;
    uint16_t type = rd16(frame + 12);
    if (type == ETH_TYPE_ARP) arp_rx(frame + 14, len - 14);
    else if (type == ETH_TYPE_IP) {
        /* Loopback endpoints are private to the software path. In
         * particular, a physical packet must not bypass the firewall by
         * pretending to originate from 127/8. */
        if (len >= 34 && (frame[26] == 127 || frame[30] == 127)) return;
        /* (nor from this computer's own address, which the firewall trusts) */
        if (len >= 34 && g_if.configured && rd32(frame + 26) == g_if.ip) return;
        ip_rx(frame + 14, len - 14);
    } else if (type == 0x86DD) {
        if (len >= 54 &&
            (ip6_is_loopback((const ip6_t*)(frame + 22)) ||
             ip6_is_loopback((const ip6_t*)(frame + 38)))) return;
        ipv6_rx(frame + 14, len - 14);
    }
}

/* ── polling / waiting ──────────────────────────────────────────── */

void net_irq_notify(void) {
    if (msi_bh_here()) return;     /* (net_rx_here runs next, on this core) */
    /* IRQ context: just make sure someone runs net_poll() soon */
    if (g_netd_pid >= 0) task_wake(g_netd_pid);
    net_wake_waiters();
}

/* the tasks sleeping in net_wait look again now (any core) */
void net_wake_waiters(void) {
    /* (and the services asleep in poll() on sockets and pipes at once: they
     * wait for the pipes' generation, which this moves too) */
    kfile_changed();
    for (int k = 0; k < TASK_MAX / 64; k++) {
        uint64_t w = g_waiters[k];
        for (int b = 0; w; b++, w >>= 1)
            if (w & 1) task_wake(k * 64 + b);
    }
}

/* packets to ourselves, IPv4 and IPv6 */
static int loop_pending(void) { return ip_loopback_pending() + ipv6_loopback_pending(); }
static void loop_drain(void) { ip_loopback_drain(); ipv6_loopback_drain(); }

/* another core, after a socket call there (kernel/usock.c): what it sent to
 * this machine is delivered now (the peer's ACKs, window updates and data
 * too, up to 16 rounds), and whoever waits for it looks again */
void net_local_deliver(void) {
    NET_GUARD;
    tcp_flush();
    int any = 0;
    for (int k = 0; k < 16 && loop_pending(); k++) {
        loop_drain();
        tcp_flush();
        any = 1;
    }
    if (loop_pending()) net_kick();
    if (any) net_wake_waiters();
}

/* any core: netd runs net_poll soon */
void net_kick(void) {
    if (g_netd_pid >= 0) task_wake(g_netd_pid);
}

/* An MSI's bottom half on another core (drivers/msi.c, interrupts off):
 * the cards that allow it (any_core) drained here, the stack's work for
 * what they bring done here too - if the lock is had within 20 us; else,
 * and for the other cards, timers and the rest, netd. */
void net_rx_here(void) {
    if (cpu_id() == 0 || !net_trylock()) { g_rx_here_busy++; net_kick(); return; }
    if (g_in_poll) { net_unlock(); net_kick(); return; }
    g_in_poll = 1;
    int frames = 0, other = 0;
    for (int round = 0; round < 4; round++) {
        int got = 0;
        for (int i = 0; i < g_ndevs; i++) {
            if (!g_devs[i]->present) continue;
            if (g_devs[i]->any_core) got += g_devs[i]->poll(g_devs[i]);
            else other = 1;
        }
        frames += got;
        if (!got) break;
    }
    tcp_flush();
    for (int k = 0; k < 16 && loop_pending(); k++) { loop_drain(); tcp_flush(); }
    g_in_poll = 0;
    int queued = g_txq_n != 0;
    net_unlock();
    g_rx_here_runs++;
    g_rx_here_frames += (uint64_t)frames;
    if (frames) net_wake_waiters();
    if (other || queued) net_kick();
}

void net_poll(void) {
    NET_GUARD;
    if (g_in_poll) return;
    g_in_poll = 1;
    txq_drain();                   /* (frames other cores sent) */
    usock_reap();                  /* (sockets other cores let go) */
    /* every card is drained (inactive ones just drop their frames) */
    int frames = 0;
    for (int i = 0; i < g_ndevs; i++)
        if (g_devs[i]->present) frames += g_devs[i]->poll(g_devs[i]);
    /* Local sockets and their TCP timers do not require a physical NIC. */
    ip_loopback_drain();
    ipv6_loopback_drain();
    uint32_t now = timer_ms();
    if ((uint32_t)(now - g_last_timer_ms) >= 10) {
        g_last_timer_ms = now;
        if (g_if.dev) {
            arp_timer();
            ipv6_timer();
            dhcp_timer();
        }
        tcp_timer();
    }
    tcp_flush();   /* delayed ACKs / window updates owed after this batch */
    /* what that sent to ourselves (ACKs, more data), at once: a loopback
     * round trip in one poll (bounded: the rest at the next) */
    int any = 0;
    for (int k = 0; k < 16 && loop_pending(); k++) {
        loop_drain();
        tcp_flush();
        any = 1;
    }
    /* (what came in: the sockets waited for may be ready - a sleeper is
     * not woken by the card's interrupt alone, which comes before this) */
    if (any || frames > 0) net_wake_waiters();
    g_in_poll = 0;
}

/* how long a blocking wait sleeps before it looks again by itself: a
 * service (init's, no window to keep painting) sleeps until woken -
 * by the network, a pipe, a signal - or 500 ms; the rest 20 ms at most
 * (net_wait keeps the desktop going meanwhile) */
uint32_t net_nap(uint32_t want) {
    uint32_t cap = app_cur_daemon() ? 500 : 20;
    if (want > cap) want = cap;
    return want ? want : 1;
}

void net_wait(uint32_t max_ms) {
    int vt = terminal_vt_get_active();
    net_poll();
    int held = net_lock_drop();        /* (no one else can have it while this sleeps) */
    /* keep the desktop alive while a network command blocks a window's shell */
    gui_poll();
    terminal_vt_set_active(vt);
    if (max_ms) {
        int pid = task_current_pid();
        if (pid >= 0 && pid < TASK_MAX) __sync_fetch_and_or(&g_waiters[pid / 64], 1ull << (pid % 64));
        task_sleep_ms(max_ms);
        if (pid >= 0 && pid < TASK_MAX) __sync_fetch_and_and(&g_waiters[pid / 64], ~(1ull << (pid % 64)));
        terminal_vt_set_active(vt);
    }
    net_lock_take(held);
    net_poll();
}

/* net_wait, for a caller that read kpipe_generation() before it looked
 * for what it waits for: what came in since (net_wake_waiters moves that
 * counter) ends the sleep at once - no wake is lost in between, so the
 * sleep can be long (net_nap: a service's 500 ms) */
void net_wait_gen(uint32_t gen, uint32_t max_ms) {
    int vt = terminal_vt_get_active();
    net_poll();
    int held = net_lock_drop();
    gui_poll();
    terminal_vt_set_active(vt);
    if (max_ms) {
        kpipe_sleep(gen, max_ms);
        terminal_vt_set_active(vt);
    }
    net_lock_take(held);
    net_poll();
}

int net_wait_configured(uint32_t timeout_ms) {
    uint32_t start = timer_ms();
    while (!g_if.configured) {
        if (!g_if.dev) return 0;
        if ((uint32_t)(timer_ms() - start) >= timeout_ms) return 0;
        if (net_interrupted()) return 0;
        net_wait(20);
    }
    return 1;
}

/* an app's blocking socket call (kernel/usock.c, net_sockwait) ends at
 * once when a signal comes for it (EINTR), not at its next look - only
 * there: a DNS lookup or a download is not cut short by one */
static int (*g_sig_intr)(void);
static volatile uint8_t g_sockwait[TASK_MAX];
void net_set_sig_intr(int (*fn)(void)) { g_sig_intr = fn; }
void net_sockwait(int on) {
    int pid = task_current_pid();
    if (pid >= 0 && pid < TASK_MAX) g_sockwait[pid] = (uint8_t)on;
}

int net_interrupted(void) {
    int pid = task_current_pid();
    if (pid >= 0 && pid < TASK_MAX && g_sockwait[pid] && g_sig_intr && g_sig_intr()) return 1;
    /* only the window (or console) the user is typing into can be ^C'd */
    if (gui_focused_vt() != terminal_vt_get_active()) return 0;
    return keyboard_try_getchar() == 3;
}

/* An alternative must remain the best choice for three seconds before
 * switching. Re-evaluate upward preferences too, so plugging Ethernet back
 * in restores it. Equal-ranked links keep the current connection. */
static netdev_t* g_candidate;
static uint32_t g_candidate_since;
static netdev_t* preferred(void) {
    return netpolicy_choose(g_devs, g_ndevs, g_if.dev,
                            netconf_priority(), netconf_pinned_iface());
}
void net_reselect(void) {
    netdev_t* best = preferred();
    g_candidate = NULL;
    if (!best || best == g_if.dev) return;
    if (netconf_claims(best)) netconf_apply_to(best);
    else net_select_device(best);
}
static void failover(void) {
    netdev_t* best = preferred();
    if (!best || best == g_if.dev) { g_candidate = NULL; return; }
    uint32_t now = timer_ms();
    if (best != g_candidate) { g_candidate = best; g_candidate_since = now; return; }
    if ((uint32_t)(now - g_candidate_since) >= 3000) net_reselect();
}

static void netd_entry(void) {
    uint32_t last_check = 0;
    for (;;) {
        net_poll();
        if ((uint32_t)(timer_ms() - last_check) >= 1000) { last_check = timer_ms(); failover(); }
        /* NIC interrupts cut this short; otherwise it's the TCP/DHCP/ARP
         * timer resolution */
        task_sleep_ms(20);
    }
}

void net_set_static(ip4_t ip, ip4_t mask, ip4_t gw, ip4_t dns) {
    NET_GUARD;
    dhcp_stop();   /* or the next lease renewal would overwrite this */
    g_if.ip = ip;
    g_if.netmask = mask;
    g_if.gateway = gw;
    if (dns) g_if.dns = dns;
    g_if.dhcp = 0;
    g_if.configured = (ip != 0);
    g_if.bound_ms = timer_ms();
}

/* ── interfaces ─────────────────────────────────────────────────── */

int net_device_count(void) { return g_ndevs; }
netdev_t* net_device_at(int i) { return (i >= 0 && i < g_ndevs) ? g_devs[i] : NULL; }

void net_select_device(netdev_t* nd) {
    NET_GUARD;
    int changed = g_if.dev != nd;
    if (changed) tcp_network_changed();
    g_if.dev = nd;
    g_if.configured = 0;
    g_if.ip = g_if.netmask = g_if.gateway = g_if.dns = 0;
    g_if.lease_s = 0;
    arp_flush();                       /* neighbours of the old network */
    if (changed) { ipv6_network_changed(); dns_flush_cache(); }
    if (!nd) { dhcp_stop(); return; }
    klog("net: using %s (%s)\n", nd->ifname, nd->model);
    dhcp_start();
}

void net_register_device(netdev_t* nd) {
    NET_GUARD;
    if (g_ndevs >= NET_MAX_DEVS) return;
    /* Pick an unused name, including after a USB unplug/replug hole. */
    const char* prefix = nd->is_wifi ? "wlan" : nd->is_usb ? "usb" : "eth";
    for (int n = 0; n < NET_MAX_DEVS; n++) {
        ksnprintf(nd->ifname, sizeof(nd->ifname), "%s%d", prefix, n);
        int used = 0;
        for (int i = 0; i < g_ndevs; i++)
            if (!strcmp(g_devs[i]->ifname, nd->ifname)) used = 1;
        if (!used) break;
    }
    nd->present = 1;
    g_devs[g_ndevs++] = nd;
    random_add_entropy(nd->mac, 6);
    klog("net: %s: %s, mac %02x:%02x:%02x:%02x:%02x:%02x\n", nd->ifname, nd->model,
         nd->mac[0], nd->mac[1], nd->mac[2], nd->mac[3], nd->mac[4], nd->mac[5]);
    if (!g_if.dev) {
        netdev_t* best = preferred();
        /* Keep an unconnected wired card visible for DHCP retries. Never
         * activate an unauthenticated radio as a fallback. */
        if (!best && !nd->is_wifi) best = nd;
        if (best) {
            if (netconf_claims(best)) netconf_apply_to(best);
            else net_select_device(best);
        }
    }
    /* Connected hotplug candidates use the same debounce as cable changes. */
}

void net_unregister_device(netdev_t* nd) {
    NET_GUARD;
    int k = 0;
    for (int i = 0; i < g_ndevs; i++) if (g_devs[i] != nd) g_devs[k++] = g_devs[i];
    g_ndevs = k;
    nd->present = 0;
    if (g_candidate == nd) g_candidate = NULL;
    if (g_if.dev == nd) { net_select_device(NULL); net_reselect(); }
}

void net_init(void) {
    memset(&g_if, 0, sizeof(g_if));
    igc_probe_all();
    r8125_probe_all();
    aqc107_probe_all();
    bcm5720_probe_all();
    ath9280_probe_all();
    ath9380_probe_all();
    netdev_t* nd = e1000_probe();
    if (nd) net_register_device(nd);
    nd = r8169_probe();
    if (nd) net_register_device(nd);
    nd = rtl8139_probe();
    if (nd) net_register_device(nd);
    nd = pcnet_probe();
    if (nd) net_register_device(nd);
    nd = virtio_net_probe();
    if (nd) net_register_device(nd);
    if (!g_ndevs) klog("net: no PCI network card found\n");
    /* always running: a USB adapter may show up later */
    g_netd_pid = task_create("netd", netd_entry);
}
