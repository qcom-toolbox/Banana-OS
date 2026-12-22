/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Remote Desktop server on the 64-bit system: FreeRDP's shadow server
 * (ports/freerdp) sharing this screen, in ring 3, started and watched here
 * behind the same calls as the kernel's own server (net/rdpd.h) - Settings
 * > Remote access, boot. It runs as root (it reads the
 * screen and puts in the keys and the mouse: screen_read, input_inject),
 * TLS only (FreeRDP's NLA wants NT hashes the system does not keep), and
 * lets in the user logged in on the desktop with that user's password.
 * The 32-bit kernel keeps its own server (net/rdpd.c). */
#ifdef __x86_64__
#include "rdpd.h"
#include "../kernel/svc.h"
#include "../fs/fs.h"
#include "../kernel/kstring.h"
#include "../gui/terminal.h"
#include "../drivers/serial.h"
#include "../kernel/config.h"
#include "sha256.h"

int rdpd_start(uint16_t port, char* err, int errcap) {
    if (svc_ask("rdpd", 1, port, 120000, err, errcap) != 0) return -1;
    cfg_persist();
    return 0;
}
void rdpd_stop(void) { char e[96]; svc_ask("rdpd", 0, 0, 20000, e, sizeof(e)); }
int rdpd_running(void) { return svc_up("rdpd", NULL, NULL); }
uint16_t rdpd_port(void) { int port = 0; svc_up("rdpd", NULL, &port); return (uint16_t)port; }

#endif
