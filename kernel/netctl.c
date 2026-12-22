/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "netctl.h"
#include "kstring.h"
#include "timer.h"
#include "../net/net.h"
#include "../net/ipv6.h"
#include "../net/firewall.h"
#include "../net/netconf.h"
#include "../fs/fsdisk.h"

static int g_saved;                              /* what saving the last order gave (netconf_save_*) */

static void line(textbuf_t* tb, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void line(textbuf_t* tb, const char* fmt, ...) {
    char b[256];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    kvsnprintf(b, sizeof(b), fmt, ap);
    __builtin_va_end(ap);
    tb_line(tb, b);
}

static void device(textbuf_t* tb, netdev_t* d) {
    netif_t* nif = net_if();
    int active = d == nif->dev;
    char ip[16], mask[16], gw[16], dns[16], irq[16] = "";
    line(tb, "%s: flags=<%sBROADCAST%s>  mtu 1500%s", d->ifname, active ? "UP," : "",
         (d->link_up ? d->link_up(d) : !d->is_wifi) ? ",RUNNING" : ",NO-CARRIER",
         active ? "" : "   (inactive - `ifconfig <name> up` to use it)");
    if (active && nif->configured) {
        ip4_to_str(nif->ip, ip);
        ip4_to_str(nif->netmask, mask);
        ip4_to_str(nif->gateway, gw);
        ip4_to_str(nif->dns, dns);
        line(tb, "        inet %s  netmask %s  gateway %s", ip, mask, gw);
        if (nif->dhcp) line(tb, "        dns %s  (dhcp %s, lease %us, obtained %us ago)", dns, dhcp_state_str(), nif->lease_s,
                            (timer_ms() - nif->bound_ms) / 1000u);
        else line(tb, "        dns %s  (static)", dns);
    } else if (active) {
        line(tb, "        inet (none)  - dhcp: %s", nif->dhcp ? dhcp_state_str() : "off");
    }
    if (d->irq != 0xFF) ksnprintf(irq, sizeof(irq), ", irq %u", d->irq);
    line(tb, "        ether %02x:%02x:%02x:%02x:%02x:%02x  (%s%s)", d->mac[0], d->mac[1], d->mac[2], d->mac[3], d->mac[4], d->mac[5], d->model, irq);
    line(tb, "        RX packets %u  bytes %u  errors %u", d->rx_packets, d->rx_bytes, d->rx_errors);
    line(tb, "        TX packets %u  bytes %u  errors %u", d->tx_packets, d->tx_bytes, d->tx_errors);
}

/* "key: value" lines, an empty one, then the cards as ifconfig shows them */
void netctl_interfaces(textbuf_t* tb) {
    int p = netconf_priority();
    line(tb, "priority: %s", p == NET_PRIORITY_WIFI ? "wifi" : p == NET_PRIORITY_ETHERNET ? "ethernet" : "auto");
    line(tb, "active: %s", net_if()->dev ? net_if()->dev->ifname : "(none)");
    line(tb, "cards: %d", net_device_count());
    line(tb, "configured: %d", net_if()->configured ? 1 : 0);
    if (netconf_pins_iface()) line(tb, "pinned: %s", netconf_pinned_iface());
    line(tb, "saved: %d", g_saved);
    line(tb, "installed: %d", fsdisk_is_installed() ? 1 : 0);
    tb_line(tb, "");
    if (!net_device_count()) tb_line(tb, "(no network card found - PCI e1000/RTL8139, or a USB RTL8152/CDC-ECM adapter)");
    for (int i = 0; i < net_device_count(); i++) device(tb, net_device_at(i));
    tb_line(tb, "lo: inet 127.0.0.1  netmask 255.0.0.0");
}

void netctl_ipv6(textbuf_t* tb) {
    ip6_t a;
    char t[48];
    int plen = 0;
    if (!ipv6_enabled()) { tb_line(tb, "IPv6: off (toggle6 on turns it on)"); return; }
    tb_line(tb, "IPv6: on");
    if (ipv6_link_local(&a)) { ip6_format(&a, t, sizeof(t)); line(tb, "        inet6 %s/64  scope link", t); }
    if (ipv6_global(&a, &plen)) { ip6_format(&a, t, sizeof(t)); line(tb, "        inet6 %s/%d  scope global", t, plen); }
    else tb_line(tb, "        (no global address yet: no router advertisement)");
    if (ipv6_router(&a)) { ip6_format(&a, t, sizeof(t)); line(tb, "        router %s", t); }
    if (ipv6_dns(&a)) { ip6_format(&a, t, sizeof(t)); line(tb, "        dns %s", t); }
}

void netctl_firewall(textbuf_t* tb) {
    uint16_t p[32];
    line(tb, "Firewall: %s", fw_enabled() ? "on - new connections from outside are refused but for the ports below"
                                          : "off (firewall on turns it on)");
    for (int k = 0; k < 2; k++) {
        int n = fw_ports(k ? FW_UDP : FW_TCP, p, 32);
        char l[240];
        int o = ksnprintf(l, sizeof(l), "  allowed in, %s:%s", k ? "UDP" : "TCP", n ? "" : " none");
        for (int i = 0; i < n && o < (int)sizeof(l) - 8; i++) o += ksnprintf(l + o, sizeof(l) - (size_t)o, " %u", p[i]);
        tb_line(tb, l);
    }
    line(tb, "  ping from outside: %s", fw_ping_allowed() ? "answered" : "not answered");
    line(tb, "  blocked so far: %u", fw_blocked_count());
    char log[16][64];
    int n = fw_log(log, 16);
    for (int i = 0; i < n; i++) line(tb, "blocked: %s", log[i]);
}

/* ── orders ── */

static netdev_t* card(const char* name) {
    for (int i = 0; i < net_device_count(); i++)
        if (!strcmp(net_device_at(i)->ifname, name)) return net_device_at(i);
    return NULL;
}

static int on_off(const char* s) { return !strcmp(s, "on") ? 1 : !strcmp(s, "off") ? 0 : -1; }

static int interfaces(int argc, char** a) {
    if (argc == 2 && !strcmp(a[0], "priority")) {
        int p = !strcmp(a[1], "auto") ? NET_PRIORITY_AUTO : !strcmp(a[1], "ethernet") ? NET_PRIORITY_ETHERNET :
                !strcmp(a[1], "wifi") ? NET_PRIORITY_WIFI : -1;
        if (p < 0) return -22;
        g_saved = netconf_set_priority(p);
        return 0;
    }
    if (argc == 1 && !strcmp(a[0], "reset")) {     /* the saved settings forgotten: DHCP on the default card again */
        g_saved = netconf_forget();
        net_reselect();
        if (net_if()->dev) net_select_device(net_if()->dev);
        return 0;
    }
    if (argc == 1 && !strcmp(a[0], "dhcp")) {
        if (!net_if()->dev) return -19;
        dhcp_start();
        g_saved = netconf_use_dhcp();
        return 0;
    }
    if (argc == 2 && !strcmp(a[0], "up")) {        /* with its saved static addresses if it has some, DHCP otherwise */
        netdev_t* d = card(a[1]);
        if (!d) return -19;
        if (netconf_claims(d) && netconf_is_static()) { netconf_apply_to(d); return 0; }
        net_select_device(d);
        g_saved = netconf_save_dhcp(d);
        return 0;
    }
    if (argc == 6 && !strcmp(a[0], "static")) {
        ip4_t v[4];
        for (int i = 0; i < 4; i++) if (!str_to_ip4(a[2 + i], &v[i])) return -22;
        if (!v[0]) return -22;
        netdev_t* d = strcmp(a[1], "-") ? card(a[1]) : net_if()->dev;
        if (!d) return -19;
        if (d != net_if()->dev) net_select_device(d);
        net_set_static(v[0], v[1], v[2], v[3]);
        g_saved = netconf_save_static(net_if()->dev, v[0], v[1], v[2], net_if()->dns);
        return 0;
    }
    return -22;
}

static int firewall(int argc, char** a) {
    if (argc == 1 && on_off(a[0]) >= 0) { fw_enable(on_off(a[0])); return 0; }
    if (argc == 2 && !strcmp(a[0], "ping") && on_off(a[1]) >= 0) { fw_set_ping(on_off(a[1])); return 0; }
    if (argc == 3 && (!strcmp(a[0], "allow") || !strcmp(a[0], "deny"))) {
        int proto = !strcmp(a[1], "udp") ? FW_UDP : !strcmp(a[1], "tcp") ? FW_TCP : 0;
        uint32_t port = 0;
        if (!proto || !k_parse_u32(a[2], &port) || !port || port > 65535) return -22;
        return fw_allow(proto, (uint16_t)port, a[0][0] == 'a') < 0 ? -28 : 0;
    }
    return -22;
}

int netctl_write(const char* name, const char* order) {
    char b[256], *a[8];
    int n = 0;
    if (kstrlcpy(b, order, sizeof(b)) >= sizeof(b)) return -22;
    for (char* p = b; *p;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (n == 8) return -22;
        a[n++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = 0;
    }
    if (!n) return -22;
    if (!strcmp(name, "interfaces")) return interfaces(n, a);
    if (!strcmp(name, "firewall")) return firewall(n, a);
    if (!strcmp(name, "ipv6") && n == 1 && on_off(a[0]) >= 0) { ipv6_enable(on_off(a[0])); return 0; }
    return -22;
}
