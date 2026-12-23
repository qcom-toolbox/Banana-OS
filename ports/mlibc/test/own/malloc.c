/* SPDX-License-Identifier: BSD-2-Clause */
/* A program that brings its own malloc: libc's functions use it too (strdup,
 * asprintf, getline), or free() would get blocks another allocator made.
 * Linked statically and against libc.so, whose calls to its own functions
 * are bound when it is linked, all but these (scripts/own-malloc.ld). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>

static _Alignas(16) char g_arena[1 << 20];
static size_t g_used;
static int g_frees;

static int mine(const void *p) { return (const char *)p >= g_arena && (const char *)p < g_arena + sizeof(g_arena); }

void *malloc(size_t n) {
	size_t *p = (size_t *)(g_arena + g_used);
	n = (n + 31) & ~(size_t)15;
	if (n > sizeof(g_arena) - g_used)
		return NULL;
	g_used += n;
	p[0] = n - 16;
	return p + 2;
}
void free(void *p) {
	if (p && !mine(p))
		abort();
	g_frees += p != NULL;
}
void *calloc(size_t a, size_t b) {
	void *p = malloc(a * b);
	return p ? memset(p, 0, a * b) : NULL;
}
void *realloc(void *p, size_t n) {
	void *q = malloc(n);
	if (p && q)
		memcpy(q, p, ((size_t *)p)[-2] < n ? ((size_t *)p)[-2] : n);
	return q;
}

int main(void) {
	int bad = 0;
	char *a = strdup("strdup"), *b = NULL, *line = NULL;
	size_t cap = 0;
	bad |= !mine(a) || strcmp(a, "strdup");
	bad |= (asprintf(&b, "%s-%d", "asprintf", 42) != 11 || !mine(b) || strcmp(b, "asprintf-42")) << 1;
	FILE *f = fopen("/proc/version", "r");
	bad |= (!f || getline(&line, &cap, f) <= 0 || !mine(line)) << 2;
	if (f)
		fclose(f);
	/* and what hands out a block in other ways */
	char *path = realpath("/bin/..", NULL), *dir = getcwd(NULL, 0), *word = NULL, *mem = NULL;
	wchar_t *wide = NULL;
	size_t ml = 0;
	bad |= (!mine(path) || strcmp(path, "/")) << 4;
	bad |= (!mine(dir) || dir[0] != '/') << 5;
	bad |= (sscanf("one two", "%ms %mls", &word, &wide) != 2 || !mine(word) || strcmp(word, "one") || !mine(wide) || wcscmp(wide, L"two")) << 6;
	f = open_memstream(&mem, &ml);
	bad |= (!f || fprintf(f, "%05d", 7) != 5 || fclose(f) || ml != 5 || !mine(mem) || strcmp(mem, "00007")) << 7;
	free(path);
	free(dir);
	free(word);
	free(wide);
	free(mem);
	free(a);
	free(b);
	free(line);
	bad |= (g_frees < 8) << 3;
	printf(bad ? "ownmalloc: failed (%x)\n" : "ownmalloc: ok\n", bad);
	return bad;
}
