/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef UPNP_H
#define UPNP_H
#include <stddef.h>

/* UPnP Internet Gateway Device client: asks the home router to forward a
 * TCP port from the Internet to this machine. 0, or -1 with why in err.
 * public_ip: the router's Internet address ("" if it would not say);
 * me: this machine's address, gateway: the router's ("" if unknown). */
int upnp_add_port(int ext, int internal, const char* me, const char* gateway, const char* what, char* public_ip, size_t ipcap, char* err, size_t errcap);
int upnp_delete_port(int ext, const char* gateway, char* err, size_t errcap);

#endif
