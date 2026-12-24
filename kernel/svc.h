/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef BANANA_SVC_H
#define BANANA_SVC_H
#include "types.h"

/* ── services: init's, asked from the kernel ───────────────────────────
 * On the 64-bit system the services - OpenSSH's sshd, Apache, FreeRDP's
 * shadow server - are started and watched by init, process 1, a ring-3
 * program (apps/init/main.c says how it is asked and what a service is).
 * The kernel starts init, starts it again if it ends, and asks it for a
 * service where a command or Settings does: `sshd start` (net/sshd_svc.c). */

/* init, at boot, before anything of /apps is used: it puts the apps that come
 * with the system in place, and this returns once it has */
void init_start(void);
/* the network's settings and the firewall are there: it may start what
 * /etc/rc.conf has on */
void init_go(void);
/* service name up on port (0: its own), or down; waits up to wait_ms for
 * it to be so. 0, or -1 with err */
int  svc_ask(const char* name, int up, uint16_t port, uint32_t wait_ms, char* err, int errcap);
/* it is up: 1, its process and port */
int  svc_up(const char* name, int* pid, int* port);
/* init runs (or is being started again) */
int  init_running(void);
/* the consoles that want a shell: "UID tty1 ttyS0" (kernel/vcons.c) */
void init_consoles(const char* line);
/* a shell cannot run on the first console or the serial line: 1, why */
int  init_console_broken(char* why, int cap);
/* the machine goes off: every service is stopped (5 s at most) */
void svc_shutdown(void);

#endif
