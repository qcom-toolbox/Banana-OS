/* SPDX-License-Identifier: BSD-2-Clause */
/* Functions of POSIX and its XSI option that mlibc has not: message catalogues
 * (<nl_types.h>), the older names for signal masks, fmtmsg, getdate, ulimit,
 * crypt, open_wmemstream and a few of a line. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <fmtmsg.h>
#include <limits.h>
#include <locale.h>
#include <nl_types.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <ulimit.h>
#include <unistd.h>
#include <wchar.h>

/* ── message catalogues: gencat's files (apps/gencat), NetBSD's format ──
 * all numbers big-endian: a header of five (magic, sets, bytes after it, where
 * the messages' list and the text are), the sets (number, messages, first),
 * the messages (number, length, where) */
#define CAT_MAGIC 0xff88ff89u
struct cat { const unsigned char *m; size_t n; };
static uint32_t be(const unsigned char *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static nl_catd cat_file(const char *path) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat st;
	if (fd < 0)
		return (nl_catd)-1;
	struct cat *c = NULL;
	unsigned char *m = MAP_FAILED;
	if (fstat(fd, &st) == 0 && st.st_size >= 20)
		m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (m == MAP_FAILED) {
		errno = ENOENT;
		return (nl_catd)-1;
	}
	if (be(m) != CAT_MAGIC || be(m + 8) + 20ull != (unsigned long long)st.st_size || !(c = malloc(sizeof(*c)))) {
		munmap(m, (size_t)st.st_size);
		errno = c ? ENOMEM : ENOENT;
		return (nl_catd)-1;
	}
	*c = (struct cat){ m, (size_t)st.st_size };
	return (nl_catd)c;
}

nl_catd catopen(const char *name, int how) {
	if (strchr(name, '/'))
		return cat_file(name);
	const char *lang = how == NL_CAT_LOCALE ? setlocale(LC_MESSAGES, NULL) : getenv("LANG");
	const char *paths = geteuid() != getuid() || getegid() != getgid() ? NULL : getenv("NLSPATH");
	if (!lang || !*lang || strchr(lang, '/'))
		lang = "C";
	if (!paths || !*paths)
		paths = "/usr/share/nls/%L/%N.cat:/usr/share/nls/%l/%N.cat:/usr/share/nls/%N/%L";
	size_t l = strcspn(lang, "_.@"), t = lang[l] == '_' ? 1 + strcspn(lang + l + 1, ".@") : 0;
	const char *code = strchr(lang, '.');
	for (const char *p = paths; *p; p += *p == ':') {
		char f[PATH_MAX];
		size_t n = 0;
		for (; *p && *p != ':'; p++) {
			const char *v = p;
			size_t k = 1;
			if (*p == '%' && p[1]) {
				p++;
				switch (*p) {
				case 'N': v = name; k = strlen(name); break;
				case 'L': v = lang; k = strlen(lang); break;
				case 'l': v = lang; k = l; break;
				case 't': v = lang + l + 1; k = t ? t - 1 : 0; break;
				case 'c': v = code ? code + 1 : ""; k = strcspn(v, "@"); break;
				default: v = p; k = 1;
				}
			}
			if (n + k >= sizeof(f)) {
				errno = ENAMETOOLONG;
				return (nl_catd)-1;
			}
			memcpy(f + n, v, k);
			n += k;
		}
		f[n] = 0;
		nl_catd c = cat_file(n ? f : name);
		if (c != (nl_catd)-1)
			return c;
	}
	errno = ENOENT;
	return (nl_catd)-1;
}

/* the entry numbered id of n at p (12 bytes each, in order) */
static const unsigned char *cat_find(const struct cat *c, uint64_t at, uint32_t n, uint32_t id) {
	if (at + n * 12ull > c->n)
		return NULL;
	for (uint32_t a = 0; a < n;) {
		uint32_t k = a + (n - a) / 2, v = be(c->m + at + k * 12ull);
		if (v == id)
			return c->m + at + k * 12ull;
		if (v < id) a = k + 1; else n = k;
	}
	return NULL;
}

char *catgets(nl_catd d, int set, int msg, const char *dflt) {
	const struct cat *c = (const struct cat *)d;
	if (d == (nl_catd)-1 || !d) {
		errno = EBADF;
		return (char *)dflt;
	}
	const unsigned char *s = cat_find(c, 20, be(c->m + 4), (uint32_t)set), *m = NULL;
	if (s)
		m = cat_find(c, 20ull + be(c->m + 12) + be(s + 8) * 12ull, be(s + 4), (uint32_t)msg);
	uint64_t at = m ? 20ull + be(c->m + 16) + be(m + 8) : 0;
	if (!m || at + be(m + 4) > c->n || !be(m + 4) || c->m[at + be(m + 4) - 1]) {
		errno = ENOMSG;
		return (char *)dflt;
	}
	return (char *)c->m + at;
}

int catclose(nl_catd d) {
	struct cat *c = (struct cat *)d;
	if (d == (nl_catd)-1 || !d) {
		errno = EBADF;
		return -1;
	}
	munmap((void *)c->m, c->n);
	free(c);
	return 0;
}

/* ── signals, the way before sigaction ── */

static int one(int how, int sig) {
	sigset_t s;
	sigemptyset(&s);
	return sigaddset(&s, sig) < 0 ? -1 : sigprocmask(how, &s, NULL);
}
int sighold(int sig) { return one(SIG_BLOCK, sig); }
int sigrelse(int sig) { return one(SIG_UNBLOCK, sig); }
int sigignore(int sig) {
	struct sigaction a = { .sa_handler = SIG_IGN };
	return sigaction(sig, &a, NULL);
}
int sigpause(int sig) {
	sigset_t s;
	sigprocmask(SIG_SETMASK, NULL, &s);
	return sigdelset(&s, sig) < 0 ? -1 : sigsuspend(&s);
}
void (*sigset(int sig, void (*fn)(int)))(int) {
	struct sigaction a = { .sa_handler = fn }, was;
	sigset_t s, old;
	sigemptyset(&s);
	if (sigaddset(&s, sig) < 0)
		return SIG_ERR;
	if (sigaction(sig, fn == SIG_HOLD ? NULL : &a, &was) < 0
			|| sigprocmask(fn == SIG_HOLD ? SIG_BLOCK : SIG_UNBLOCK, &s, &old) < 0)
		return SIG_ERR;
	return sigismember(&old, sig) ? SIG_HOLD : was.sa_handler;
}

/* ── fmtmsg ── */

int fmtmsg(long class, const char *label, int severity, const char *text, const char *action, const char *tag) {
	static const char *const sev[] = { "", "HALT: ", "ERROR: ", "WARNING: ", "INFO: " };
	if (label) {
		const char *c = strchr(label, ':');
		if (!c || c - label > 10 || strlen(c + 1) > 14)
			return MM_NOTOK;
	}
	if (severity < 0 || severity > 4)
		return MM_NOTOK;
	int bad = 0;
	const char *verb = getenv("MSGVERB");
	unsigned show = 0;
	for (const char *v = verb; v && *v; v += strcspn(v, ":"), v += *v == ':') {
		static const char *const word[] = { "label", "severity", "text", "action", "tag" };
		size_t n = strcspn(v, ":");
		int k = 0;
		while (k < 5 && (strlen(word[k]) != n || memcmp(word[k], v, n)))
			k++;
		if (k == 5) {
			show = 31;
			break;
		}
		show |= 1u << k;
	}
	if (!show)
		show = 31;
	const char *const part[] = { label, severity ? sev[severity] : NULL, text, action, tag };
	for (int to = 0; to < 2; to++) {
		if (!(class & (to ? MM_CONSOLE : MM_PRINT)))
			continue;
		const char *p[5];
		for (int k = 0; k < 5; k++)
			p[k] = (to || (show >> k & 1)) ? part[k] : NULL;
		int fd = to ? open("/dev/console", O_WRONLY | O_CLOEXEC | O_NOCTTY) : 2;
		if (fd < 0 || dprintf(fd, "%s%s%s%s%s%s%s%s\n", p[0] ? p[0] : "", p[0] && (p[1] || p[2]) ? ": " : "",
				p[1] ? p[1] : "", p[2] ? p[2] : "", p[3] || p[4] ? "\nTO FIX: " : "", p[3] ? p[3] : "",
				p[4] ? "  " : "", p[4] ? p[4] : "") < 0)
			bad |= to ? MM_NOCON : MM_NOMSG;
		if (to && fd >= 0)
			close(fd);
	}
	return bad == (MM_NOCON | MM_NOMSG) ? MM_NOTOK : bad;
}

/* ── getdate: the forms are in the file $DATEMSK names ── */

int getdate_err;

struct tm *getdate(const char *s) {
	static struct tm t;
	const char *mask = getenv("DATEMSK");
	struct stat st;
	getdate_err = 1;
	if (!mask || !*mask)
		return NULL;
	getdate_err = 2;
	FILE *f = fopen(mask, "re");
	if (!f)
		return NULL;
	if (fstat(fileno(f), &st) < 0 || !S_ISREG(st.st_mode)) {
		getdate_err = fstat(fileno(f), &st) < 0 ? 3 : 4;
		fclose(f);
		return NULL;
	}
	char line[256];
	const char *end = NULL;
	enum { NONE = INT_MIN };
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		if (!*line)
			continue;
		t = (struct tm){ .tm_sec = NONE, .tm_min = NONE, .tm_hour = NONE, .tm_mday = NONE, .tm_mon = NONE, .tm_year = NONE, .tm_wday = NONE, .tm_yday = NONE, .tm_isdst = -1 };
		end = strptime(s, line, &t);
		while (end && (*end == ' ' || *end == '\t' || *end == '\n'))
			end++;
		if (end && !*end)
			break;
		end = NULL;
	}
	int io = ferror(f);
	fclose(f);
	getdate_err = io ? 5 : 7;
	if (!end)
		return NULL;
	time_t now = time(NULL);
	struct tm n;
	localtime_r(&now, &n);
	int day = t.tm_mday != NONE, mon = t.tm_mon != NONE, year = t.tm_year != NONE, wday = t.tm_wday, hours = t.tm_hour != NONE;
	if (!hours && t.tm_min == NONE && t.tm_sec == NONE) {
		t.tm_hour = n.tm_hour; t.tm_min = n.tm_min; t.tm_sec = n.tm_sec;
	}
	if (t.tm_hour == NONE) t.tm_hour = 0;
	if (t.tm_min == NONE) t.tm_min = 0;
	if (t.tm_sec == NONE) t.tm_sec = 0;
	/* (what is missing: the next time it is that hour, weekday or month) */
	int early = t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec < n.tm_hour * 3600 + n.tm_min * 60 + n.tm_sec;
	if (!year) t.tm_year = n.tm_year + (mon && (t.tm_mon < n.tm_mon));
	if (!mon) t.tm_mon = year && !day ? 0 : n.tm_mon;
	if (!day) t.tm_mday = mon || year ? 1 : n.tm_mday;
	if (wday != NONE && !day && !mon && !year)
		t.tm_mday += (wday - n.tm_wday + 7) % 7;
	else if (wday != NONE && !day) {
		struct tm first = t;
		first.tm_isdst = -1;
		mktime(&first);
		t.tm_mday += (wday - first.tm_wday + 7) % 7;
	} else if (wday == NONE && !day && !mon && !year && hours && early)
		t.tm_mday++;
	int want = t.tm_mday;
	int asked = day;
	t.tm_wday = t.tm_yday = 0;
	getdate_err = 8;
	if (mktime(&t) == (time_t)-1 || (asked && t.tm_mday != want))
		return NULL;
	getdate_err = 0;
	return &t;
}

/* ── limits, clocks, scheduling ── */

long ulimit(int cmd, ...) {
	struct rlimit r;
	if (getrlimit(cmd == __UL_GETOPENMAX ? RLIMIT_NOFILE : RLIMIT_FSIZE, &r) < 0)
		return -1;
	if (cmd == UL_SETFSIZE) {
		va_list ap;
		va_start(ap, cmd);
		long v = va_arg(ap, long);
		va_end(ap);
		r.rlim_cur = v < 0 || v > LONG_MAX / 512 ? RLIM_INFINITY : (rlim_t)v * 512;
		if (r.rlim_cur > r.rlim_max && geteuid()) {
			errno = EPERM;
			return -1;
		}
		r.rlim_max = r.rlim_cur;
		if (setrlimit(RLIMIT_FSIZE, &r) < 0)
			return -1;
	} else if (cmd == __UL_GETOPENMAX) {
		return (long)r.rlim_cur;
	} else if (cmd != UL_GETFSIZE) {
		errno = EINVAL;
		return -1;
	}
	return r.rlim_cur == RLIM_INFINITY || r.rlim_cur / 512 > LONG_MAX ? LONG_MAX : (long)(r.rlim_cur / 512);
}

int timespec_getres(struct timespec *t, int base) {
	int c = base == TIME_UTC ? CLOCK_REALTIME : -1;
	return c < 0 || (t && clock_getres(c, t) < 0) ? 0 : base;
}

/* (a turn is 10 ms at the usual priority: kernel/task.c) */
int sched_rr_get_interval(pid_t pid, struct timespec *t) {
	if (pid < 0 || (pid && kill(pid, 0) < 0 && errno == ESRCH)) {
		errno = pid < 0 ? EINVAL : ESRCH;
		return -1;
	}
	if (!t) {
		errno = EFAULT;
		return -1;
	}
	*t = (struct timespec){ 0, 10000000 };
	return 0;
}

int pthread_setschedprio(pthread_t th, int prio) {
	int policy;
	struct sched_param p;
	int e = pthread_getschedparam(th, &policy, &p);
	if (e)
		return e;
	p.sched_priority = prio;
	return pthread_setschedparam(th, policy, &p);
}

/* (no mutex has a priority of its own: real-time priorities are an option) */
int pthread_mutex_getprioceiling(const pthread_mutex_t *restrict m, int *restrict prio) { (void)m; (void)prio; return EINVAL; }
int pthread_mutex_setprioceiling(pthread_mutex_t *restrict m, int prio, int *restrict old) { (void)m; (void)prio; (void)old; return EINVAL; }

/* ── a stream that writes wide characters to memory ── */

struct wmem { wchar_t **buf; size_t *size, len, cap, at; wchar_t *b; mbstate_t st; };

static int wmem_room(struct wmem *w, size_t n) {
	if (n < w->cap)
		return 0;
	size_t cap = n + n / 2 + 32;
	wchar_t *b = realloc(w->b, cap * sizeof(wchar_t));
	if (!b)
		return -1;
	wmemset(b + w->cap, 0, cap - w->cap);
	*w->buf = w->b = b;
	w->cap = cap;
	return 0;
}
static ssize_t wmem_write(void *c, const char *p, size_t n) {
	struct wmem *w = c;
	size_t left = n;
	while (left) {
		wchar_t ch;
		size_t k = mbrtowc(&ch, p, left, &w->st);
		if (k == (size_t)-2)
			break;
		if (k == (size_t)-1 || wmem_room(w, w->at + 2) < 0)
			return left == n ? 0 : (ssize_t)(n - left);
		if (!k)
			k = 1;
		w->b[w->at++] = ch;
		if (w->at > w->len)
			w->b[w->len = w->at] = 0;
		p += k;
		left -= k;
	}
	*w->size = w->at < w->len ? w->at : w->len;
	return (ssize_t)n;
}
static int wmem_seek(void *c, off_t *off, int how) {
	struct wmem *w = c;
	off_t to = *off + (how == SEEK_SET ? 0 : how == SEEK_CUR ? (off_t)w->at : (off_t)w->len);
	if (to < 0 || to > INT_MAX / 8 || wmem_room(w, (size_t)to + 1) < 0) {
		errno = EINVAL;
		return -1;
	}
	memset(&w->st, 0, sizeof(w->st));
	w->at = (size_t)to;
	*w->size = w->at < w->len ? w->at : w->len;
	*off = to;
	return 0;
}
static int wmem_close(void *c) { free(c); return 0; }

FILE *open_wmemstream(wchar_t **buf, size_t *size) {
	struct wmem *w = calloc(1, sizeof(*w));
	if (!w)
		return NULL;
	w->buf = buf;
	w->size = size;
	*size = 0;
	if (wmem_room(w, 1) < 0) {
		free(w);
		return NULL;
	}
	FILE *f = fopencookie(w, "w", (cookie_io_functions_t){ .write = wmem_write, .seek = wmem_seek, .close = wmem_close });
	if (!f) {
		free(w->b);
		free(w);
	}
	return f;
}
