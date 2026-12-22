// SPDX-License-Identifier: MIT
// mlibc.patch's getopt against glibc's, on random command lines: what each call
// returns, optarg, optind, the words' new order and the messages
// (getopt-vs-glibc.sh builds and runs it on this machine)
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#define optarg my_optarg
#define optind my_optind
#define opterr my_opterr
#define optopt my_optopt
#define __MLIBC_BSD_OPTION 0
#include "getopt_body.inc"
#undef optarg
#undef optind
#undef opterr
#undef optopt
typedef std::vector<std::string> V;
static std::string run(bool mine, V a, const char *os, const struct option *lo, int mode, bool err) {
	std::vector<char *> v; for (auto &s : a) v.push_back(&s[0]); int argc = v.size(); v.push_back(nullptr);
	std::string out; char b[200]; char *eb = nullptr; size_t en = 0;
	FILE *save = stderr; stderr = open_memstream(&eb, &en);
	if (mine) { my_optind = 0; my_opterr = err; my_optopt = 0; } else { optind = 0; opterr = err; optopt = 0; }
	for (int k = 0; k < 40; k++) {
		int li = -1, r;
		if (mine) r = mlibc::getopt_common(argc, v.data(), os, lo, &li, (mlibc::GetoptMode)mode);
		else r = mode == 0 ? getopt(argc, v.data(), os) : mode == 1 ? getopt_long(argc, v.data(), os, lo, &li) : getopt_long_only(argc, v.data(), os, lo, &li);
		const char *oa = mine ? my_optarg : optarg;
		snprintf(b, sizeof b, "%d/%s/%d/%d ", r, oa ? oa : "-", li, r == '?' || r == ':' ? (mine ? my_optopt : optopt) : 0); out += b;
		if (r == -1) break;
	}
	snprintf(b, sizeof b, "end%d ", mine ? my_optind : optind); out += b;
	for (int i = 0; i < argc; i++) { out += v[i]; out += "|"; }
	fclose(stderr); stderr = save; out += "\n"; out += std::string(eb, en); free(eb); return out;
}
int main() {
	static int fl; 
	static const struct option lo[] = { {"all", 0, 0, 'a'}, {"file", 1, 0, 'f'}, {"color", 2, 0, 'c'}, {"colour", 2, 0, 'c'},
		{"filter", 0, 0, 300}, {"flag", 0, &fl, 7}, {"b", 0, 0, 301}, {0, 0, 0, 0} };
	const char *oss[] = { "abf:o::", "+abf:o::", "-abf:o::", ":abf:o::", "+:abf:o::", "abf:W;", "vD:" };
	const char *w[] = { "-a", "-b", "-ab", "-aab", "-f", "-fx", "-abf", "-abfx", "-o", "-ox", "-aox", "--", "-", "x", "y", "file", "-z", "-az", "-za", "-1",
		"--all", "--al", "--all=1", "--file", "--file=q", "--fi", "--fil=2", "--color", "--color=z", "--col", "--flag", "--nope", "--nope=1", "--=", "-all", "-file", "-file=3",
		"-vvv", "-D", "-W", "-Wall", "-Wfile=1", "-Wnope", "-:", "-;", "-bf", "", "--f" };
	srand(1); long n = 0, bad = 0;
	for (; n < 400000; n++) {
		V a = { "prog" }; int k = rand() % 7; while (k--) a.push_back(w[rand() % (sizeof w / sizeof *w)]);
		const char *os = oss[rand() % 7]; int mode = rand() % 3; bool err = rand() % 2;
		std::string x = run(false, a, os, mode ? lo : nullptr, mode, err), y = run(true, a, os, mode ? lo : nullptr, mode, err);
		if (x != y && bad++ < 8) { printf("os=%s mode=%d:", os, mode); for (auto &s : a) printf(" '%s'", s.c_str()); printf("\n glibc: %s\n mine : %s\n", x.c_str(), y.c_str()); }
	}
	printf("%ld command lines, %ld differ\n", n, bad); return bad != 0;
}
