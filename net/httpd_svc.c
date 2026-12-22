/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The web server on the 64-bit system: Apache HTTP Server (ports/apache2),
 * in ring 3 as www-data, started and watched by init (apps/init/httpd.svc:
 * its folders and first page too), asked here behind the same calls as
 * the kernel's own server (net/httpd.h) - Settings > Remote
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

int httpd_start(uint16_t port, char* err, int errcap) { return svc_ask("httpd", 1, port, 90000, err, errcap); }
void httpd_stop(void) { char e[96]; svc_ask("httpd", 0, 0, 20000, e, sizeof(e)); }
int httpd_running(void) { return svc_up("httpd", NULL, NULL); }
uint16_t httpd_port(void) { int port = 0; svc_up("httpd", NULL, &port); return (uint16_t)port; }

#endif
