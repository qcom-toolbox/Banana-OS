/* SPDX-License-Identifier: BSD-2-Clause */
/* What GNU libstdc++.a - built against glibc on the build machine - calls
 * that mlibc does not have under those names (ports/mlibc, banana-mlibc-c++
 * links it): its "gnu" locale model's C locale, gettext without catalogs,
 * futexes through syscall(), and a few glibc-internal names. Not a second
 * C library: everything else is mlibc's. (After ports/llvm/compat.c, which
 * does the same over the SDK's own library.) */
#include <ctype.h>
#include <errno.h>
#include <langinfo.h>
#include <locale.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <banana.h>

/* glibc's C-locale layout, which libstdc++'s ctype<char> reads: masks,
 * lower and upper tables indexed -128..255 */
struct glibc_locale {
	void *categories[13];
	const unsigned short *b;
	const int *lower;
	const int *upper;
	const char *names[13];
};
static struct glibc_locale classic;
static unsigned short masks[384];
static int lower_tab[384], upper_tab[384];
static pthread_once_t once = PTHREAD_ONCE_INIT;

static void locale_init(void) {
	for (int i = -128; i < 256; i++) {
		int c = i < 0 ? i + 256 : i;
		unsigned short m = 0;
		/* (ASCII by hand: the C library's own tables go through its current
		 *  locale, which may be the very one being made) */
		int up = c >= 'A' && c <= 'Z', lo = c >= 'a' && c <= 'z', dig = c >= '0' && c <= '9';
		int sp = c == ' ' || (c >= '\t' && c <= '\r'), cntrl = c < 32 || c == 127;
		int print = c >= 32 && c < 127, graph = c > 32 && c < 127;
		if (up) m |= 0x100;
		if (lo) m |= 0x200;
		if (up || lo) m |= 0x400;
		if (dig) m |= 0x800;
		if (dig || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) m |= 0x1000;
		if (sp) m |= 0x2000;
		if (print) m |= 0x4000;
		if (graph) m |= 0x8000;
		if (c == ' ' || c == '\t') m |= 1;
		if (cntrl) m |= 2;
		if (graph && !up && !lo && !dig) m |= 4;
		if (up || lo || dig) m |= 8;
		masks[i + 128] = m;
		lower_tab[i + 128] = up ? c + 32 : c;
		upper_tab[i + 128] = lo ? c - 32 : c;
	}
	classic.b = masks + 128;
	classic.lower = lower_tab + 128;
	classic.upper = upper_tab + 128;
	for (int i = 0; i < 13; i++)
		classic.names[i] = "C";
}

static locale_t c_locale(void) {
	pthread_once(&once, locale_init);
	return &classic;
}

locale_t __newlocale(int mask, const char *name, locale_t base) {
	(void)mask; (void)base;
	if (!name || (*name && strcmp(name, "C") && strcmp(name, "POSIX") && strcmp(name, "C.UTF-8"))) {
		errno = ENOENT;
		return NULL;
	}
	return c_locale();
}
locale_t __duplocale(locale_t l) { (void)l; return c_locale(); }
void __freelocale(locale_t l) { (void)l; }
static __thread locale_t current;
locale_t __uselocale(locale_t l) {
	locale_t old = current ? current : c_locale();
	if (l)
		current = l == LC_GLOBAL_LOCALE ? c_locale() : l;
	return old;
}
char *__nl_langinfo_l(nl_item i, locale_t l) {
	(void)l;
	switch (i) {
	case CODESET: return "UTF-8";
	case 0x10000: return ".";               /* RADIXCHAR */
	case 0x10003: return (char *)L".";      /* _NL_NUMERIC_DECIMAL_POINT_WC */
	case 0x10004: return (char *)L"";       /* _NL_NUMERIC_THOUSANDS_SEP_WC */
	default: return "";
	}
}
size_t __ctype_get_mb_cur_max(void) { return 4; }
int __strcoll_l(const char *a, const char *b, locale_t l) { (void)l; return strcmp(a, b); }
size_t __strxfrm_l(char *d, const char *s, size_t n, locale_t l) { (void)l; return strxfrm(d, s, n); }
int __wcscoll_l(const wchar_t *a, const wchar_t *b, locale_t l) { (void)l; return wcscmp(a, b); }
size_t __wcsxfrm_l(wchar_t *d, const wchar_t *s, size_t n, locale_t l) { (void)l; return wcsxfrm(d, s, n); }
double __strtod_l(const char *s, char **e, locale_t l) { (void)l; return strtod(s, e); }
float __strtof_l(const char *s, char **e, locale_t l) { (void)l; return strtof(s, e); }
size_t __strftime_l(char *d, size_t n, const char *f, const struct tm *t, locale_t l) {
	(void)l; return strftime(d, n, f, t);
}
size_t __wcsftime_l(wchar_t *d, size_t n, const wchar_t *f, const struct tm *t, locale_t l) {
	(void)l; return wcsftime(d, n, f, t);
}
static const char *classes[] = {"alnum", "alpha", "blank", "cntrl", "digit", "graph",
                                "lower", "print", "punct", "space", "upper", "xdigit"};
unsigned long __wctype_l(const char *n, locale_t l) {
	(void)l;
	for (int i = 0; i < 12; i++)
		if (!strcmp(n, classes[i]))
			return i + 1;
	return 0;
}
int __iswctype_l(wint_t c, unsigned long t, locale_t l) {
	(void)l;
	if (c > 127) return 0;
	switch (t) {
	case 1: return isalnum(c);  case 2: return isalpha(c);  case 3: return c == ' ' || c == '\t';
	case 4: return iscntrl(c);  case 5: return isdigit(c);  case 6: return isgraph(c);
	case 7: return islower(c);  case 8: return isprint(c);  case 9: return ispunct(c);
	case 10: return isspace(c); case 11: return isupper(c); case 12: return isxdigit(c);
	default: return 0;
	}
}
wint_t __towlower_l(wint_t c, locale_t l) { (void)l; return c < 128 ? (wint_t)tolower(c) : c; }
wint_t __towupper_l(wint_t c, locale_t l) { (void)l; return c < 128 ? (wint_t)toupper(c) : c; }

/* libstdc++ also calls the C library's own newlocale, uselocale,
 * freelocale and strtold_l, with the locale above: the C++ link wraps them
 * (ld --wrap) so that one is taken for what it is and every other goes on
 * to mlibc's */
locale_t __real_newlocale(int, const char *, locale_t);
locale_t __real_uselocale(locale_t);
void __real_freelocale(locale_t);
locale_t __real_duplocale(locale_t);
locale_t __wrap_newlocale(int mask, const char *name, locale_t base) {
	if (base == (locale_t)&classic || !name || !*name || !strcmp(name, "C") || !strcmp(name, "POSIX"))
		return __newlocale(mask, name ? name : "C", base);
	return __real_newlocale(mask, name, base);
}
locale_t __wrap_uselocale(locale_t l) {
	/* (the global locale stands in: "C" unless the program set another) */
	return __real_uselocale(l == (locale_t)&classic ? LC_GLOBAL_LOCALE : l);
}
void __wrap_freelocale(locale_t l) {
	if (l != (locale_t)&classic)
		__real_freelocale(l);
}
locale_t __wrap_duplocale(locale_t l) {
	return l == (locale_t)&classic ? l : __real_duplocale(l);
}
long double __wrap_strtold_l(const char *s, char **e, locale_t l) {
	(void)l;
	return strtold(s, e);
}

/* no message catalogs */
char *gettext(const char *s) { return (char *)s; }
char *dgettext(const char *d, const char *s) { (void)d; return (char *)s; }
char *bindtextdomain(const char *d, const char *p) { (void)d; (void)p; return "/"; }
char *bind_textdomain_codeset(const char *d, const char *c) { (void)d; return (char *)(c ? c : "UTF-8"); }

/* no iconv yet (codecvt's conversions other than UTF-8 use it): refused */
typedef void *iconv_t;
iconv_t iconv_open(const char *to, const char *from) { (void)to; (void)from; errno = EINVAL; return (iconv_t)-1; }
size_t iconv(iconv_t cd, char **in, size_t *inleft, char **out, size_t *outleft) {
	(void)cd; (void)in; (void)inleft; (void)out; (void)outleft; errno = EBADF; return (size_t)-1;
}
int iconv_close(iconv_t cd) { (void)cd; return 0; }

/* glibc's _FORTIFY_SOURCE checks: a libstdc++.a built with it (Ubuntu's)
 * calls these - the bound checked, then the plain function */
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
size_t __mbsrtowcs_chk(wchar_t *d, const char **s, size_t n, mbstate_t *st, size_t cap) {
	bounds(!d || n <= cap); return mbsrtowcs(d, s, n, st);
}
size_t __mbsnrtowcs_chk(wchar_t *d, const char **s, size_t nms, size_t n, mbstate_t *st, size_t cap) {
	bounds(!d || n <= cap); return mbsnrtowcs(d, s, nms, n, st);
}
size_t __wcsrtombs_chk(char *d, const wchar_t **s, size_t n, mbstate_t *st, size_t cap) {
	bounds(!d || n <= cap); return wcsrtombs(d, s, n, st);
}
int __vsnprintf_chk(char *d, size_t n, int flags, size_t cap, const char *fmt, va_list a) {
	(void)flags; bounds(n <= cap); return vsnprintf(d, n, fmt, a);
}
int __snprintf_chk(char *d, size_t n, int flags, size_t cap, const char *fmt, ...) {
	va_list a; va_start(a, fmt); int r = __vsnprintf_chk(d, n, flags, cap, fmt, a); va_end(a); return r;
}
int __vsprintf_chk(char *d, int flags, size_t cap, const char *fmt, va_list a) {
	(void)flags; int r = vsnprintf(d, cap, fmt, a); bounds(r >= 0 && (size_t)r < cap); return r;
}
int __sprintf_chk(char *d, int flags, size_t cap, const char *fmt, ...) {
	va_list a; va_start(a, fmt); int r = __vsprintf_chk(d, flags, cap, fmt, a); va_end(a); return r;
}
int __fprintf_chk(FILE *f, int flags, const char *fmt, ...) {
	(void)flags; va_list a; va_start(a, fmt); int r = vfprintf(f, fmt, a); va_end(a); return r;
}

/* glibc-internal names */
char __libc_single_threaded = 0;
unsigned long __isoc23_strtoul(const char *s, char **e, int b) { return strtoul(s, e, b); }
uint32_t arc4random(void) {
	uint32_t n;
	if (getrandom(&n, sizeof(n), 0) != sizeof(n))
		abort();
	return n;
}

/* syscall(): libstdc++ waits on atomics (std::atomic::wait, call_once,
 * semaphores) with Linux's futex, and asks gettid; the rest is refused */
long syscall(long nr, ...) {
	va_list a;
	va_start(a, nr);
	if (nr == 186) {                        /* SYS_gettid */
		va_end(a);
		return __banana->thread_id() ? __banana->thread_id() + 0x20000000 : __banana->app_id();
	}
	if (nr != 202) {                        /* SYS_futex */
		va_end(a);
		errno = ENOSYS;
		return -1;
	}
	volatile int *addr = va_arg(a, volatile int *);
	int op = va_arg(a, int);
	int val = va_arg(a, int);
	const struct timespec *ts = va_arg(a, const struct timespec *);
	va_end(a);
	int cmd = op & ~(128 | 256);            /* FUTEX_PRIVATE_FLAG, FUTEX_CLOCK_REALTIME */
	if (cmd == 1 || cmd == 10)              /* FUTEX_WAKE, FUTEX_WAKE_BITSET */
		return __banana->wake(addr, val), 0;
	if (cmd != 0 && cmd != 9) {             /* FUTEX_WAIT, FUTEX_WAIT_BITSET */
		errno = ENOSYS;
		return -1;
	}
	int ms = -1;
	if (ts) {
		long long t = (long long)ts->tv_sec * 1000 + (ts->tv_nsec + 999999) / 1000000;
		if (cmd == 9) {                     /* an absolute time */
			struct timespec now;
			clock_gettime(op & 256 ? CLOCK_REALTIME : CLOCK_MONOTONIC, &now);
			t -= (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
			if (t < 0) t = 0;
		}
		ms = t > 0x7fffffff ? 0x7fffffff : (int)t;
	}
	if (__atomic_load_n(addr, __ATOMIC_SEQ_CST) != val) {
		errno = EAGAIN;
		return -1;
	}
	if (__banana->wait(addr, val, ms) == 1) {
		errno = ETIMEDOUT;
		return -1;
	}
	return 0;
}
