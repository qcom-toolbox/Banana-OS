/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SVC_H
#define SVC_H

#include "types.h"

/*
 * Servers that run in ring 3 (64-bit): the kernel starts the program as a
 * user, with no terminal, and watches it - OpenSSH's sshd (net/sshd.c),
 * Apache (net/httpd.c). A server is up once a file it writes when it
 * listens is there (its pid file); if it ends first, its log's last line
 * says why.
 */

typedef struct {
    int app, seq;               /* its slot and process number; app -1: none */
} svc_t;

#define SVC_NONE { -1, -1 }

/* starts path argv as uid and waits up to wait_ms for ready_file (removed
 * first) to appear; 0, or -1 with err (the last line of log, when given) */
int  svc_start(svc_t* s, uint32_t uid, const char* path, int argc, char** argv,
               const char* ready_file, const char* log, uint32_t wait_ms, char* err, int errcap);
int  svc_up(const svc_t* s);
/* ends it - SIGTERM, then (10 s on) killed with its process group - and
 * waits for it to be gone */
void svc_stop(svc_t* s);
/* runs path argv as uid to its end (up to wait_ms); its exit code, -1 */
int  svc_run(uint32_t uid, const char* path, int argc, char** argv, uint32_t wait_ms);
/* the last non-empty line of a (small) text file, "" if none */
void svc_last_line(const char* path, char* out, int cap);
/* a file of the server's own, empty, owned by uid (mode 0644) */
void svc_own_file(const char* path, uint32_t uid);

#endif
