/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef _STRING_H
#define _STRING_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
void*  memcpy(void* dst, const void* src, size_t n);
void*  memmove(void* dst, const void* src, size_t n);
void*  memset(void* dst, int c, size_t n);
int    memcmp(const void* a, const void* b, size_t n);
void*  memchr(const void* s, int c, size_t n);
size_t strlen(const char* s);
size_t strnlen(const char* s, size_t max);
char*  strcpy(char* dst, const char* src);
char*  strncpy(char* dst, const char* src, size_t n);
char*  stpcpy(char* dst, const char* src);
char*  stpncpy(char* dst, const char* src, size_t n);
/* (common extensions, as glibc and musl have them) */
char*  strcasestr(const char* hay, const char* needle);
void*  memmem(const void* hay, size_t hlen, const void* needle, size_t nlen);
void*  memrchr(const void* s, int c, size_t n);
char*  strchrnul(const char* s, int c);
char*  strcat(char* dst, const char* src);
char*  strncat(char* dst, const char* src, size_t n);
int    strcmp(const char* a, const char* b);
int    strncmp(const char* a, const char* b, size_t n);
int    strcasecmp(const char* a, const char* b);
int    strncasecmp(const char* a, const char* b, size_t n);
char*  strchr(const char* s, int c);
char*  strrchr(const char* s, int c);
char*  strstr(const char* hay, const char* needle);
int    strcoll(const char* a, const char* b);
size_t strxfrm(char* d, const char* s, size_t n);
char*  strdup(const char* s);
char*  strndup(const char* s, size_t n);
char*  strtok(char* s, const char* delim);
char*  strtok_r(char* s, const char* delim, char** save);
char*  strsep(char** s, const char* delim);
size_t strspn(const char* s, const char* accept);
size_t strcspn(const char* s, const char* reject);
char*  strpbrk(const char* s, const char* accept);
size_t strlcpy(char* dst, const char* src, size_t n);
size_t strlcat(char* dst, const char* src, size_t n);
char*  strerror(int err);
int    strerror_r(int err, char* buf, size_t len);
char*  strsignal(int sig);
#ifdef __cplusplus
}
#endif
#endif
/* (as glibc: <strings.h> comes with it - bcopy, bzero, ffs...) */
#include <strings.h>
