/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REPOD_INST_H
#define REPOD_INST_H

/* The installer: packages (kernel/pkg.h has their format) put on this system
 * and taken off it. Nothing here knows who asks or if they may; one call at
 * a time (main.c's lock). Paths are the system's; inst_root goes before
 * them all ("": a test's folder). */
extern const char* inst_root;

/* a .bpk file: 0, or -1; msg says what happened, or why not */
int  inst_package(const char* bpk, char* msg, int mcap);
int  inst_remove(const char* name, char* msg, int mcap);
/* what a power cut left halfway, finished or undone */
void inst_recover(void);

/* what the system does for it (main.c) */
int  sys_detach(const char* where);                       /* a folder of the image's, mounted there, goes: 0 (-1: none there) */
int  sys_driver(const char* name, char* err, int ecap);   /* an installed driver runs: 0, or -1 with err */
int  sys_in_ram(void);                                    /* files are kept in memory (the live system) */
void sys_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef INST_TEST
void inst_step(void);                                     /* (a test stops it here: tools/tests/inst.c) */
#define STEP() inst_step()
#else
#define STEP() ((void)0)
#endif

#endif
