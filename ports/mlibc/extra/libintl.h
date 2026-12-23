/* SPDX-License-Identifier: BSD-2-Clause */
/* <libintl.h>: a program's translated messages. The system has no
 * catalogs of them: each message is its own translation, as with glibc
 * when it finds no catalog. */
#ifndef _LIBINTL_H
#define _LIBINTL_H
#ifdef __cplusplus
extern "C" {
#endif
char* gettext(const char* msgid) __attribute__((__format_arg__(1)));
char* dgettext(const char* domain, const char* msgid) __attribute__((__format_arg__(2)));
char* dcgettext(const char* domain, const char* msgid, int category) __attribute__((__format_arg__(2)));
char* ngettext(const char* one, const char* many, unsigned long n)
    __attribute__((__format_arg__(1), __format_arg__(2)));
char* dngettext(const char* domain, const char* one, const char* many, unsigned long n)
    __attribute__((__format_arg__(2), __format_arg__(3)));
char* dcngettext(const char* domain, const char* one, const char* many, unsigned long n, int category)
    __attribute__((__format_arg__(2), __format_arg__(3)));
char* textdomain(const char* domain);
char* bindtextdomain(const char* domain, const char* folder);
char* bind_textdomain_codeset(const char* domain, const char* codeset);
#ifdef __cplusplus
}
#endif
#endif
