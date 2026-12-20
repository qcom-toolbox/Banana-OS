/* SPDX-License-Identifier: GPL-3.0-or-later */
/* crc32c_sum FILE... - "crc32c size path" of each file, as kernel/crc32c.c
 * computes it (CRC-32C, Castagnoli): tools/mk_sysapps.py's file lists */
#include <stdint.h>
#include <stdio.h>

static uint32_t tab[256];

int main(int argc, char** argv) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1u) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        tab[i] = c;
    }
    static unsigned char buf[1 << 16];
    int rc = 0;
    for (int a = 1; a < argc; a++) {
        FILE* f = fopen(argv[a], "rb");
        if (!f) { perror(argv[a]); rc = 1; continue; }
        uint32_t crc = ~0u;
        unsigned long long size = 0;
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            for (size_t i = 0; i < n; i++) crc = tab[(crc ^ buf[i]) & 0xFFu] ^ (crc >> 8);
            size += n;
        }
        fclose(f);
        printf("%08x %llu %s\n", ~crc, size, argv[a]);
    }
    return rc;
}
