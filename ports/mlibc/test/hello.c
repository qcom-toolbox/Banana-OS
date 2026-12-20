/* the first program on mlibc (ports/mlibc/build.sh): stdio, malloc, the
 * environment, a file, the time, uname */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/utsname.h>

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
	printf("mlibc-hello: ok\n");
	return 0;
}
