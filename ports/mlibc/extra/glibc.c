/* SPDX-License-Identifier: BSD-2-Clause */
/* Names glibc has and mlibc has not, for what was compiled with glibc's
 * headers: a libstdc++.a built with _FORTIFY_SOURCE (Ubuntu's), and the
 * libraries that Java programs bring along (JNA, LWJGL's natives...), which
 * dlopen finds here. Types and numbers are Linux's in both. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdio_ext.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

/* ── _FORTIFY_SOURCE: the bound checked, then the plain function ── */

static void bounds(int ok) {
	if (!ok) {
		static const char m[] = "*** buffer overflow detected ***: terminated\n";
		write(2, m, sizeof(m) - 1);
		abort();
	}
}

void *__memcpy_chk(void *d, const void *s, size_t n, size_t cap) { bounds(n <= cap); return memcpy(d, s, n); }
void *__memmove_chk(void *d, const void *s, size_t n, size_t cap) { bounds(n <= cap); return memmove(d, s, n); }
void *__memset_chk(void *d, int c, size_t n, size_t cap) { bounds(n <= cap); return memset(d, c, n); }
char *__strcpy_chk(char *d, const char *s, size_t cap) { bounds(strlen(s) < cap); return strcpy(d, s); }
ssize_t __read_chk(int fd, void *d, size_t n, size_t cap) { bounds(n <= cap); return read(fd, d, n); }
wchar_t *__wmemcpy_chk(wchar_t *d, const wchar_t *s, size_t n, size_t cap) { bounds(n <= cap); return wmemcpy(d, s, n); }
wchar_t *__wmemmove_chk(wchar_t *d, const wchar_t *s, size_t n, size_t cap) { bounds(n <= cap); return wmemmove(d, s, n); }
wchar_t *__wmemset_chk(wchar_t *d, wchar_t c, size_t n, size_t cap) { bounds(n <= cap); return wmemset(d, c, n); }
size_t __mbsrtowcs_chk(wchar_t *d, const char **s, size_t n, mbstate_t *st, size_t cap) { bounds(!d || n <= cap); return mbsrtowcs(d, s, n, st); }
size_t __mbsnrtowcs_chk(wchar_t *d, const char **s, size_t nms, size_t n, mbstate_t *st, size_t cap) { bounds(!d || n <= cap); return mbsnrtowcs(d, s, nms, n, st); }
size_t __wcsrtombs_chk(char *d, const wchar_t **s, size_t n, mbstate_t *st, size_t cap) { bounds(!d || n <= cap); return wcsrtombs(d, s, n, st); }
int __vsnprintf_chk(char *d, size_t n, int flags, size_t cap, const char *fmt, va_list a) { (void)flags; bounds(n <= cap); return vsnprintf(d, n, fmt, a); }
int __vsprintf_chk(char *d, int flags, size_t cap, const char *fmt, va_list a) {
	(void)flags; int r = vsnprintf(d, cap, fmt, a); bounds(r < 0 || (size_t)r < cap); return r;
}
#define ARGS(type, call) { va_list a; va_start(a, fmt); type r = call; va_end(a); return r; }
int __snprintf_chk(char *d, size_t n, int flags, size_t cap, const char *fmt, ...) ARGS(int, __vsnprintf_chk(d, n, flags, cap, fmt, a))
int __sprintf_chk(char *d, int flags, size_t cap, const char *fmt, ...) ARGS(int, __vsprintf_chk(d, flags, cap, fmt, a))
int __fprintf_chk(FILE *f, int flags, const char *fmt, ...) {
	(void)flags; va_list a; va_start(a, fmt); int r = vfprintf(f, fmt, a); va_end(a); return r;
}
unsigned long __isoc23_strtoul(const char *s, char **e, int b) { return strtoul(s, e, b); }

/* (up to here: what libstdc++.a calls. ../either/compat.c includes only this, for
 * libraries that also run with the SDK's library, which has not all of it) */
#ifndef GLIBC_FOR_LIBSTDCXX

void *__mempcpy_chk(void *d, const void *s, size_t n, size_t cap) { bounds(n <= cap); return (char *)memcpy(d, s, n) + n; }
void __explicit_bzero_chk(void *d, size_t n, size_t cap) { bounds(n <= cap); explicit_bzero(d, n); }
char *__stpcpy_chk(char *d, const char *s, size_t cap) { bounds(strlen(s) < cap); return stpcpy(d, s); }
char *__strncpy_chk(char *d, const char *s, size_t n, size_t cap) { bounds(n <= cap); return strncpy(d, s, n); }
char *__stpncpy_chk(char *d, const char *s, size_t n, size_t cap) { bounds(n <= cap); return stpncpy(d, s, n); }
char *__strcat_chk(char *d, const char *s, size_t cap) {
	size_t a = strnlen(d, cap); bounds(a < cap && strlen(s) < cap - a); return strcat(d, s);
}
char *__strncat_chk(char *d, const char *s, size_t n, size_t cap) {
	size_t a = strnlen(d, cap); bounds(a < cap && strnlen(s, n) < cap - a); return strncat(d, s, n);
}
wchar_t *__wcscpy_chk(wchar_t *d, const wchar_t *s, size_t cap) { bounds(wcslen(s) < cap); return wcscpy(d, s); }
wchar_t *__wcsncpy_chk(wchar_t *d, const wchar_t *s, size_t n, size_t cap) { bounds(n <= cap); return wcsncpy(d, s, n); }

size_t __mbstowcs_chk(wchar_t *d, const char *s, size_t n, size_t cap) { bounds(!d || n <= cap); return mbstowcs(d, s, n); }
size_t __wcstombs_chk(char *d, const wchar_t *s, size_t n, size_t cap) { bounds(!d || n <= cap); return wcstombs(d, s, n); }
size_t __wcsnrtombs_chk(char *d, const wchar_t **s, size_t nwc, size_t n, mbstate_t *st, size_t cap) { bounds(!d || n <= cap); return wcsnrtombs(d, s, nwc, n, st); }

int __vfprintf_chk(FILE *f, int flags, const char *fmt, va_list a) { (void)flags; return vfprintf(f, fmt, a); }
int __vprintf_chk(int flags, const char *fmt, va_list a) { (void)flags; return vprintf(fmt, a); }
int __vasprintf_chk(char **d, int flags, const char *fmt, va_list a) { (void)flags; return vasprintf(d, fmt, a); }
int __vdprintf_chk(int fd, int flags, const char *fmt, va_list a) { (void)flags; return vdprintf(fd, fmt, a); }
int __vswprintf_chk(wchar_t *d, size_t n, int flags, size_t cap, const wchar_t *fmt, va_list a) { (void)flags; bounds(n <= cap); return vswprintf(d, n, fmt, a); }
void __vsyslog_chk(int pri, int flags, const char *fmt, va_list a) { (void)flags; vsyslog(pri, fmt, a); }

int __printf_chk(int flags, const char *fmt, ...) ARGS(int, __vprintf_chk(flags, fmt, a))
int __asprintf_chk(char **d, int flags, const char *fmt, ...) ARGS(int, __vasprintf_chk(d, flags, fmt, a))
int __dprintf_chk(int fd, int flags, const char *fmt, ...) ARGS(int, __vdprintf_chk(fd, flags, fmt, a))
int __swprintf_chk(wchar_t *d, size_t n, int flags, size_t cap, const wchar_t *fmt, ...) ARGS(int, __vswprintf_chk(d, n, flags, cap, fmt, a))
void __syslog_chk(int pri, int flags, const char *fmt, ...) { va_list a; va_start(a, fmt); __vsyslog_chk(pri, flags, fmt, a); va_end(a); }

char *__fgets_chk(char *d, size_t cap, int n, FILE *f) { bounds(n >= 0 && (size_t)n <= cap); return fgets(d, n, f); }
size_t __fread_chk(void *d, size_t cap, size_t size, size_t n, FILE *f) {
	size_t all; bounds(!__builtin_mul_overflow(size, n, &all) && all <= cap); return fread(d, size, n, f);
}
ssize_t __pread_chk(int fd, void *d, size_t n, off_t at, size_t cap) { bounds(n <= cap); return pread(fd, d, n, at); }
ssize_t __pread64_chk(int fd, void *d, size_t n, off_t at, size_t cap) { bounds(n <= cap); return pread(fd, d, n, at); }
ssize_t __recv_chk(int fd, void *d, size_t n, size_t cap, int flags) { bounds(n <= cap); return recv(fd, d, n, flags); }
ssize_t __recvfrom_chk(int fd, void *d, size_t n, size_t cap, int flags, struct sockaddr *from, socklen_t *len) {
	bounds(n <= cap); return recvfrom(fd, d, n, flags, from, len);
}
ssize_t __readlink_chk(const char *path, char *d, size_t n, size_t cap) { bounds(n <= cap); return readlink(path, d, n); }
ssize_t __readlinkat_chk(int fd, const char *path, char *d, size_t n, size_t cap) { bounds(n <= cap); return readlinkat(fd, path, d, n); }
char *__realpath_chk(const char *path, char *d, size_t cap) { bounds(!d || cap >= 4096); return realpath(path, d); }
char *__getcwd_chk(char *d, size_t n, size_t cap) { bounds(!d || n <= cap); return getcwd(d, n); }
int __gethostname_chk(char *d, size_t n, size_t cap) { bounds(n <= cap); return gethostname(d, n); }
int __getgroups_chk(int n, gid_t *d, size_t cap) { bounds(n < 0 || (size_t)n * sizeof(gid_t) <= cap); return getgroups(n, d); }
int __poll_chk(struct pollfd *p, nfds_t n, int ms, size_t cap) { bounds(n <= cap / sizeof(*p)); return poll(p, n, ms); }
int __ppoll_chk(struct pollfd *p, nfds_t n, const struct timespec *t, const sigset_t *m, size_t cap) { bounds(n <= cap / sizeof(*p)); return ppoll(p, n, t, m); }
long __fdelt_chk(long fd) { bounds(fd >= 0 && fd < 1024); return fd / 64; }

/* ── C99's and C23's scanf and strtol, under glibc's names ── */

int __isoc99_vsscanf(const char *s, const char *fmt, va_list a) { return vsscanf(s, fmt, a); }
int __isoc99_vfscanf(FILE *f, const char *fmt, va_list a) { return vfscanf(f, fmt, a); }
int __isoc99_sscanf(const char *s, const char *fmt, ...) ARGS(int, vsscanf(s, fmt, a))
int __isoc99_fscanf(FILE *f, const char *fmt, ...) ARGS(int, vfscanf(f, fmt, a))
int __isoc99_scanf(const char *fmt, ...) ARGS(int, vfscanf(stdin, fmt, a))
int __isoc23_vsscanf(const char *s, const char *fmt, va_list a) { return vsscanf(s, fmt, a); }
int __isoc23_vfscanf(FILE *f, const char *fmt, va_list a) { return vfscanf(f, fmt, a); }
int __isoc23_sscanf(const char *s, const char *fmt, ...) ARGS(int, vsscanf(s, fmt, a))
int __isoc23_fscanf(FILE *f, const char *fmt, ...) ARGS(int, vfscanf(f, fmt, a))
int __isoc23_scanf(const char *fmt, ...) ARGS(int, vfscanf(stdin, fmt, a))
long __isoc23_strtol(const char *s, char **e, int b) { return strtol(s, e, b); }
long long __isoc23_strtoll(const char *s, char **e, int b) { return strtoll(s, e, b); }
unsigned long long __isoc23_strtoull(const char *s, char **e, int b) { return strtoull(s, e, b); }
intmax_t __isoc23_strtoimax(const char *s, char **e, int b) { return strtoimax(s, e, b); }
uintmax_t __isoc23_strtoumax(const char *s, char **e, int b) { return strtoumax(s, e, b); }
long __isoc23_wcstol(const wchar_t *s, wchar_t **e, int b) { return wcstol(s, e, b); }
unsigned long __isoc23_wcstoul(const wchar_t *s, wchar_t **e, int b) { return wcstoul(s, e, b); }

/* ── stat before glibc 2.33 (the first argument: struct stat's version) ── */

int __xstat(int v, const char *path, struct stat *st) { (void)v; return stat(path, st); }
int __lxstat(int v, const char *path, struct stat *st) { (void)v; return lstat(path, st); }
int __fxstat(int v, int fd, struct stat *st) { (void)v; return fstat(fd, st); }
int __fxstatat(int v, int fd, const char *path, struct stat *st, int flags) { (void)v; return fstatat(fd, path, st, flags); }
int __xstat64(int v, const char *path, struct stat *st) { (void)v; return stat(path, st); }
int __lxstat64(int v, const char *path, struct stat *st) { (void)v; return lstat(path, st); }
int __fxstat64(int v, int fd, struct stat *st) { (void)v; return fstat(fd, st); }
int __fxstatat64(int v, int fd, const char *path, struct stat *st, int flags) { (void)v; return fstatat(fd, path, st, flags); }

/* ── functions of its own (the SDK's older library has them too) ── */

int euidaccess(const char *path, int mode) { return faccessat(AT_FDCWD, path, mode, AT_EACCESS); }
int eaccess(const char *path, int mode) { return faccessat(AT_FDCWD, path, mode, AT_EACCESS); }
void fpurge(FILE *f) { __fpurge(f); }
int futimesat(int fd, const char *path, const struct timeval t[2]) {
	struct timespec n[2];
	if (t) for (int i = 0; i < 2; i++) n[i] = (struct timespec){ t[i].tv_sec, t[i].tv_usec * 1000 };
	return utimensat(fd, path, t ? n : NULL, 0);
}
int malloc_trim(size_t keep) { (void)keep; return 0; }          /* (large blocks go back when freed) */
int pthread_yield(void) { return sched_yield(); }
int toascii(int c) { return c & 0x7f; }
useconds_t ualarm(useconds_t us, useconds_t every) {
	struct itimerval n = { { every / 1000000, every % 1000000 }, { us / 1000000, us % 1000000 } }, o;
	return setitimer(ITIMER_REAL, &n, &o) ? 0 : (useconds_t)(o.it_value.tv_sec * 1000000 + o.it_value.tv_usec);
}
#endif
