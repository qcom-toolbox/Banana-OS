/* SPDX-License-Identifier: GPL-3.0-or-later */
/* uuencode, uudecode: a file as lines of text and back, the old way and as
 * base64 (-m) */
#include "tools.h"
#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
#define UU(v) ((v) ? (char)((v) + 32) : '`')

int uuencode_main(int argc, char** argv) {
    int c, m = 0;
    while ((c = getopt(argc, argv, "m")) != -1) {
        if (c != 'm') goto usage;
        m = 1;
    }
    if (argc - optind < 1 || argc - optind > 2) {
usage:
        fputs("usage: uuencode [-m] [FILE] NAME\n", stderr);
        return 1;
    }
    FILE* f = stdin;
    struct stat st;
    mode_t mode = 0666;
    if (argc - optind == 2) {
        const char* n = argv[optind++];
        if (!(f = fopen(n, "r")) || fstat(fileno(f), &st) < 0) {
            fprintf(stderr, "uuencode: %s: %s\n", n, strerror(errno));
            return 1;
        }
        mode = st.st_mode & 0777;
    } else {
        mode_t u = umask(0);
        umask(u);
        mode &= ~u;
    }
    printf("begin%s %03o %s\n", m ? "-base64" : "", (unsigned)mode, argv[optind]);
    unsigned char b[45];
    size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0) {
        if (n < sizeof(b)) memset(b + n, 0, sizeof(b) - n);
        if (!m) putchar(UU((int)n));
        for (size_t i = 0; i < n; i += 3) {
            unsigned v = (unsigned)b[i] << 16 | b[i + 1] << 8 | b[i + 2];
            for (int k = 0; k < 4; k++) {
                int d = v >> (18 - 6 * k) & 63;
                putchar(!m ? UU(d) : i + (size_t)k > n ? '=' : B64[d]);
            }
        }
        putchar('\n');
    }
    puts(m ? "====" : "`\nend");
    if (ferror(f) || fflush(stdout)) {
        perror("uuencode");
        return 1;
    }
    return 0;
}

/* one file from f; to: where (NULL: where it says). 0, 1 a mistake, -1 no more in there */
static int decode(FILE* f, const char* name, const char* to) {
    char l[1024], *path = NULL;
    unsigned mode = 0;
    int m = 0;
    do {
        if (!fgets(l, sizeof(l), f)) return -1;
        m = !strncmp(l, "begin-base64 ", 13);
    } while (!m && (strncmp(l, "begin ", 6) || sscanf(l + 6, "%o", &mode) != 1));
    l[strcspn(l, "\r\n")] = 0;
    char* p = strchr(l, ' ') + 1;
    mode = (unsigned)strtoul(p, &p, 8);
    while (*p == ' ') p++;
    if (!to) to = p;
    if (!*to) { fprintf(stderr, "uudecode: %s: no name on the \"begin\" line\n", name); return 1; }
    path = strdup(to);
    if (!path) return 1;
    int out = !strcmp(path, "/dev/stdout") || !strcmp(path, "-");
    FILE* o = out ? stdout : fopen(path, "w");
    if (!o) { fprintf(stderr, "uudecode: %s: %s\n", path, strerror(errno)); free(path); return 1; }
    if (!out) fchmod(fileno(o), mode & 0777);
    int bad = 1;
    while (fgets(l, sizeof(l), f)) {
        size_t n = strcspn(l, "\r\n");
        l[n] = 0;
        if (m) {
            if (!strncmp(l, "====", 4)) { bad = 0; break; }
            unsigned v = 0;
            int k = 0;
            for (size_t i = 0; i < n; i++) {
                const char* d = l[i] == '=' ? NULL : strchr(B64, l[i]);
                if (l[i] == '=') break;
                if (!d) continue;
                v = v << 6 | (unsigned)(d - B64);
                if (++k == 4) { putc((int)(v >> 16 & 255), o); putc((int)(v >> 8 & 255), o); putc((int)(v & 255), o); k = 0; v = 0; }
            }
            if (k == 2) putc((int)(v >> 4 & 255), o);
            if (k == 3) { putc((int)(v >> 10 & 255), o); putc((int)(v >> 2 & 255), o); }
            continue;
        }
        int left = (l[0] - 32) & 63;
        if (!l[0] || !left) {
            if (l[0] && fgets(l, sizeof(l), f) && !strncmp(l, "end", 3)) bad = 0;
            break;
        }
        for (size_t i = 1; left > 0; i += 4, left -= 3) {
            unsigned v = 0;
            for (size_t k = 0; k < 4; k++) v = v << 6 | (unsigned)((i + k < n ? l[i + k] : ' ') - 32) % 64;
            for (int k = 0; k < 3 && k < left; k++) putc((int)(v >> (16 - 8 * k) & 255), o);
        }
    }
    if (bad) fprintf(stderr, "uudecode: %s: it ends too early\n", name);
    if ((out ? fflush(o) : fclose(o))) { fprintf(stderr, "uudecode: %s: %s\n", path, strerror(errno)); bad = 1; }
    free(path);
    return bad;
}

int uudecode_main(int argc, char** argv) {
    const char* to = NULL;
    int c, r = 0;
    while ((c = getopt(argc, argv, "o:")) != -1) {
        if (c != 'o') { fputs("usage: uudecode [-o OUTPUT] [FILE...]\n", stderr); return 1; }
        to = optarg;
    }
    for (int i = optind; i < argc || i == optind; i++) {
        const char* n = i < argc ? argv[i] : "stdin";
        FILE* f = i < argc && strcmp(n, "-") ? fopen(n, "r") : stdin;
        if (!f) { fprintf(stderr, "uudecode: %s: %s\n", n, strerror(errno)); r = 1; continue; }
        int k = decode(f, n, to), any = k >= 0;
        if (k > 0) r = 1;
        while (k >= 0) if ((k = decode(f, n, to)) > 0) r = 1;
        if (!any) { fprintf(stderr, "uudecode: %s: there is no \"begin\" line\n", n); r = 1; }
        if (f != stdin) fclose(f);
    }
    return r;
}
