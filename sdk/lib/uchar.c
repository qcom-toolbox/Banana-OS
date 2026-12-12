/* SPDX-License-Identifier: BSD-2-Clause */
/* <uchar.h>: UTF-16 and UTF-32 from and to UTF-8. A character outside the
 * BMP is two UTF-16 units: mbrtoc16 gives the second on its next call
 * (returning -3), c16rtomb keeps the first until the second comes - each in
 * a state of its own (as glibc, not in the caller's mbstate_t) */
#include <uchar.h>
#include <wchar.h>
#include <errno.h>

static char16_t pending_low;          /* mbrtoc16: the second half to give */
static char32_t pending_high;         /* c16rtomb: the first half kept */

size_t mbrtoc32(char32_t* pc32, const char* s, size_t n, mbstate_t* ps) {
    wchar_t w;
    size_t r = mbrtowc(&w, s, n, ps);
    if (r <= 4 && pc32) *pc32 = (char32_t)w;
    return r;
}

size_t c32rtomb(char* s, char32_t c32, mbstate_t* ps) {
    return wcrtomb(s, (wchar_t)c32, ps);
}

size_t mbrtoc16(char16_t* pc16, const char* s, size_t n, mbstate_t* ps) {
    if (pending_low) {
        if (pc16) *pc16 = pending_low;
        pending_low = 0;
        return (size_t)-3;
    }
    if (!s) return 0;
    char32_t c;
    size_t r = mbrtoc32(&c, s, n, ps);
    if (r > 4) return r;
    if (c >= 0x10000) {
        c -= 0x10000;
        if (pc16) *pc16 = (char16_t)(0xd800 + (c >> 10));
        pending_low = (char16_t)(0xdc00 + (c & 0x3ff));
    } else if (pc16) {
        *pc16 = (char16_t)c;
    }
    return r;
}

size_t c16rtomb(char* s, char16_t c16, mbstate_t* ps) {
    char buf[8];
    if (!s) { pending_high = 0; s = buf; c16 = 0; }
    if (c16 >= 0xd800 && c16 < 0xdc00) {
        pending_high = c16;
        return 0;
    }
    char32_t c = c16;
    if (c16 >= 0xdc00 && c16 < 0xe000) {
        if (!pending_high) { errno = EILSEQ; return (size_t)-1; }
        c = 0x10000 + ((pending_high - 0xd800) << 10) + (c16 - 0xdc00);
        pending_high = 0;
    }
    return c32rtomb(s, c, ps);
}
