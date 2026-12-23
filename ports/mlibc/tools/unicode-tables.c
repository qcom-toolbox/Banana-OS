/* SPDX-License-Identifier: BSD-2-Clause */
/* Writes options/internal/include/mlibc/unicode-tables.hpp of the mlibc port:
 * which characters beyond ASCII are letters or spaces, and their other case,
 * as the host's C library has them (from Unicode's data).
 *   cc -o t ports/mlibc/tools/unicode-tables.c && ./t > .../unicode-tables.hpp */
#include <locale.h>
#include <stdio.h>
#include <wchar.h>
#include <wctype.h>

#define TOP 0x20000
static void ranges(const char *name, int (*is)(wint_t), unsigned top) {
	printf("inline constexpr UnicodeRange %s[] = {", name);
	int n = 0;
	for (unsigned c = 0x80; c < top; c++)
		if (is(c)) {
			unsigned e = c;
			while (e + 1 < top && is(e + 1)) e++;
			printf("%s{0x%x, 0x%x},", n++ % 6 ? " " : "\n\t", c, e);
			c = e;
		}
	printf("\n};\n\n");
}
static void cases(const char *name, wint_t (*to)(wint_t)) {
	printf("inline constexpr UnicodeCase %s[] = {", name);
	int n = 0;
	for (unsigned c = 0x80; c < TOP; c++) {
		int d = (int)to(c) - (int)c;
		if (!d) continue;
		unsigned step = (int)to(c + 1) - (int)(c + 1) == d ? 1 : 2, e = c;
		while ((int)to(e + step) - (int)(e + step) == d && (step == 1 || to(e + 1) == e + 1)) e += step;
		printf("%s{0x%x, 0x%x, %d, %u},", n++ % 5 ? " " : "\n\t", c, e, d, e == c ? 1 : step);
		c = e;
	}
	printf("\n};\n\n");
}
/* capitals (and small letters) that have no other case */
static int upper_only(wint_t c) { return iswupper(c) && towlower(c) == c; }
static int lower_only(wint_t c) { return iswlower(c) && towupper(c) == c; }

int main(void) {
	if (!setlocale(LC_ALL, "C.UTF-8")) return 1;
	printf("#pragma once\n\n// made by ports/mlibc/tools/unicode-tables.c: the characters beyond ASCII\n\n#include <stdint.h>\n\nnamespace mlibc {\n\n"
	       "struct UnicodeRange {\n\tuint32_t first, last;\n};\n\n// first, first + step ... last: the other case is `other` further\nstruct UnicodeCase {\n\tuint32_t first, last;\n\tint32_t other;\n\tuint32_t step;\n};\n\n");
	ranges("unicode_alpha", iswalpha, 0x40000);
	ranges("unicode_space", iswspace, 0x40000);
	ranges("unicode_upper_only", upper_only, 0x40000);
	ranges("unicode_lower_only", lower_only, 0x40000);
	cases("unicode_upper", towupper);
	cases("unicode_lower", towlower);
	printf("} // namespace mlibc\n");
	/* what charset.cpp makes of them, against the library */
	int bad = 0;
	for (unsigned c = 0x80; c < 0x40000; c++) {
		int p = iswprint(c) != 0, graph = iswgraph(c) != 0;
		if (!p) continue;
		if (graph != !iswspace(c)) bad++, fprintf(stderr, "graph %x\n", c);
		if ((iswpunct(c) != 0) != (graph && !iswalpha(c))) bad++, fprintf(stderr, "punct %x\n", c);
		if ((iswupper(c) != 0) != (towlower(c) != c || upper_only(c))) bad++, fprintf(stderr, "upper %x\n", c);
		if ((iswlower(c) != 0) != (towupper(c) != c || lower_only(c))) bad++, fprintf(stderr, "lower %x\n", c);
		if ((iswblank(c) != 0) != (iswspace(c) && c != 0x2028 && c != 0x2029 && c != 0x85)) bad++, fprintf(stderr, "blank %x\n", c);
		if (iswcntrl(c)) bad++, fprintf(stderr, "cntrl %x\n", c);
	}
	fprintf(stderr, "%d differences\n", bad);
	return 0;
}
