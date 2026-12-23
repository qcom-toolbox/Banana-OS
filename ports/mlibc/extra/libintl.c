/* SPDX-License-Identifier: BSD-2-Clause */
/* gettext without catalogs (libintl.h): what glibc's answers when there is
 * none for the program or the language */
#include <libintl.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

char *gettext(const char *s) { return (char *)s; }
char *dgettext(const char *d, const char *s) { (void)d; return (char *)s; }
char *dcgettext(const char *d, const char *s, int c) { (void)d; (void)c; return (char *)s; }
char *ngettext(const char *a, const char *b, unsigned long n) { return (char *)(n == 1 ? a : b); }
char *dngettext(const char *d, const char *a, const char *b, unsigned long n) { (void)d; return ngettext(a, b, n); }
char *dcngettext(const char *d, const char *a, const char *b, unsigned long n, int c) { (void)d; (void)c; return ngettext(a, b, n); }

/* the name last set, and the folder and codeset of the domain last asked for */
static char *keep(char **slot, const char *s) {
    char *c = strdup(s);
    if (!c)
        return NULL;
    free(*slot);
    return *slot = c;
}
char *textdomain(const char *d) {
    static char *now;
    if (d)
        return keep(&now, *d ? d : "messages");
    return now ? now : "messages";
}
char *bindtextdomain(const char *d, const char *folder) {
    static char *now;
    if (!d || !*d) {
        errno = EINVAL;
        return NULL;
    }
    if (folder)
        return keep(&now, folder);
    return now ? now : "/usr/share/locale";
}
char *bind_textdomain_codeset(const char *d, const char *set) {
    static char *now;
    if (!d || !*d)
        return NULL;
    return set ? keep(&now, set) : now;
}
