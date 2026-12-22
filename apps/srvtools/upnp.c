/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SSDP discovery (multicast, and straight to the router), the router's
 * description, then WANIPConnection / WANPPPConnection SOAP calls */
#include "upnp.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define DESC_MAX 65536

static char g_location[512], g_control[1024], g_service[96], g_reply[DESC_MAX];

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ── discovery ── */

static int location(const char* s) {
    const char* v = strcasestr(s, "\nLOCATION:");
    if (!v) return 0;
    v += 10;
    v += strspn(v, " \t");
    snprintf(g_location, sizeof(g_location), "%.*s", (int)strcspn(v, "\r\n"), v);
    return !strncmp(g_location, "http://", 7);
}

static int discover(const char* gateway, char* err, size_t cap) {
    static const char* const ST[] = {
        "urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:service:WANIPConnection:1", "upnp:rootdevice",
    };
    struct sockaddr_in to[2] = { { .sin_family = AF_INET, .sin_port = htons(1900) }, { .sin_family = AF_INET, .sin_port = htons(1900) } };
    int n = 1, fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { snprintf(err, cap, "%s", strerror(errno)); return -1; }
    inet_pton(AF_INET, "239.255.255.250", &to[0].sin_addr);
    if (inet_pton(AF_INET, gateway, &to[1].sin_addr) == 1 && to[1].sin_addr.s_addr) n = 2;   /* (many answer a search sent straight to them) */
    for (int round = 0; round < 3; round++) {
        for (size_t t = 0; t < sizeof(ST) / sizeof(ST[0]); t++) {
            char m[256];
            int l = snprintf(m, sizeof(m), "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: %s\r\n\r\n", ST[t]);
            for (int i = 0; i < n; i++) sendto(fd, m, (size_t)l, 0, (struct sockaddr*)&to[i], sizeof(to[i]));
        }
        for (long long end = now_ms() + 1500, left; (left = end - now_ms()) > 0;) {
            struct pollfd p = { fd, POLLIN, 0 };
            char b[2048];
            if (poll(&p, 1, (int)left) <= 0) continue;
            ssize_t r = recv(fd, b, sizeof(b) - 1, 0);
            if (r <= 0) continue;
            b[r] = 0;
            if (location(b)) { close(fd); return 0; }
        }
    }
    close(fd);
    snprintf(err, cap, "no UPnP router answered (UPnP may be off in the router's settings)");
    return -1;
}

/* ── HTTP: one request, the answer's body in g_reply; its status, or -1 ── */

static int http(const char* url, const char* head, const char* body, char* err, size_t cap) {
    char host[256], port[8] = "80", req[4096];
    const char* h = url + 7;                                 /* (http:// - looked at before) */
    size_t n = strcspn(h, "/");
    const char* path = h[n] ? h + n : "/";
    if (strncmp(url, "http://", 7) || !n || n >= sizeof(host)) { snprintf(err, cap, "a bad address: %.80s", url); return -1; }
    snprintf(host, sizeof(host), "%.*s", (int)n, h);
    int l = body ? snprintf(req, sizeof(req), "POST %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nContent-Length: %zu\r\n%s\r\n%s", path, host, strlen(body), head, body)
                 : snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
    if (l < 0 || l >= (int)sizeof(req)) { snprintf(err, cap, "too long a request"); return -1; }
    char* c = strchr(host, ':');
    if (c) { *c = 0; snprintf(port, sizeof(port), "%s", c + 1); }
    struct addrinfo hint = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *ai = NULL;
    int e = getaddrinfo(host, port, &hint, &ai);
    if (e || !ai) { snprintf(err, cap, "%.60s: %s", host, gai_strerror(e)); return -1; }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct timeval tv = { 5, 0 };
    if (fd >= 0) { setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)); setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)); }
    if (fd < 0 || connect(fd, ai->ai_addr, ai->ai_addrlen)) goto bad;
    for (int at = 0; at < l;) {
        ssize_t w = write(fd, req + at, (size_t)(l - at));
        if (w <= 0) goto bad;
        at += (int)w;
    }
    size_t got = 0;
    for (ssize_t r; got < sizeof(g_reply) - 1; got += (size_t)r) {
        r = read(fd, g_reply + got, sizeof(g_reply) - 1 - got);
        if (r < 0) goto bad;
        if (!r) break;
    }
    g_reply[got] = 0;
    close(fd);
    freeaddrinfo(ai);
    int status = 0;
    char* b = strstr(g_reply, "\r\n\r\n");
    if (sscanf(g_reply, "HTTP/%*s %d", &status) != 1 || !b) { snprintf(err, cap, "not an HTTP answer"); return -1; }
    memmove(g_reply, b + 4, strlen(b + 4) + 1);
    return status;
bad:
    snprintf(err, cap, "%.60s: %s", host, errno == EAGAIN ? "no answer" : strerror(errno));
    if (fd >= 0) close(fd);
    freeaddrinfo(ai);
    return -1;
}

/* the text of <tag> after from: 1 if it is there */
static int tag(const char* from, const char* name, char* out, size_t cap) {
    char open[64], end[64];
    snprintf(open, sizeof(open), "<%s>", name);
    snprintf(end, sizeof(end), "</%s>", name);
    const char* a = strstr(from, open);
    const char* b = a ? strstr(a += strlen(open), end) : NULL;
    if (!b) return 0;
    snprintf(out, cap, "%.*s", (int)(b - a), a);
    return 1;
}

static int find_service(char* err, size_t cap) {
    static const char* const S[] = {
        "urn:schemas-upnp-org:service:WANIPConnection:2", "urn:schemas-upnp-org:service:WANIPConnection:1", "urn:schemas-upnp-org:service:WANPPPConnection:1",
    };
    char why[200] = "", ctl[256], base[512];
    const char* at = NULL;
    int st = http(g_location, "", NULL, why, sizeof(why));
    if (st != 200) { snprintf(err, cap, "router description: %s", st < 0 ? why : "HTTP error"); return -1; }
    for (size_t i = 0; i < sizeof(S) / sizeof(S[0]) && !at; i++)
        if ((at = strstr(g_reply, S[i]))) snprintf(g_service, sizeof(g_service), "%s", S[i]);
    if (!at || !tag(at, "controlURL", ctl, sizeof(ctl))) { snprintf(err, cap, "the router has no WAN connection service"); return -1; }
    if (!strncmp(ctl, "http://", 7)) { snprintf(g_control, sizeof(g_control), "%s", ctl); return 0; }
    if (!tag(g_reply, "URLBase", base, sizeof(base)) || strncmp(base, "http://", 7)) snprintf(base, sizeof(base), "%s", g_location);
    /* http://host:port, then the path: from the root, or beside the base's */
    char* slash = strchr(base + 7, '/');
    if (ctl[0] == '/') { if (slash) *slash = 0; }
    else if (slash) strrchr(base, '/')[1] = 0;
    snprintf(g_control, sizeof(g_control), "%s%s%s", base, ctl[0] == '/' || slash ? "" : "/", ctl);
    return 0;
}

static int soap(const char* action, const char* args, char* err, size_t cap) {
    char body[2048], head[256], why[200] = "";
    snprintf(body, sizeof(body), "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:%s xmlns:u=\"%s\">%s</u:%s></s:Body></s:Envelope>\r\n",
             action, g_service, args, action);
    snprintf(head, sizeof(head), "SOAPAction: \"%s#%s\"\r\n", g_service, action);
    int st = http(g_control, head, body, why, sizeof(why));
    if (st == 200) return 0;
    if (st < 0) { snprintf(err, cap, "%s: %s", action, why); return -1; }
    char code[16] = "HTTP error", desc[128] = "";
    tag(g_reply, "errorCode", code, sizeof(code));
    tag(g_reply, "errorDescription", desc, sizeof(desc));
    snprintf(err, cap, "the router refused %s (%s%s%s)", action, code, desc[0] ? ": " : "", desc);
    return -1;
}

int upnp_add_port(int ext, int internal, const char* me, const char* gateway, const char* what, char* public_ip, size_t ipcap, char* err, size_t cap) {
    char args[640], why[200];
    public_ip[0] = 0;
    if (discover(gateway, err, cap) || find_service(err, cap)) return -1;
    snprintf(args, sizeof(args), "<NewRemoteHost></NewRemoteHost><NewExternalPort>%d</NewExternalPort><NewProtocol>TCP</NewProtocol>"
             "<NewInternalPort>%d</NewInternalPort><NewInternalClient>%s</NewInternalClient><NewEnabled>1</NewEnabled>"
             "<NewPortMappingDescription>%s</NewPortMappingDescription><NewLeaseDuration>0</NewLeaseDuration>", ext, internal, me, what);
    if (soap("AddPortMapping", args, err, cap)) return -1;
    if (!soap("GetExternalIPAddress", "", why, sizeof(why))) tag(g_reply, "NewExternalIPAddress", public_ip, ipcap);
    return 0;
}

int upnp_delete_port(int ext, const char* gateway, char* err, size_t cap) {
    char args[256];
    if (discover(gateway, err, cap) || find_service(err, cap)) return -1;
    snprintf(args, sizeof(args), "<NewRemoteHost></NewRemoteHost><NewExternalPort>%d</NewExternalPort><NewProtocol>TCP</NewProtocol>", ext);
    return soap("DeletePortMapping", args, err, cap);
}
