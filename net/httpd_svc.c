/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The web server on the 64-bit system: Apache HTTP Server (ports/apache2),
 * in ring 3 as www-data, started and watched by init (apps/init/httpd.svc:
 * its folders and first page too), asked here behind the same calls as
 * the kernel's own server (net/httpd.h) - `httpd start`, Settings > Remote
 * access, boot. The 32-bit kernel keeps its own server (net/httpd.c). */
#ifdef __x86_64__
#include "httpd.h"
#include "svc.h"
#include "users.h"
#include "fs.h"
#include "kstring.h"
#include "terminal.h"
#include "serial.h"
#include "config.h"

#define CONFIG      "/etc/apache2/httpd.conf"
#define LOGDIR      "/var/log/apache2"
#define ACCESSLOG   LOGDIR "/access.log"
#define SHOWN       8

int httpd_start(uint16_t port, char* err, int errcap) { return svc_ask("httpd", 1, port, 90000, err, errcap); }
void httpd_stop(void) { char e[96]; svc_ask("httpd", 0, 0, 20000, e, sizeof(e)); }
int httpd_running(void) { return svc_up("httpd", NULL, NULL); }
uint16_t httpd_port(void) { int port = 0; svc_up("httpd", NULL, &port); return (uint16_t)port; }

void httpd_print_status(void) {
    char line[160];
    int pid = 0, port = 0;
    if (!svc_up("httpd", &pid, &port)) {
        terminal_writeln("httpd: stopped");
        return;
    }
    netif_t* nif = net_if();
    char ip[16];
    ip4_to_str(nif->ip, ip);
    char url[40];
    if (port == 80) ksnprintf(url, sizeof(url), "http://%s/", ip);
    else ksnprintf(url, sizeof(url), "http://%s:%u/", ip, port);
    ksnprintf(line, sizeof(line), "httpd: running on port %u, serving %s - %s", port, HTTPD_ROOT, url);
    terminal_writeln(line);
    ksnprintf(line, sizeof(line), "       Apache, in ring 3 as www-data (process %d); settings: %s", pid, CONFIG);
    terminal_writeln(line);
    /* the requests: access.log's lines, the last few shown */
    int fi = fs_find_file(ACCESSLOG);
    if (fi < 0) return;
    fs_pin(fi);
    fs_file_t* f = fs_get_file(fi);
    uint32_t requests = 0;
    const char* last[SHOWN] = { 0 };
    int lens[SHOWN] = { 0 };
    if (f && f->content) {
        uint32_t start = 0;
        for (uint32_t i = 0; i < f->size; i++)
            if (f->content[i] == '\n') {
                last[requests % SHOWN] = f->content + start;
                lens[requests % SHOWN] = (int)(i - start);
                requests++;
                start = i + 1;
            }
    }
    ksnprintf(line, sizeof(line), "       %u requests in %s", requests, ACCESSLOG);
    terminal_writeln(line);
    if (requests) terminal_writeln("       recent:");
    for (uint32_t k = requests > SHOWN ? requests - SHOWN : 0; k < requests; k++) {
        int i = (int)(k % SHOWN), n = lens[i] < 120 ? lens[i] : 120;
        char one[124];
        memcpy(one, last[i], (size_t)n);
        one[n] = 0;
        ksnprintf(line, sizeof(line), "         %s", one);
        terminal_writeln(line);
    }
    fs_unpin(fi);
}
#endif
