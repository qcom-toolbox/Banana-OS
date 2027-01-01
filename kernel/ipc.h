/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef IPC_H
#define IPC_H

#include "types.h"
#include "kshm.h"
#include "fs.h"

/*
 * What processes send each other by name or by key (64-bit; POSIX): message
 * queues (mq_open), and System V's message queues, sets of semaphores and
 * shared memory (msgget, semget, shmget). kernel/app.c's a_ipc is the system
 * call in front of it.
 *
 * Nothing here waits: -11 (EAGAIN) is "not now", and the caller sleeps until
 * something changes and asks again. While it sleeps it is noted here
 * (ipc_wait_on), so the first to wait is the first served, and a semaphore can
 * say how many wait for it. All of it is on the boot core, one call at a time.
 *
 * Results are 0 or more, or -errno.
 */

/* who asks: its process number and its rights */
typedef struct { int pid; const fs_cred_t* cred; } ipc_who_t;

/* ── who waits, and for what ── */
#define IPCW_RECV  1        /* a message queue: for a message */
#define IPCW_SEND  2        /* ... for room */
#define IPCW_MORE  3        /* a semaphore: for its value to grow */
#define IPCW_ZERO  4        /* ... to be 0 */
void ipc_wait_on(int task, const void* what, int kind, int num);   /* (again, for the same: its place is kept) */
void ipc_wait_over(int task);
/* a process ended: its message queue notices go, and what it did to
 * semaphores with SEM_UNDO is undone */
void ipc_proc_gone(int pid);
/* 1, once, if something was changed that others may wait for */
int  ipc_changed(void);

/* ── POSIX message queues ── */
#define KMQ_PRIO_MAX 32768
typedef struct kmq kmq_t;
typedef struct { int pid, how, sig; uint64_t value; } kmq_note_t;  /* to be told: pid 0, nobody */
#define KMQ_NOTE_SIGNAL 1
#define KMQ_NOTE_NONE   2
#define KMQ_NOTE_THREAD 3   /* (the C library's thread waits for it: kmq_note_state) */

/* flags: O_CREAT 0100, O_EXCL 0200, and 0, 1, 2 to read, to write, both;
 * most, size: 0 for the usual. *out has a reference more */
int   kmq_open(const char* name, int flags, uint32_t mode, long most, long size, const ipc_who_t* who, kmq_t** out);
int   kmq_unlink(const char* name, const ipc_who_t* who);
void  kmq_ref(kmq_t* q);
void  kmq_put(kmq_t* q);
/* note: who is to be told of it (the queue was empty and nobody waited) */
int   kmq_send(kmq_t* q, int task, const void* buf, unsigned long n, uint32_t prio, kmq_note_t* note);
long  kmq_recv(kmq_t* q, int task, void* buf, unsigned long cap, uint32_t* prio);
void  kmq_attr(const kmq_t* q, long long* most, long long* size, long long* now);
int   kmq_notify(kmq_t* q, int pid, int how, int sig, uint64_t value);   /* how 0: no more. The notice's number */
int   kmq_note_state(const kmq_t* q, int number);                        /* -11: still to come; 1: it came; 0: taken back */
void  kmq_closed(kmq_t* q, int pid);                                     /* pid closed a descriptor of it */
int   kmq_ready(const kmq_t* q);                                         /* 1: a message is there; 2: room for one */
void  kmq_stat(const kmq_t* q, fs_stat_t* st);

/* ── System V ── */
#define SV_MSG 0
#define SV_SEM 1
#define SV_SHM 2
#define SV_STAT_N 16
#define SV_NOWAIT 04000

/* size: a set's semaphores, a memory's bytes. The number */
int  sv_get(int kind, int key, uint64_t size, int flags, const ipc_who_t* who);
int  sv_rm(int kind, int id, const ipc_who_t* who);
/* what there is to know: key, uid, gid, cuid, cgid, mode, seq, then
 * messages:   last sent, last received, changed, bytes, messages, most bytes, last sender, last receiver
 * semaphores: last operation, changed, how many
 * memory:     bytes, last attached, last detached, changed, creator, last user, how often it is mapped */
int  sv_stat(int kind, int id, const ipc_who_t* who, long long* st);
int  sv_set(int kind, int id, const ipc_who_t* who, uint32_t uid, uint32_t gid, uint32_t mode, long long most);

int  sv_msgsnd(int id, int task, const ipc_who_t* who, long type, const void* buf, unsigned long n);
const void* sv_place(int kind, int id);                                 /* what ipc_wait_on wants to know it by */
long sv_msgrcv(int id, int task, const ipc_who_t* who, long* type, void* buf, unsigned long cap, int flags);

typedef struct { uint16_t num; int16_t op, flags; } sv_op_t;       /* (struct sembuf) */
#define SV_UNDO 0x1000
/* all of them, or none: -11, and it is noted what it waits for */
int  sv_semop(int id, int task, const ipc_who_t* who, const sv_op_t* ops, unsigned n);
#define SV_GETPID  11
#define SV_GETVAL  12
#define SV_GETALL  13
#define SV_GETNCNT 14
#define SV_GETZCNT 15
#define SV_SETVAL  16
#define SV_SETALL  17
int  sv_semctl(int id, int num, int cmd, const ipc_who_t* who, int val, uint16_t* all, unsigned room);
int  sv_sem_count(int id);                                              /* a set's semaphores */

/* the memory of id, a reference for the caller: 0 */
int  sv_shm(int id, const ipc_who_t* who, int write, kshm_t** out);
void sv_shm_used(const kshm_t* s, int pid, int attached);
uint64_t sv_shm_bytes(const kshm_t* s);                                 /* as many as were asked for; 0: it is none of these */
void sv_sweep(void);                                                    /* removed memories nobody maps any more go */
/* /proc/sysvipc/msg, sem, shm: its length */
int  sv_text(int kind, char* out, int cap);

int  ipc_objects(void);                                                 /* queues, sets, memories there are (tests) */

#endif
