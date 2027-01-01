/* SPDX-License-Identifier: BSD-2-Clause */
/* <ndbm.h>: a small database, one datum for each key. NAME.pag holds the
 * records one after another - the key's length, the datum's (-1: this one is
 * deleted), the two - and an index of them is made in memory as it is opened;
 * NAME.dir is there because POSIX says there are two files. What was replaced
 * is left out once it is more than half of the file. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <ndbm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAGIC "BananaDB1\n"
#define HEAD  16                            /* the magic, and nothing yet */
#define MOST  (1u << 30)

struct rec { uint32_t hash, klen, dlen; int64_t at; int next; };    /* at: the key's place in the file */
struct __dbm {
	int fd, dir, error, readonly;
	struct rec *r;
	int n, cap, *head, heads, step;
	int64_t end, waste;
	char *buf;
	size_t room;
};

static uint32_t hash(const char *p, size_t n) {
	uint32_t h = 2166136261u;
	while (n--)
		h = (h ^ (unsigned char)*p++) * 16777619u;
	return h;
}
static int whole(int fd, void *p, size_t n, int64_t at, int out) {
	while (n) {
		ssize_t k = out ? pwrite(fd, p, n, at) : pread(fd, p, n, at);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0) {
			if (!k)
				errno = EIO;
			return -1;
		}
		p = (char *)p + k;
		n -= (size_t)k;
		at += k;
	}
	return 0;
}
static char *room(DBM *d, size_t n) {
	if (n > d->room || !d->buf) {
		char *b = realloc(d->buf, n + 64);
		if (!b)
			return NULL;
		d->buf = b;
		d->room = n + 64;
	}
	return d->buf;
}
static int grow(DBM *d) {
	int heads = d->heads ? d->heads * 2 : 64;
	int *h = malloc((size_t)heads * sizeof(int));
	if (!h)
		return -1;
	memset(h, -1, (size_t)heads * sizeof(int));
	for (int i = 0; i < d->n; i++)
		if (d->r[i].at) {
			int *at = &h[d->r[i].hash & (uint32_t)(heads - 1)];
			d->r[i].next = *at;
			*at = i;
		}
	free(d->head);
	d->head = h;
	d->heads = heads;
	return 0;
}
/* the record of a key, or -1 */
static int find(DBM *d, const char *key, size_t n, uint32_t h) {
	for (int i = d->heads ? d->head[h & (uint32_t)(d->heads - 1)] : -1; i >= 0; i = d->r[i].next) {
		if (d->r[i].hash != h || d->r[i].klen != n)
			continue;
		char *b = room(d, n + 1);
		if (!b || whole(d->fd, b, n, d->r[i].at, 0) < 0) {
			d->error = 1;
			return -1;
		}
		if (!memcmp(b, key, n))
			return i;
	}
	return -1;
}
static void drop(DBM *d, int i) {
	int *at = &d->head[d->r[i].hash & (uint32_t)(d->heads - 1)];
	while (*at != i)
		at = &d->r[*at].next;
	*at = d->r[i].next;
	d->waste += 8 + d->r[i].klen + d->r[i].dlen;
	d->r[i].at = 0;                         /* (its place in the list stays: dbm_nextkey) */
}
static int insert(DBM *d, uint32_t h, uint32_t klen, uint32_t dlen, int64_t at) {
	if (d->n == d->cap) {
		int cap = d->cap ? d->cap * 2 : 64;
		struct rec *r = realloc(d->r, (size_t)cap * sizeof(*r));
		if (!r)
			return -1;
		d->r = r;
		d->cap = cap;
	}
	if (d->n >= d->heads && grow(d) < 0)
		return -1;
	int *head = &d->head[h & (uint32_t)(d->heads - 1)];
	d->r[d->n] = (struct rec){ h, klen, dlen, at, *head };
	*head = d->n++;
	return 0;
}

void dbm_close(DBM *d) {
	if (!d)
		return;
	close(d->fd);
	close(d->dir);
	free(d->r);
	free(d->head);
	free(d->buf);
	free(d);
}

DBM *dbm_open(const char *name, int flags, mode_t mode) {
	char path[PATH_MAX];
	if (snprintf(path, sizeof(path), "%s.pag", name) >= (int)sizeof(path)) {
		errno = ENAMETOOLONG;
		return NULL;
	}
	if ((flags & O_ACCMODE) == O_WRONLY)    /* (as the standard has it) */
		flags = (flags & ~O_ACCMODE) | O_RDWR;
	DBM *d = calloc(1, sizeof(*d));
	if (!d)
		return NULL;
	d->readonly = (flags & O_ACCMODE) == O_RDONLY;
	d->dir = -1;
	d->fd = open(path, flags | O_CLOEXEC, mode);
	memcpy(path + strlen(path) - 3, "dir", 3);
	if (d->fd >= 0)
		d->dir = open(path, flags | O_CLOEXEC, mode);
	struct stat st;
	if (d->fd < 0 || d->dir < 0 || fstat(d->fd, &st) < 0)
		goto bad;
	char head[HEAD] = MAGIC;
	if (!st.st_size && !d->readonly) {
		if (whole(d->fd, head, HEAD, 0, 1) < 0)
			goto bad;
	} else if (st.st_size) {
		char is[HEAD];
		if (st.st_size < HEAD || whole(d->fd, is, HEAD, 0, 0) < 0 || memcmp(is, head, HEAD)) {
			errno = EINVAL;
			goto bad;
		}
	}
	d->end = HEAD;
	while (d->end + 8 <= st.st_size) {
		uint32_t n[2];
		if (whole(d->fd, n, 8, d->end, 0) < 0)
			goto bad;
		uint32_t dlen = n[1] == ~0u ? 0 : n[1];
		if (n[0] > MOST || dlen > MOST || d->end + 8 + n[0] + (int64_t)dlen > st.st_size)
			break;                      /* (cut short as it was written: not there) */
		char *b = malloc(n[0] + 1u);
		if (!b || whole(d->fd, b, n[0], d->end + 8, 0) < 0) {
			free(b);
			goto bad;
		}
		uint32_t h = hash(b, n[0]);
		int old = find(d, b, n[0], h);
		free(b);
		if (old >= 0)
			drop(d, old);
		if (n[1] == ~0u)
			d->waste += 8 + n[0];
		else if (insert(d, h, n[0], n[1], d->end + 8) < 0)
			goto bad;
		d->end += 8 + n[0] + (int64_t)dlen;
	}
	return d;
bad:;
	int e = errno;
	if (d->fd >= 0) close(d->fd);
	if (d->dir >= 0) close(d->dir);
	free(d->r);
	free(d->head);
	free(d->buf);
	free(d);
	errno = e;
	return NULL;
}

static int by_place(const void *a, const void *b) {
	int64_t x = ((const struct rec *)a)->at, y = ((const struct rec *)b)->at;
	return (x > y) - (x < y);
}

/* the records that count, one after another again */
static int pack(DBM *d) {
	int64_t at = HEAD;
	qsort(d->r, (size_t)d->n, sizeof(*d->r), by_place);
	int n = 0;
	for (int i = 0; i < d->n; i++) {
		struct rec *r = &d->r[i];
		if (!r->at)
			continue;
		size_t len = 8 + (size_t)r->klen + r->dlen;
		if (r->at - 8 != at) {              /* (always towards the front, in the order they are in) */
			char *b = room(d, len);
			if (!b || whole(d->fd, b, len, r->at - 8, 0) < 0 || whole(d->fd, b, len, at, 1) < 0)
				return -1;
			r->at = at + 8;
		}
		at += (int64_t)len;
		d->r[n++] = *r;
	}
	d->n = n;
	d->end = at;
	d->waste = 0;
	memset(d->head, -1, (size_t)d->heads * sizeof(int));
	for (int i = 0; i < n; i++) {
		int *h = &d->head[d->r[i].hash & (uint32_t)(d->heads - 1)];
		d->r[i].next = *h;
		*h = i;
	}
	return ftruncate(d->fd, at);
}

static int put(DBM *d, const char *key, uint32_t klen, const char *data, uint32_t dlen) {
	uint32_t n[2] = { klen, dlen };
	size_t len = dlen == ~0u ? 0 : dlen;
	char *b = malloc(8 + klen + len);       /* (in one write: whole, or not there) */
	if (!b)
		return -1;
	memcpy(b, n, 8);
	memcpy(b + 8, key, klen);
	if (len)
		memcpy(b + 8 + klen, data, len);
	int r = whole(d->fd, b, 8 + klen + len, d->end, 1);
	free(b);
	if (r < 0)
		return -1;
	d->end += 8 + klen + (int64_t)len;
	return 0;
}

static int refuse(DBM *d) {
	if (!d->readonly)
		return 0;
	d->error = 1;
	errno = EPERM;
	return -1;
}

int dbm_store(DBM *d, datum key, datum data, int how) {
	if (refuse(d) < 0)
		return -1;
	if (key.dsize > MOST || data.dsize > MOST) {
		errno = EINVAL;
		d->error = 1;
		return -1;
	}
	uint32_t h = hash(key.dptr, key.dsize);
	int old = find(d, key.dptr, key.dsize, h);
	if (old >= 0 && how == DBM_INSERT)
		return 1;
	int64_t at = d->end + 8;
	if (put(d, key.dptr, (uint32_t)key.dsize, data.dptr, (uint32_t)data.dsize) < 0) {
		d->error = 1;
		return -1;
	}
	if (old >= 0) {                         /* (in the old one's place in the list: a walk goes on) */
		d->waste += 8 + d->r[old].klen + d->r[old].dlen;
		d->r[old].dlen = (uint32_t)data.dsize;
		d->r[old].at = at;
	} else if (insert(d, h, (uint32_t)key.dsize, (uint32_t)data.dsize, at) < 0) {
		d->error = 1;
		return -1;
	}
	return 0;
}

int dbm_delete(DBM *d, datum key) {
	if (refuse(d) < 0)
		return -1;
	int i = find(d, key.dptr, key.dsize, hash(key.dptr, key.dsize));
	if (i < 0) {
		errno = ENOENT;
		return -1;
	}
	if (put(d, key.dptr, (uint32_t)key.dsize, NULL, ~0u) < 0) {
		d->error = 1;
		return -1;
	}
	drop(d, i);
	d->waste += 8 + (int64_t)key.dsize;
	return 0;
}

datum dbm_fetch(DBM *d, datum key) {
	datum r = { NULL, 0 };
	int i = find(d, key.dptr, key.dsize, hash(key.dptr, key.dsize));
	if (i < 0)
		return r;
	char *b = room(d, d->r[i].dlen + 1u);
	if (!b || whole(d->fd, b, d->r[i].dlen, d->r[i].at + d->r[i].klen, 0) < 0) {
		d->error = 1;
		return r;
	}
	r.dptr = b;
	r.dsize = d->r[i].dlen;
	return r;
}

datum dbm_nextkey(DBM *d) {
	datum r = { NULL, 0 };
	while (d->step < d->n && !d->r[d->step].at)
		d->step++;
	if (d->step >= d->n)
		return r;
	struct rec *k = &d->r[d->step++];
	char *b = room(d, k->klen + 1u);
	if (!b || whole(d->fd, b, k->klen, k->at, 0) < 0) {
		d->error = 1;
		return r;
	}
	r.dptr = b;
	r.dsize = k->klen;
	return r;
}
datum dbm_firstkey(DBM *d) {
	d->step = 0;
	if (!d->readonly && d->waste > 65536 && d->waste * 2 > d->end && pack(d) < 0)
		d->error = 1;
	return dbm_nextkey(d);
}

int dbm_error(DBM *d) { return d->error; }
int dbm_clearerr(DBM *d) { return d->error = 0; }
