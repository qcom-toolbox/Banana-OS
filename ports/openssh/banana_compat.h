/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What OpenSSH needs that the SDK headers lack (ports/openssh/build.sh
 * gives it to every file with -include) */
#ifndef BANANA_OPENSSH_COMPAT_H
#define BANANA_OPENSSH_COMPAT_H
/* syslog facilities (the SDK sends every message to standard error) */
#ifndef LOG_AUTH
#define LOG_KERN     (0 << 3)
#define LOG_MAIL     (2 << 3)
#define LOG_AUTH     (4 << 3)
#define LOG_SYSLOG   (5 << 3)
#define LOG_LPR      (6 << 3)
#define LOG_NEWS     (7 << 3)
#define LOG_UUCP     (8 << 3)
#define LOG_CRON     (9 << 3)
#define LOG_AUTHPRIV (10 << 3)
#define LOG_FTP      (11 << 3)
#define LOG_LOCAL0   (16 << 3)
#define LOG_LOCAL1   (17 << 3)
#define LOG_LOCAL2   (18 << 3)
#define LOG_LOCAL3   (19 << 3)
#define LOG_LOCAL4   (20 << 3)
#define LOG_LOCAL5   (21 << 3)
#define LOG_LOCAL6   (22 << 3)
#define LOG_LOCAL7   (23 << 3)
#endif
#ifndef _PATH_MAILDIR
#define _PATH_MAILDIR "/var/mail"
#endif
#ifndef IN_LOOPBACKNET
#define IN_LOOPBACKNET 127
#endif
#ifndef IPPORT_RESERVED
#define IPPORT_RESERVED 1024
#endif
/* (mlibc has these as functions in <sys/time.h>: macros here would break it) */
#if !defined(timerisset) && !defined(BANANA_MLIBC)
#define timerisset(t)  ((t)->tv_sec || (t)->tv_usec)
#define timerclear(t)  ((t)->tv_sec = (t)->tv_usec = 0)
#define timercmp(a, b, CMP) (((a)->tv_sec == (b)->tv_sec) ? ((a)->tv_usec CMP (b)->tv_usec) : ((a)->tv_sec CMP (b)->tv_sec))
#endif
#endif
