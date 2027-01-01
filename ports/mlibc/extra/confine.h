/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _CONFINE_H
#define _CONFINE_H
/* confine(): this process gives up its user's rights but those named here, for
 * good - a program calls it before it reads what strangers wrote, so that whoever
 * finds a mistake in it gets no more than that. The programs and processes it
 * starts have the same. It may be called again, to give up more.
 *
 *     static const char* const mine[] = { "r/usr/share/dict", "w/home/me/out", NULL };
 *     if (confine(CONFINE_NET, mine) != 0) perror("confine");
 *
 * paths (NULL: none), ended by NULL: 'r' (may be read), 'x' (read, and run) or
 * 'w' (read and written, and things made and removed in it) and a path, with all
 * that is in it. Always there: what is open already, its own memory, threads and
 * children, /dev/null and the like, its terminal, and in /proc itself. It knows
 * of no process but those confined with it, and becomes no other user.
 * 0, or -1 (errno; ENOSYS: an older system, where nothing was given up). */
#define CONFINE_NET       0x001u   /* the network */
#define CONFINE_UDP       0x002u   /* ... only datagrams, and looking names up */
#define CONFINE_EXEC      0x004u   /* to start the programs of its 'x' paths */
#define CONFINE_JIT       0x008u   /* to run code it makes or loads (dlopen); with CONFINE_EXEC too */
#define CONFINE_WINDOW    0x010u   /* windows, and what is typed and clicked in them */
#define CONFINE_CLIPBOARD 0x020u
#define CONFINE_AUDIO     0x040u   /* to be heard */
#define CONFINE_MIC       0x080u
#define CONFINE_CAMERA    0x100u
#define CONFINE_GPU       0x200u
#define CONFINE_IPC       0x400u   /* shared memory, semaphores, queues and sockets found by a name */
#ifdef __cplusplus
extern "C" {
#endif
int confine(unsigned int __keep, const char *const *__paths);
#ifdef __cplusplus
}
#endif
#endif
