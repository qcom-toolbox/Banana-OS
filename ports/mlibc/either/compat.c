/* SPDX-License-Identifier: BSD-2-Clause */
/* Linked into every library that runs with either C library (README.md): what
 * GNU libstdc++.a and libgcc_eh.a, or the library itself, call that one of the
 * two has not, or has as another function. Hidden: none of it is seen outside. */
#include <arpa/inet.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <wchar.h>
#pragma GCC visibility push(hidden)

/* glibc's (GNU) strerror_r, for _GNU_SOURCE: under mlibc's name for it, and
 * libstdc++.a's (ld --wrap); the SDK's strerror_r is the one of POSIX */
char* __gnu_strerror_r(int e, char* buf, size_t n) {
    const char* s = strerror(e);
    if (n) snprintf(buf, n, "%s", s ? s : "Unknown error");
    return n ? buf : (char*)"";
}
char* __wrap_strerror_r(int e, char* buf, size_t n) { return __gnu_strerror_r(e, buf, n); }

/* glibc's names that libstdc++.a calls */
#define GLIBC_FOR_LIBSTDCXX
#include "../extra/glibc.c"

/* the unwinder: not found - it then asks dl_iterate_phdr, which both have */
int _dl_find_object(void* pc, void* result) { (void)pc; (void)result; return -1; }

/* no message catalogs */
char* gettext(const char* s) { return (char*)s; }
char* dgettext(const char* domain, const char* s) { (void)domain; return (char*)s; }
char* bindtextdomain(const char* domain, const char* dir) { (void)domain; (void)dir; return (char*)"/"; }
char* bind_textdomain_codeset(const char* domain, const char* codeset) { (void)domain; return (char*)(codeset ? codeset : "UTF-8"); }

/* (fseek, not fseeko: programs built with the first SDKs have no fseeko, and
 * long has 64 bits) */
int fseeko64(FILE* f, off64_t off, int whence) { return fseek(f, off, whence); }
off64_t ftello64(FILE* f) { return ftell(f); }
/* the names for 64-bit files: macros in the SDK's headers, no functions of its
 * library (off_t has 64 bits in both, struct stat64 is struct stat; stat64
 * itself is a macro in both) */
_Static_assert(sizeof(struct stat64) == sizeof(struct stat) && sizeof(struct statvfs64) == sizeof(struct statvfs), "the same struct");
int open64(const char* path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    mode_t mode = flags & O_CREAT ? va_arg(ap, mode_t) : 0;
    va_end(ap);
    return open(path, flags, mode);
}
int lstat64(const char* path, struct stat64* st) { return lstat(path, (struct stat*)st); }
int fstat64(int fd, struct stat64* st) { return fstat(fd, (struct stat*)st); }
int statvfs64(const char* path, struct statvfs64* st) { return statvfs(path, (struct statvfs*)st); }
int fstatvfs64(int fd, struct statvfs64* st) { return fstatvfs(fd, (struct statvfs*)st); }
int ftruncate64(int fd, off64_t size) { return ftruncate(fd, size); }
off64_t lseek64(int fd, off64_t off, int whence) { return lseek(fd, off, whence); }
ssize_t pread64(int fd, void* buf, size_t n, off_t off) { return pread(fd, buf, n, off); }
ssize_t pwrite64(int fd, const void* buf, size_t n, off_t off) { return pwrite(fd, buf, n, off); }
void* mmap64(void* at, size_t n, int prot, int flags, int fd, off64_t off) { return mmap(at, n, prot, flags, fd, off); }

/* (inline functions of the SDK's headers) */
uint32_t htonl(uint32_t x) { return __builtin_bswap32(x); }
uint32_t ntohl(uint32_t x) { return __builtin_bswap32(x); }
uint16_t htons(uint16_t x) { return __builtin_bswap16(x); }
uint16_t ntohs(uint16_t x) { return __builtin_bswap16(x); }

size_t mbsnrtowcs(wchar_t* d, const char** src, size_t bytes, size_t n, mbstate_t* state) {
    static mbstate_t own;
    const char *s = *src, *end = s + bytes;
    size_t count = 0;
    if (!state) state = &own;
    while (s < end && (!d || count < n)) {
        wchar_t c;
        size_t k = mbrtowc(&c, s, (size_t)(end - s), state);
        if (k == (size_t)-1) { if (d) *src = s; return k; }
        if (k == (size_t)-2) { s = end; break; }     /* (the start of a character: kept in state) */
        if (d) d[count] = c;
        if (!c) { if (d) *src = NULL; return count; }
        count++;
        s += k;
    }
    if (d) *src = s;
    return count;
}

size_t wcsnrtombs(char* d, const wchar_t** src, size_t chars, size_t n, mbstate_t* state) {
    static mbstate_t own;
    const wchar_t* s = *src;
    size_t count = 0;
    if (!state) state = &own;
    for (; chars; chars--, s++) {
        char b[8];
        size_t k = wcrtomb(b, *s, state);
        if (k == (size_t)-1) { if (d) *src = s; return k; }
        if (d && k > n - count) break;
        if (d) memcpy(d + count, b, k);
        if (!*s) { if (d) *src = NULL; return count; }
        count += k;
    }
    if (d) *src = s;
    return count;
}
