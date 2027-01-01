/* SPDX-License-Identifier: GPL-3.0-or-later */
/* iconv: text from one character set to another */
#include "tools.h"
#include <errno.h>
#include <iconv.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char* const NAMES[] = { "ASCII", "ISO-8859-1", "UTF-8", "UTF-16", "UTF-16BE", "UTF-16LE", "UTF-32", "UTF-32BE", "UTF-32LE", NULL };

static int put(const char* b, size_t n) {
    if (fwrite(b, 1, n, stdout) == n) return 0;
    perror("iconv: stdout");
    return -1;
}

/* 0, 1: something could not be converted, 2: a mistake that ends it */
static int one(iconv_t cd, FILE* f, const char* name, int skip, int quiet) {
    char in[16384], out[65536];
    size_t have = 0;
    int bad = 0;
    unsigned long long at = 0;
    iconv(cd, NULL, NULL, NULL, NULL);
    for (;;) {
        size_t n = fread(in + have, 1, sizeof(in) - have, f);
        if (!n && ferror(f)) { fprintf(stderr, "iconv: %s: %s\n", name, strerror(errno)); return 2; }
        int end = !n;
        have += n;
        char* p = in;
        while (have) {
            char* o = out;
            size_t left = sizeof(out);
            char* was = p;
            size_t r = iconv(cd, &p, &have, &o, &left);
            int e = errno;
            at += (unsigned long long)(p - was);
            if (put(out, (size_t)(o - out)) < 0) return 2;
            if (r != (size_t)-1 || e == E2BIG) continue;
            if (e == EINVAL && !end) break;             /* (a character cut in two: the rest comes) */
            bad = 1;
            if (!skip) {
                if (!quiet) fprintf(stderr, "iconv: %s: %s at byte %llu\n", name,
                                    e == EINVAL ? "the text ends in the middle of a character" : "a character that cannot be converted", at);
                return 1;
            }
            p++;
            have--;
            at++;
        }
        if (end) break;
        memmove(in, p, have);
    }
    char* o = out;
    size_t left = sizeof(out);
    iconv(cd, NULL, NULL, &o, &left);
    return put(out, (size_t)(o - out)) < 0 ? 2 : bad;
}

int iconv_main(int argc, char** argv) {
    const char *from = "UTF-8", *to = "UTF-8";
    int c, skip = 0, quiet = 0, list = 0, r = 0;
    while ((c = getopt(argc, argv, "csf:t:l")) != -1) {
        if (c == 'c') skip = 1;
        else if (c == 's') quiet = 1;
        else if (c == 'f') from = optarg;
        else if (c == 't') to = optarg;
        else if (c == 'l') list = 1;
        else {
            fputs("usage: iconv [-cs] [-f FROM] [-t TO] [FILE...]\n       iconv -l\n", stderr);
            return 2;
        }
    }
    if (list) {
        for (int i = 0; NAMES[i]; i++) puts(NAMES[i]);
        return 0;
    }
    iconv_t cd = iconv_open(to, from);
    if (cd == (iconv_t)-1) {
        fprintf(stderr, "iconv: from %s to %s: not possible (iconv -l lists the character sets)\n", from, to);
        return 2;
    }
    if (optind >= argc) r = one(cd, stdin, "stdin", skip, quiet);
    for (int i = optind; i < argc; i++) {
        int is = !strcmp(argv[i], "-"), k = 2;
        FILE* f = is ? stdin : fopen(argv[i], "r");
        if (!f) fprintf(stderr, "iconv: %s: %s\n", argv[i], strerror(errno));
        else k = one(cd, f, argv[i], skip, quiet);
        if (f && !is) fclose(f);
        if (k > r) r = k;
    }
    iconv_close(cd);
    if (fflush(stdout)) return 2;
    return r;
}
