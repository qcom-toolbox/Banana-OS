/* SPDX-License-Identifier: BSD-2-Clause */
/* confine() (<confine.h>), over the system's call of that name: the paths made
 * one block of texts, those that are not absolute completed */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <banana_api.h>
#include <confine.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern const banana_api_t *__banana;

int confine(unsigned int keep, const char *const *paths) {
	char *b = NULL, *more, full[PATH_MAX];
	size_t n = 0;
	int r = -ENOMEM;
	if (!BANANA_HAS(__banana, confine)) {
		errno = ENOSYS;
		return -1;
	}
	for (; paths && *paths; paths++) {
		const char *p = *paths + (**paths != 0);
		/* ("r.", "w../out": from the folder it is in) */
		if (*p != '/' || strstr(p, "/..")) {
			if (!realpath(p, full)) {
				if (*p == '/' || !getcwd(full, sizeof(full) - 1) || strlen(full) + strlen(p) + 2 > sizeof(full)) {
					r = -errno;
					goto out;
				}
				strcat(strcat(full, "/"), p);
			}
			p = full;
		}
		size_t l = strlen(p);
		if (!(more = realloc(b, n + l + 2))) goto out;
		b = more;
		b[n] = **paths;
		memcpy(b + n + 1, p, l + 1);
		n += l + 2;
	}
	r = __banana->confine(keep, b ? b : "", n);
out:
	free(b);
	if (!r) return 0;
	errno = r < 0 ? -r : EINVAL;
	return -1;
}
