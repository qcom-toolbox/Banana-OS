/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FWPORT_H
#define FWPORT_H
#include <stdio.h>
#include <string.h>

/* The firewall as /proc/net/firewall shows it (net/firewall.c fw_status): may
 * somebody connect to this TCP port? */
static int fw_port_open(const char* text, int port) {
    if (strncmp(text, "Firewall: on", 12)) return 1;
    int otherwise = strstr(text, "new connections: in allowed") != NULL;
    for (const char* l = text; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
        char act[8], rest[200], proto[8] = "";
        int n, lo = 0, hi = 0, at = 0;
        if (sscanf(l, " rule %d: %7s in %199[^\n]", &n, act, rest) != 3) continue;
        if (sscanf(rest, "%7[a-z]%n", proto, &at) == 1 && strcmp(proto, "from")) {
            if (strcmp(proto, "tcp")) continue;
        } else at = 0;
        const char* p = rest + at;
        while (*p == ' ') p++;
        if (sscanf(p, "%d-%d", &lo, &hi) == 1) hi = lo;
        if (lo && (port < lo || port > hi)) continue;
        if (strcmp(act, "deny")) return 1;
        if (!strstr(rest, "from ")) return 0;
    }
    return otherwise;
}
#endif
