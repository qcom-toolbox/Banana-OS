/* SPDX-License-Identifier: BSD-2-Clause */
/* What a C library says to many small questions, a line each. Built with the
 * host's library and with this port, the two have to say the same
 * (tools/test_mlibc_vm.py compares them). Only what the standards settle, or
 * what programs count on everywhere: no error texts, no addresses. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fnmatch.h>
#include <getopt.h>
#include <inttypes.h>
#include <libgen.h>
#include <limits.h>
#include <langinfo.h>
#include <locale.h>
#include <math.h>
#include <regex.h>
#include <search.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <ftw.h>
#include <glob.h>
#include <netdb.h>
#include <search.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <semaphore.h>
#include <termios.h>
#include <poll.h>
#include <dlfcn.h>
#include <sched.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <arpa/nameser.h>
#include <resolv.h>
#include <netinet/ether.h>
#include <printf.h>
#include <execinfo.h>
#include <libintl.h>
#include <ucontext.h>
#include <sys/file.h>

static void quote(const char *s) {
	putchar('"');
	for (; s && *s; s++)
		if ((unsigned char)*s < 32 || (unsigned char)*s > 126 || *s == '"') printf("\\%02x", (unsigned char)*s);
		else putchar(*s);
	putchar('"');
}

/* ── scanf: up to four arguments of one kind ── */
static void si(const char *in, const char *f) {
	int a[4] = { -7, -7, -7, -7 };
	int r = sscanf(in, f, &a[0], &a[1], &a[2], &a[3]);
	printf("scanf "); quote(in); putchar(' '); quote(f);
	printf(" = %d: %d %d %d %d\n", r, a[0], a[1], a[2], a[3]);
}
static void sl(const char *in, const char *f) {
	long long a[3] = { -7, -7, -7 };
	int r = sscanf(in, f, &a[0], &a[1], &a[2]);
	printf("scanf "); quote(in); putchar(' '); quote(f);
	printf(" = %d: %lld %lld %lld\n", r, a[0], a[1], a[2]);
}
static void sd(const char *in, const char *f) {
	double a[3] = { -7, -7, -7 };
	int r = sscanf(in, f, &a[0], &a[1], &a[2]);
	printf("scanf "); quote(in); putchar(' '); quote(f);
	printf(" = %d: %a %a %a\n", r, a[0], a[1], a[2]);
}
static void ss(const char *in, const char *f) {
	char a[3][64];
	memset(a, 0, sizeof(a));
	int r = sscanf(in, f, a[0], a[1], a[2]);
	printf("scanf "); quote(in); putchar(' '); quote(f);
	printf(" = %d: ", r); quote(a[0]); putchar(' '); quote(a[1]); putchar(' '); quote(a[2]); putchar('\n');
}
static void do_scanf(void) {
	si("1024x768", "%d%*1[xX]%d%n");
	si("1024x768", "%dx%d%n");
	si("1024 x 768", "%d x %d");
	si("12345678", "%2d%3d%d");
	si("-12345", "%2d%2d%d");
	si("+5 -6", "%d%d");
	si("0x1F 017 9", "%i%i%i");
	si("ff:0a:3", "%2x:%2x:%2x");
	si("deadbeef", "%4x%2x%x");
	si("0x10", "%x");
	si("1,2,3,4", "%d,%d,%d,%d");
	si("1,2;3", "%d,%d,%d");
	si("", "%d");
	si("   ", "%d");
	si("abc", "%d");
	si("12 abc", "%d%d");
	si("50%", "%d%%%n");
	si("50 %x", "%d %%x%n");
	si("7 8 9", "%*d %d %*d%n");
	si("a7", "%*c%d");
	si("99 1", "%*2d%d");
	si("777 8", "%3o%o");
	si("192.168.1.42/24", "%d.%d.%d.%d");
	si("x", "y%d");
	si("3 4", "%d\n%d\n");
	si("1-2", "%d-%d%n");
	sl("123456789012 -9223372036854775808", "%lld%lld");
	sl("18446744073709551615", "%llu");
	sl("ffffffffffffffff 777", "%llx%llo");
	sl("5 6 7", "%jd%zd%td");
	sd("0", "%lf");
	sd("0 0.0 -0", "%lf%lf%lf");
	sd("1.5 .25 3.", "%lf%lf%lf");
	sd("1e3 1.5E-3 -2e+2", "%lf%lf%lf");
	sd("3.14159", "%4lf%lf");
	sd("0x1.8p1 inf -nan", "%lf%lf");
	sd("0.1 0.2 0.3", "%lf%lf%lf");
	sd("1.7976931348623157e308 2.2250738585072014e-308 5e-324", "%lf%lf%lf");
	sd("12abc", "%lf");
	sd("abc", "%lf");
	sd("100000000000000000000000 123456789.123456789", "%lf%lf");
	ss("hello world", "%s %s");
	ss("hello world", "%3s%s%s");
	ss("h\xc3\xa9llo w\xc3\xb6rld", "%s %s");
	ss("h\xc3\xa9llo", "%2s%s");
	ss("key = some value ", "%[a-z] = %[^\n]");
	ss("a]b", "%[]a]%s");
	ss("a-b_c", "%[a-]%s");
	ss("a^b", "%[b^a]");
	ss("caf\xc3\xa9, bar", "%[^,], %s");
	ss("\xc3\xa9t\xc3\xa9 x", "%[^ ] %s");
	ss("12345", "%2c%2c%c");
	ss("a b", "%c%c%c");
	ss("one,two,three", "%[^,],%[^,],%s");
	ss("one,,three", "%[^,],%[^,],%s");
	ss("abcdef", "%*3s%s");
	ss("abcdef", "%*2c%2s%s");
	ss("  lead", "%s");
	ss("tab\tsep", "%s\t%s");
	ss("0123456789", "%4[0-9]%[0-9]");
	ss("", "%s");
	ss("x:y", "%*[^:]:%s");
	short h[2] = { -7, -7 };
	signed char c[2] = { -7, -7 };
	int r = sscanf("300 -5 65 200", "%hd%hd%hhd%hhd", &h[0], &h[1], &c[0], &c[1]);
	printf("scanf h: %d: %d %d %d %d\n", r, h[0], h[1], c[0], c[1]);
	wchar_t w[2][16] = { L"", L"" };
	r = sscanf("h\xc3\xa9 \xe2\x82\xacuro", "%ls %l[^z]", w[0], w[1]);
	printf("scanf l: %d: %zu %x %zu %x\n", r, wcslen(w[0]), (unsigned)w[0][1], wcslen(w[1]), (unsigned)w[1][0]);
	int v = -7;
	r = swscanf(L"n\x00e9 42", L"%ls %d", w[0], &v);
	printf("swscanf: %d: %zu %x %d\n", r, wcslen(w[0]), (unsigned)w[0][1], v);
	char *m = NULL, *m2 = NULL;
	r = sscanf("alloc 12345", "%ms %3m[0-9]", &m, &m2);
	printf("scanf m: %d: ", r); quote(m); quote(m2); putchar('\n');
	free(m); free(m2);
}

/* ── printf ── */
static void do_printf(void) {
	static const char *const FI[] = { "%d", "%5d|", "%-5d|", "%05d", "%+d", "% d", "%.3d", "%8.3d|", "%-8.3d|", "%x", "%#x", "%X", "%#X", "%o", "%#o", "%u", "%08x", "%#010x", "%.0d|", "%+.2d", "%'d", "%hhd", "%hd", "%+5d|", "%-+5d|", "%0-5d|",
		"%#d", "%#8d|", "%#u", "%#10x|", "%-#10X|", "%#.5x", "%#12.5x|", "%#.0o|", "%#8o|", "%#08o", "%#.4o", "%b", "%#b", "%#40b|", "%+x", "% o", "%Q", "%" };
	static const int VI[] = { 0, 1, -1, 42, 255, -255, 123456, INT_MAX, INT_MIN };
	for (size_t f = 0; f < sizeof(FI) / sizeof(*FI); f++) {
		printf("printf %%%s:", FI[f] + 1);
		for (size_t i = 0; i < sizeof(VI) / sizeof(*VI); i++) { putchar(' '); printf(FI[f], VI[i]); }
		putchar('\n');
	}
	{	/* flags and precisions that mean nothing for these: no harm; a format cut short: -1 */
		static const char *const FS[] = { "%010s|", "%-010s|", "%#s|", "%#10.2s|", "%5s|", "%hs|", "%10p|", "%-10p|", "%#p|" };
		static const char *const FC[] = { "%05c|", "%#c|", "%.3c|", "%-5c|", "%5lc|", "%-5lc|", "%hc|" };
		static const char *const FB[] = { "a%", "a%-", "a%5", "a%.", "a%l", "a%hh", "a%*", "a%.*" };
		for (size_t f = 0; f < sizeof(FS) / sizeof(*FS); f++) { printf(FS[f], strchr(FS[f], 'p') ? (const char *)0x1234 : "abc"); putchar(' '); }
		for (size_t f = 0; f < sizeof(FC) / sizeof(*FC); f++) { printf(FC[f], 'x'); putchar(' '); }
		for (size_t f = 0; f < sizeof(FB) / sizeof(*FB); f++) { char b[64]; printf("%d ", snprintf(b, sizeof(b), FB[f], 3, 3)); }
		putchar('\n');
	}
	static const char *const FD[] = { "%f", "%.0f", "%.1f", "%.2f", "%10.3f|", "%-10.2f|", "%010.2f", "%+.1f", "% .1f", "%e", "%.0e", "%.3E", "%g", "%.3g", "%.10g", "%G", "%.17g", "%.15g", "%a", "%.2a", "%A", "%#.0f", "%12e|", "%.20f", "%5.1f|" };
	static const double VD[] = { 0.0, -0.0, 1.0, -1.5, 0.1, 0.5, 1.5, 2.5, 3.14159265358979, 100.0, 1e5, 123456.789, 1e6, 999999.5, 1e15, 1e16, 1.7976931348623157e308, 5e-324, 1e-5, 0.0001, 1234567890123456789.0, 0.045, 1e100, INFINITY, -INFINITY };
	for (size_t f = 0; f < sizeof(FD) / sizeof(*FD); f++)
		for (size_t i = 0; i < sizeof(VD) / sizeof(*VD); i++) {
			char b[512];
			int n = snprintf(b, sizeof(b), FD[f], VD[i]);
			printf("printf %%%s %zu: %d %s\n", FD[f] + 1, i, n, b);
		}
	printf("printf nan: %f %5.1f| %F %e\n", fabs(NAN), fabs(NAN), fabs(NAN), fabs(NAN));
	printf("printf long double: %Lf %.3Le %Lg %La\n", 1.25L, 12345.678L, 0.0001L, 0.0L);
	printf("printf s: [%s] [%10s] [%-10s] [%.3s] [%10.3s] [%-10.3s] [%*s] [%-*s] [%.*s]\n", "hello", "hello", "hello", "hello", "hello", "hello", 8, "ab", 8, "ab", 2, "hello");
	printf("printf neg star: [%*s] [%.*s]\n", -6, "ab", -1, "hello");
	printf("printf c: [%c] [%5c] [%-5c]\n", 'x', 'y', 'z');
	printf("printf l: %ld %lld %lu %llu %lx %jd %zu %td\n", LONG_MIN, LLONG_MAX, ULONG_MAX, ULLONG_MAX, ULONG_MAX, INTMAX_MIN, SIZE_MAX, (ptrdiff_t)-5);
	printf("printf positions: %2$s %1$d %2$s %3$*1$d|\n", 5, "two", 7);
	printf("printf utf-8: [%s] [%8s] [%.2s]\n", "h\xc3\xa9", "h\xc3\xa9", "a\xc3\xa9");
	printf("printf wide: [%ls] [%lc] [%5ls]\n", L"h\x00e9\x20ac", (wint_t)0x20ac, L"\x00e9");
	int n = -1;
	printf("printf n: 12345%n", &n); printf(" %d\n", n);
	char b[8];
	n = snprintf(b, sizeof(b), "%s", "longer than it");
	printf("snprintf cut: %d %s %d\n", n, b, snprintf(NULL, 0, "%d-%s", 123, "xyz"));
	wchar_t w[32];
	n = swprintf(w, 32, L"%d %ls %s %5.2f", 5, L"wide", "narrow", 2.5);
	printf("swprintf: %d %ls\n", n, w);
	printf("printf unknown: %y| p: %d\n", snprintf(b, sizeof(b), "%p", (void *)0x1234));
	char *a = NULL;
	n = asprintf(&a, "%s-%d", "as", 9);
	printf("asprintf: %d %s\n", n, a); free(a);
}

/* ── numbers ── */
static void do_numbers(void) {
	static const char *const N[] = { "0", "42", "-42", "  +7x", "0x1f", "017", "08", "0x", "", "-", "zz", "2147483648", "-9223372036854775808", "9223372036854775808", "99999999999999999999", "-99999999999999999999", "0b11", "1_000", "\t\n12" };
	static const int B[] = { 10, 0, 16, 8, 36, 2 };
	for (size_t i = 0; i < sizeof(N) / sizeof(*N); i++)
		for (size_t j = 0; j < sizeof(B) / sizeof(*B); j++) {
			if (!strcmp(N[i], "0b11") && B[j] != 10) continue;          /* (new in C23) */
			char *e; errno = 0;
			long v = strtol(N[i], &e, B[j]);
			int er = errno; char *e2; errno = 0;
			unsigned long u = strtoul(N[i], &e2, B[j]);
			printf("strtol "); quote(N[i]); printf(" %d: %ld %d %d; %lu %d %d\n", B[j], v, (int)(e - N[i]), er == ERANGE, u, (int)(e2 - N[i]), errno == ERANGE);
		}
	static const char *const D[] = { "0", "-0", "1", "1.", ".5", ".", "1e5", "1e", "1e+", "1e-2x", "0x1p-3", "0x.8", "0x", "inf", "-INFINITY", "infin", "nan", "1e400", "-1e400", "1e-400", "4.9e-324", "2.4703282292062327e-324", "2.4703282292062328e-324", "9007199254740993", "9007199254740992.5", "0.1", "0.3", "123456789012345678901234567890", "1.7976931348623158e308", "1.7976931348623159e308", " 12", "+3", "--3", "1,5", "8.41", "9.5367431640625e-07", "2.2250738585072011e-308" };
	for (size_t i = 0; i < sizeof(D) / sizeof(*D); i++) {
		char *e; errno = 0;
		double v = strtod(D[i], &e);
		int er = errno; char *e2;
		float f = strtof(D[i], &e2);
		if (isnan(v)) v = 0, f = 0;
		uint64_t u; uint32_t fu; memcpy(&u, &v, 8); memcpy(&fu, &f, 4);
		printf("strtod "); quote(D[i]); printf(": %016llx %d %d; %08x %d\n", (unsigned long long)u, (int)(e - D[i]), er == ERANGE, fu, (int)(e2 - D[i]));
	}
	/* many decimals, there and back */
	uint64_t x = 88172645463325252ull, sum = 0, fsum = 0; int bad = 0, badg = 0;
	for (int i = 0; i < 20000; i++) {
		x ^= x << 13; x ^= x >> 7; x ^= x << 17;
		char b[64];
		snprintf(b, sizeof(b), "%llu.%llue%d", (unsigned long long)(x >> 40), (unsigned long long)(x & 0xFFFFFFF), (int)(x >> 33 & 127) - 64);
		double v = strtod(b, NULL), back; uint64_t u; uint32_t fu; float f = strtof(b, NULL);
		memcpy(&u, &v, 8); sum = sum * 31 + u; memcpy(&fu, &f, 4); fsum = fsum * 31 + fu;
		snprintf(b, sizeof(b), "%.17g", v); back = strtod(b, NULL); bad += back != v;
		u = x & ~(0x7FFull << 52) | (uint64_t)(1023 - 300 + (x >> 52) % 600) << 52; memcpy(&v, &u, 8);
		snprintf(b, sizeof(b), "%.16e", v); badg += strtod(b, NULL) != v;
		if (i % 1000 == 0) printf("strtod many %d: %s %a %016llx\n", i, b, strtod(b, NULL), (unsigned long long)sum);
	}
	printf("strtod many: %016llx %016llx, not the same back: %d %d\n", (unsigned long long)sum, (unsigned long long)fsum, bad, badg);
	printf("atoi: %d %d %ld %g\n", atoi(" -12ab"), atoi("x"), atol("123456789012"), atof("2.5e1x"));
	div_t q = div(-7, 2); ldiv_t l = ldiv(7, -2);
	printf("div: %d %d %ld %ld %d %ld\n", q.quot, q.rem, l.quot, l.rem, abs(-5), labs(-6L));
}

/* ── math: the exact ones, and the others to 12 digits ── */
static void do_math(void) {
	static const double V[] = { 0, 0.5, -0.5, 1, -1, 1.5, 2.5, -2.5, 3.7, -3.7, 10, 1e10, 1e-10, 0.1 };
	for (size_t i = 0; i < sizeof(V) / sizeof(*V); i++) {
		double x = V[i], p; int e;
		printf("math %g: %g %g %g %g %g %g %ld", x, floor(x), ceil(x), trunc(x), round(x), rint(x), nearbyint(x), lround(x));
		double m = frexp(x, &e), g = modf(x, &p);
		printf(" %a %d %a %a %a %g", m, e, g, p, ldexp(x, 5), fmod(x, 3));
		printf(" %.12g %.12g %.12g %.12g %.12g", sin(x), cos(x), atan(x), exp(x > 100 ? 1 : x), cbrt(x));
		if (x > 0) printf(" %.12g %.12g %.12g %.12g %.12g", log(x), log10(x), log2(x), sqrt(x), pow(x, 1.7));
		putchar('\n');
	}
	printf("math two: %.12g %.12g %g %g %g %g %.12g\n", atan2(1, -2), hypot(3, 4), fmax(1, 2), fmin(1, 2), copysign(3, -1), remainder(7, 4), pow(2, 0.5));
	printf("math kinds: %d %d %d %d %d %d\n", !!isnan(NAN), !!isinf(INFINITY), !!isfinite(1.0), !!signbit(-0.0), fpclassify(0.0) == FP_ZERO, fpclassify(5e-324) == FP_SUBNORMAL);
	printf("math f: %.7g %.7g %.7g %.7g\n", (double)sinf(1), (double)powf(2, 0.5f), (double)floorf(-1.5f), (double)sqrtf(2));
	printf("math more: %.10g %.10g %.10g %.10g %.10g %.10g\n", tgamma(5), lgamma(10), erf(0.5), sinh(1), tanh(0.5), asin(0.5));
	printf("math next: %a %d %a\n", nextafter(1, 2), nextafter(0, 1) > 0 && nextafter(0, 1) / 2 == 0, fma(2, 3, 4));
}

/* ── strings ── */
static int by_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int by_int(const void *a, const void *b) { return (*(const int *)a > *(const int *)b) - (*(const int *)a < *(const int *)b); }
static int sign(int v) { return (v > 0) - (v < 0); }
static void do_strings(void) {
	char b[64], *save, *p;
	strcpy(b, ",a,,b;c,");
	for (p = strtok_r(b, ",;", &save); p; p = strtok_r(NULL, ",;", &save)) { printf("strtok_r "); quote(p); putchar('\n'); }
	strcpy(b, ",a,,b"); p = b;
	for (char *t; (t = strsep(&p, ",")); ) { printf("strsep "); quote(t); putchar('\n'); }
	printf("str: %zu %zu %zu %d %d %d %d\n", strspn("aabbc", "ab"), strcspn("hello", "lo"), strnlen("hello", 3), sign(strcmp("a", "b")), sign(strcmp("\xe9", "a")), sign(strncmp("abc", "abd", 2)), sign(strcasecmp("HeLLo", "hEllO")));
	printf("str: %s %s %s %s %d %d\n", strstr("hello world", "o w"), strrchr("a/b/c", '/'), strpbrk("key=val", "=:"), strcasestr("Hello World", "WORLD"), strstr("abc", "x") == NULL, strchr("abc", 0) != NULL);
	printf("str: %d %d %d %d\n", sign(strverscmp("file9", "file10")), sign(strverscmp("a01", "a1")), sign(strncasecmp("ABx", "aby", 2)), sign(memcmp("a\0b", "a\0c", 3)));
	memset(b, 'z', sizeof(b)); strncpy(b, "ab", 5); b[6] = 0; printf("strncpy: %d %d %c\n", b[2], b[4], b[5]);
	strcpy(b, "ab"); strncat(b, "cdef", 2); printf("strncat: %s %s\n", b, stpcpy(b + 10, "x") == b + 11 ? "end" : "no");
	printf("mem: %d %s %s\n", memchr("abc", 'c', 2) == NULL, (char *)memrchr("a/b/c", '/', 5), (char *)memmem("hello", 5, "ll", 2));
	printf("strndup: %s\n", p = strndup("hello", 3)); free(p);
	static const char *const P[] = { "/usr/lib", "/usr/", "usr", "/", ".", "", "a/b/", "/a" };
	for (size_t i = 0; i < sizeof(P) / sizeof(*P); i++) {
		char c[32], d[32]; strcpy(c, P[i]); strcpy(d, P[i]);
		printf("path %s: %s", P[i], dirname(c)); printf(" %s\n", basename(d));
	}
	for (int c = 0; c < 128; c += 1) {
		int v = !!isalpha(c) | !!isdigit(c) << 1 | !!isspace(c) << 2 | !!isupper(c) << 3 | !!islower(c) << 4 | !!ispunct(c) << 5 | !!isprint(c) << 6 | !!iscntrl(c) << 7 | !!isxdigit(c) << 8 | !!isgraph(c) << 9 | !!isblank(c) << 10 | !!isalnum(c) << 11;
		printf("%s%x,%c", c % 16 ? " " : "\nctype ", v, isprint(toupper(c)) ? toupper(c) : '.');
	}
	putchar('\n');
	char *w[] = { "pear", "Apple", "fig", "\xc3\xa9t\xc3\xa9", "apple", "10", "9" };
	qsort(w, 7, sizeof(*w), by_str); printf("qsort:"); for (int i = 0; i < 7; i++) putchar(' '), quote(w[i]); putchar('\n');
	int v[1000]; unsigned x = 1; for (int i = 0; i < 1000; i++) v[i] = (int)((x = x * 1103515245u + 12345u) >> 16) % 500;
	qsort(v, 1000, sizeof(int), by_int); int ok = 1; for (int i = 1; i < 1000; i++) ok &= v[i - 1] <= v[i];
	int key = v[500]; int *f = bsearch(&key, v, 1000, sizeof(int), by_int); int none = 1000;
	printf("qsort many: %d %d %d\n", ok, f && *f == key, bsearch(&none, v, 1000, sizeof(int), by_int) == NULL);
	strcpy(b, "FOO=bar,ro,size=5"); p = b; char *val; static char *const T[] = { "ro", "size", NULL };
	while (*p) { int k = getsubopt(&p, T, &val); printf("getsubopt: %d %s\n", k, val ? val : "-"); }
}

/* ── characters of more bytes ── */
static void do_wide(void) {
	const char *u = "a\xc3\xa9\xe2\x82\xac\xf0\x9f\x8d\x8c!";
	wchar_t w[16]; char b[32];
	size_t n = mbstowcs(w, u, 16);
	printf("mbstowcs: %zu %x %x %x\n", n, (unsigned)w[1], (unsigned)w[2], (unsigned)w[3]);
	printf("wcstombs: %zu %d %d\n", wcstombs(b, w, sizeof(b)), !strcmp(b, u), MB_CUR_MAX > 1);
	mbstate_t st = { 0 }; wchar_t c = 0;
	printf("mbrtowc: %zd", (ssize_t)mbrtowc(&c, "\xe2", 1, &st)); printf(" %zd", (ssize_t)mbrtowc(&c, "\x82\xacz", 3, &st)); printf(" %x", (unsigned)c);
	memset(&st, 0, sizeof(st)); printf(" %zd", (ssize_t)mbrtowc(&c, "\xff", 1, &st)); memset(&st, 0, sizeof(st)); printf(" %zd\n", (ssize_t)mbrtowc(&c, "", 1, &st));
	printf("wcwidth: %d %d %d %d %d\n", wcwidth('a'), wcwidth(0xe9), wcwidth(0x4e2d), wcwidth(0x301), wcwidth(7));
	printf("towupper: %x %x %x %d %d %d\n", (unsigned)towupper(0xe9), (unsigned)towlower(0xc9), (unsigned)towupper(0x3b1), !!iswalpha(0xe9), !!iswupper(0xc9), !!iswspace(0x20));
	printf("wcs: %d %zu %ld %a\n", wcscmp(L"a", L"b") < 0, wcslen(L"\x00e9t\x00e9"), wcstol(L"-77x", NULL, 10), wcstod(L"2.5", NULL));
	printf("mblen: %d %d\n", mblen("\xc3\xa9", 2), mblen("", 1));
}

/* ── patterns ── */
static void do_patterns(void) {
	static const char *const F[][2] = { { "*.c", "a.c" }, { "*.c", ".c" }, { "a?c", "abc" }, { "[a-c]x", "bx" }, { "[!a-c]x", "bx" }, { "a\\*b", "a*b" }, { "*/b", "a/x/b" }, { "[[:digit:]]*", "7up" }, { "", "" }, { "a*b*c", "aXbYc" }, { "[]]", "]" }, { "*\xc3\xa9", "\xc3\xa9t\xc3\xa9" }, { "?", "\xc3\xa9" }, { "[", "[" } };
	for (size_t i = 0; i < sizeof(F) / sizeof(*F); i++)
		printf("fnmatch %zu: %d %d %d %d\n", i, !fnmatch(F[i][0], F[i][1], 0), !fnmatch(F[i][0], F[i][1], FNM_PATHNAME), !fnmatch(F[i][0], F[i][1], FNM_PERIOD), !fnmatch(F[i][0], F[i][1], FNM_CASEFOLD));
	static const struct { const char *re, *s; int fl; } R[] = {
		{ "a.c", "xabcx", REG_EXTENDED }, { "^(a|b)+$", "abab", REG_EXTENDED }, { "([0-9]+)-([0-9]+)", "tel 12-345", REG_EXTENDED }, { "\\(a\\)\\1", "baa", 0 }, { "a{2,3}", "caaaa", REG_EXTENDED }, { "a\\{2\\}", "aaa", 0 },
		{ "HELLO", "say hello", REG_EXTENDED | REG_ICASE }, { "x*", "aaa", REG_EXTENDED }, { "[[:space:]]+", "a \tb", REG_EXTENDED }, { "^b", "a\nb", REG_EXTENDED | REG_NEWLINE }, { "(a)|(b)", "b", REG_EXTENDED }, { "foo$", "foobar", 0 }, { "[^a-z]", "abc9", 0 }, { "a+", "a+", 0 }, { "\\.", "a.b", 0 }, { "\xc3\xa9.", "t\xc3\xa9t", REG_EXTENDED }, { ".", "\xc3\xa9", REG_EXTENDED },
		/* (from here in the C locale, as file does: bytes that are no UTF-8) */
		{ "ab", "x\x8a\xffyab", REG_EXTENDED }, { "ab$", "\xe2\x82yab", 0 }, { "^[=.<>|!^\x8a]{3}", "=\x8a.x", REG_EXTENDED }, { "a\x8a+", "ba\x8a\x8a\xc3\xa9", REG_EXTENDED }, { "[^a]b", "ab\x90" "b", REG_EXTENDED } };
	for (size_t i = 0; i < sizeof(R) / sizeof(*R); i++) {
		regex_t r; regmatch_t m[4];
		if (i == 17) setlocale(LC_ALL, "C");
		int c = regcomp(&r, R[i].re, R[i].fl);
		if (c) { printf("regex %zu: not compiled\n", i); continue; }
		int x = regexec(&r, R[i].s, 4, m, 0);
		printf("regex %zu: %d %zu", i, x != 0, r.re_nsub);
		for (int k = 0; !x && k < 3; k++) printf(" %d-%d", (int)m[k].rm_so, (int)m[k].rm_eo);
		putchar('\n'); regfree(&r);
	}
	setlocale(LC_ALL, "");
	regex_t r;
	printf("regex bad: %d %d %d\n", regcomp(&r, "(", REG_EXTENDED) != 0, regcomp(&r, "[a", REG_EXTENDED) != 0, regcomp(&r, "a{2,1}", REG_EXTENDED) != 0);
}

/* ── dates ── */
static void do_time(void) {
	static const char *const Z[] = { "UTC0", "CET-1CEST,M3.5.0,M10.5.0/3", "EST5EDT,M3.2.0,M11.1.0", "<+0530>-5:30" };
	static const time_t T[] = { 0, 86399, 951782400, 1000000000, 1711846799, 1711846800, 1729990800, 1729994400, 1798000000, 2147483648LL, -1, -86401, 4102444799LL };
	static const char *const F[] = { "%Y-%m-%d %H:%M:%S", "%a %A %b %B %e %j %U %W %V %G %u %w", "%y %C %I %p %l %k %n%t%% %D %F %T %R %r", "%c|%x|%X", "%s %z %Z %h" };
	for (size_t z = 0; z < sizeof(Z) / sizeof(*Z); z++) {
		setenv("TZ", Z[z], 1); tzset();
		printf("tz %s: %s %s %ld %d\n", Z[z], tzname[0], tzname[1], timezone, daylight != 0);
		for (size_t t = 0; t < sizeof(T) / sizeof(*T); t++) {
			struct tm tm, g; localtime_r(&T[t], &tm); gmtime_r(&T[t], &g);
			char b[256];
			for (size_t f = 0; f < sizeof(F) / sizeof(*F); f++) { size_t n = strftime(b, sizeof(b), F[f], &tm); printf("strftime %zu %lld: %zu %s\n", f, (long long)T[t], n, b); }
			struct tm c = tm; printf("mktime %lld %lld %ld %s", (long long)(mktime(&c) - T[t]), (long long)(timegm(&g) - T[t]), tm.tm_gmtoff, asctime_r(&tm, b));
		}
		struct tm o = { .tm_year = 124, .tm_mon = 13, .tm_mday = 35, .tm_hour = 25, .tm_min = -5, .tm_isdst = -1 };
		time_t r = mktime(&o); printf("mktime over: %lld %d-%d-%d %d:%d wday %d yday %d dst %d\n", (long long)r, o.tm_year, o.tm_mon, o.tm_mday, o.tm_hour, o.tm_min, o.tm_wday, o.tm_yday, o.tm_isdst);
	}
	setenv("TZ", "UTC0", 1); tzset();
	static const char *const P[][2] = { { "2024-02-29 12:34:56", "%Y-%m-%d %H:%M:%S" }, { "Mon, 05 Aug 2024", "%a, %d %b %Y" }, { "3/4/99 1:02 PM", "%m/%d/%y %I:%M %p" }, { "August 7", "%B %e" }, { "12:30:05x", "%T" }, { "2024 060", "%Y %j" }, { "bad", "%Y" }, { "  7", "%d" }, { "20240102T030405", "%Y%m%dT%H%M%S" }, { "Tue Mar  5 09:08:07 1996", "%c" }, { "2026 12 3", "%Y %U %w" }, { "2026 12 3", "%Y %W %u" }, { "20 26-07-08", "%C %y-%m-%d" }, { "12:00 am", "%I:%M %p" }, { "13", "%m" }, { "2024-13-01", "%F" }, { "1:02:03 pm x", "%r x" }, { "10%", "%d%%" }, { "may 9 2025", "%b %d %Y" }, { "03/04/05", "%D" } };
	for (size_t i = 0; i < sizeof(P) / sizeof(*P); i++) {
		struct tm tm = { 0 }; char *e = strptime(P[i][0], P[i][1], &tm);
		printf("strptime %zu: %d", i, e ? (int)(e - P[i][0]) : -1);
		if (e) printf(" %d %d %d %d %d %d; %d %d", tm.tm_year, tm.tm_mon, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_wday, tm.tm_yday);
		putchar('\n');
	}
}

/* ── options ── */
static void opts(const char *s, const struct option *l, int n, ...) {
	char *v[12]; va_list a; va_start(a, n);
	for (int i = 0; i < n; i++) v[i] = va_arg(a, char *);
	va_end(a); v[n] = NULL;
	optind = 0; opterr = 0; int c, i = -1;
	printf("getopt %s:", s);
	while ((c = l ? getopt_long(n, v, s, l, &i) : getopt(n, v, s)) != -1) { printf(" %c", c ? c : '0'); if (optarg) printf("=%s", optarg); if (c == '?') printf("(%c)", isprint(optopt) ? optopt : '.'); if (!c) printf("[%d]", i); }
	printf(" |"); for (i = optind; i < n; i++) printf(" %s", v[i]); putchar('\n');
}
/* every letter up to U+024F, and Greek, Cyrillic: a line of sums for 64 characters */
static void do_letters(void) {
	for (unsigned from = 0x80; from < 0x2100; from += 64) {
		if (from == 0x600) from = 0x1E00;
		unsigned long long k = 0, m = 0;
		for (unsigned c = from; c < from + 64; c++) {
			if (c == 0x19B || c == 0x264 || (c >= 0x363 && c <= 0x36F)) continue;   /* (Unicode 16 changed them: a glibc before 2.41 says otherwise) */
			unsigned v = !!iswalpha(c) | !!iswspace(c) << 1 | !!iswupper(c) << 2 | !!iswlower(c) << 3 | !!iswalnum(c) << 4 | !!iswcntrl(c) << 5 | !!iswblank(c) << 6 | !!iswdigit(c) << 7;
			k = k * 1000003 + v; m = m * 1000003 + towupper(c) * 7 + towlower(c);
		}
		printf("letters %x: %016llx %016llx\n", from, k, m);
	}
	printf("letters by name: %d %d %x %x\n", !!iswctype(0xe9, wctype("alpha")), !!iswctype(0xe9, wctype("upper")), (unsigned)towctrans(0xe9, wctrans("toupper")), (unsigned)towctrans(0xc9, wctrans("tolower")));
}

/* streams, files and folders, in a folder of its own */
static int by_name(const struct dirent **a, const struct dirent **b) { return strcmp((*a)->d_name, (*b)->d_name); }
static int no_dots(const struct dirent *d) { return d->d_name[0] != '.'; }
static int walked, depth_sum;
static int walk(const char *p, const struct stat *st, int kind, struct FTW *f) { (void)p; (void)st; walked = walked * 3 + kind; depth_sum += f->level * 10 + f->base; return 0; }
static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static int cmp_str(const void *a, const void *b) { return strcmp(a, b); }
static void on_node(const void *n, VISIT v, int level) { if (v == postorder || v == leaf) printf(" %s%d", *(char *const *)n, level >= 0); }
static void stream(const char *mode, const char *text) {
	FILE *f = fopen("s.txt", mode);
	if (!f) { printf("stream %s: no (%d)\n", mode, errno == ENOENT || errno == EEXIST); return; }
	int w = fputs(text, f), e = ferror(f);
	long at = ftell(f);
	int s = fseek(f, 0, SEEK_SET), c = fgetc(f);
	printf("stream %s: %d %d %ld %d %d %d %d", mode, w >= 0, e != 0, at, s, c, feof(f) != 0, ferror(f) != 0);
	clearerr(f);
	printf(" %d", ferror(f) != 0);
	printf(" %d\n", fclose(f));
}
static void do_files(void) {
	char b[300], *line = NULL;
	size_t cap = 0;
	system("rm -rf same.dir");
	int made = mkdir("same.dir", 0755);
	if (chdir("same.dir")) { printf("files: no folder\n"); return; }
	printf("files mkdir: %d\n", made);
	static const char *const MODE[] = { "r", "w", "a", "r+", "w+", "a+", "wx", "rb+", "wb", "we" };
	for (size_t i = 0; i < sizeof MODE / sizeof *MODE; i++) stream(MODE[i], "one\ntwo");
	FILE *f = fopen("l.txt", "w+");
	fprintf(f, "first\n\nthird line is longer than the others\nlast without end");
	rewind(f);
	for (long n; (n = getline(&line, &cap, f)) >= 0;) printf("files getline: %ld %d\n", n, line[n]);
	printf("files at the end: %d %d\n", feof(f) != 0, fgetc(f));
	fseek(f, -3, SEEK_END);
	printf("files the end: %ld", ftell(f));
	printf(" %c", fgetc(f)); ungetc('X', f);
	printf(" %ld", ftell(f)); printf(" %c", fgetc(f));
	printf(" %s", fgets(b, sizeof b, f)); printf(" %d\n", fgets(b, sizeof b, f) == NULL);
	fseek(f, 0, SEEK_SET);
	printf("files getdelim: %ld", (long)getdelim(&line, &cap, 't', f)); quote(line);
	printf(" %d", fgets(b, 3, f) != NULL); quote(b);
	fpos_t pos; fgetpos(f, &pos); int c1 = fgetc(f); fsetpos(f, &pos); printf(" %d\n", c1 == fgetc(f));
	fseek(f, 2, SEEK_SET); fputs("RE", f); fflush(f); fseek(f, 0, SEEK_SET);
	printf("files written over: %s", fgets(b, sizeof b, f));
	printf("files read: %d", (int)fread(b, 4, sizeof b / 4, f)); printf(" %d %d", feof(f) != 0, (int)fread(b, 1, 1, f));
	printf(" %d\n", ftruncate(fileno(f), 5));
	freopen("m.txt", "w", f); fprintf(f, "%d %s", 12, "again"); fclose(f);
	f = fopen("m.txt", "r"); int n = 0; char w[20] = "";
	printf("files fscanf: %d", fscanf(f, "%d %19s", &n, w)); printf(" %d %s", n, w); printf(" %d %d\n", fscanf(f, "%d", &n), feof(f) != 0); fclose(f);
	static const int KIND[] = { _IOFBF, _IOLBF, _IONBF };
	for (int k = 0; k < 3; k++) {
		struct stat st; f = fopen("b.txt", "w"); setvbuf(f, NULL, KIND[k], 64);
		printf("files buffer %d:", k);
		fputs("ab", f); stat("b.txt", &st); printf(" %d", (int)st.st_size);
		fputs("c\n", f); stat("b.txt", &st); printf(" %d", (int)st.st_size);
		fclose(f); stat("b.txt", &st); printf(" %d\n", (int)st.st_size);
	}
	char mem[32] = "in memory"; f = fmemopen(mem, sizeof mem, "r+");
	printf("files fmemopen: %d", fgetc(f)); fseek(f, 3, SEEK_SET); fputs("MEM", f); fclose(f); quote(mem); printf("\n");
	char *grown = NULL; size_t len = 0; f = open_memstream(&grown, &len);
	for (int i = 0; i < 2000; i++) fprintf(f, "%d,", i);
	fflush(f); printf("files open_memstream: %d %d", (int)len, (int)strlen(grown)); fputs("end", f); fclose(f); printf(" %d %s\n", (int)len, grown + len - 8); free(grown);
	f = popen("echo out; exit 3", "r"); printf("files popen: %s", fgets(b, sizeof b, f)); int rc = pclose(f); printf("files pclose: %d %d\n", WIFEXITED(rc), WEXITSTATUS(rc));
	f = popen("cat > p.txt", "w"); fputs("to it", f); printf("files popen w: %d", pclose(f)); f = fopen("p.txt", "r"); printf(" %s\n", fgets(b, sizeof b, f)); fclose(f);
	rc = system("exit 5"); printf("files system: %d %d %d\n", WIFEXITED(rc), WEXITSTATUS(rc), system(NULL) != 0);
	char t[] = "tmpXXXXXX"; int fd = mkstemp(t); struct stat st; fstat(fd, &st);
	printf("files mkstemp: %d %o %d", fd >= 0, st.st_mode & 0777, (int)strlen(t)); close(fd); unlink(t);
	char u[] = "dXXXXXX", bad[] = "badXXX"; printf(" %d", mkdtemp(u) != NULL); printf(" %d", rmdir(u)); errno = 0; printf(" %d", mkstemp(bad)); printf(" %d\n", errno == EINVAL);
	/* (a stream opened again keeps its number: what is started then writes to it as descriptor 1) */
	FILE *a = fopen("/tmp/same.re1", "w"); int was = a ? fileno(a) : -1; a = freopen("/tmp/same.re2", "w+", a);
	printf("files freopen: %d", a && fileno(a) == was); if (a) fclose(a);
	fflush(stdout); pid_t kid = fork();
	if (!kid) { if (!freopen("/tmp/same.re1", "w", stdout)) _exit(9); printf("one "); fflush(stdout); int k = dup(1); if (k < 0 || write(k, "two ", 4) != 4) _exit(8); system("echo three"); _exit(fileno(stdout) == 1 ? 7 : 6); }
	int ks = 0; waitpid(kid, &ks, 0); printf(" %d", WIFEXITED(ks) ? WEXITSTATUS(ks) : -1); char got[64] = ""; a = fopen("/tmp/same.re1", "r"); if (a && fgets(got, sizeof(got), a)) printf(" %s", got); else putchar('\n'); if (a) fclose(a);
	unlink("/tmp/same.re1"); unlink("/tmp/same.re2");
	f = tmpfile(); printf("files tmpfile: %d %d\n", f != NULL, fputs("x", f) >= 0); fclose(f);
	mkdir("d", 0755); mkdir("d/e", 0700); close(open("d/e/x1.c", O_CREAT | O_WRONLY, 0644)); close(open("d/e/x2.c", O_CREAT | O_WRONLY, 0600)); close(open("d/y.h", O_CREAT | O_WRONLY, 0644)); symlink("e/x1.c", "d/link");
	static const char *const G[] = { "d/*", "d/*/x?.c", "d/[!y]*", "none*", "d/{e,y.h}", "*/e/", "d/\\*", "~none", "d/.*", "{none,d/y}*", "d/{y.h,{e,none}}", "{}", "d/{e", "{a,b}", "d/{,y.h}" };
	for (size_t i = 0; i < sizeof G / sizeof *G; i++) for (int fl = 0; fl < 3; fl++) {
		glob_t g = { 0 }; rc = glob(G[i], fl == 0 ? 0 : fl == 1 ? GLOB_NOCHECK | GLOB_MARK : GLOB_BRACE, NULL, &g);
		printf("files glob %s %d: %s", G[i], fl, !rc ? "ok" : rc == GLOB_NOMATCH ? "none" : "error"); for (size_t k = 0; !rc && k < g.gl_pathc; k++) printf(" %s", g.gl_pathv[k]); printf("\n"); if (!rc) globfree(&g);
	}
	struct dirent **list; int cnt = scandir("d", &list, no_dots, by_name);
	printf("files scandir:"); for (int i = 0; i < cnt; i++) { printf(" %s", list[i]->d_name); free(list[i]); } printf("\n"); free(list);
	walked = depth_sum = 0; printf("files nftw: %d", nftw("d", walk, 8, FTW_PHYS | FTW_DEPTH)); printf(" %d\n", depth_sum);
	static const char *const P[] = { "d/../d/./e", "d/link", "d/none", "", "/", "/.." };
	for (size_t i = 0; i < sizeof P / sizeof *P; i++) { char cwd[256]; getcwd(cwd, sizeof cwd); char *r = realpath(P[i], NULL); printf("files realpath %s: %d %s\n", P[i], r ? 0 : errno == ENOENT, !r ? "-" : !strncmp(r, cwd, strlen(cwd)) ? r + strlen(cwd) : r); free(r); }
	n = (int)readlink("d/link", b, 3); printf("files readlink: %d %.3s", n, b); lstat("d/link", &st); printf(" %d %d", S_ISLNK(st.st_mode) != 0, (int)st.st_size); printf(" %d\n", (errno = 0, readlink("d/y.h", b, 9)) < 0 && errno == EINVAL);
	printf("files errors: %d %d %d %d %d\n", rmdir("d") < 0 && errno == ENOTEMPTY, mkdir("d", 0755) < 0 && errno == EEXIST, open("d/y.h/z", O_RDONLY) < 0, open("d", O_WRONLY) < 0 && errno == EISDIR, unlink("none") < 0 && errno == ENOENT);
	printf("files remove: %d", remove("d/y.h")); printf(" %d", rename("d/e", "d/f")); printf(" %d %d\n", access("d/f/x1.c", R_OK), access("d/e", F_OK) < 0);
	chdir(".."); system("rm -rf same.dir");
}

/* tables, the environment, messages, ids */
static void do_tables(void) {
	static const char *const W[] = { "pear", "apple", "fig", "kiwi", "banana", "fig", "date" };
	void *root = NULL;
	printf("tables tsearch:"); for (int i = 0; i < 7; i++) printf(" %d", *(char **)tsearch(W[i], &root, cmp_str) == W[i]);
	twalk(root, on_node); printf(" %d %d", tfind("kiwi", &root, cmp_str) != NULL, tfind("plum", &root, cmp_str) != NULL); tdelete("kiwi", &root, cmp_str); printf(" %d\n", tfind("kiwi", &root, cmp_str) != NULL);
	hcreate(20); for (long i = 0; i < 7; i++) hsearch((ENTRY){ (char *)W[i], (void *)i }, ENTER); ENTRY *e = hsearch((ENTRY){ "date", NULL }, FIND);
	printf("tables hsearch: %ld %d\n", e ? (long)e->data : -1, hsearch((ENTRY){ "none", NULL }, FIND) != NULL); hdestroy();
	int a[8] = { 1, 3, 5, 7, 9 }; size_t n = 5; int k = 7, m = 8;
	int (*ci)(const void *, const void *) = cmp_int;
	int *p = bsearch(&k, a, n, sizeof *a, ci); printf("tables bsearch: %d %d", p ? (int)(p - a) : -1, bsearch(&m, a, n, sizeof *a, ci) != NULL); p = lsearch(&m, a, &n, sizeof *a, ci); printf(" %d %d\n", (int)(p - a), (int)n);
	setenv("SAME_A", "1", 1); setenv("SAME_A", "2", 0); printf("tables env: %s", getenv("SAME_A")); char put[] = "SAME_B=x=y"; putenv(put); printf(" %s", getenv("SAME_B")); put[7] = 'z'; printf(" %s", getenv("SAME_B")); unsetenv("SAME_A"); printf(" %d %d %d\n", getenv("SAME_A") == NULL, (errno = 0, setenv("a=b", "", 1)) < 0 && errno == EINVAL, setenv("", "", 1) < 0);
	for (int i = 0; i <= 133; i++) printf("tables strerror %d: %s\n", i, strerror(i));
	printf("tables strerror: %s\n", strerror(9999));
	for (int i = 0; i < 32; i++) printf("tables strsignal %d: %s\n", i, strsignal(i));
	static const int EA[] = { EAI_AGAIN, EAI_BADFLAGS, EAI_FAIL, EAI_FAMILY, EAI_MEMORY, EAI_NONAME, EAI_SERVICE, EAI_SOCKTYPE, EAI_SYSTEM, EAI_OVERFLOW };
	for (size_t i = 0; i < sizeof EA / sizeof *EA; i++) printf("tables gai_strerror %d: %s\n", (int)i, gai_strerror(EA[i]));
	char r[60]; printf("tables strerror_r: %s\n", strerror_r(ENOENT, r, sizeof r));
	long l = 0; char *end; errno = 0; l = strtol("99999999999999999999", &end, 10); printf("tables strtol: %ld %d %d; %lu %d\n", l, errno == ERANGE, *end, strtoul("-1", NULL, 10), abs(-3));
	struct in_addr in; static const char *const A[] = { "1.2.3.4", "1.2.3", "0x7f.1", "256.1.1.1", "1.2.3.4 x", "010.0.0.1", "", "4294967295", "4294967296", "1.2.3.4.", "1.2.3.4.5", "+1.2.3.4", " 1.2.3.4", "1..2.3", "1.2.3.256", "1.65536", "1.16777216", "1.2.3.4\t", "0", "0.0.0.0", "00.0.0.0", "08.1.1.1" };
	for (size_t i = 0; i < sizeof A / sizeof *A; i++) { in.s_addr = 0; int ok = inet_aton(A[i], &in), ok2 = inet_pton(AF_INET, A[i], &(struct in_addr){ 0 }); printf("tables address %s: %d %08x %d\n", A[i], ok, ok ? ntohl(in.s_addr) : 0, ok2); }
	static const char *const S[] = { "::", "::1", "1::", "fe80::1:2", "1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7::", "::ffff:1.2.3.4", "::1.2.3.4", "1::2::3", "12345::", "1:0:0:2:0:0:0:3", "0:0:1::", "2001:db8:0:1:1:1:1:1", ":1", "1:", "", ":::", "1:2:3:4:5:6:7:8:9", "1:2:3:4:5:6:7:8::", "::1:2:3:4:5:6:7:8", "::1:2:3:4:5:6:7", "1::8", "g::", "::1.2.3", "::ffff:1.2.3.04", "1:2:3:4:5:6:1.2.3.4", "1:2:3:4:5:6:7:1.2.3.4", "ABCD::EF", "0:0:0:0:0:0:0:0", "0:1:0:1:0:1:0:1", "1:0:0:0:0:0:0:0", "::0001", "::00001", "::ffff:0:0", "1:0:0:1:0:0:0:0", "1:0:0:1:1:0:0:1", "::1%eth0" };
	for (size_t i = 0; i < sizeof S / sizeof *S; i++) { struct in6_addr x; char o[64] = ""; int ok = inet_pton(AF_INET6, S[i], &x); if (ok == 1) inet_ntop(AF_INET6, &x, o, sizeof o); printf("tables address %s: %d %s\n", S[i], ok, o); }
	srand(1); srandom(1); unsigned short x[3] = { 1, 2, 3 }; printf("tables erand48: %.10f %ld\n", erand48(x), 0L); printf("tables nrand48: %ld", nrand48(x)); printf(" %ld\n", jrand48(x)); srand48(7); printf("tables drand48: %.10f", drand48()); printf(" %ld", lrand48()); printf(" %ld\n", mrand48());
	uint32_t s1 = 0x01020304; printf("tables bytes: %x %x %d %d %d\n", htonl(s1), htons(0x102), ffs(0x50), ffsl(0), ffsll(1ull << 40));
	printf("tables a64l: %ld %s\n", a64l("zz1."), l64a(123456)); div_t d = div(-7, 2); printf("tables div: %d %d\n", d.quot, d.rem);
}

static void do_getopt(void) {
	static const struct option L[] = { { "all", no_argument, NULL, 'a' }, { "file", required_argument, NULL, 'f' }, { "color", optional_argument, NULL, 0 }, { "columns", required_argument, NULL, 'c' }, { 0 } };
	opts("abf:", NULL, 5, "p", "-ab", "-fx", "y", "-a");
	opts("+abf:", NULL, 5, "p", "-a", "y", "-b", "z");
	opts("af:", NULL, 4, "p", "-a", "--", "-f");
	opts("af:", NULL, 3, "p", "-x", "-f");
	opts(":af:", NULL, 2, "p", "-f");
	opts("-af:", NULL, 4, "p", "x", "-a", "y");
	opts("a::b", NULL, 4, "p", "-a1", "-a", "2");
	opts("af:c:", L, 7, "p", "--all", "x", "--file=1", "--file", "2", "--color=on");
	opts("af:c:", L, 5, "p", "--fi=1", "--col", "--nope", "--colo");
	opts("af:c:", L, 4, "p", "--color", "--file", "--");
}

static void do_locale(void) {
	static const int cat[] = { LC_ALL, LC_CTYPE, LC_NUMERIC, LC_TIME, LC_COLLATE, LC_MONETARY, LC_MESSAGES };
	static const char* const env[] = { "LC_ALL", "LC_CTYPE", "LC_NUMERIC", "LC_TIME", "LC_COLLATE", "LC_MONETARY", "LC_MESSAGES", "LC_PAPER",
		"LC_NAME", "LC_ADDRESS", "LC_TELEPHONE", "LC_MEASUREMENT", "LC_IDENTIFICATION", "LANG", "LANGUAGE" };
	static const char* const names[] = { "C.UTF-8", "C.utf8", "C", "POSIX", "nonsense", "xx_YY", "nonsense.ISO-8859-1", "" };
	for (int i = 0; i < (int)(sizeof(env) / sizeof(env[0])); i++) unsetenv(env[i]);
#define L(x) do { const char* l_ = (x); printf("locale %s = %s\n", #x, l_ ? l_ : "null"); } while (0)
	for (int n = 0; n < 8; n++)
		for (int c = 0; c < 7; c++) {
			const char* r;
			setlocale(LC_ALL, "C");
			r = setlocale(cat[c], names[n]);
			printf("locale setlocale %d %s: %s", c, names[n], r ? r : "null");
			r = setlocale(LC_ALL, NULL); printf(" all %s", r ? r : "null");
			r = setlocale(LC_CTYPE, NULL); printf(" ctype %s\n", r ? r : "null");
		}
	/* a failure changes nothing */
	setlocale(LC_ALL, "C.UTF-8"); L(setlocale(LC_ALL, "nonsense")); L(setlocale(LC_ALL, NULL)); L(setlocale(LC_TIME, "nonsense")); L(setlocale(LC_TIME, NULL));
	/* a name for each, given back */
	setlocale(LC_CTYPE, "C");
	{ char keep[512]; snprintf(keep, sizeof(keep), "%s", setlocale(LC_ALL, NULL)); setlocale(LC_ALL, "C"); L(setlocale(LC_ALL, keep)); L(setlocale(LC_CTYPE, NULL)); L(setlocale(LC_TIME, NULL)); }
	/* the environment: LC_ALL, the category's own, LANG */
	setlocale(LC_ALL, "C"); setenv("LANG", "C.UTF-8", 1); L(setlocale(LC_ALL, ""));
	setlocale(LC_ALL, "C"); L(setlocale(LC_CTYPE, "")); L(setlocale(LC_ALL, NULL));
	setlocale(LC_ALL, "C"); setenv("LC_NUMERIC", "C", 1); L(setlocale(LC_ALL, ""));
	setlocale(LC_ALL, "C"); setenv("LC_TIME", "nonsense", 1); L(setlocale(LC_ALL, "")); L(setlocale(LC_ALL, NULL)); L(setlocale(LC_CTYPE, ""));
	setlocale(LC_ALL, "C"); setenv("LC_ALL", "C.UTF-8", 1); L(setlocale(LC_ALL, "")); L(setlocale(LC_NUMERIC, ""));
	setlocale(LC_ALL, "C"); setenv("LC_ALL", "", 1); unsetenv("LC_TIME"); unsetenv("LC_NUMERIC"); L(setlocale(LC_ALL, ""));
	for (int i = 0; i < (int)(sizeof(env) / sizeof(env[0])); i++) unsetenv(env[i]);
	/* what it says */
	setlocale(LC_ALL, "C.UTF-8");
	static const struct { const char* n; nl_item i; } it[] = { { "CODESET", CODESET }, { "RADIXCHAR", RADIXCHAR }, { "THOUSEP", THOUSEP }, { "D_T_FMT", D_T_FMT },
		{ "D_FMT", D_FMT }, { "T_FMT", T_FMT }, { "T_FMT_AMPM", T_FMT_AMPM }, { "AM_STR", AM_STR }, { "PM_STR", PM_STR }, { "DAY_1", DAY_1 }, { "DAY_7", DAY_7 },
		{ "ABDAY_4", ABDAY_4 }, { "MON_1", MON_1 }, { "MON_12", MON_12 }, { "ABMON_5", ABMON_5 }, { "YESEXPR", YESEXPR }, { "NOEXPR", NOEXPR }, { "CRNCYSTR", CRNCYSTR } };
	for (int i = 0; i < (int)(sizeof(it) / sizeof(it[0])); i++) printf("locale langinfo %s [%s]\n", it[i].n, nl_langinfo(it[i].i));
	struct lconv* l = localeconv();
	printf("locale localeconv [%s][%s][%s][%s][%s][%s][%s][%s] %d %d %d %d\n", l->decimal_point, l->thousands_sep, l->int_curr_symbol, l->currency_symbol, l->mon_decimal_point,
		   l->mon_thousands_sep, l->positive_sign, l->negative_sign, l->frac_digits, l->int_frac_digits, l->p_cs_precedes, l->n_sign_posn);
	printf("locale max %d btowc %d wctob %d\n", MB_CUR_MAX >= 4, (int)btowc(0xc3), wctob(0xe9));
	/* and a locale of one's own */
	locale_t a = newlocale(LC_ALL_MASK, "C.UTF-8", (locale_t)0), b = newlocale(LC_CTYPE_MASK, "nonsense", (locale_t)0);
	printf("locale newlocale %d %d", a != 0, b != 0);
	if (a) {
		printf(" [%s] up %x alpha %d", nl_langinfo_l(CODESET, a), (unsigned)towupper_l(0xe9, a), iswalpha_l(0xe9, a) != 0);
		locale_t was = uselocale(a); printf(" was-global %d now %d", was == LC_GLOBAL_LOCALE, uselocale((locale_t)0) == a); uselocale(LC_GLOBAL_LOCALE); freelocale(a);
	}
	printf("\n");
	setlocale(LC_ALL, "");
}

/* the shape of types and the numbers of constants, which other languages'
 * interfaces to C have built in (Rust's libc crate, Go, LuaJIT's ffi).
 * Not here: the sizes of the pthread types (a mutex is 64 bytes, 40 with
 * glibc; Rust uses futexes instead), msghdr's lengths (int, as POSIX and
 * musl have them; size_t in glibc) */
#define ABI_S(t) printf("abi sizeof " #t ": %zu\n", sizeof(t));
#define ABI_O(t, m) printf("abi " #t " " #m ": %zu %zu\n", offsetof(t, m), sizeof(((t *)0)->m));
#define ABI_V(x) printf("abi " #x ": %lld\n", (long long)(x));
static void do_abi(void) {
	ABI_S(struct stat) ABI_S(struct dirent) ABI_S(pthread_t) ABI_S(pthread_key_t) ABI_S(sigset_t) ABI_S(struct sigaction) ABI_S(siginfo_t) ABI_S(stack_t)
	ABI_S(struct sockaddr) ABI_S(struct sockaddr_in) ABI_S(struct sockaddr_in6) ABI_S(struct sockaddr_un) ABI_S(struct sockaddr_storage)
	ABI_S(struct addrinfo) ABI_S(struct msghdr) ABI_S(struct cmsghdr) ABI_S(struct linger) ABI_S(struct termios) ABI_S(struct winsize)
	ABI_S(struct pollfd) ABI_S(struct epoll_event) ABI_S(struct tm) ABI_S(struct timespec) ABI_S(struct timeval) ABI_S(struct rusage)
	ABI_S(struct rlimit) ABI_S(struct statvfs) ABI_S(struct statfs) ABI_S(struct iovec) ABI_S(struct flock) ABI_S(Dl_info) ABI_S(cpu_set_t) ABI_S(off_t)
	ABI_S(time_t) ABI_S(clockid_t) ABI_S(socklen_t) ABI_S(mode_t) ABI_S(dev_t) ABI_S(nfds_t)
	ABI_O(struct stat, st_dev) ABI_O(struct stat, st_ino) ABI_O(struct stat, st_nlink) ABI_O(struct stat, st_mode) ABI_O(struct stat, st_uid)
	ABI_O(struct stat, st_gid) ABI_O(struct stat, st_rdev) ABI_O(struct stat, st_size) ABI_O(struct stat, st_blksize) ABI_O(struct stat, st_blocks)
	ABI_O(struct stat, st_atim) ABI_O(struct stat, st_mtim) ABI_O(struct stat, st_ctim)
	ABI_O(struct dirent, d_ino) ABI_O(struct dirent, d_off) ABI_O(struct dirent, d_reclen) ABI_O(struct dirent, d_type) ABI_O(struct dirent, d_name)
	ABI_O(struct sigaction, sa_sigaction) ABI_O(struct sigaction, sa_mask) ABI_O(struct sigaction, sa_flags) ABI_O(struct sigaction, sa_restorer)
	ABI_O(siginfo_t, si_signo) ABI_O(siginfo_t, si_errno) ABI_O(siginfo_t, si_code) ABI_O(siginfo_t, si_addr)
	ABI_O(stack_t, ss_sp) ABI_O(stack_t, ss_flags) ABI_O(stack_t, ss_size)
	ABI_O(struct addrinfo, ai_flags) ABI_O(struct addrinfo, ai_family) ABI_O(struct addrinfo, ai_socktype) ABI_O(struct addrinfo, ai_protocol)
	ABI_O(struct addrinfo, ai_addrlen) ABI_O(struct addrinfo, ai_addr) ABI_O(struct addrinfo, ai_canonname) ABI_O(struct addrinfo, ai_next)
	ABI_O(struct msghdr, msg_iov) ABI_O(struct msghdr, msg_control) ABI_O(struct msghdr, msg_flags)
	ABI_O(struct cmsghdr, cmsg_level) ABI_O(struct cmsghdr, cmsg_type)
	ABI_O(struct termios, c_cc) ABI_O(struct termios, c_iflag) ABI_O(struct termios, c_lflag)
	ABI_O(struct epoll_event, data)
	ABI_O(struct tm, tm_gmtoff)
	ABI_O(struct rusage, ru_maxrss)
	ABI_O(struct statvfs, f_bsize) ABI_O(struct statvfs, f_frsize) ABI_O(struct statvfs, f_blocks) ABI_O(struct statvfs, f_bavail)
	ABI_O(struct statvfs, f_namemax)
	ABI_O(struct statfs, f_bsize) ABI_O(struct statfs, f_blocks)
	ABI_O(struct flock, l_type) ABI_O(struct flock, l_start) ABI_O(struct flock, l_pid)
	ABI_V(O_RDONLY) ABI_V(O_WRONLY) ABI_V(O_RDWR) ABI_V(O_CREAT) ABI_V(O_EXCL) ABI_V(O_TRUNC) ABI_V(O_APPEND) ABI_V(O_NONBLOCK) ABI_V(O_CLOEXEC)
	ABI_V(O_DIRECTORY) ABI_V(O_NOFOLLOW) ABI_V(O_PATH) ABI_V(O_SYNC) ABI_V(O_NOCTTY) ABI_V(O_TMPFILE) ABI_V(AT_FDCWD) ABI_V(AT_SYMLINK_NOFOLLOW)
	ABI_V(AT_REMOVEDIR) ABI_V(AT_EMPTY_PATH) ABI_V(AT_SYMLINK_FOLLOW) ABI_V(F_DUPFD) ABI_V(F_DUPFD_CLOEXEC) ABI_V(F_GETFD) ABI_V(F_SETFD) ABI_V(F_GETFL)
	ABI_V(F_SETFL) ABI_V(F_GETLK) ABI_V(F_SETLK) ABI_V(F_SETLKW) ABI_V(F_RDLCK) ABI_V(F_WRLCK) ABI_V(F_UNLCK) ABI_V(F_ADD_SEALS) ABI_V(EPERM)
	ABI_V(ENOENT) ABI_V(EINTR) ABI_V(EIO) ABI_V(EAGAIN) ABI_V(ENOMEM) ABI_V(EACCES) ABI_V(EEXIST) ABI_V(ENOTDIR) ABI_V(EISDIR) ABI_V(EINVAL)
	ABI_V(ENOSYS) ABI_V(ENOTEMPTY) ABI_V(ELOOP) ABI_V(ENAMETOOLONG) ABI_V(EDEADLK) ABI_V(ENOTSUP) ABI_V(EOPNOTSUPP) ABI_V(ENOTSOCK) ABI_V(EADDRINUSE)
	ABI_V(ECONNREFUSED) ABI_V(ECONNRESET) ABI_V(ENOTCONN) ABI_V(EISCONN) ABI_V(ETIMEDOUT) ABI_V(EINPROGRESS) ABI_V(EALREADY) ABI_V(EOVERFLOW)
	ABI_V(EILSEQ) ABI_V(EHOSTUNREACH) ABI_V(ECANCELED) ABI_V(SIGHUP) ABI_V(SIGCHLD) ABI_V(SIGUSR1) ABI_V(SIGUSR2) ABI_V(SIGPIPE) ABI_V(SIGBUS)
	ABI_V(SIGSEGV) ABI_V(SIGWINCH) ABI_V(SIGCONT) ABI_V(SIGSTOP) ABI_V(SIGTSTP) ABI_V(SIGSYS) ABI_V(SA_RESTART) ABI_V(SA_SIGINFO) ABI_V(SA_ONSTACK)
	ABI_V(SA_NODEFER) ABI_V(SA_RESETHAND) ABI_V(SA_NOCLDSTOP) ABI_V(SIG_BLOCK) ABI_V(SIG_UNBLOCK) ABI_V(SIG_SETMASK) ABI_V(SS_DISABLE) ABI_V(AF_INET)
	ABI_V(AF_INET6) ABI_V(AF_UNIX) ABI_V(SOCK_STREAM) ABI_V(SOCK_DGRAM) ABI_V(SOCK_CLOEXEC) ABI_V(SOCK_NONBLOCK) ABI_V(SOL_SOCKET) ABI_V(SO_REUSEADDR)
	ABI_V(SO_KEEPALIVE) ABI_V(SO_ERROR) ABI_V(SO_BROADCAST) ABI_V(SO_RCVTIMEO) ABI_V(SO_SNDTIMEO) ABI_V(SO_LINGER) ABI_V(SO_PEERCRED) ABI_V(SCM_RIGHTS)
	ABI_V(MSG_NOSIGNAL) ABI_V(MSG_PEEK) ABI_V(MSG_DONTWAIT) ABI_V(MSG_CMSG_CLOEXEC) ABI_V(IPPROTO_TCP) ABI_V(TCP_NODELAY) ABI_V(IPV6_V6ONLY)
	ABI_V(SHUT_RD) ABI_V(SHUT_WR) ABI_V(SHUT_RDWR) ABI_V(AI_PASSIVE) ABI_V(AI_ADDRCONFIG) ABI_V(EAI_AGAIN) ABI_V(EAI_SYSTEM) ABI_V(EAI_NONAME)
	ABI_V(POLLIN) ABI_V(POLLOUT) ABI_V(POLLERR) ABI_V(POLLHUP) ABI_V(POLLNVAL) ABI_V(EPOLL_CTL_ADD) ABI_V(EPOLL_CTL_MOD) ABI_V(EPOLL_CTL_DEL)
	ABI_V(EPOLLET) ABI_V(EPOLL_CLOEXEC) ABI_V(EFD_CLOEXEC) ABI_V(EFD_NONBLOCK) ABI_V(PROT_READ) ABI_V(PROT_WRITE) ABI_V(PROT_EXEC) ABI_V(MAP_SHARED)
	ABI_V(MAP_PRIVATE) ABI_V(MAP_ANONYMOUS) ABI_V(MAP_FIXED) ABI_V(MAP_NORESERVE) ABI_V(MAP_STACK) ABI_V(MAP_FIXED_NOREPLACE) ABI_V(MADV_DONTNEED)
	ABI_V(MADV_FREE) ABI_V(MADV_WILLNEED) ABI_V(MREMAP_MAYMOVE) ABI_V(MFD_CLOEXEC) ABI_V(MS_SYNC) ABI_V(CLOCK_REALTIME) ABI_V(CLOCK_MONOTONIC)
	ABI_V(CLOCK_PROCESS_CPUTIME_ID) ABI_V(CLOCK_THREAD_CPUTIME_ID) ABI_V(_SC_PAGESIZE) ABI_V(_SC_NPROCESSORS_ONLN) ABI_V(_SC_NPROCESSORS_CONF)
	ABI_V(_SC_OPEN_MAX) ABI_V(_SC_GETPW_R_SIZE_MAX) ABI_V(_SC_HOST_NAME_MAX) ABI_V(_SC_PHYS_PAGES) ABI_V(_SC_IOV_MAX) ABI_V(_SC_SIGSTKSZ)
	ABI_V(_SC_CLK_TCK) ABI_V(_SC_ARG_MAX) ABI_V(PTHREAD_MUTEX_NORMAL) ABI_V(PTHREAD_MUTEX_RECURSIVE) ABI_V(PTHREAD_MUTEX_ERRORCHECK)
	ABI_V(PTHREAD_CREATE_DETACHED) ABI_V(PTHREAD_CREATE_JOINABLE) ABI_V(WNOHANG) ABI_V(WUNTRACED) ABI_V(RLIMIT_NOFILE) ABI_V(RLIMIT_STACK)
	ABI_V(TIOCGWINSZ) ABI_V(FIONBIO) ABI_V(FIONREAD) ABI_V(FIOCLEX) ABI_V(RTLD_LAZY) ABI_V(RTLD_NOW) ABI_V(RTLD_GLOBAL) ABI_V(RTLD_LOCAL) ABI_V(LOCK_SH)
	ABI_V(LOCK_EX) ABI_V(LOCK_NB) ABI_V(LOCK_UN) ABI_V(DT_DIR) ABI_V(DT_REG) ABI_V(DT_LNK) ABI_V(TCSANOW) ABI_V(ECHO) ABI_V(ICANON) ABI_V(VMIN)
	ABI_V(VTIME) ABI_V(SYS_futex) ABI_V(SYS_getrandom) ABI_V(TIMER_ABSTIME) ABI_V(EOF) ABI_V(PRIO_PROCESS) ABI_V(SEEK_DATA) ABI_V(SEEK_HOLE)
	ABI_V(S_IFSOCK) ABI_V(UTIME_OMIT) ABI_V(UTIME_NOW)
}

/* ── the calls few programs make ── */
static ucontext_t cx_main, cx_a, cx_b;
static char cx_stack[2][65536] __attribute__((aligned(16)));
static int cx_sum;
static void cx_one(int a, int b, int c, int d, int e, int f, int g, int h) {
	char t[32]; double v = a / 8.0;
	snprintf(t, sizeof(t), "%.3f", v);          /* (needs the stack aligned) */
	printf("context a: %d %d %d %d %d %d %d %d %s\n", a, b, c, d, e, f, g, h, t);
	cx_sum += a + b + c + d + e + f + g + h;
	swapcontext(&cx_a, &cx_b);
	puts("context a again");
}
static void cx_two(void) { puts("context b"); swapcontext(&cx_b, &cx_a); puts("never"); }
static void on_usr2(int s) { (void)s; puts("usr2"); }
static void do_more(void) {
	/* contexts */
	getcontext(&cx_a);
	cx_a.uc_stack.ss_sp = cx_stack[0]; cx_a.uc_stack.ss_size = sizeof(cx_stack[0]); cx_a.uc_link = &cx_main;
	makecontext(&cx_a, (void (*)(void))cx_one, 8, 1, 2, 3, 4, 5, 6, 7, 8);
	getcontext(&cx_b);
	cx_b.uc_stack.ss_sp = cx_stack[1]; cx_b.uc_stack.ss_size = sizeof(cx_stack[1]); cx_b.uc_link = &cx_main;
	makecontext(&cx_b, cx_two, 0);
	int k = swapcontext(&cx_main, &cx_a);
	printf("swapcontext: %d, sum %d\n", k, cx_sum);
	volatile int turns = 0;
	getcontext(&cx_main);
	if (++turns < 3) setcontext(&cx_main);
	printf("setcontext: %d turns\n", turns);
	/* a context keeps the signals held back */
	sigset_t s, now; sigemptyset(&s); sigaddset(&s, SIGUSR2);
	signal(SIGUSR2, on_usr2);
	volatile int back = 0;
	getcontext(&cx_main);
	if (!back) { back = 1; sigprocmask(SIG_BLOCK, &s, NULL); raise(SIGUSR2); puts("held"); setcontext(&cx_main); }
	sigprocmask(SIG_BLOCK, NULL, &now);
	printf("held after: %d\n", sigismember(&now, SIGUSR2));
	signal(SIGUSR2, SIG_DFL);

	/* printf's arguments */
	static const char *const P[] = { "", "plain %% text", "%d %s %c %p", "%ld %lld %hd %hhd %zu %jd %td", "%5.2f %Lf %e %a", "%*d %.*s %-*.*f", "%2$s %1$d", "%1$*2$d", "%ls %lc", "%n", "%u%%%x", "%m %d" };
	for (size_t i = 0; i < sizeof(P) / sizeof(*P); i++) {
		int t[12] = { 0 };
		size_t n = parse_printf_format(P[i], 12, t);
		printf("arguments of \"%s\": %zu:", P[i], n);
		for (size_t k = 0; k < n && k < 12; k++) printf(" %x", t[k]);
		putchar('\n');
	}
	/* addresses */
	static const char *const M[] = { "00:1a:2b:3c:4d:5e", "0:1:2:3:4:5", "ff:ff:ff:ff:ff:ff", "00:1a:2b:3c:4d", "0g:1:2:3:4:5", "", "1:2:3:4:5:6:7" };
	for (size_t i = 0; i < sizeof(M) / sizeof(*M); i++) {
		struct ether_addr *a = ether_aton(M[i]);
		printf("ether %s: %s\n", M[i], a ? ether_ntoa(a) : "no");
	}
	static const unsigned N[][2] = { { 10, 5 }, { 0x7f, 1 }, { 0x8001, 7 }, { 0xc0a801, 142 } };
	for (size_t i = 0; i < sizeof(N) / sizeof(*N); i++) {
		struct in_addr a = inet_makeaddr(N[i][0], N[i][1]);
		printf("makeaddr %x %x: %s, net %x\n", N[i][0], N[i][1], inet_ntoa(a), (unsigned)inet_netof(a));
	}
	/* names of the network, and a message of it */
	unsigned char m[512] = { 0x12, 0x34, 0x81, 0x80, 0, 1, 0, 2, 0, 0, 0, 0 }, *p = m + 12, *end = m + sizeof(m);
	unsigned char *names[8] = { m, NULL }, **last = names + 8;
	k = dn_comp("www.example.com", p, end - p, names, last); p += k;
	printf("dn_comp: %d", k);
	ns_put16(ns_t_a, p); ns_put16(ns_c_in, p + 2); p += 4;
	k = dn_comp("WWW.example.com", p, end - p, names, last); p += k; printf(" %d", k);
	ns_put16(ns_t_cname, p); ns_put16(ns_c_in, p + 2); ns_put32(300, p + 4); p += 10;
	k = dn_comp("cdn.example.com", p, end - p, names, last); ns_put16(k, p - 2); p += k; printf(" %d", k);
	k = dn_comp("cdn.example.com.", p, end - p, names, last); p += k; printf(" %d", k);
	ns_put16(ns_t_a, p); ns_put16(ns_c_in, p + 2); ns_put32(60, p + 4); ns_put16(4, p + 8); p += 10;
	memcpy(p, "\x0a\x00\x02\x0f", 4); p += 4;
	printf(" all %d bad %d %d\n", (int)(p - m), dn_comp("a..b", p, 100, NULL, NULL), dn_comp("long.name", p, 5, NULL, NULL));
	ns_msg h;
	k = ns_initparse(m, p - m, &h);
	printf("ns_initparse: %d id %x counts %d %d\n", k, ns_msg_id(h), ns_msg_count(h, ns_s_qd), ns_msg_count(h, ns_s_an));
	for (int i = 0; i < 3; i++) {
		ns_rr rr; char t[256] = "";
		errno = 0;
		int r = ns_parserr(&h, ns_s_an, i, &rr);
		if (r) { printf("rr %d: no %d\n", i, errno == ENODEV); continue; }
		if (ns_rr_type(rr) == ns_t_cname) k = dn_expand(ns_msg_base(h), ns_msg_end(h), ns_rr_rdata(rr), t, sizeof(t));
		else { inet_ntop(AF_INET, ns_rr_rdata(rr), t, sizeof(t)); k = 0; }
		printf("rr %d: %s type %d class %d ttl %u len %d: %s %d\n", i, ns_rr_name(rr), ns_rr_type(rr), ns_rr_class(rr), (unsigned)ns_rr_ttl(rr), ns_rr_rdlen(rr), t, k);
	}
	k = ns_initparse(m, 40, &h); printf("short message: %d %d\n", k, errno == EMSGSIZE);
	/* several buffers at a place of a file */
	char a[4] = "", b[8] = ""; int fd = memfd_create("same", 0);
	struct iovec w[3] = { { "abc", 3 }, { "", 0 }, { "defgh", 5 } }, r[2] = { { a, 3 }, { b, 7 } };
	printf("pwritev: %d", (int)pwritev(fd, w, 3, 2));
	printf(" preadv: %d", (int)preadv(fd, r, 2, 3)); printf(" %s %s", a, b);
	printf(" past the end: %d, at %d\n", (int)preadv(fd, r, 2, 100), (int)lseek(fd, 0, SEEK_CUR));
	/* several datagrams at once */
	int in = socket(AF_INET, SOCK_DGRAM, 0), out = socket(AF_INET, SOCK_DGRAM, 0);
	struct sockaddr_in at = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) }; socklen_t l = sizeof(at);
	bind(in, (struct sockaddr *)&at, sizeof(at)); getsockname(in, (struct sockaddr *)&at, &l); connect(out, (struct sockaddr *)&at, sizeof(at));
	char got[4][8] = { "" }; struct iovec sv[3], gv[4]; struct mmsghdr sm[3] = { 0 }, gm[4] = { 0 };
	static const char *const D[] = { "one", "three", "seven77" };
	for (int i = 0; i < 3; i++) { sv[i] = (struct iovec){ (void *)D[i], strlen(D[i]) }; sm[i].msg_hdr.msg_iov = &sv[i]; sm[i].msg_hdr.msg_iovlen = 1; }
	for (int i = 0; i < 4; i++) { gv[i] = (struct iovec){ got[i], 7 }; gm[i].msg_hdr.msg_iov = &gv[i]; gm[i].msg_hdr.msg_iovlen = 1; }
	k = sendmmsg(out, sm, 3, 0); usleep(20000);
	printf("sendmmsg: %d %u %u %u", k, sm[0].msg_len, sm[1].msg_len, sm[2].msg_len);
	k = recvmmsg(in, gm, 4, MSG_DONTWAIT, NULL);
	printf(" recvmmsg: %d %u %u %u %.7s %.7s %.7s\n", k, gm[0].msg_len, gm[1].msg_len, gm[2].msg_len, got[0], got[1], got[2]);
	close(in); close(out);
	/* small ones */
	errno = 0; k = (int)confstr(99999, NULL, 0); printf("confstr: %d %d\n", k, errno == EINVAL);
	pthread_rwlockattr_t ra; int kind = -1; pthread_rwlockattr_init(&ra);
	printf("rwlock kind: %d", pthread_rwlockattr_getkind_np(&ra, &kind)); printf(" %d", kind);
	printf(" %d", pthread_rwlockattr_setkind_np(&ra, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP)); pthread_rwlockattr_getkind_np(&ra, &kind);
	printf(" %d %d\n", kind, pthread_rwlockattr_setkind_np(&ra, 7) == EINVAL);
	cpu_set_t c; sched_getaffinity(0, sizeof(c), &c);
	printf("affinity: %d %d\n", sched_setaffinity(0, sizeof(c), &c), CPU_COUNT(&c) > 0); CPU_ZERO(&c);
	k = sched_setaffinity(0, sizeof(c), &c); printf("no processor: %d %d\n", k, errno == EINVAL);
	void *bt[1] = { (void *)&do_more }; char **names2 = backtrace_symbols(bt, 1);
	printf("backtrace_symbols: %d %d\n", names2 != NULL, names2 && strchr(names2[0], '[') != NULL); free(names2);
	printf("gettext: %s %s %s %s\n", gettext("hello"), ngettext("file", "files", 1), ngettext("file", "files", 3), textdomain(NULL));
	printf("domain: %s", textdomain("same")); printf(" %s", textdomain(NULL)); printf(" %s", bindtextdomain("same", NULL)); printf(" %s", bindtextdomain("same", "/x")); printf(" %s\n", bindtextdomain("same", NULL));
	close(fd);
}

/* what a path that cannot be used is answered with: "", a slash after a file,
 * links that go round in circles, a name too long... */
static const char *why(long r) {
	static char u[16];
	if (r >= 0) return "ok";
	switch (errno) {
#define W(x) case x: return #x + 1
	W(EPERM); W(ENOENT); W(EBADF); W(EACCES); W(EFAULT); W(EBUSY); W(EEXIST); W(EXDEV); W(ENOTDIR); W(EISDIR); W(EINVAL); W(ENOTEMPTY); W(ELOOP); W(ENAMETOOLONG); W(ENOEXEC); W(ESPIPE); W(ENOSYS); W(ETXTBSY);
#undef W
	}
	sprintf(u, "%d", errno);
	return u;
}
static int shut(int fd) { if (fd < 0) return -1; close(fd); return 0; }
static int folder(const char *p) { DIR *d = opendir(p); if (!d) return -1; closedir(d); return 0; }
static int nothing(const char *p, const struct stat *s, int k, struct FTW *f) { (void)p; (void)s; (void)k; (void)f; return 0; }
static int old_system(void) {
	/* (a Banana OS from before December 23, 2026, which said ENOENT here: the mlibc tests run on it too) */
	struct stat st;
	if (!stat("/etc/passwd/x", &st) || errno != ENOENT) return 0;
	puts("old system");
	return 1;
}
/* a release up to this one: /proc/version has its number ("dev" for an image of one's own) */
static int old_build(int last) {
	char s[256] = "", *b; int n;
	FILE *f = fopen("/proc/version", "r");
	if (f) { if (!fgets(s, sizeof(s), f)) *s = 0; fclose(f); }
	if (!(b = strstr(s, "(build ")) || sscanf(b + 7, "%d", &n) != 1 || n > last) return 0;
	puts("old system");
	return 1;
}
#define Y(x) (errno = 0, printf(" " #x "=%s", why((long)(x))))
static void lay_out(void) { system("cd /tmp && rm -rf same.d && mkdir same.d && cd same.d && mkdir d && echo hi > f && ln -s f l && ln -s nowhere dang && ln -s d dl && ln -s loop loop"); chdir("/tmp/same.d"); }
static void do_paths(void) {
	if (old_system()) return;
	static const char *const P[] = { "", "f/", "f/x", "d/", "l/", "dang", "dang/", "loop", "loop/x", "nothere/", "nothere/x", "d/..", "d/../f", "f/..", ".", "..//.//same.d/f", "dl/", "dl", "l" };
	struct stat st; struct statvfs sv; char b[4096], *av[] = { "x", NULL };
	for (size_t i = 0; i < sizeof(P) / sizeof(*P); i++) {
		const char *p = P[i];
		int dots = !strcmp(p, ".") || !strcmp(p, "d/..");
		lay_out();
		printf("path \"%s\":", p);
		Y(stat(p, &st)); Y(lstat(p, &st)); Y(fstatat(AT_FDCWD, p, &st, AT_EMPTY_PATH)); Y(access(p, F_OK)); Y(shut(open(p, O_RDONLY))); Y(shut(open(p, O_RDONLY | O_DIRECTORY))); Y(shut(open(p, O_RDONLY | O_NOFOLLOW))); Y(shut(open(p, O_WRONLY)));
		Y(folder(p)); Y(readlink(p, b, 100)); Y(realpath(p, b) ? 0 : -1); Y(statvfs(p, &sv)); Y(chmod(p, 0755)); Y(chown(p, getuid(), getgid())); Y(lchown(p, getuid(), getgid())); Y(utimes(p, NULL)); Y(utimensat(AT_FDCWD, p, NULL, AT_SYMLINK_NOFOLLOW)); Y(truncate(p, 3)); Y(pathconf(p, _PC_NAME_MAX)); Y(execv(p, av));
		Y(mkdir(p, 0755)); lay_out(); Y(rmdir(p)); lay_out(); Y(link(p, "new")); lay_out(); Y(link("f", p)); lay_out(); Y(symlink("x", p)); lay_out(); Y(unlink(p)); lay_out(); Y(shut(open(p, O_CREAT | O_RDWR, 0600))); lay_out(); Y(shut(open(p, O_CREAT | O_EXCL | O_RDWR, 0600))); lay_out();
		if (!dots) { Y(rename(p, "new2")); lay_out(); Y(rename("f", p)); lay_out(); Y(rename("d", p)); lay_out(); Y(chdir(p)); }
		putchar('\n');
	}
	lay_out();
	char t1[] = "", t2[] = "XXXXX", t3[] = "abXXXXXX", t4[] = "cdXXXXXX.txt", t5[] = "efXXXXXX", lng[300], vl[5000];
	memset(lng, 'a', 299); lng[299] = 0; memset(vl, 'a', 4999); for (int i = 100; i < 4999; i += 101) vl[i] = '/'; vl[4999] = 0;
	printf("one by one:"); Y(symlink("", "sy")); Y(execv("f", av)); Y(mkstemp(t1)); Y(mkstemp(t2)); Y(mkdtemp(t2) ? 0 : -1); Y(nftw("", nothing, 5, 0)); Y(execvp("", av)); Y(shut(mkstemp(t3))); Y(shut(mkstemps(t4, 4))); Y(mkdtemp(t5) ? 0 : -1); Y(shut(open(lng, O_RDONLY))); Y(mkdir(lng, 0755)); Y(shut(open(vl, O_RDONLY))); Y(stat(vl, &st));
	printf(" %zu %zu %d\n", strlen(t3), strlen(t4), strcmp(t4 + 8, ".txt"));
	/* a folder without the right to search it; a file made read-only, written by who opened it */
	mkdir("shut", 0755); shut(open("shut/x", O_CREAT | O_RDWR, 0600)); symlink("x", "shut/l"); mkdir("shut/s", 0755); chmod("shut", 0);
	printf("no way in:"); Y(stat("shut/x", &st)); Y(stat("shut/none", &st)); Y(access("shut/none", F_OK)); Y(shut(open("shut/x", O_RDONLY))); Y(shut(open("shut/none", O_RDONLY))); Y(shut(open("shut/new", O_CREAT | O_RDWR, 0600))); Y(mkdir("shut/d", 0755)); Y(unlink("shut/x")); Y(rename("shut/x", "y")); Y(link("shut/x", "y")); Y(symlink("x", "shut/l2")); Y(chmod("shut/x", 0600)); Y(chmod("shut/s", 0700)); Y(chown("shut/x", getuid(), getgid())); Y(utimes("shut/x", NULL)); Y(access("shut/x", F_OK)); Y(truncate("shut/x", 0)); Y(readlink("shut/l", b, 100)); Y(rmdir("shut/s")); Y(chdir("shut/s")); Y(folder("shut/s")); Y(realpath("shut/x", b) ? 0 : -1); Y(chmod("/etc/passwd", 0644)); Y(chown("/etc/passwd", getuid(), getgid())); Y(utimes("/etc/passwd", NULL)); Y(readlink("shut/none", b, 100)); Y(utimes("shut/none", NULL)); Y(execv("shut/none", av)); Y(chdir("shut")); Y(stat("none", &st)); Y(execv("none", av)); Y(shut(open("none", O_RDONLY))); Y(mkdir("nothere/x", 0755)); putchar('\n');
	chmod("shut", 0755); system("rm -r shut");
	int ro = open("ro", O_CREAT | O_RDWR, 0400);
	printf("read-only:"); Y(write(ro, "hello", 5)); Y(fchmod(ro, 0)); Y(write(ro, " you", 4)); Y(lseek(ro, 1, SEEK_SET)); Y(write(ro, "E", 1)); Y(ftruncate(ro, 7)); Y(ftruncate(ro, 4000)); Y(lseek(ro, 0, SEEK_SET)); Y(read(ro, b, 9)); printf(" %.7s", b); Y(shut(open("ro", O_WRONLY))); Y(shut(open("ro", O_RDONLY))); Y(truncate("ro", 1)); Y(shut(ro)); Y(unlink("ro")); putchar('\n');
	printf("two:"); Y(unlink("d")); Y(rmdir("f")); Y(rmdir("d/.")); Y(rename("d", "d/x")); Y(link("d", "dd")); Y(mkdir("nothere/x", 0755)); Y(rename("nothere", "x")); Y(rename("f", "nothere/x")); Y(rename("f", "f")); Y(mkdir("/", 0755)); Y(rmdir("/")); Y(unlink("/")); Y(mkdir("d/sub", 0755)); Y(rmdir("d")); Y(rename("d", "/tmp/same.d/d")); Y(mkdir("e", 0755)); Y(rename("e", "d")); Y(rename("d", "e")); Y(stat("e/sub", &st)); putchar('\n');
	int f = open("f", O_RDONLY), w = open("f", O_WRONLY), d = open("e", O_RDONLY);
	printf("open:"); Y(lseek(f, -1, SEEK_SET)); Y(read(d, b, 10)); Y(write(f, b, 1)); Y(read(w, b, 1)); Y(ftruncate(f, 0)); Y(truncate("f", -1)); Y(fchdir(f)); Y(fchdir(d)); Y(chdir("..")); Y(openat(f, "x", O_RDONLY)); Y(shut(openat(d, "sub", O_RDONLY))); Y(fstatat(d, "", &st, 0)); putchar('\n');
	close(f); close(w); close(d);
	/* the permissions a new file or folder gets: what is asked, less the umask */
	static const int UM[] = { 0, 022, 027, 077, 0777 }, MO[] = { 0777, 0755, 0666, 0644, 0600, 0400, 0, 04755, 0070 };
	for (size_t i = 0; i < 5; i++) {
		printf("umask %03o:", UM[i]);
		for (size_t j = 0; j < sizeof(MO) / sizeof(*MO); j++) {
			mode_t was = umask((mode_t)UM[i]); int k = open("mo", O_CREAT | O_RDWR, MO[j]); mkdir("md", (mode_t)MO[j]); umask(was);
			memset(&st, 0, sizeof(st)); fstat(k, &st); printf(" %o", st.st_mode & 07777); printf("%s", write(k, "x", 1) == 1 ? "" : "!"); close(k);
			stat("md", &st); printf("/%o", st.st_mode & 07777); unlink("mo"); rmdir("md");
		}
		mode_t was = umask((mode_t)UM[i]); FILE *fo = fopen("fo", "w"); umask(was); fstat(fileno(fo), &st); printf(" fopen %o\n", st.st_mode & 07777); fclose(fo); unlink("fo");
	}
	umask(027); fflush(stdout); system("umask; (umask 077; sh -c umask); echo x > um; mkdir umd"); umask(022); stat("um", &st); printf("started program: %o", st.st_mode & 07777); stat("umd", &st); printf(" %o\n", st.st_mode & 07777); unlink("um"); rmdir("umd");
	open("f", O_CREAT | O_RDWR, 0777); stat("f", &st); printf("there already: %o\n", st.st_mode & 07777);
	/* realpath: through links to links; "~" is a name like any other */
	system("rm -rf /tmp/same.d/* && mkdir -p /tmp/same.d/a/b/c && cd /tmp/same.d && echo hi > a/f && ln -s a/b L && ln -s /tmp/same.d/L/c M && ln -s L/c N && ln -s ../same.d/N O && ln -s a/f F && ln -s /tmp/same.d P && ln -s P/L/c/../c Q");
	static const char *const R[] = { "L", "M", "N", "O", "O/..", "N/../..", "F", "F/", "F/x", "F/.", "Q", "P/Q/../../f", "/", "//", "/..", ".", "~", "a//b/./c///", "a/f/..", "nothere", "a/nothere/..", "P/P/P/P/N" };
	int made = mkdir("~", 0755); struct stat h;
	printf("realpath: %d %d\n", made, stat("~", &st) == 0 && stat("/tmp/same.d/~", &h) == 0 && st.st_ino == h.st_ino);
	for (size_t i = 0; i < sizeof(R) / sizeof(*R); i++) { errno = 0; char *r = realpath(R[i], b); printf("  %s -> %s\n", R[i], r ? r : why(-1)); }
	printf("~ removed: %d\n", rmdir("~"));
	chdir("/tmp"); system("rm -rf same.d");
}
#undef Y

/* a folder read entry by entry: each one's number and type as lstat says them,
 * names of 255 letters, places gone back to, files deleted on the way */
static int entries(const char *dir, int *wrong) {
	DIR *d = opendir(dir); struct dirent *e; int n = 0;
	*wrong = 0;
	if (!d) return -1;
	while ((e = readdir(d))) {
		struct stat st; n++;
		if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) || st.st_ino != e->d_ino || e->d_type != ((st.st_mode & S_IFMT) >> 12)) ++*wrong;
	}
	closedir(d);
	return n;
}
static void do_folders(void) {
	if (old_system()) return;
	int bad, n; char nm[256], want[256] = "", b[8];
	lay_out(); link("f", "g");
	n = entries(".", &bad); printf("folder: %d wrong %d\n", n, bad);
	memset(nm, 'n', 255); nm[255] = 0;
	for (int i = 0; i < 200; i++) { nm[254] = (char)('a' + i % 26); nm[253] = (char)('a' + i / 26); shut(open(nm, O_CREAT | O_WRONLY, 0644)); }
	n = entries(".", &bad); printf("long names: %d wrong %d\n", n, bad);
	DIR *d = opendir("."); struct dirent *e; long at = -1; int k = 0;
	while ((e = readdir(d))) { if (k == 120) at = telldir(d); if (k == 121) strcpy(want, e->d_name); k++; }
	seekdir(d, at); e = readdir(d); printf("seekdir: %d %d", k, e && !strcmp(e->d_name, want));
	rewinddir(d); for (k = 0; readdir(d); k++) { } printf(" rewinddir: %d\n", k);
	rewinddir(d); k = 0; while ((e = readdir(d))) if (e->d_name[0] == 'n') k += unlink(e->d_name) == 0;
	closedir(d); n = entries(".", &bad); printf("deleted on the way: %d, left %d wrong %d\n", k, n, bad);
	int f = open("d", O_RDONLY | O_DIRECTORY); d = fdopendir(f); for (k = 0; readdir(d); k++) { } closedir(d);
	f = open(".", O_RDONLY); errno = 0; bad = (int)getdents64(f, b, 8); printf("fdopendir: %d, no room: %d %s\n", k, bad, why(-1)); close(f);
	DIR *many[100]; for (k = 0; k < 100 && (many[k] = opendir(".")); k++) readdir(many[k]);
	printf("open at once: %d\n", k); while (k--) closedir(many[k]);
	chdir("/tmp"); system("rm -rf same.d");
}

/* named pipes: who waits for whom, several writers, the end, what poll says */
#define Y(x) (errno = 0, printf(" " #x "=%s", why((long)(x))))
static int ready(int fd, int ev) { struct pollfd p = { fd, (short)ev, 0 }; poll(&p, 1, 0); return p.revents; }
static long since(const struct timespec *t) { struct timespec n; clock_gettime(CLOCK_MONOTONIC, &n); return (n.tv_sec - t->tv_sec) * 1000 + (n.tv_nsec - t->tv_nsec) / 1000000; }
static volatile sig_atomic_t rang;
static void ring(int s) { rang = s; }
static void do_fifo(void) {
	static const char F[] = "/tmp/same.fifo";
	char b[64] = ""; struct stat st, fs; struct timespec t; int r, w, w2, ws, i; pid_t k;
	unlink(F);
	if (mkfifo(F, 0640) && errno == ENOSYS) { puts("old system"); return; }
	stat(F, &st); printf("fifo: %o size %d;", st.st_mode, (int)st.st_size);
	Y(mkfifo(F, 0600)); Y(mknod("/tmp/same.fifo2", S_IFIFO | 0600, 0)); Y(mknod("/tmp/same.fifo3", S_IFREG | 0600, 0)); Y(mkfifo("/tmp/nothere/x", 0600)); Y(mkfifo("/tmp", 0600));
	printf(" %d", lstat("/tmp/same.fifo2", &fs) == 0 && S_ISFIFO(fs.st_mode) && lstat("/tmp/same.fifo3", &fs) == 0 && S_ISREG(fs.st_mode)); unlink("/tmp/same.fifo2"); unlink("/tmp/same.fifo3");
	printf("\nopen:"); Y(r = open(F, O_PATH)); printf(" %d %d;", fstat(r, &fs) == 0 && S_ISFIFO(fs.st_mode), (int)read(r, b, 9)); Y(shut(open(F, O_WRONLY | O_NONBLOCK))); close(r); Y(fchmodat(AT_FDCWD, F, 0620, 0)); stat(F, &fs); printf(" %o", fs.st_mode); Y(shut(open(F, O_WRONLY | O_NONBLOCK))); Y(r = open(F, O_RDONLY | O_NONBLOCK)); printf(" poll %x read %d", ready(r, POLLIN), (int)read(r, b, 9));
	Y(w = open(F, O_WRONLY | O_NONBLOCK)); printf(" poll %x", ready(r, POLLIN)); Y(read(r, b, 9)); Y(w2 = open(F, O_WRONLY));
	fstat(w, &fs); printf(" same file %d %o", fs.st_ino == st.st_ino && fs.st_dev == st.st_dev, fs.st_mode); Y(lseek(w, 0, SEEK_CUR)); Y(ftruncate(w, 0)); Y(fchmod(w, 0600)); stat(F, &fs); printf(" %o", fs.st_mode);
	i = (int)(write(w, "one", 3) + write(w2, "two", 3)); printf("\nio: %d poll %x;", i, ready(r, POLLIN)); i = (int)read(r, b, 60); printf(" %d %.6s", i, b);
	close(w); Y(read(r, b, 9)); close(w2); printf(" the end: poll %x read %d;", ready(r, POLLIN), (int)read(r, b, 9));
	w = open(F, O_WRONLY); printf(" again: poll %x", ready(r, POLLIN)); i = (int)write(w, "left", 4); close(r);
	signal(SIGPIPE, ring); rang = 0; Y(write(w, "x", 1)); printf(" signal %d poll %x", rang, ready(w, POLLOUT)); signal(SIGPIPE, SIG_DFL);
	r = open(F, O_RDONLY); i = (int)read(r, b, 9); printf(" kept %d %.4s;", i, b); i = (int)write(w, "gone", 4); close(w); close(r);
	r = open(F, O_RDWR); fcntl(r, F_SETFL, O_NONBLOCK); Y(read(r, b, 9)); i = (int)write(r, "me", 2); printf(" both %d %d\n", i, (int)read(r, b, 9)); close(r);
	/* an open that waits: for the reader, for the writer, and one a signal ends */
	for (int side = 0; side < 2; side++) {
		fflush(stdout);
		if (!(k = fork())) { usleep(300000); int c = open(F, side ? O_RDONLY : O_WRONLY); char x[8] = ""; _exit(side ? (read(c, x, 8) == 5 && !strcmp(x, "hello") ? 3 : 1) : (write(c, "hello", 5) == 5 ? 3 : 1)); }
		clock_gettime(CLOCK_MONOTONIC, &t);
		int c = open(F, side ? O_WRONLY : O_RDONLY); long ms = since(&t); memset(b, 0, 9);
		i = side ? (int)write(c, "hello", 5) : (int)read(c, b, 9); waitpid(k, &ws, 0);
		printf("waited for the %s: %d, %d %s, %d;", side ? "reader" : "writer", ms >= 100 && ms < 5000, i, b, WEXITSTATUS(ws)); close(c);
	}
	struct sigaction sa = { .sa_handler = ring }; sigaction(SIGALRM, &sa, NULL); rang = 0;
	struct itimerval tv = { { 0, 100000 }, { 0, 100000 } }, off = { { 0, 0 }, { 0, 0 } }; setitimer(ITIMER_REAL, &tv, NULL);
	errno = 0; i = open(F, O_RDONLY); int e = errno; setitimer(ITIMER_REAL, &off, NULL); printf(" a signal: %d %d %d\n", i, e == EINTR, rang == SIGALRM);
	/* four writers at once: whole lines, all of them, then the end */
	fflush(stdout);
	for (i = 0; i < 4; i++) if (!fork()) { int c = open(F, O_WRONLY); char x[32]; for (int j = 0; j < 500; j++) { memset(x, 'a' + i, 31); x[31] = '\n'; if (write(c, x, 32) != 32) _exit(1); } _exit(0); }
	FILE *f = fopen(F, "r"); int n = 0, bad = 0; r = open(F, O_WRONLY); char l[64];
	while (n < 2000 && fgets(l, 64, f)) { n++; if (strlen(l) != 32 || strspn(l, (char[2]){ l[0], 0 }) != 31) bad++; }
	for (i = 0; i < 4; i++) { wait(&ws); bad += ws != 0; }
	close(r); printf("four writers: %d lines, %d bad, then %s\n", n, bad, fgets(l, 64, f) ? "more" : "the end"); fclose(f);
	/* its name gone, what is open goes on; through a shell */
	r = open(F, O_RDONLY | O_NONBLOCK); w = open(F, O_WRONLY); unlink(F); i = (int)write(w, "on", 2); memset(b, 0, 9); read(r, b, 9); fstat(r, &fs);
	printf("deleted: %d %s %d;", i, b, S_ISFIFO(fs.st_mode)); close(r); close(w); fflush(stdout);
	system("cd /tmp; mkfifo same.fifo; ls -l same.fifo | cut -c1-10; test -p same.fifo && echo is a pipe; (sleep 0.1; echo by the shell > same.fifo) & cat same.fifo; wait; rm same.fifo; ls same.fifo 2>/dev/null; mkfifo -m 604 same.fifo && stat -c '%a %F' same.fifo; rm same.fifo");
}
/* what a program may not write: its code, its constants, the addresses its
 * loader wrote; and a function that writes past its array does not return */
static int shut_code(int n) { return n * 3 + 1; }
static const char SHUT_TEXT[64] = "constant";
static const void *const SHUT_LIST[4] = { SHUT_TEXT, "a", "b", "c" };
static void *volatile shut_at;
static volatile int shut_n;
static void shut_write(void) { *(volatile char *)shut_at = 1; }
static void __attribute__((noinline)) shut_long(void) { char b[16]; memset(b, 'x', shut_n); shut_at = b; }
static int shut_ends(void (*f)(void), const void *at, int n) {
	int ws; pid_t k; fflush(stdout);
	if (!(k = fork())) { struct rlimit no = { 0, 0 }; setrlimit(RLIMIT_CORE, &no); freopen("/dev/null", "w", stderr); shut_at = (void *)at; shut_n = n; f(); _exit(0); }
	waitpid(k, &ws, 0);
	return WIFSIGNALED(ws) ? WTERMSIG(ws) : WEXITSTATUS(ws) ? -1 : 0;
}
static void do_shut(void) {
	static char own[8]; int k_open;
	void *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (old_build(628)) return;
	printf("writing: own %d code %d text %d list %d; an array %d %d;", shut_ends(shut_write, own, 0), shut_ends(shut_write, (void *)shut_code, 0), shut_ends(shut_write, SHUT_TEXT, 0),
	       shut_ends(shut_write, SHUT_LIST, 0), shut_ends(shut_long, NULL, 16), shut_ends(shut_long, NULL, 64));
	*(unsigned char *)page = 0xc3; printf(" running data %d", shut_ends((void (*)(void))page, NULL, 0));
	printf(", after mprotect %d", mprotect(page, 4096, PROT_READ | PROT_EXEC)); printf(" %d\n", shut_ends((void (*)(void))page, NULL, 0));
	/* (a program may open its own code to writing, as a debugger does) */
	page = (void *)((uintptr_t)shut_code & ~4095ul); k_open = mprotect(page, 8192, PROT_READ | PROT_WRITE | PROT_EXEC);
	printf("its code opened %d %d, %d\n", k_open, shut_ends(shut_write, (void *)((uintptr_t)page + 1), 0), shut_code(2));
}
/* the folder one is in, deleted: nothing can be found or made from there */
static void do_gone(void) {
	static const char D[] = "/tmp/same.gone";
	char b[4096]; struct stat st; int p[2], ws; pid_t k;
	if (old_build(626)) return;                              /* (link: EPERM for the file, before ENOENT for its new name) */
	mkdir(D, 0755); chdir(D);
	if (rmdir(D) && errno == EBUSY) { puts("old system"); chdir("/tmp"); rmdir(D); return; }
	printf("gone:"); Y(stat(D, &st)); Y(getcwd(b, sizeof b) ? 0 : -1); Y(shut(open("x", O_CREAT | O_WRONLY, 0600))); Y(mkdir("x", 0700)); Y(stat("x", &st)); Y(symlink("a", "x")); Y(link("/etc/passwd", "x"));
	Y(rename("x", "y")); Y(rename("/etc", "x/y")); Y(unlink("x")); Y(chdir("x")); Y(realpath(".", b) ? 0 : -1); mkdir(D, 0755); Y(getcwd(b, sizeof b) ? 0 : -1); fflush(stdout);
	if (!(k = fork())) { Y(getcwd(b, sizeof b) ? 0 : -1); chdir("/"); puts(getcwd(b, sizeof b) ? b : "?"); fflush(stdout); _exit(0); }
	waitpid(k, &ws, 0); printf("back:"); Y(chdir(D)); Y(getcwd(b, sizeof b) ? strcmp(b, D) : -1); Y(rmdir("/tmp/same.gone/")); chdir("/tmp");
	/* another process's: it does not find itself in a new folder instead */
	mkdir(D, 0755); pipe(p); fflush(stdout);
	if (!(k = fork())) { chdir(D); write(p[1], "a", 1); usleep(200000); Y(getcwd(b, sizeof b) ? 0 : -1); Y(shut(open("x", O_CREAT | O_WRONLY, 0600))); puts(""); fflush(stdout); _exit(0); }
	read(p[0], b, 1); rmdir(D);
	for (int i = 0; i < 3; i++) { snprintf(b, sizeof b, "/tmp/same.gone%d", i); mkdir(b, 0755); }
	waitpid(k, &ws, 0); chdir("/tmp/same.gone1"); printf("replaced:"); Y(rename("/tmp/same.gone0", "/tmp/same.gone1")); Y(getcwd(b, sizeof b) ? 0 : -1); chdir("/tmp"); Y(rmdir("same.gone1")); Y(rmdir("same.gone2")); puts(""); fflush(stdout);
	system("mkdir -p /tmp/same.gone/a/b; cd /tmp/same.gone/a; rm -rf /tmp/same.gone; echo rm $?; ls /tmp/same.gone 2>/dev/null; touch x 2>/dev/null || echo no touch; echo y 2>/dev/null > y || echo no y; cd /tmp && pwd");
}
/* text that ends in the middle of a character (e2 82 ac is a euro) */
static void do_cut(void) {
	static const char HALF[] = "\xe2\x82", E[] = "ab\xc3", BAD[] = "x\xc3\xa9y\xff" "z";
	mbstate_t st; wchar_t c = 0, w[16]; char b[32]; const char *s; const wchar_t *ws; long n;
#define Z memset(&st, 0, sizeof(st))
#define R(x) (errno = 0, n = (long)(x), printf(" " #x "=%ld%s", n, n < 0 && errno == EILSEQ ? "!" : ""))
	printf("read:"); Z; R(mbrtowc(&c, HALF, 2, &st)); R(mbsinit(&st)); R(mbrtowc(&c, "\xac", 1, &st)); printf(" %x", (int)c); R(mbrtowc(&c, "a", 0, &st)); R(mbrlen("a", 0, &st)); R(mbrlen("\xc3", 1, &st)); R(mbrlen("\xa9", 1, &st)); R(mbsinit(&st));
	printf("\nand write with the same state:"); Z; mbrtowc(&c, HALF, 2, &st); R(wcrtomb(b, L'A', &st)); R(mbsinit(&st)); R(wcrtomb(b, 0, &st)); R(mbsinit(&st)); R(wcrtomb(b, L'A', &st));
	Z; mbrtowc(&c, HALF, 2, &st); ws = L"h\u00e9llo"; R(wcsrtombs(b, &ws, 32, &st)); R(wcsrtombs(NULL, &ws, 0, &st)); R(wcsnrtombs(b, &ws, 3, 32, &st));
	printf("\nno room:"); Z; ws = L"h\u00e9llo"; const wchar_t *w0 = ws; R(wcsrtombs(b, &ws, 2, &st)); printf(" at %d", (int)(ws - w0)); R(wcsrtombs(b, &ws, 3, &st)); printf(" at %d", (int)(ws - w0)); ws = w0; R(wcsnrtombs(b, &ws, 9, 2, &st)); printf(" at %d", (int)(ws - w0)); R(wcstombs(b, w0, 2));
	printf("\nmbtowc:"); R(mbtowc(NULL, NULL, 0)); R(mbtowc(&c, "\xc3", 1)); R(mbtowc(&c, "\xa9", 1)); printf(" %x", (int)c); R(mbtowc(&c, HALF, 2)); R(mbtowc(NULL, NULL, 0)); R(mbtowc(&c, "\xc3\xa9", 2)); R(mbtowc(&c, "", 1)); R(mbtowc(&c, "\xff", 1));
	printf("\nmblen:"); R(mblen(NULL, 0)); R(mblen("\xc3", 1)); R(mblen("\xc3\xa9", 2)); R(mblen(HALF, 3)); R(mblen("a", 1)); R(mblen("", 1)); R(mblen("a", 0));
	printf("\nstrings:"); R(mbstowcs(w, E, 16)); R(mbstowcs(NULL, E, 0)); R(mbstowcs(w, E, 2));
	Z; s = E; R(mbsrtowcs(w, &s, 16, &st)); printf(" at %d", (int)(s - E)); R(mbsinit(&st)); s = E; R(mbsrtowcs(NULL, &s, 0, &st)); printf(" at %d", (int)(s - E));
	Z; s = BAD; R(mbsrtowcs(w, &s, 16, &st)); printf(" at %d", (int)(s - BAD)); Z; s = BAD; R(mbsnrtowcs(w, &s, 6, 16, &st)); printf(" at %d", (int)(s - BAD));
	Z; s = E; R(mbsnrtowcs(w, &s, 3, 16, &st)); printf(" at %d", (int)(s - E)); R(mbsinit(&st)); R(mbrtowc(&c, "\xa9", 1, &st)); printf(" %x", (int)c); Z; s = E; R(mbsnrtowcs(NULL, &s, 3, 0, &st)); R(mbsinit(&st));
	puts("");
#undef R
#undef Z
}
/* semaphores and robust mutexes in memory that processes share */
static struct shared { sem_t a, b, c; pthread_mutex_t m; pthread_cond_t cond; int n; } *sh;
static int shfd = -1;
static void *map_shared(void) { return mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, shfd, 0); }
/* (a child maps it itself: on Banana OS it has the descriptor, not the mapping) */
static pid_t fork_shared(void) { pid_t k = fork(); if (!k && (sh = map_shared()) == MAP_FAILED) _exit(99); return k; }
static void lock_new(int type) {
	pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED); pthread_mutexattr_settype(&a, type);
	int r = pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST); memset(&sh->m, 0, sizeof(sh->m)); if (r || (r = pthread_mutex_init(&sh->m, &a))) printf(" robust: %d", r);
	pthread_mutexattr_destroy(&a);
}
static const char *lk(int e) { return !e ? "ok" : e == EOWNERDEAD ? "EOWNERDEAD" : e == ENOTRECOVERABLE ? "ENOTRECOVERABLE" : e == EBUSY ? "EBUSY" : e == EPERM ? "EPERM" : e == EDEADLK ? "EDEADLK" : e == ETIMEDOUT ? "ETIMEDOUT" : e == EINVAL ? "EINVAL" : strerror(e); }
#define K(x) printf(" " #x "=%s", lk(pthread_mutex_##x))
static void *holds(void *p) { pthread_mutex_lock(&sh->m); sem_post(&sh->a); usleep((long)p); return NULL; }
/* a child that takes the mutex, says so and ends so many us later, still holding it */
static pid_t holder(int us, int sig) { fflush(stdout); pid_t k = fork_shared(); if (!k) { holds((void *)(long)us); if (sig) kill(getpid(), sig); _exit(0); } sem_wait(&sh->a); return k; }
static struct timespec in_ms(int ms) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_nsec += ms % 1000 * 1000000l; t.tv_sec += ms / 1000 + t.tv_nsec / 1000000000l; t.tv_nsec %= 1000000000l; return t; }
static void do_shared(void) {
	int i, v = -1, ws; pid_t k; struct timespec t; pthread_t th; pthread_mutexattr_t a;
	shfd = memfd_create("same", MFD_CLOEXEC);
	if (shfd < 0 || ftruncate(shfd, 4096) || (sh = map_shared()) == MAP_FAILED) { puts("old system"); return; }
#define E(x) (errno = 0, printf(" " #x "=%s", (x) == 0 ? "ok" : errno == EAGAIN ? "EAGAIN" : errno == EOVERFLOW ? "EOVERFLOW" : lk(errno)))
	printf("semaphores:"); E(sem_init(&sh->a, 1, 0)); E(sem_init(&sh->b, 1, 0)); E(sem_init(&sh->c, 1, 1)); E(sem_init(&sh->b, 1, 0x80000000u)); fflush(stdout);
	clock_gettime(CLOCK_MONOTONIC, &t);
	if (!(k = fork_shared())) { for (i = 0; i < 300; i++) { sem_wait(&sh->a); sh->n++; sem_post(&sh->b); } _exit(0); }
	for (i = 0; i < 300; i++) { v = sh->n; sem_post(&sh->a); sem_wait(&sh->b); if (sh->n != v + 1) break; }
	waitpid(k, &ws, 0); printf(" there and back %d %d", i, since(&t) < 20000); fflush(stdout); sh->n = 0;
	for (i = 0; i < 4; i++) if (!fork_shared()) { for (int j = 0; j < 2000; j++) { sem_wait(&sh->c); sh->n++; sem_post(&sh->c); } _exit(0); }
	while (wait(&ws) > 0) ;
	printf(" four at once %d\n", sh->n);
	t = in_ms(50); E(sem_timedwait(&sh->a, &t)); E(sem_trywait(&sh->a)); E(sem_post(&sh->a)); sem_getvalue(&sh->a, &v); printf(" %d", v); E(sem_trywait(&sh->a)); E(sem_trywait(&sh->a)); fflush(stdout);
	if (!(k = fork_shared())) { usleep(100000); sem_post(&sh->a); _exit(0); }
	t = in_ms(10000); E(sem_timedwait(&sh->a, &t)); waitpid(k, &ws, 0); sem_init(&sh->b, 1, SEM_VALUE_MAX); E(sem_post(&sh->b)); E(sem_destroy(&sh->b)); puts("");

	pthread_mutexattr_init(&a); pthread_mutexattr_getrobust(&a, &v); printf("robust: %d", v); printf(" %s", lk(pthread_mutexattr_setrobust(&a, 5))); printf(" %s", lk(pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST))); pthread_mutexattr_getrobust(&a, &v); printf(" %d", v); pthread_mutexattr_destroy(&a);
	lock_new(PTHREAD_MUTEX_NORMAL); K(lock(&sh->m)); K(consistent(&sh->m)); fflush(stdout);
	if (!(k = fork_shared())) { t = in_ms(50); K(trylock(&sh->m)); K(timedlock(&sh->m, &t)); K(unlock(&sh->m)); fflush(stdout); _exit(0); }
	waitpid(k, &ws, 0); K(unlock(&sh->m)); K(unlock(&sh->m));
	/* its owner ended, and nobody has waited for that process yet */
	printf("\nended:"); k = holder(0, 0); usleep(200000); K(trylock(&sh->m)); K(consistent(&sh->m)); K(consistent(&sh->m)); K(unlock(&sh->m)); K(lock(&sh->m)); K(unlock(&sh->m)); waitpid(k, &ws, 0);
	k = holder(0, 0); waitpid(k, &ws, 0); K(lock(&sh->m)); K(consistent(&sh->m)); K(unlock(&sh->m));
	printf("\nkilled while others wait:"); k = holder(300000, SIGKILL); K(trylock(&sh->m)); t = in_ms(50); K(timedlock(&sh->m, &t)); K(lock(&sh->m)); K(unlock(&sh->m)); K(lock(&sh->m)); waitpid(k, &ws, 0); fflush(stdout);
	if (!(k = fork_shared())) { K(lock(&sh->m)); fflush(stdout); _exit(0); }
	waitpid(k, &ws, 0); K(trylock(&sh->m)); K(destroy(&sh->m));
	printf("\na thread:"); lock_new(PTHREAD_MUTEX_ERRORCHECK); pthread_create(&th, NULL, holds, (void *)100000l); sem_wait(&sh->a); K(trylock(&sh->m)); K(unlock(&sh->m)); K(lock(&sh->m)); K(lock(&sh->m)); pthread_join(th, NULL); K(consistent(&sh->m)); K(unlock(&sh->m)); K(unlock(&sh->m));
	/* left by one that died after EOWNERDEAD: the same again for the next */
	printf("\ntwice:"); lock_new(PTHREAD_MUTEX_RECURSIVE); waitpid(holder(0, 0), &ws, 0); fflush(stdout); if (!(k = fork_shared())) { K(lock(&sh->m)); K(lock(&sh->m)); fflush(stdout); _exit(0); }
	waitpid(k, &ws, 0); K(lock(&sh->m)); K(lock(&sh->m)); K(consistent(&sh->m)); K(unlock(&sh->m)); K(unlock(&sh->m)); K(unlock(&sh->m));
	/* a condition: the one that signals dies with the mutex */
	pthread_condattr_t ca; pthread_condattr_init(&ca); pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED); pthread_cond_init(&sh->cond, &ca); fflush(stdout);
	pthread_mutex_lock(&sh->m); if (!(k = fork_shared())) { pthread_mutex_lock(&sh->m); pthread_cond_signal(&sh->cond); usleep(100000); _exit(0); }
	printf("\ncondition: %s", lk(pthread_cond_wait(&sh->cond, &sh->m))); K(consistent(&sh->m)); K(unlock(&sh->m)); waitpid(k, &ws, 0);
	/* four processes, each ends now and then while it holds the mutex */
	lock_new(PTHREAD_MUTEX_NORMAL); sh->n = 0; int died = 0; fflush(stdout);
	for (i = 0; i < 12; i++) { if (!fork_shared()) for (int j = 0;; j++) { v = pthread_mutex_lock(&sh->m); if (v == EOWNERDEAD) pthread_mutex_consistent(&sh->m); else if (v) _exit(2); sh->n++; if (j == 99) _exit(0); pthread_mutex_unlock(&sh->m); } if (i >= 3) { wait(&ws); died += WEXITSTATUS(ws); } }
	while (wait(&ws) > 0) died += WEXITSTATUS(ws);
	printf("\ntwelve: %d %d", sh->n, died); K(lock(&sh->m)); puts("");
	munmap(sh, 4096); close(shfd);
#undef E
}
#undef K
/* a process's limits */
static void do_limits(void) {
	struct rlimit lim, was; int k;
	if (prlimit(0, RLIMIT_NOFILE, NULL, &was) && errno == ENOSYS) { puts("old system"); return; }
	getrlimit(RLIMIT_NOFILE, &lim);
	k = prlimit(0, RLIMIT_NOFILE, NULL, &was);
	printf("prlimit: %d %d", k, lim.rlim_cur == was.rlim_cur && lim.rlim_max == was.rlim_max);
	k = prlimit(0x3ffffff0, RLIMIT_NOFILE, NULL, &was); printf(", no such process: %d %d\n", k, errno == ESRCH);
}
/* socket calls on what is no socket, or nothing */
static void do_nosock(void) {
	struct sockaddr_in a = { .sin_family = AF_INET }; socklen_t n = sizeof(a), l = sizeof(int); int v = 1, f = open("/dev/null", O_RDWR), t[] = { -1, 999, f };
	unlink("/tmp/same.fifo"); if (mkfifo("/tmp/same.fifo", 0600) && errno == ENOSYS) { puts("old system"); return; }
	unlink("/tmp/same.fifo");
#define E(x) (errno = 0, printf(" %s", (x) == 0 ? "ok" : errno == EBADF ? "EBADF" : errno == ENOTSOCK ? "ENOTSOCK" : strerror(errno)))
	for (int i = 0; i < 3; i++) { printf("no socket %d:", i); E(getsockopt(t[i], SOL_SOCKET, SO_TYPE, &v, &l)); E(setsockopt(t[i], SOL_SOCKET, SO_REUSEADDR, &v, l)); E(getsockname(t[i], (void *)&a, &n)); E(getpeername(t[i], (void *)&a, &n)); puts(""); }
	close(f);
#undef E
	/* the file of a named socket: fchmod() before bind() says its mode */
	for (int i = 0; i < 2; i++) {
		struct sockaddr_un u = { .sun_family = AF_UNIX, .sun_path = "/tmp/same.sock" }; struct stat st = { 0 };
		int s = socket(AF_UNIX, SOCK_STREAM, 0); mode_t old = umask(022);
		unlink(u.sun_path);
		int c = i ? fchmod(s, 0600) : 0, b = bind(s, (void *)&u, sizeof(u));
		stat(u.sun_path, &st); umask(old);
		printf("socket file%s: %d %d %o\n", i ? ", fchmod 600" : "", c, b, (unsigned)st.st_mode);
		close(s); unlink(u.sun_path);
	}
}
#undef Y
/* threads: their stacks, that ended ones give theirs back, more of them than
 * the system starts, and memory mapped and unmapped by several at once (each
 * must keep what it wrote, and get fresh pages) */
static int stack_ok(size_t want, size_t guard) {
	pthread_attr_t a; void *base = NULL; size_t n = 0, g = 0; char here;
	if (pthread_getattr_np(pthread_self(), &a)) return -1;
	pthread_attr_getstack(&a, &base, &n); pthread_attr_getguardsize(&a, &g); pthread_attr_destroy(&a);
	return (want ? n == want : n >= 1 << 20) && g == guard && &here >= (char *)base && &here < (char *)base + n;
}
static volatile int go_on, running;
static void *th_stack(void *a) { return (void *)(long)stack_ok((size_t)a, 4096); }
static void *th_here(void *a) { char c; (void)a; return (void *)((uintptr_t)&c & ~(uintptr_t)4095); }
static void *th_wait(void *a) { __sync_fetch_and_add(&running, 1); while (!go_on) usleep(1000); return a; }
static void *th_start(void *a) {
	for (int i = 0; i < 200; i++) {
		pthread_t t;
		if (pthread_create(&t, NULL, th_here, NULL)) { usleep(1000); i--; continue; }
		if (i & 1) pthread_detach(t); else pthread_join(t, NULL);
	}
	return a;
}
static void *th_map(void *a) {
	unsigned r = (unsigned)(uintptr_t)a * 7919u + 1; long bad = 0;
	for (int k = 0; k < 1500; k++) {
		r = r * 1103515245u + 12345u;
		size_t n = ((r >> 8) % 60 + 1) * 512;
		unsigned long *p = mmap(NULL, n * 8, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED) { bad++; continue; }
		for (size_t i = 0; i < n; i += 512) bad += p[i] != 0;
		for (size_t i = 0; i < n; i += 64) p[i] = r + i;
		for (size_t i = 0; i < n; i += 64) bad += p[i] != r + i;
		munmap(p, n * 8);
	}
	return (void *)bad;
}
/* two threads that hand a turn to and fro, in several processes with the same
 * addresses: one's wake must not go to another's thread (ms for all) */
static pthread_mutex_t tm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tm_cond[2] = { PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER };
static int tm_turn;
static void *th_turns(void *a) {
	int me = (int)(long)a;
	for (int i = 0; i < 400; i++) {
		pthread_mutex_lock(&tm_lock);
		while (tm_turn != me) pthread_cond_wait(&tm_cond[me], &tm_lock);
		tm_turn = !me; pthread_cond_signal(&tm_cond[!me]);
		pthread_mutex_unlock(&tm_lock);
	}
	return NULL;
}
static long turns_in(int processes) {
	struct timespec a, b; pthread_t t; int k;
	clock_gettime(CLOCK_MONOTONIC, &a);
	for (int i = 0; i < processes; i++) if (!fork()) { pthread_create(&t, NULL, th_turns, (void *)1l); th_turns(NULL); pthread_join(t, NULL); _exit(0); }
	while (wait(&k) > 0) ;
	clock_gettime(CLOCK_MONOTONIC, &b);
	return (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
}
static void do_threads(void) {
	if (old_system() || old_build(592)) return;             /* (memory given back by one thread, given to another too early) */
	static pthread_t t[300]; void *r; int n, k, wrong = 0;
	pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 8 << 20);
	pthread_create(&t[0], &a, th_stack, (void *)(8l << 20)); pthread_join(t[0], &r); pthread_attr_destroy(&a);
	printf("stacks: %d %d\n", stack_ok(0, 0), (int)(long)r);
	/* (a stack of the program's own: free to go once the thread is joined) */
	for (n = 0; n < 200; n++) {
		void *own = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		pthread_attr_init(&a); pthread_attr_setstack(&a, own, 1 << 16);
		k = pthread_create(&t[0], &a, th_here, NULL); pthread_attr_destroy(&a);
		if (k) break;
		pthread_join(t[0], &r); munmap(own, 1 << 16); wrong += (char *)r < (char *)own || (char *)r >= (char *)own + (1 << 16);
	}
	printf("own stacks: %d, wrong %d\n", n, wrong);
	void *seen[100]; for (n = k = 0; k < 100; k++) {
		int i = 0; pthread_create(&t[0], NULL, th_here, NULL); pthread_join(t[0], &r);
		while (i < n && seen[i] != r) i++;
		if (i == n) seen[n++] = r;
	}
	printf("used again: %d\n", n < 10);
	for (n = 0; n < 300 && !(k = pthread_create(&t[n], NULL, th_wait, (void *)(long)n)); n++) { }
	go_on = 1; for (int i = 0; i < n; i++) { pthread_join(t[i], &r); wrong += r != (void *)(long)i; }
	printf("many: %d %d, all ran: %d, wrong %d\n", n >= 60, k == 0 || k == EAGAIN, running == n, wrong);
	for (int i = 0; i < 6; i++) pthread_create(&t[i], NULL, th_start, &t[i]);
	for (n = 0; n < 6; n++) { pthread_join(t[n], &r); wrong += r != &t[n]; }
	printf("started by threads: wrong %d\n", wrong);
	pid_t p = fork(); if (!p) { th_start(NULL); _exit(7); }
	waitpid(p, &k, 0); printf("in a fork's child: %d\n", WEXITSTATUS(k));
	for (int i = 0; i < 6; i++) pthread_create(&t[i], NULL, th_map, (void *)(long)(i + 1));
	long bad = 0; for (int i = 0; i < 6; i++) { pthread_join(t[i], &r); bad += (long)r; }
	printf("mapped at once: %ld wrong\n", bad);
	fflush(stdout); long ms = turns_in(4); printf("turns in four processes: in time %d\n", ms < 4000);
	if (ms >= 4000) fprintf(stderr, "(%ld ms)\n", ms);
}

/* a pipe's data moved without the program seeing it (GNU grep's input, when its
 * output is /dev/null) */
static void spl(const char *what, int in, off_t *io, int out, off_t *oo, size_t n, unsigned f) {
	errno = 0;
	ssize_t r = splice(in, io, out, oo, n, f);
	printf("%s %zd %d\n", what, r, r < 0 ? errno : 0);
}
static void do_splice(void) {
	int a[2], b[2];
	char buf[64] = "";
	char name[] = "/tmp/same-splXXXXXX";
	int file = mkstemp(name), nul = open("/dev/null", O_WRONLY);
	unlink(name);
	if (pipe(a) || pipe(b) || file < 0 || nul < 0) { printf("no pipes\n"); return; }
	if (write(a[1], "0123456789", 10) != 10 || pwrite(file, "abcdefgh", 8, 0) != 8) return;
	spl("pipe to pipe", a[0], NULL, b[1], NULL, 4, 0);
	printf("got %zd %.4s\n", read(b[0], buf, sizeof(buf)), buf);
	spl("pipe to null", a[0], NULL, nul, NULL, 100, SPLICE_F_MOVE);
	spl("empty", a[0], NULL, nul, NULL, 100, SPLICE_F_NONBLOCK);
	spl("nothing asked", a[0], NULL, nul, NULL, 0, 0);
	off_t o = 3;
	spl("file to pipe", file, &o, b[1], NULL, 100, 0);
	printf("offset %d, the file's own %d\n", (int)o, (int)lseek(file, 0, SEEK_CUR));
	printf("got %zd %.5s\n", read(b[0], buf, sizeof(buf)), buf);
	spl("file, at its end", file, &o, b[1], NULL, 100, 0);
	if (write(a[1], "XY", 2) != 2) return;
	o = 1;
	spl("pipe to file", a[0], NULL, file, &o, 100, 0);
	printf("offset %d file %zd %.8s\n", (int)o, pread(file, buf, sizeof(buf), 0), buf);
	spl("no pipe", file, NULL, nul, NULL, 1, 0);
	o = 0;
	spl("a pipe's offset", a[0], &o, nul, NULL, 1, 0);
	spl("not open", 99, NULL, a[1], NULL, 1, 0);
	close(a[1]);
	spl("the end", a[0], NULL, nul, NULL, 100, 0);
	close(a[0]); close(b[0]); close(b[1]); close(file); close(nul);
}

/* getaddrinfo without the network: the addresses of a host given as one, or not at all */
static void host(const char *node, const char *serv, int fam, int type, int flags) {
	struct addrinfo h = { .ai_family = fam, .ai_socktype = type, .ai_flags = flags }, *r = NULL;
	int e = getaddrinfo(node, serv, &h, &r);
	printf("%s %s, family %d type %d flags %s%s%s%s:", node ? node : "-", serv ? serv : "-", fam == AF_INET6 ? 6 : 4, type,
	       flags & AI_PASSIVE ? "p" : "", flags & AI_NUMERICHOST ? "h" : "", flags & AI_NUMERICSERV ? "s" : "", flags & AI_V4MAPPED ? "m" : "");
	if (e) { puts(e == EAI_NONAME ? " no name" : e == EAI_FAMILY ? " family" : e == EAI_SERVICE ? " service" : " fails"); return; }
	for (struct addrinfo *a = r; a; a = a->ai_next) {
		char b[100] = "?", p[40] = "?";
		getnameinfo(a->ai_addr, a->ai_addrlen, b, sizeof(b), p, sizeof(p), NI_NUMERICHOST | NI_NUMERICSERV);
		printf(" %s port %s type %d", b, p, a->ai_socktype);
	}
	puts("");
	freeaddrinfo(r);
}
static void do_hosts(void) {
	for (int fam = 0; fam < 2; fam++)
		for (int pas = 0; pas < 2; pas++) host(NULL, "54321", fam ? AF_INET6 : AF_INET, SOCK_STREAM, pas ? AI_PASSIVE : 0);
	host("127.0.0.1", "80", AF_INET, SOCK_STREAM, 0);
	host("127.0.0.1", "80", AF_INET, SOCK_DGRAM, AI_NUMERICHOST | AI_NUMERICSERV);
	host("::1", "80", AF_INET6, SOCK_DGRAM, AI_NUMERICHOST);
	host("abc", "80", AF_INET, SOCK_STREAM, AI_NUMERICHOST);
	host("127.0.0.1", "abc", AF_INET, SOCK_STREAM, AI_NUMERICSERV);
	host(NULL, NULL, AF_INET, SOCK_STREAM, 0);
}

#define PART(x) { #x, do_##x }
static const struct { const char *name; void (*run)(void); } PARTS[] = {
	PART(scanf), PART(printf), PART(numbers), PART(math), PART(strings), PART(wide), PART(patterns), PART(time), PART(getopt), PART(letters), PART(files), PART(tables), PART(locale), PART(abi), PART(more), PART(paths), PART(folders), PART(fifo), PART(splice), PART(gone), PART(shut), PART(cut), PART(shared), PART(nosock), PART(limits), PART(threads), PART(hosts),
};

/* same [PART...]: these parts, or all */
int main(int argc, char **argv) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	setlocale(LC_ALL, "");
	for (size_t i = 0; i < sizeof(PARTS) / sizeof(*PARTS); i++) {
		int want = argc < 2;
		for (int k = 1; k < argc; k++) want |= !strcmp(argv[k], PARTS[i].name);
		if (want) { PARTS[i].run(); printf("end of %s\n", PARTS[i].name); }
	}
	return 0;
}
