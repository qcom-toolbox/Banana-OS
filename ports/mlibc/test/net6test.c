/* SPDX-License-Identifier: GPL-3.0-or-later */
/* IPv6 sockets and names (kernel/usock.c, sysdeps/banana/generic/resolve.cpp).
 * net6test        with IPv6 on: every check
 * net6test off    with IPv6 off: AF_INET6 is refused, IPv4 as always
 * net6test ask NAME | name ADDRESS     what getaddrinfo, getnameinfo say */
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int bad, good;
static void check(const char *what, int ok) {
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (ok) good++;
	else bad++;
}

static const char *text(const struct sockaddr_in6 *a) {
	static char t[4][80];
	static int k;
	char ip[INET6_ADDRSTRLEN];
	inet_ntop(AF_INET6, &a->sin6_addr, ip, sizeof(ip));
	k = (k + 1) & 3;
	snprintf(t[k], sizeof(t[k]), "%s", ip);
	return t[k];
}

static struct sockaddr_in6 at(const char *ip, int port) {
	struct sockaddr_in6 a = { .sin6_family = AF_INET6, .sin6_port = htons(port) };
	inet_pton(AF_INET6, ip, &a.sin6_addr);
	return a;
}
static struct sockaddr_in at4(const char *ip, int port) {
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
	inet_pton(AF_INET, ip, &a.sin_addr);
	return a;
}
#define SA(x) (struct sockaddr *)&(x), sizeof(x)

/* a listener on ip (port 0); its port, 0 if it could not */
static int listener(const char *ip, int only6, int *fd) {
	struct sockaddr_in6 a = at(ip, 0);
	socklen_t len = sizeof(a);
	int one = 1;
	*fd = socket(AF_INET6, SOCK_STREAM, 0);
	if (only6 && setsockopt(*fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one))) return 0;
	if (bind(*fd, SA(a)) || listen(*fd, 4) || getsockname(*fd, (struct sockaddr *)&a, &len)) return 0;
	return ntohs(a.sin6_port);
}

/* an exchange over connected c and its other end s */
static int talk(int c, int s) {
	char b[16] = "";
	if (write(c, "hello", 5) != 5 || read(s, b, sizeof(b)) != 5 || memcmp(b, "hello", 5)) return 0;
	if (write(s, "back", 4) != 4 || read(c, b, sizeof(b)) != 4 || memcmp(b, "back", 4)) return 0;
	return 1;
}

static void tcp(void) {
	int l, port = listener("::1", 0, &l), c, s;
	struct sockaddr_in6 to = at("::1", port), a;
	socklen_t len = sizeof(a);
	check("listen on ::1", port > 0);
	c = socket(AF_INET6, SOCK_STREAM, 0);
	check("connect to ::1", connect(c, SA(to)) == 0);
	s = accept(l, (struct sockaddr *)&a, &len);
	check("accept: from ::1", s >= 0 && len == sizeof(a) && !strcmp(text(&a), "::1"));
	check("both ways", talk(c, s));
	len = sizeof(a);
	check("getpeername", !getpeername(c, (struct sockaddr *)&a, &len) && !strcmp(text(&a), "::1") && ntohs(a.sin6_port) == port);
	len = sizeof(a);
	check("getsockname", !getsockname(c, (struct sockaddr *)&a, &len) && !strcmp(text(&a), "::1") && a.sin6_port);
	/* 1 MB, as it comes (more than any queue) */
	if (!fork()) {
		static char b[65536];
		close(s);
		for (int i = 0; i < 16; i++) {
			memset(b, i, sizeof(b));
			for (size_t k = 0; k < sizeof(b); ) {
				ssize_t w = write(c, b + k, sizeof(b) - k);
				if (w <= 0) _exit(1);
				k += (size_t)w;
			}
		}
		_exit(0);
	}
	close(c);
	static char b[65536];
	long got = 0, wrong = 0, t0 = time(NULL);
	for (ssize_t n; (n = read(s, b, sizeof(b))) > 0; got += n)
		for (ssize_t k = 0; k < n; k++) wrong += b[k] != (char)((got + k) >> 16);
	check("1 MB arrives whole", got == 1 << 20 && !wrong);
	check("  and soon", time(NULL) - t0 < 5);
	close(s);
	close(l);
	c = socket(AF_INET6, SOCK_STREAM, 0);
	check("nobody listens: ECONNREFUSED", connect(c, SA(to)) == -1 && errno == ECONNREFUSED);
	close(c);
}

static void both(void) {
	int l, port = listener("::", 0, &l), c, s;
	struct sockaddr_in to4 = at4("127.0.0.1", port);
	struct sockaddr_in6 to6 = at("::1", port), m = at("::ffff:127.0.0.1", port), any = at("::", port), a;
	socklen_t len = sizeof(a);
	c = socket(AF_INET, SOCK_STREAM, 0);
	check(":: takes IPv4 too", connect(c, SA(to4)) == 0 && (s = accept(l, (struct sockaddr *)&a, &len)) >= 0);
	check("  as ::ffff:127.0.0.1", !strcmp(text(&a), "::ffff:127.0.0.1") && talk(c, s));
	close(c), close(s);
	c = socket(AF_INET6, SOCK_STREAM, 0);
	struct pollfd p = { l, POLLIN, 0 };
	check("  and IPv6", connect(c, SA(to6)) == 0 && poll(&p, 1, 1000) == 1 && (s = accept(l, NULL, NULL)) >= 0 && talk(c, s));
	close(c), close(s);
	c = socket(AF_INET6, SOCK_STREAM, 0);
	check("connect to ::ffff:127.0.0.1", connect(c, SA(m)) == 0 && (s = accept(l, NULL, NULL)) >= 0 && talk(c, s));
	close(c), close(s);
	c = socket(AF_INET6, SOCK_STREAM, 0);
	check("connect to ::", connect(c, SA(any)) == 0 && (s = accept(l, NULL, NULL)) >= 0 && talk(c, s));
	close(c), close(s), close(l);

	port = listener("::", 1, &l);
	to4 = at4("127.0.0.1", port);
	to6 = at("::1", port);
	c = socket(AF_INET, SOCK_STREAM, 0);
	check("IPV6_V6ONLY: not IPv4", port && connect(c, SA(to4)) == -1 && errno == ECONNREFUSED);
	close(c);
	int l4 = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in any4 = at4("0.0.0.0", port);
	check("  the port is free for IPv4", bind(l4, SA(any4)) == 0 && listen(l4, 1) == 0);
	c = socket(AF_INET6, SOCK_STREAM, 0);
	check("  IPv6 goes to its own", connect(c, SA(to6)) == 0 && (s = accept(l, NULL, NULL)) >= 0 && talk(c, s));
	close(c), close(s), close(l), close(l4);
}

/* bound to one address: only what is sent there */
static void one_address(const char *mine) {
	struct sockaddr_in a = at4("127.0.0.1", 0), to;
	socklen_t len = sizeof(a);
	int l = socket(AF_INET, SOCK_STREAM, 0), c = socket(AF_INET, SOCK_STREAM, 0), s;
	check("bind 127.0.0.1", bind(l, SA(a)) == 0 && listen(l, 2) == 0 && getsockname(l, (struct sockaddr *)&a, &len) == 0 &&
	      a.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
	if (mine) {
		to = at4(mine, ntohs(a.sin_port));
		check("  not reached at the network's address", connect(c, SA(to)) == -1 && errno == ECONNREFUSED);
		close(c), c = socket(AF_INET, SOCK_STREAM, 0);
	}
	to = at4("0.0.0.0", ntohs(a.sin_port));
	check("  reached at 127.0.0.1 (as 0.0.0.0)", connect(c, SA(to)) == 0 && (s = accept(l, NULL, NULL)) >= 0 && talk(c, s));
	close(c), close(l);
	int u = socket(AF_INET, SOCK_DGRAM, 0);
	a = at4("192.0.2.77", 0);
	check("bind to another machine's address: EADDRNOTAVAIL", bind(u, SA(a)) == -1 && errno == EADDRNOTAVAIL);
	close(u);
}

static void udp(void) {
	struct sockaddr_in6 a = at("::", 0), from;
	struct sockaddr_in to4;
	socklen_t len = sizeof(a);
	char b[2000];
	int s = socket(AF_INET6, SOCK_DGRAM, 0), c = socket(AF_INET6, SOCK_DGRAM, 0), c4 = socket(AF_INET, SOCK_DGRAM, 0);
	check("UDP: bind ::", bind(s, SA(a)) == 0 && getsockname(s, (struct sockaddr *)&a, &len) == 0 && a.sin6_port);
	struct sockaddr_in6 to = at("::1", ntohs(a.sin6_port));
	len = sizeof(from);
	check("  a datagram from ::1", sendto(c, "six", 3, 0, SA(to)) == 3 && recvfrom(s, b, sizeof(b), 0, (struct sockaddr *)&from, &len) == 3 &&
	      !strcmp(text(&from), "::1"));
	check("  answered", sendto(s, "yes", 3, 0, (struct sockaddr *)&from, len) == 3 && recv(c, b, sizeof(b), 0) == 3);
	to4 = at4("127.0.0.1", ntohs(a.sin6_port));
	len = sizeof(from);
	check("  one from 127.0.0.1", sendto(c4, "four", 4, 0, SA(to4)) == 4 && recvfrom(s, b, sizeof(b), 0, (struct sockaddr *)&from, &len) == 4 &&
	      !strcmp(text(&from), "::ffff:127.0.0.1"));
	check("  answered", sendto(s, "yes", 3, 0, (struct sockaddr *)&from, len) == 3 && recv(c4, b, sizeof(b), 0) == 3);
	check("  too long: EMSGSIZE", sendto(c, b, 1500, 0, SA(to)) == -1 && errno == EMSGSIZE);
	close(s), close(c), close(c4);
}

static void ask(const char *name, int family) {
	struct addrinfo h = { .ai_family = family, .ai_socktype = SOCK_STREAM }, *r = NULL;
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	int e = getaddrinfo(name, NULL, &h, &r);
	clock_gettime(CLOCK_MONOTONIC, &b);
	printf("%s:%s%s", name, e ? " " : "", e ? gai_strerror(e) : "");
	for (struct addrinfo *i = r; i; i = i->ai_next) {
		char t[80];
		getnameinfo(i->ai_addr, i->ai_addrlen, t, sizeof(t), NULL, 0, NI_NUMERICHOST);
		printf(" %s", t);
	}
	printf(" (%ld ms)\n", (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000);
	if (r) freeaddrinfo(r);
}

static void name_of(const char *ip) {
	struct sockaddr_in6 a = at(ip, 0);
	struct sockaddr_in a4 = at4(ip, 0);
	char t[256] = "";
	int six = strchr(ip, ':') != NULL, e = getnameinfo(six ? (struct sockaddr *)&a : (struct sockaddr *)&a4, six ? sizeof(a) : sizeof(a4), t, sizeof(t), NULL, 0, 0);
	printf("%s: %s\n", ip, e ? gai_strerror(e) : t);
}

static void names(void) {
	struct addrinfo h = { .ai_family = AF_INET6, .ai_socktype = SOCK_STREAM }, *r = NULL;
	char t[80] = "", u[80] = "";
	check("getaddrinfo ::1", !getaddrinfo("::1", "80", &h, &r) && r->ai_family == AF_INET6 && ntohs(((struct sockaddr_in6 *)r->ai_addr)->sin6_port) == 80);
	check("localhost over IPv6", !getaddrinfo("localhost", NULL, &h, &r) && !strcmp(text((struct sockaddr_in6 *)r->ai_addr), "::1"));
	check("getaddrinfo without hints", !getaddrinfo("127.0.0.1", "80", NULL, &r) && r->ai_family == AF_INET);
	check("fe80::1%eth0", !getaddrinfo("fe80::1%eth0", NULL, &h, &r) && ((struct sockaddr_in6 *)r->ai_addr)->sin6_scope_id == if_nametoindex("eth0") &&
	      !getnameinfo(r->ai_addr, r->ai_addrlen, t, sizeof(t), NULL, 0, NI_NUMERICHOST) && !strcmp(t, "fe80::1%eth0"));
	struct servent *v = getservbyname("https", "tcp");
	check("services: https, port 22", v && ntohs(v->s_port) == 443 && (v = getservbyport(htons(22), "tcp")) && !strcmp(v->s_name, "ssh") &&
	      !getaddrinfo("127.0.0.1", "domain", NULL, &r) && ntohs(((struct sockaddr_in *)r->ai_addr)->sin_port) == 53 && getaddrinfo("127.0.0.1", "nosuch", NULL, &r) == EAI_SERVICE);
	struct hostent *e = gethostbyname("localhost");
	check("gethostbyname: IPv4", e && e->h_addrtype == AF_INET && e->h_length == 4);
	struct sockaddr_in6 web = at("::1", 80);
	check("numbers for a name and a port, each alone", !getnameinfo(SA(web), t, sizeof(t), u, sizeof(u), NI_NUMERICHOST) && !strcmp(t, "::1") && !strcmp(u, "http") &&
	      !getnameinfo(SA(web), t, sizeof(t), u, sizeof(u), NI_NUMERICSERV) && !strcmp(t, "localhost") && !strcmp(u, "80"));
	struct sockaddr_in6 one = at("::1", 0);
	struct sockaddr_in self = at4("127.0.0.1", 0);
	check("::1 and 127.0.0.1 are localhost", !getnameinfo(SA(one), t, sizeof(t), NULL, 0, 0) && !strcmp(t, "localhost") &&
	      !getnameinfo(SA(self), u, sizeof(u), NULL, 0, 0) && !strcmp(u, "localhost"));
}

/* the interfaces: lo, the card; returns the card's IPv4 address */
static const char *cards(int six) {
	static char mine[INET_ADDRSTRLEN];
	struct ifaddrs *l;
	int lo = 0, lo6 = 0, link = 0;
	if (getifaddrs(&l)) return NULL;
	for (struct ifaddrs *i = l; i; i = i->ifa_next) {
		int is_lo = !strcmp(i->ifa_name, "lo");
		if (i->ifa_addr->sa_family == AF_INET) {
			if (is_lo) lo = 1;
			else inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, mine, sizeof(mine));
		} else {
			struct in6_addr *a = &((struct sockaddr_in6 *)i->ifa_addr)->sin6_addr;
			if (is_lo && IN6_IS_ADDR_LOOPBACK(a)) lo6 = 1;
			if (!is_lo && IN6_IS_ADDR_LINKLOCAL(a)) link = 1;
		}
	}
	check("getifaddrs: lo and the card", lo && mine[0]);
	check(six ? "  their IPv6 addresses" : "  no IPv6 addresses", lo6 == six && link == six);
	freeifaddrs(l);
	return mine[0] ? mine : NULL;
}

int main(int argc, char **argv) {
	if (argc == 3 && !strcmp(argv[1], "ask")) { ask(argv[2], AF_UNSPEC); ask(argv[2], AF_INET6); return 0; }
	if (argc == 3 && !strcmp(argv[1], "name")) { name_of(argv[2]); return 0; }
	alarm(60);
	if (argc == 2 && !strcmp(argv[1], "off")) {
		check("AF_INET6: EAFNOSUPPORT", socket(AF_INET6, SOCK_STREAM, 0) == -1 && errno == EAFNOSUPPORT);
		one_address(cards(0));
	} else {
		const char *mine = cards(1);
		tcp();
		both();
		one_address(mine);
		udp();
		names();
	}
	printf("net6test: %d ok, %d failed\n", good, bad);
	return bad != 0;
}
