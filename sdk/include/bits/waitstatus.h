/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _BITS_WAITSTATUS_H
#define _BITS_WAITSTATUS_H
/* what a wait status says (<sys/wait.h>; <stdlib.h> has them too, as glibc's) */
#define WEXITSTATUS(s) (((s) & 0xff00) >> 8)
#define WTERMSIG(s)    ((s) & 0x7f)
#define WIFEXITED(s)   (WTERMSIG(s) == 0)
#define WIFSIGNALED(s) (((signed char)(((s) & 0x7f) + 1) >> 1) > 0)
#define WIFSTOPPED(s)  (((s) & 0xff) == 0x7f)
#define WSTOPSIG(s)    WEXITSTATUS(s)
#define WIFCONTINUED(s) ((s) == 0xffff)
#ifndef WNOHANG
#define WNOHANG    1
#define WUNTRACED  2
#endif
#endif
