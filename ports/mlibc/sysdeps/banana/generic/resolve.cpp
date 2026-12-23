// SPDX-License-Identifier: MIT
// Names: what getaddrinfo and getnameinfo ask (mlibc.patch: lookup.cpp).
//   - IPv4 addresses: the system's own resolver, with its cache;
//   - IPv6 addresses (AAAA) and names of addresses (PTR): asked here, of the
//     name servers in /etc/resolv.conf, or else /proc/net/pnp (the network's).
// Also the interfaces' addresses (getifaddrs), from /proc/net.
#include "common.hpp"
#include <strings.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <mlibc/all-sysdeps.hpp>

namespace {

constexpr int A_PTR = 12, A_AAAA = 28, MAX_SERVERS = 3, TRY_MS = 2000;

long now_ms() {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

// a small file whole; its length, 0 if there is none
int slurp(const char *path, char *buf, int cap) {
	int fd = open(path, O_RDONLY | O_CLOEXEC), n = 0;
	if (fd < 0)
		return 0;
	while (n < cap - 1) {
		ssize_t k = read(fd, buf + n, cap - 1 - n);
		if (k <= 0)
			break;
		n += k;
	}
	close(fd);
	buf[n] = 0;
	return n;
}

struct Server {
	union { struct sockaddr sa; struct sockaddr_in v4; struct sockaddr_in6 v6; };
	socklen_t len;
};

int servers(Server *out) {
	char text[2048];
	int n = 0;
	for (const char *path : {"/etc/resolv.conf", "/proc/net/pnp"}) {
		if (!slurp(path, text, sizeof(text)))
			continue;
		char *next;
		for (char *l = strtok_r(text, "\n", &next); l && n < MAX_SERVERS; l = strtok_r(nullptr, "\n", &next)) {
			char ip[64];
			if (sscanf(l, " nameserver %63s", ip) != 1)
				continue;
			Server *s = &out[n];
			memset(s, 0, sizeof(*s));
			if (inet_pton(AF_INET, ip, &s->v4.sin_addr) == 1) {
				s->v4.sin_family = AF_INET;
				s->v4.sin_port = htons(53);
				s->len = sizeof(s->v4);
				n++;
			} else if (inet_pton(AF_INET6, ip, &s->v6.sin6_addr) == 1) {
				s->v6.sin6_family = AF_INET6;
				s->v6.sin6_port = htons(53);
				s->len = sizeof(s->v6);
				n++;
			}
		}
		if (n)
			break;
	}
	return n;
}

// the question: a header and the name in labels; its length, 0: not a name
int question(unsigned char *q, const char *name, int type) {
	int n = 12;
	memset(q, 0, 12);
	if (getrandom(q, 2, 0) != 2)                    // (what makes a false answer hard to send)
		q[0] = (unsigned char)now_ms();
	q[2] = 1;                                       // recursion wanted
	q[5] = 1;
	while (*name) {
		const char *dot = strchrnul(name, '.');
		int l = (int)(dot - name);
		if (l < 1 || l > 63 || n + l > 12 + 253)
			return 0;
		q[n++] = (unsigned char)l;
		memcpy(q + n, name, l);
		n += l;
		name = *dot ? dot + 1 : dot;
	}
	if (n == 12)
		return 0;
	q[n++] = 0;
	q[n++] = (unsigned char)(type >> 8);
	q[n++] = (unsigned char)type;
	q[n++] = 0;
	q[n++] = 1;
	return n;
}

// is r the answer to q (the same number and question)?
bool answers(const unsigned char *q, int ql, const unsigned char *r, int rl) {
	return rl >= ql && r[0] == q[0] && r[1] == q[1] && (r[2] & 0x80) && r[4] == 0 && r[5] == 1 &&
	       !strncasecmp((const char *)q + 12, (const char *)r + 12, strlen((const char *)q + 12)) &&
	       !memcmp(q + ql - 4, r + ql - 4, 4);
}

bool wait_for(int fd, short what, long until) {
	for (;;) {
		long left = until - now_ms();
		struct pollfd p = {fd, what, 0};
		int k = left > 0 ? poll(&p, 1, (int)left) : 0;
		if (k > 0)
			return true;
		if (k == 0 || errno != EINTR)
			return false;
	}
}

// over TCP, for an answer too long for a datagram
int ask_tcp(const Server &s, const unsigned char *q, int ql, unsigned char *r, int cap) {
	int fd = socket(s.sa.sa_family, SOCK_STREAM | SOCK_CLOEXEC, 0), got = 0;
	if (fd < 0)
		return -1;
	struct timeval tv = {3, 0};
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	unsigned char m[2 + 300] = {(unsigned char)(ql >> 8), (unsigned char)ql};
	memcpy(m + 2, q, ql);
	long until = now_ms() + 5000;
	int want = 2;
	unsigned char head[2];
	if (connect(fd, &s.sa, s.len) == 0 && send(fd, m, 2 + ql, MSG_NOSIGNAL) == 2 + ql) {
		while (got < want && wait_for(fd, POLLIN, until)) {
			ssize_t k = got < 2 ? recv(fd, head + got, 2 - got, 0) : recv(fd, r + got - 2, want - got, 0);
			if (k <= 0)
				break;
			got += (int)k;
			if (got == 2)
				want = 2 + (head[0] << 8 | head[1]);
			if (want > 2 + cap)
				want = 2 + cap;
		}
	}
	close(fd);
	return got > 2 && got == want && answers(q, ql, r, got - 2) ? got - 2 : -1;
}

// the answer to a question, from the first server that gives one; -1: none
int ask(const char *name, int type, unsigned char *r, int cap, int tries) {
	Server s[MAX_SERVERS];
	unsigned char q[300];
	int ns = servers(s), ql = question(q, name, type);
	if (!ns || !ql)
		return -1;
	for (int t = 0; t < tries * ns; t++) {
		const Server &to = s[t % ns];
		int fd = socket(to.sa.sa_family, SOCK_DGRAM | SOCK_CLOEXEC, 0), n = -1;
		if (fd < 0)
			continue;
		long until = now_ms() + TRY_MS;
		if (connect(fd, &to.sa, to.len) == 0 && send(fd, q, ql, 0) == ql)
			while (wait_for(fd, POLLIN, until)) {
				int k = (int)recv(fd, r, cap, 0);
				if (k < 0)
					break;
				if (answers(q, ql, r, k)) {
					n = k;
					break;
				}
			}
		close(fd);
		if (n < 0)
			continue;
		if (r[2] & 2) {                             // cut short: again, over TCP
			int k = ask_tcp(to, q, ql, r, cap);
			if (k > 0)
				n = k;
		}
		if ((r[3] & 15) == 0 || (r[3] & 15) == 3)   // an answer, or "no such name"; else the next server
			return n;
	}
	return -1;
}

// past a name in a message (at o); its text to out, if wanted. The end, -1: broken
int name_at(const unsigned char *r, int n, int o, char *out, int cap) {
	int end = -1, at = 0, hops = 0;
	while (o < n) {
		int l = r[o];
		if (l >= 0xC0) {                            // the rest is elsewhere
			if (o + 1 >= n || ++hops > 20)
				return -1;
			if (end < 0)
				end = o + 2;
			o = (l & 0x3F) << 8 | r[o + 1];
			continue;
		}
		if (l > 63 || o + 1 + l > n)
			return -1;
		if (!l) {
			if (out && cap)
				out[at < cap ? at : cap - 1] = 0;
			return end < 0 ? o + 1 : end;
		}
		if (out) {
			if (at + l + 2 > cap)
				return -1;
			if (at)
				out[at++] = '.';
			for (int i = 1; i <= l; i++) {          // (what a host's name may have; nothing for a terminal to obey)
				unsigned char c = r[o + i];
				if (!isalnum(c) && c != '-' && c != '_')
					return -1;
				out[at++] = (char)c;
			}
		}
		o += 1 + l;
	}
	return -1;
}

// calls f(data's place, its length) for each record of that type
template <typename F>
void each(const unsigned char *r, int n, int type, F f) {
	int o = name_at(r, n, 12, nullptr, 0);
	if (o < 0)
		return;
	o += 4;
	for (int k = r[6] << 8 | r[7]; k > 0; k--) {
		o = name_at(r, n, o, nullptr, 0);
		if (o < 0 || o + 10 > n)
			return;
		int t = r[o] << 8 | r[o + 1], c = r[o + 2] << 8 | r[o + 3], l = r[o + 8] << 8 | r[o + 9];
		o += 10;
		if (o + l > n)
			return;
		if (t == type && c == 1)
			f(o, l);
		o += l;
	}
}

// this machine's IPv6 addresses (/proc/net/if_inet6, as Linux writes it)
struct Own6 { unsigned char ip[16]; int index, plen, scope; };
int own6(Own6 *out, int max) {
	char text[1024];
	int n = 0;
	slurp("/proc/net/if_inet6", text, sizeof(text));
	char *next;
	for (char *l = strtok_r(text, "\n", &next); l && n < max; l = strtok_r(nullptr, "\n", &next)) {
		if (strlen(l) < 44)
			continue;
		Own6 *a = &out[n];
		bool ok = true;
		for (int i = 0; i < 16; i++) {
			unsigned v = 0;
			ok = ok && sscanf(l + 2 * i, "%2x", &v) == 1;
			a->ip[i] = (unsigned char)v;
		}
		unsigned x, p, s;
		if (ok && sscanf(l + 32, " %x %x %x", &x, &p, &s) == 3) {
			a->index = (int)x;
			a->plen = (int)p;
			a->scope = (int)s;
			n++;
		}
	}
	return n;
}

// 0: no IPv6 address that reaches further than this link; 1: one of a
// private network; 2: one of the internet's (IPv6 first, then: RFC 6724)
int reach6() {
	Own6 a[6];
	int n = own6(a, 6), best = 0;
	for (int i = 0; i < n; i++) {
		if (a[i].scope == 0x10 || a[i].scope == 0x20)
			continue;
		int r = (a[i].ip[0] & 0xE0) == 0x20 ? 2 : 1;
		if (r > best)
			best = r;
	}
	return best;
}

bool is_this(const char *name) { return !strcasecmp(name, "localhost") || !strcasecmp(name, "localhost.localdomain"); }

} // namespace

// a name's IPv6 addresses: how many. any: IPv4 ones are wanted as well (then
// only where IPv6 leads somewhere, and a silent server is asked once).
// *first: these go before IPv4's
extern "C" int __banana_resolve6(const char *name, unsigned char (*ip)[16], int max, int any, int *first) {
	Own6 own;
	*first = 0;
	if (!own6(&own, 1))                             // (IPv6 is off)
		return 0;
	if (is_this(name) || !strcasecmp(name, "ip6-localhost")) {
		memset(ip[0], 0, 16);
		ip[0][15] = 1;
		return 1;
	}
	int reach = reach6();
	if (any && !reach)
		return 0;
	*first = reach == 2;
	int n = 0;
	unsigned char *r = (unsigned char *)malloc(4096);
	if (!r)
		return 0;
	int len = ask(name, A_AAAA, r, 4096, any ? 1 : 2);
	if (len > 0)
		each(r, len, A_AAAA, [&](int o, int l) {
			if (l == 16 && n < max)
				memcpy(ip[n++], r + o, 16);
		});
	free(r);
	return n;
}

// an address's name: 1, or 0 when it has none
extern "C" int __banana_name_of(int family, const unsigned char *a, char *name, size_t cap) {
	static const unsigned char SELF6[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
	static const unsigned char MAPPED[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
	if (family == AF_INET6 && !memcmp(a, MAPPED, 12)) {
		family = AF_INET;
		a += 12;
	}
	if (family == AF_INET ? a[0] == 127 : !memcmp(a, SELF6, 16)) {
		if (cap < 10)
			return 0;
		strcpy(name, "localhost");
		return 1;
	}
	char q[80];
	if (family == AF_INET) {
		if (!a[0] || a[0] >= 224)
			return 0;
		snprintf(q, sizeof(q), "%d.%d.%d.%d.in-addr.arpa", a[3], a[2], a[1], a[0]);
	} else {
		if (a[0] == 0xFF || (a[0] == 0xFE && (a[1] & 0xC0) == 0x80))
			return 0;                               // (a group's, a link's own: no server knows them)
		for (int i = 0; i < 16; i++)
			snprintf(q + 4 * i, 5, "%x.%x.", a[15 - i] & 15, a[15 - i] >> 4);
		strcpy(q + 64, "ip6.arpa");
	}
	unsigned char *r = (unsigned char *)malloc(4096);
	if (!r)
		return 0;
	int found = 0, len = ask(q, A_PTR, r, 4096, 2);
	if (len > 0)
		each(r, len, A_PTR, [&](int o, int) {
			if (!found && name_at(r, len, o, name, (int)cap) > 0 && name[0])
				found = 1;
		});
	free(r);
	return found;
}

namespace mlibc {

// which of IPv4 and IPv6 this machine uses (AI_ADDRCONFIG)
int Sysdeps<InetConfigured>::operator()(bool *ipv4, bool *ipv6) {
	Own6 own;
	*ipv4 = true;
	*ipv6 = own6(&own, 1) > 0;
	return 0;
}

// the interfaces' addresses: the loopback's, the network card's (IPv4 from
// /proc/net/route's own network and the address a socket gets; IPv6's) -
// kept here, a list a thread, so freeifaddrs has nothing to free
int Sysdeps<Getifaddrs>::operator()(struct ifaddrs **out) {
	constexpr int MAX = 8;
	struct Entry {
		struct ifaddrs i;
		char name[16];
		union { struct sockaddr sa; struct sockaddr_in v4; struct sockaddr_in6 v6; } addr, mask, brd;
	};
	static thread_local Entry e[MAX];
	int n = 0;
	auto add = [&](const char *name, int family) -> Entry * {
		Entry *x = &e[n++];
		memset(x, 0, sizeof(*x));
		strlcpy(x->name, name, sizeof(x->name));
		x->i.ifa_name = x->name;
		x->i.ifa_flags = IFF_UP | IFF_RUNNING | (strcmp(name, "lo") ? IFF_BROADCAST | IFF_MULTICAST : IFF_LOOPBACK);
		x->addr.sa.sa_family = x->mask.sa.sa_family = (sa_family_t)family;
		x->i.ifa_addr = &x->addr.sa;
		x->i.ifa_netmask = &x->mask.sa;
		return x;
	};
	Entry *lo = add("lo", AF_INET);
	lo->addr.v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	lo->mask.v4.sin_addr.s_addr = htonl(0xFF000000u);
	// "eth0  00000A0A(network)  00000000(gateway)  0001  0 0 0  mask  ..." and our address in it
	char text[1024], card[16] = "eth0", *next;
	slurp("/proc/net/route", text, sizeof(text));
	for (char *l = strtok_r(text, "\n", &next); l; l = strtok_r(nullptr, "\n", &next)) {
		unsigned net, gw, flags, mask;
		char name[16];
		if (sscanf(l, "%15s %x %x %x %*d %*d %*d %x", name, &net, &gw, &flags, &mask) != 5 || gw || !mask)
			continue;
		strlcpy(card, name, sizeof(card));
		int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
		struct sockaddr_in to = {}, me = {};
		socklen_t len = sizeof(me);
		to.sin_family = AF_INET;
		to.sin_port = htons(9);
		to.sin_addr.s_addr = net | htonl(1);        // (nothing is sent)
		if (fd >= 0 && connect(fd, (struct sockaddr *)&to, sizeof(to)) == 0 && getsockname(fd, (struct sockaddr *)&me, &len) == 0 &&
		    (me.sin_addr.s_addr & mask) == net) {
			Entry *x = add(name, AF_INET);
			x->addr.v4.sin_addr = me.sin_addr;
			x->mask.v4.sin_addr.s_addr = mask;
			x->brd.v4.sin_family = AF_INET;
			x->brd.v4.sin_addr.s_addr = me.sin_addr.s_addr | ~mask;
			x->i.ifa_broadaddr = &x->brd.sa;
		}
		if (fd >= 0)
			close(fd);
		break;
	}
	Own6 own[4];
	int k = own6(own, 4);
	for (int i = 0; i < k && n < MAX; i++) {
		Entry *x = add(own[i].index == 1 ? "lo" : card, AF_INET6);
		memcpy(&x->addr.v6.sin6_addr, own[i].ip, 16);
		if (own[i].scope == 0x20)
			x->addr.v6.sin6_scope_id = (uint32_t)own[i].index;
		for (int b = 0; b < 16; b++) {
			int left = own[i].plen - 8 * b;
			x->mask.v6.sin6_addr.s6_addr[b] = (unsigned char)(left >= 8 ? 0xFF : left <= 0 ? 0 : 0xFF << (8 - left));
		}
	}
	for (int i = 0; i + 1 < n; i++)
		e[i].i.ifa_next = &e[i + 1].i;
	*out = &e[0].i;
	return 0;
}

} // namespace mlibc

// for res_query (mlibc.patch: resolv.cpp): the whole answer
int __banana_res_query(const char *name, int type, unsigned char *answer, int cap) {
	return ask(name, type, answer, cap, 2);
}
