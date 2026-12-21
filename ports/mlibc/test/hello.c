/* the first program on mlibc (ports/mlibc/build.sh): stdio, malloc, the
 * environment, a file, the time, uname */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/utsname.h>
#include <banana/syscall.h>
#include <sys/auxv.h>

int main(int argc, char **argv) {
	printf("hello from mlibc, argc=%d argv[0]=%s\n", argc, argv[0]);
	char *p = malloc(1 << 20);
	memset(p, 'x', 1 << 20);
	printf("malloc 1 MiB: %s\n", p && p[12345] == 'x' ? "ok" : "FAILED");
	free(p);
	const char *home = getenv("HOME");
	printf("HOME=%s\n", home ? home : "(none)");
	FILE *f = fopen("/tmp/mlibc-hello.txt", "w");
	if (f) { fprintf(f, "written by mlibc %d\n", 42); fclose(f); }
	f = fopen("/tmp/mlibc-hello.txt", "r");
	char line[64] = "";
	if (f) { fgets(line, sizeof line, f); fclose(f); }
	printf("file: %s", line[0] ? line : "FAILED\n");
	struct utsname u;
	if (uname(&u) == 0) printf("uname: %s %s %s\n", u.sysname, u.release, u.machine);
	struct timespec t;
	clock_gettime(CLOCK_REALTIME, &t);
	printf("time: %lld\n", (long long)t.tv_sec);
	extern int __banana_tableless;
	if (__banana_tableless)     // (a number the system has not: -ENOSYS, not the end of the program)
		printf("calls: by number (no table), unknown call %ld\n", __banana_syscall6(SYS_banana_COUNT + 500, 0, 0, 0, 0, 0, 0));
	else
		printf("calls: through the system's table\n");
	// the auxiliary vector (docs/ABI.md, step 2): what the kernel said of the program
	unsigned long ph = getauxval(AT_PHDR), phn = getauxval(AT_PHNUM), ent = getauxval(AT_ENTRY);
	const unsigned char *rnd = (const unsigned char *)getauxval(AT_RANDOM);
	const char *fn = (const char *)getauxval(AT_EXECFN);
	extern char _start[];
	printf("auxv: phdr %s, phnum %lu, entry %s, random %s, execfn %s, uid %lu\n",
		ph ? "set" : "none", phn, ent == (unsigned long)_start ? "_start" : "other",
		rnd && (rnd[0] | rnd[1] | rnd[2] | rnd[3]) ? "set" : "none", fn ? fn : "(none)", getauxval(AT_UID));
	printf("mlibc-hello: ok\n");
	return 0;
}
