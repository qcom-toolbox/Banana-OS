/* SPDX-License-Identifier: MIT */
/* What the SDK's banana.c takes from the SDK's own C library (sdk/lib),
 * done on mlibc - built into libbanana.a with it (ports/mlibc/build.sh). */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* banana_sleep, banana_key...: what printf buffered goes out first */
void __stdio_flush_all(void) { fflush(NULL); }

/* banana_thread() / banana_join(): a thread whose function returns an int,
 * known by a small number */
#define RAW_MAX 256
struct raw { int (*fn)(void *); void *arg; };
static pthread_t g_raw[RAW_MAX];
static unsigned char g_used[RAW_MAX];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static void *raw_start(void *p) {
	struct raw r = *(struct raw *)p;
	free(p);
	return (void *)(intptr_t)r.fn(r.arg);
}

int __pthread_raw_create(int (*fn)(void *), void *arg) {
	struct raw *r = malloc(sizeof *r);
	if (!r) return -1;
	r->fn = fn;
	r->arg = arg;
	pthread_mutex_lock(&g_lock);
	int id = -1;
	for (int i = 1; i < RAW_MAX; i++)
		if (!g_used[i]) { id = i; g_used[i] = 1; break; }
	pthread_mutex_unlock(&g_lock);
	if (id < 0 || pthread_create(&g_raw[id], NULL, raw_start, r) != 0) {
		free(r);
		if (id > 0) g_used[id] = 0;
		return -1;
	}
	return id;
}

int __pthread_raw_join(int id) {
	if (id <= 0 || id >= RAW_MAX || !g_used[id]) return -1;
	void *ret = NULL;
	pthread_join(g_raw[id], &ret);
	pthread_mutex_lock(&g_lock);
	g_used[id] = 0;
	pthread_mutex_unlock(&g_lock);
	return (int)(intptr_t)ret;
}

/* the SDK's systest asks whose heap malloc uses: the app's own here */
int __malloc_heap(void) { return 1; }
