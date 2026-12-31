/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef REPOD_H
#define REPOD_H
#include "types.h"

/* What kernel/repo.c asks of the program it is in (main.c, get.c). Its data
 * has one lock, the program's, held by whoever is in repo.c and let go
 * while a server is waited for or a package is installed. */

/* the system's build number ("611"), or "dev" */
const char* repod_system_build(void);
/* a step of the install or update going on, for repo_status (-1: over) */
void repod_status(int pct, const char* text);
/* 1: who asked for it is gone (Ctrl+C): stop */
int  repod_stopped(void);
/* a URL (http, https, file) in memory, malloc'd and NUL-terminated: 0, or -1
 * with err. what: its name in the status */
int  repod_fetch(const char* url, const char* what, char** data, uint32_t* len, char* err, int ecap);
/* a short answer of an HTTPS server, its certificate checked: 0, or -1 (get.c) */
int  repod_ask(const char* url, char* out, int cap);
/* a package in a file only root can write: 0 with its size and SHA-256, or
 * -1; then installed, or thrown away. (builtin:/NAME.bpk: the kernel's) */
int  repod_get(const char* url, const char* what, uint32_t* len, uint8_t hash[32], char* err, int ecap);
int  repod_put(char* msg, int mcap);
void repod_drop(void);
void repod_lock(void);
void repod_unlock(void);
/* (repo.c) a download's step, as its status */
void repo_progress(const char* what, uint32_t got, int32_t total);

/* get.c: the URL's bytes handed to sink (0: go on), from another process
 * without rights: 0, or -1 with err */
int  get_url(const char* url, const char* what, int (*sink)(void* ctx, const uint8_t* d, uint32_t n), void* ctx, char* err, int ecap);
/* ... that process: `repod --get URL` */
int  get_main(const char* url);

#endif
