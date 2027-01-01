/* SPDX-License-Identifier: GPL-3.0-or-later */
/* compress: LZW, the .Z files of old (gzip and tar read them). uncompress is
 * gzip's work. */
#include "tools.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CLEAR 256
#define TAB   (1 << 18)                                        /* (four times the codes there are) */

typedef struct { FILE* f; uint64_t acc; int have, width, maxbits; long long bits, out; } out_t;

static void put(out_t* o, unsigned v, int n) {
    o->acc |= (uint64_t)v << o->have;
    o->have += n;
    o->bits += n;
    for (; o->have >= 8; o->have -= 8, o->acc >>= 8, o->out++) putc((int)(o->acc & 0xFF), o->f);
}
/* codes come eight at a time: another width begins after eight of them, used or not */
static void width(out_t* o, int w) {
    while (o->bits % (o->width * 8)) put(o, 0, 1);
    o->bits = 0;
    o->width = w;
}

/* f to g; the sizes */
static int squeeze(FILE* f, FILE* g, int maxbits, long long* in, long long* out) {
    static uint32_t key[TAB];                                  /* (code before << 8 | letter) + 1; 0: free */
    static uint16_t val[TAB];
    out_t o = { .f = g, .width = 9, .maxbits = maxbits };
    unsigned next = CLEAR + 1, top = 1u << maxbits;
    long long n = 0, look = 10000, best = 0;
    memset(key, 0, sizeof(key));
    putc(0x1F, g); putc(0x9D, g); putc(0x80 | maxbits, g);
    o.out = 3;
    int code = getc(f);
    if (code != EOF) n = 1;
    for (int c; code != EOF && (c = getc(f)) != EOF;) {
        n++;
        uint32_t k = ((uint32_t)code << 8 | (uint32_t)c) + 1, h = (k * 2654435761u) >> 14;
        while (key[h] && key[h] != k) h = (h + 1) & (TAB - 1);
        if (key[h]) { code = val[h]; continue; }
        put(&o, (unsigned)code, o.width);
        if (next > (1u << o.width) - 1 && (o.width < maxbits || o.width == 9)) width(&o, o.width + 1);      /* (-b 9 goes to 10 too: it always has) */
        code = c;
        if (next < top) { key[h] = k; val[h] = (uint16_t)next++; continue; }
        if (n < look) continue;
        look = n + 10000;
        long long rate = n * 256 / o.out;                      /* full: begun anew once it no longer gets better */
        if (rate > best) { best = rate; continue; }
        best = 0;
        put(&o, CLEAR, o.width);
        width(&o, 9);
        memset(key, 0, sizeof(key));
        next = CLEAR + 1;
    }
    if (code != EOF) put(&o, (unsigned)code, o.width);
    if (o.have) put(&o, 0, 8 - o.have);
    *in = n;
    *out = o.out;
    return ferror(f) || fflush(g) != 0 || ferror(g);
}

static int one(const char* name, int maxbits, int to_out, int force, int say) {
    char path[4096];
    struct stat st;
    long long in, out;
    size_t n = strlen(name);
    if (n + 3 > sizeof(path)) { fprintf(stderr, "compress: %s: %s\n", name, strerror(ENAMETOOLONG)); return 1; }
    if (n > 2 && !strcmp(name + n - 2, ".Z")) { fprintf(stderr, "compress: %s: it has the suffix .Z already\n", name); return 1; }
    FILE* f = fopen(name, "r");
    if (!f || fstat(fileno(f), &st) != 0) { fprintf(stderr, "compress: %s: %s\n", name, strerror(errno)); if (f) fclose(f); return 1; }
    if (to_out) {
        int bad = squeeze(f, stdout, maxbits, &in, &out);
        fclose(f);
        if (bad) fprintf(stderr, "compress: %s: %s\n", name, strerror(errno));
        return bad;
    }
    if (!S_ISREG(st.st_mode)) { fprintf(stderr, "compress: %s: not a file\n", name); fclose(f); return 1; }
    snprintf(path, sizeof(path), "%s.Z", name);
    if (!force && access(path, F_OK) == 0) {
        int yes = 0;
        if (isatty(0)) {
            fprintf(stderr, "%s is there already; replace it? [y/N] ", path);
            int c = getchar();
            yes = c == 'y' || c == 'Y';
            while (c != '\n' && c != EOF) c = getchar();
        } else fprintf(stderr, "compress: %s is there already (-f replaces it)\n", path);
        if (!yes) { fclose(f); return 1; }
    }
    unlink(path);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    FILE* g = fd < 0 ? NULL : fdopen(fd, "w");
    if (!g) { fprintf(stderr, "compress: %s: %s\n", path, strerror(errno)); if (fd >= 0) close(fd); fclose(f); return 1; }
    int bad = squeeze(f, g, maxbits, &in, &out);
    struct timespec t[2] = { st.st_atim, st.st_mtim };
    if (!bad) {
        (void)!fchown(fd, st.st_uid, st.st_gid);               /* (only root can) */
        bad |= fchmod(fd, st.st_mode & 0777) != 0;
        futimens(fd, t);
    }
    bad |= fclose(g) != 0;
    fclose(f);
    if (bad) { fprintf(stderr, "compress: %s: %s\n", path, strerror(errno)); unlink(path); return 1; }
    if (out >= in && !force) {
        if (say) fprintf(stderr, "%s: no smaller, it stays as it is\n", name);
        unlink(path);
        return 2;
    }
    if (say) fprintf(stderr, "%s: %.1f%% smaller, now %s\n", name, in ? 100.0 - 100.0 * (double)out / (double)in : 0.0, path);
    if (unlink(name) != 0) { fprintf(stderr, "compress: %s: %s\n", name, strerror(errno)); return 1; }
    return 0;
}

int compress_main(int argc, char** argv) {
    int c, bits = 16, to_out = 0, force = 0, say = 0, r = 0;
    while ((c = getopt(argc, argv, "b:cfv")) != -1) {
        if (c == 'b') bits = atoi(optarg);
        else if (c == 'c') to_out = 1;
        else if (c == 'f') force = 1;
        else if (c == 'v') say = 1;
        else bits = 0;
    }
    if (bits < 9 || bits > 16) { fputs("usage: compress [-cfv] [-b 9-16] [file...]\n", stderr); return 1; }
    if (optind >= argc) {
        long long in, out;
        if (squeeze(stdin, stdout, bits, &in, &out)) { fprintf(stderr, "compress: %s\n", strerror(errno)); return 1; }
        return 0;
    }
    for (; optind < argc; optind++) {
        int e = strcmp(argv[optind], "-") ? one(argv[optind], bits, to_out, force, say) : squeeze(stdin, stdout, bits, &(long long){ 0 }, &(long long){ 0 });
        if (e > r || e == 1) r = e;
    }
    return r;
}

int uncompress_main(int argc, char** argv) {
    char** v = calloc((size_t)argc + 2, sizeof(*v));
    if (!v) return 1;
    v[0] = "gzip";
    v[1] = "-d";
    for (int i = 1; i < argc; i++) v[i + 1] = argv[i];
    execvp(v[0], v);
    fprintf(stderr, "uncompress: gzip: %s\n", strerror(errno));
    return 1;
}
