/* SPDX-License-Identifier: GPL-3.0-or-later */
/* web addresses taken apart (http.h) */
#include "http.h"
#include "ipv6.h"
#include "kstring.h"

int url_parse(const char* s, url_t* out) {
    memset(out, 0, sizeof(*out));
    if (strncasecmp(s, "https://", 8) == 0) { out->https = 1; s += 8; }
    else if (strncasecmp(s, "http://", 7) == 0) { s += 7; }
    else if (strstr(s, "://")) return 0;             /* ftp:// etc. */
    out->port = out->https ? 443 : 80;

    /* IPv6 literals must be bracketed: http://[::1]:8080/path. The
     * parsed host excludes brackets (DNS/TLS), authorities put them back. */
    uint32_t i = 0;
    if (*s == '[') {
        s++;
        while (s[i] && s[i] != ']') {
            if (i + 1 >= sizeof(out->host)) return 0;
            out->host[i] = s[i]; i++;
        }
        if (s[i] != ']') return 0;
        out->host[i] = 0;
        ip6_t ip;
        if (!ip6_parse(out->host, &ip)) return 0;
        s += i + 1;
    } else {
        while (s[i] && s[i] != '/' && s[i] != ':' && s[i] != '?' && s[i] != '#') {
            if (i + 1 >= sizeof(out->host)) return 0;
            out->host[i] = s[i]; i++;
        }
        out->host[i] = 0;
        s += i;
    }
    if (!out->host[0]) return 0;
    if (*s == ':') {
        uint32_t port;
        int n = k_parse_u32(s + 1, &port);
        if (n == 0 || port == 0 || port > 65535) return 0;
        out->port = (uint16_t)port;
        s += 1 + n;
    }
    if (*s && *s != '/' && *s != '?' && *s != '#') return 0;
    /* path: keep the query, drop any #fragment (never sent to servers) */
    uint32_t o = 0;
    if (*s != '/') out->path[o++] = '/';
    for (; *s && *s != '#'; s++) {
        if (o + 4 >= sizeof(out->path)) return 0;
        if (*s == ' ') {                    /* be forgiving about spaces */
            out->path[o++] = '%'; out->path[o++] = '2'; out->path[o++] = '0';
        } else {
            out->path[o++] = *s;
        }
    }
    out->path[o] = '\0';
    return 1;
}
