/* SPDX-License-Identifier: BSD-2-Clause */
/* mbrtoc16 and c16rtomb (C11 <uchar.h>), which mlibc has not: over its
 * mbrtoc32 and c32rtomb, a character above U+FFFF as two UTF-16 halves. The
 * half still to come is kept in the mbstate_t (marked in __shift, which
 * UTF-8 does not use). ports/mlibc/build.sh adds this to libc.a */
#include <errno.h>
#include <string.h>
#include <uchar.h>

#define LOW_PENDING  0x5a5a   /* mbrtoc16: the low half to give next */
#define HIGH_PENDING 0x5a5b   /* c16rtomb: the high half seen */

size_t mbrtoc16(char16_t *pc16, const char *s, size_t n, mbstate_t *ps) {
	static mbstate_t own;
	if (!ps)
		ps = &own;
	if (ps->__shift == LOW_PENDING) {
		if (pc16)
			*pc16 = (char16_t)ps->__cpoint;
		memset(ps, 0, sizeof(*ps));
		return (size_t)-3;
	}
	char32_t c;
	size_t r = mbrtoc32(&c, s, n, ps);
	if (r > (size_t)-4)                 /* -1 and -2 */
		return r;
	if (s && c >= 0x10000) {
		c -= 0x10000;
		if (pc16)
			*pc16 = (char16_t)(0xD800 + (c >> 10));
		ps->__shift = LOW_PENDING;
		ps->__cpoint = 0xDC00 + (c & 0x3FF);
		return r;
	}
	if (pc16 && s)
		*pc16 = (char16_t)c;
	return r;
}

size_t c16rtomb(char *s, char16_t c16, mbstate_t *ps) {
	static mbstate_t own;
	if (!ps)
		ps = &own;
	char buf[8];
	if (!s) {                           /* back to the initial state */
		s = buf;
		c16 = 0;
	}
	if (ps->__shift == HIGH_PENDING) {
		unsigned high = ps->__cpoint;
		memset(ps, 0, sizeof(*ps));
		if (c16 < 0xDC00 || c16 > 0xDFFF) {
			errno = EILSEQ;
			return (size_t)-1;
		}
		mbstate_t st = {0};
		return c32rtomb(s, 0x10000 + ((char32_t)(high - 0xD800) << 10) + (c16 - 0xDC00), &st);
	}
	if (c16 >= 0xD800 && c16 <= 0xDBFF) {
		ps->__shift = HIGH_PENDING;
		ps->__cpoint = c16;
		return 0;
	}
	if (c16 >= 0xDC00 && c16 <= 0xDFFF) {
		errno = EILSEQ;
		return (size_t)-1;
	}
	return c32rtomb(s, c16, ps);
}
