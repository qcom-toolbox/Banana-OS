/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _SYS_TIME_H
#define _SYS_TIME_H
#ifdef __cplusplus
extern "C" {
#endif
#include <time.h>
#ifndef _STRUCT_TIMEVAL
#define _STRUCT_TIMEVAL
struct timeval { long tv_sec; long tv_usec; };
#endif
int gettimeofday(struct timeval* tv, void* tz);
int utimes(const char* path, const struct timeval times[2]);
int futimes(int fd, const struct timeval times[2]);
int lutimes(const char* path, const struct timeval times[2]);
int futimesat(int dirfd, const char* path, const struct timeval times[2]);
/* interval timers: ITIMER_REAL (SIGALRM, version 30) - the other two: ENOSYS but to disarm */
struct itimerval { struct timeval it_interval, it_value; };
#define ITIMER_REAL    0
#define ITIMER_VIRTUAL 1
#define ITIMER_PROF    2
int getitimer(int which, struct itimerval* cur);
int setitimer(int which, const struct itimerval* val, struct itimerval* old);
/* timeval arithmetic (as glibcs, BSDs) */
#ifndef timerisset
#define timerisset(t) ((t)->tv_sec || (t)->tv_usec)
#define timerclear(t) ((t)->tv_sec = (t)->tv_usec = 0)
#define timercmp(a, b, CMP) \
    ((a)->tv_sec == (b)->tv_sec ? (a)->tv_usec CMP (b)->tv_usec : (a)->tv_sec CMP (b)->tv_sec)
#define timeradd(a, b, r) do { \
        (r)->tv_sec = (a)->tv_sec + (b)->tv_sec; (r)->tv_usec = (a)->tv_usec + (b)->tv_usec; \
        if ((r)->tv_usec >= 1000000) { (r)->tv_sec++; (r)->tv_usec -= 1000000; } } while (0)
#define timersub(a, b, r) do { \
        (r)->tv_sec = (a)->tv_sec - (b)->tv_sec; (r)->tv_usec = (a)->tv_usec - (b)->tv_usec; \
        if ((r)->tv_usec < 0) { (r)->tv_sec--; (r)->tv_usec += 1000000; } } while (0)
#endif
#ifndef TIMESPEC_TO_TIMEVAL
#define TIMEVAL_TO_TIMESPEC(tv, ts) do { (ts)->tv_sec = (tv)->tv_sec; (ts)->tv_nsec = (tv)->tv_usec * 1000; } while (0)
#define TIMESPEC_TO_TIMEVAL(tv, ts) do { (tv)->tv_sec = (ts)->tv_sec; (tv)->tv_usec = (ts)->tv_nsec / 1000; } while (0)
#endif
#ifdef __cplusplus
}
#endif
/* (fd_set, select: glibc's <sys/time.h> has them, and code counts on it) */
#include <sys/select.h>
#endif
