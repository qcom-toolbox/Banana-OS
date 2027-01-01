/* SPDX-License-Identifier: BSD-2-Clause */
/* crypt(): passwords hashed the SHA-crypt way, "$5$" (SHA-256) and "$6$"
 * (SHA-512), as every other system writes them (Ulrich Drepper's
 * specification, public domain). The old DES form is not made: it is broken,
 * and EINVAL says so; encrypt() and setkey(), DES by the bit, say ENOSYS. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* SHA-2, 256 (w 0) or 512 bits (w 1). The constants are the first bits of the
 * cube roots of the first 80 primes, the beginnings those of the square roots
 * of the first 8: the 32-bit ones are the high halves of the 64-bit ones. */
static const uint64_t K[80] = {
	0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc, 0x3956c25bf348b538, 0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118,
	0xd807aa98a3030242, 0x12835b0145706fbe, 0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2, 0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235, 0xc19bf174cf692694,
	0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65, 0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5,
	0x983e5152ee66dfab, 0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4, 0xc6e00bf33da88fc2, 0xd5a79147930aa725, 0x06ca6351e003826f, 0x142929670a0e6e70,
	0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed, 0x53380d139d95b3df, 0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
	0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30, 0xd192e819d6ef5218, 0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8,
	0x19a4c116b8d2d0c8, 0x1e376c085141ab53, 0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8, 0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373, 0x682e6ff3d6b2b8a3,
	0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec, 0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b,
	0xca273eceea26619c, 0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178, 0x06f067aa72176fba, 0x0a637dc5a2c898a6, 0x113f9804bef90dae, 0x1b710b35131c471b,
	0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc, 0x431d67c49c100d4c, 0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817
};
struct sha { int w; uint64_t h[8], n; unsigned char b[128]; };

static uint64_t rot(int w, uint64_t v, int n) { return w ? v >> n | v << (64 - n) : (uint32_t)(v >> n | v << (32 - n)); }

static void block(struct sha *s) {
	static const unsigned char R[2][12] = {
		{ 2, 13, 22, 6, 11, 25, 7, 18, 3, 17, 19, 10 },
		{ 28, 34, 39, 14, 18, 41, 1, 8, 7, 19, 61, 6 }
	};
	int w = s->w, step = w ? 8 : 4, rounds = w ? 80 : 64;
	const unsigned char *r = R[w];
	uint64_t mask = w ? ~0ull : 0xffffffffull, m[80], v[8];
	for (int i = 0; i < 16; i++) {
		m[i] = 0;
		for (int k = 0; k < step; k++)
			m[i] = m[i] << 8 | s->b[i * step + k];
	}
	for (int i = 16; i < rounds; i++) {
		uint64_t a = m[i - 15], b = m[i - 2];
		m[i] = (m[i - 16] + m[i - 7] + (rot(w, a, r[6]) ^ rot(w, a, r[7]) ^ a >> r[8]) + (rot(w, b, r[9]) ^ rot(w, b, r[10]) ^ b >> r[11])) & mask;
	}
	memcpy(v, s->h, sizeof(v));
	for (int i = 0; i < rounds; i++) {
		uint64_t a = v[0], e = v[4];
		uint64_t t = v[7] + (rot(w, e, r[3]) ^ rot(w, e, r[4]) ^ rot(w, e, r[5])) + ((e & v[5]) ^ (~e & v[6])) + (w ? K[i] : K[i] >> 32) + m[i];
		uint64_t u = (rot(w, a, r[0]) ^ rot(w, a, r[1]) ^ rot(w, a, r[2])) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
		memmove(v + 1, v, 7 * sizeof(v[0]));
		v[4] = (v[4] + t) & mask;
		v[0] = (t + u) & mask;
	}
	for (int i = 0; i < 8; i++)
		s->h[i] = (s->h[i] + v[i]) & mask;
}

static void start(struct sha *s, int w) {
	static const uint64_t H[8] = {
		0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
		0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179
	};
	s->w = w;
	s->n = 0;
	for (int i = 0; i < 8; i++)
		s->h[i] = w ? H[i] : H[i] >> 32;
}
static void add(struct sha *s, const void *p, size_t n) {
	size_t size = s->w ? 128 : 64;
	for (const unsigned char *c = p; n; n--) {
		s->b[s->n++ % size] = *c++;
		if (s->n % size == 0)
			block(s);
	}
}
static void finish(struct sha *s, unsigned char *out) {
	size_t size = s->w ? 128 : 64, step = s->w ? 8 : 4;
	uint64_t bits = s->n * 8;
	add(s, "\x80", 1);
	while (s->n % size != size - (s->w ? 16 : 8))
		add(s, "", 1);
	unsigned char l[8];
	for (int i = 0; i < 8; i++)
		l[i] = (unsigned char)(bits >> (56 - i * 8));
	if (s->w)                               /* (a length of 128 bits) */
		add(s, "\0\0\0\0\0\0\0", 8);
	add(s, l, 8);
	for (size_t i = 0; i < 8 * step; i++)
		out[i] = (unsigned char)(s->h[i / step] >> ((step - 1 - i % step) * 8));
}
/* the first n bytes of the 32 (64) at d, over again */
static void again(struct sha *s, const unsigned char *d, size_t n) {
	size_t size = s->w ? 64 : 32;
	for (; n > size; n -= size)
		add(s, d, size);
	add(s, d, n);
}

static char *sha_crypt(const char *key, const char *setting, char *out, size_t room) {
	int w = setting[1] == '6';
	size_t size = w ? 64 : 32, klen = strlen(key);
	const char *salt = setting + 3;
	unsigned long rounds = 5000;
	int given = 0;
	if (!strncmp(salt, "rounds=", 7)) {
		char *end;
		if (salt[7] < '0' || salt[7] > '9')
			return NULL;
		rounds = strtoul(salt + 7, &end, 10);
		if (*end != '$')
			return NULL;
		salt = end + 1;
		given = 1;
		rounds = rounds < 1000 ? 1000 : rounds > 999999999 ? 999999999 : rounds;
	}
	size_t slen = strcspn(salt, "$");
	if (slen > 16)
		slen = 16;
	for (size_t i = 0; i < slen; i++)
		if (salt[i] == '\n' || salt[i] == ':')
			return NULL;
	if (klen > 4096)                        /* (an hour of work is nobody's password) */
		return NULL;
	unsigned char a[64], p[64], q[64];
	struct sha s;
	start(&s, w);
	add(&s, key, klen);
	add(&s, salt, slen);
	add(&s, key, klen);
	finish(&s, a);
	start(&s, w);
	add(&s, key, klen);
	add(&s, salt, slen);
	again(&s, a, klen);
	for (size_t n = klen; n; n >>= 1)
		if (n & 1)
			add(&s, a, size);
		else
			add(&s, key, klen);
	finish(&s, a);
	start(&s, w);
	for (size_t i = 0; i < klen; i++)
		add(&s, key, klen);
	finish(&s, p);
	start(&s, w);
	for (int i = 0; i < 16 + a[0]; i++)
		add(&s, salt, slen);
	finish(&s, q);
	for (unsigned long i = 0; i < rounds; i++) {
		start(&s, w);
		if (i & 1) again(&s, p, klen); else add(&s, a, size);
		if (i % 3) add(&s, q, slen);
		if (i % 7) again(&s, p, klen);
		if (i & 1) add(&s, a, size); else again(&s, p, klen);
		finish(&s, a);
	}
	int n = given ? snprintf(out, room, "$%c$rounds=%lu$%.*s$", setting[1], rounds, (int)slen, salt)
	              : snprintf(out, room, "$%c$%.*s$", setting[1], (int)slen, salt);
	char *o = out + n;
	static const char B64[] = "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
	int groups = w ? 21 : 10, x = 0, y = groups, z = 2 * groups;
	for (int g = 0; g <= groups; g++) {     /* (three bytes at a time, from the thirds in turn) */
		unsigned long v;
		int k = 4;
		if (g == groups) {
			v = w ? a[63] : (unsigned long)a[31] << 8 | a[30];
			k = w ? 2 : 3;
		} else {
			v = (unsigned long)a[x] << 16 | a[y] << 8 | a[z];
			int t = x;
			if (w) { x = y + 1; y = z + 1; z = t + 1; }
			else { x = z + 1; z = y + 1; y = t + 1; }
		}
		for (; k; k--, v >>= 6)
			*o++ = B64[v & 63];
	}
	*o = 0;
	explicit_bzero(&s, sizeof(s));
	explicit_bzero(a, sizeof(a));
	explicit_bzero(p, sizeof(p));
	return out;
}

char *crypt(const char *key, const char *salt) {
	static char out[128];
	char *r = salt[0] == '$' && (salt[1] == '5' || salt[1] == '6') && salt[2] == '$' ? sha_crypt(key, salt, out, sizeof(out)) : NULL;
	if (!r)
		errno = EINVAL;
	return r;
}
void encrypt(char block64[64], int edflag) { (void)block64; (void)edflag; errno = ENOSYS; }
void setkey(const char *key) { (void)key; errno = ENOSYS; }
