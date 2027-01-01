/* SPDX-License-Identifier: GPL-3.0-or-later */
/* newgrp [-l] [GROUP]: a shell whose files are that group's from now on;
 * sg GROUP [-c] COMMAND: one command. The system lets a program take a group
 * its user is in, and no other. localedef: this system has the locales C and
 * C.UTF-8 and makes no others, which POSIX has an exit status for. */
#include "tools.h"
#include <banana.h>
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int take_group(const char* me, const char* name, const struct passwd* pw) {
    gid_t g = pw->pw_gid;
    if (name) {
        struct group* gr = getgrnam(name);
        char* end;
        if (gr) g = gr->gr_gid;
        else {
            g = (gid_t)strtoul(name, &end, 10);
            if (!*name || *end) { fprintf(stderr, "%s: there is no group %s\n", me, name); return -1; }
        }
    }
    unsigned int id = g;
    int r = BANANA_HAS(__banana, proc_cred) ? __banana->proc_cred(BANANA_CRED_NEWGRP, &id, sizeof(id)) : -1;
    if (r == 0) return 0;
    if (r == -1) fprintf(stderr, "%s: %s is not in the group %s\n", me, pw->pw_name, name ? name : "");
    else fprintf(stderr, "%s: %s\n", me, strerror(-r));
    return -1;
}

int newgrp_main(int argc, char** argv) {
    int login = 0, i = 1;
    if (i < argc && (!strcmp(argv[i], "-l") || !strcmp(argv[i], "-"))) { login = 1; i++; }
    if (i < argc && !strcmp(argv[i], "--")) i++;
    if (argc - i > 1 || (i < argc && argv[i][0] == '-')) { fputs("usage: newgrp [-l] [GROUP]\n", stderr); return 2; }
    struct passwd* pw = getpwuid(getuid());
    if (!pw) { fputs("newgrp: who are you?\n", stderr); return 1; }
    if (take_group("newgrp", i < argc ? argv[i] : NULL, pw)) return 1;
    const char* sh = login ? pw->pw_shell : getenv("SHELL");
    if (!sh || sh[0] != '/') sh = pw->pw_shell && pw->pw_shell[0] == '/' ? pw->pw_shell : "/bin/sh";
    const char* base = strrchr(sh, '/') + 1;
    char zero[64];
    snprintf(zero, sizeof(zero), "%s%s", login ? "-" : "", base);
    if (login) {                                         /* (as at a login: that user's own surroundings) */
        const char* term = getenv("TERM");
        char* t = term ? strdup(term) : NULL;
        clearenv();
        if (t) setenv("TERM", t, 1);
        setenv("HOME", pw->pw_dir, 1);
        setenv("USER", pw->pw_name, 1);
        setenv("LOGNAME", pw->pw_name, 1);
        setenv("SHELL", sh, 1);
        setenv("PATH", "/usr/local/bin:/bin:/usr/bin:/apps", 1);
        if (chdir(pw->pw_dir) != 0 && chdir("/") != 0) {}
    }
    execl(sh, zero, (char*)NULL);
    fprintf(stderr, "newgrp: %s: %s\n", sh, strerror(errno));
    return errno == ENOENT ? 127 : 126;
}

int sg_main(int argc, char** argv) {
    int i = 2;
    if (i < argc && !strcmp(argv[i], "-c")) i++;
    if (argc < 3 || argc - i != 1 || argv[1][0] == '-') { fputs("usage: sg GROUP [-c] COMMAND\n", stderr); return 2; }
    struct passwd* pw = getpwuid(getuid());
    if (!pw || take_group("sg", argv[1], pw)) return 1;
    execl("/bin/sh", "sh", "-c", argv[i], (char*)NULL);
    perror("sg: /bin/sh");
    return 127;
}

int localedef_main(int argc, char** argv) {
    int c;
    while ((c = getopt(argc, argv, "cf:i:u:")) != -1)
        if (c == '?') { fputs("usage: localedef [-c] [-f CHARMAP] [-i SOURCE] [-u CODESET] NAME\n", stderr); return 4; }
    if (argc - optind != 1) { fputs("usage: localedef [-c] [-f CHARMAP] [-i SOURCE] [-u CODESET] NAME\n", stderr); return 4; }
    fputs("localedef: this system has the locales C and C.UTF-8 and makes no others\n", stderr);
    return 3;                                            /* (POSIX's: new locales are not supported) */
}
