/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Printers of the local network say they are there by multicast DNS
 * (RFC 6762, 6763): "_ipp._tcp.local" is asked for, each answers itself. */
#ifndef PRINT_MDNS_H
#define PRINT_MDNS_H
#include <sys/socket.h>

typedef struct {
    char name[128];                                      /* as people call it: "HP LaserJet in the office" */
    char uri[420];
    char make[96], where[96];                            /* its model; where it stands, if it says so */
} found_t;
/* those that answer within ms; of: an address ("192.168.3.4" or "a.b.c.d:port")
 * asked instead of everyone, for a printer of another network (NULL) */
int mdns_printers(found_t* out, int max, int ms, const char* of);

/* a name of this network ("hp-office.local"): the address's length, 0: nobody has it */
socklen_t mdns_address(const char* host, int port, struct sockaddr_storage* a);
#endif
