/* SPDX-License-Identifier: GPL-3.0-or-later */
/* confine [-k WHAT,...] [-r PATH]... [-x PATH]... [-w PATH]... COMMAND [ARGUMENT...]:
 * runs a command that may do no more than what is said here (<confine.h>). It
 * always has the system's programs and libraries to run and /etc to read, and the
 * terminal it was started on; its user's files, the network, windows... only when asked. */
#include "tools.h"
#include <confine.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const struct { const char* name; unsigned bit; const char* what; } KEEP[] = {
    { "net", CONFINE_NET, "the network" },
    { "udp", CONFINE_UDP, "only datagrams (UDP), and looking names up" },
    { "window", CONFINE_WINDOW, "windows, the keyboard and the mouse in them" },
    { "clipboard", CONFINE_CLIPBOARD, "the clipboard" },
    { "audio", CONFINE_AUDIO, "sound" },
    { "mic", CONFINE_MIC, "the microphone" },
    { "camera", CONFINE_CAMERA, "the camera" },
    { "gpu", CONFINE_GPU, "the graphics card" },
    { "ipc", CONFINE_IPC, "shared memory, semaphores, queues and sockets by name" },
};
#define NKEEP (sizeof(KEEP) / sizeof(KEEP[0]))

static int usage(FILE* to) {
    fputs("usage: confine [-k WHAT[,WHAT...]] [-r PATH]... [-x PATH]... [-w PATH]... COMMAND [ARGUMENT...]\n"
          "Runs COMMAND, which may then only read the system's files and use this terminal, and:\n"
          "  -r PATH   read that file, or what is in that folder\n"
          "  -x PATH   and run the programs there\n"
          "  -w PATH   read and change it, and make and remove things in it\n"
          "  -k WHAT   keep:\n", to);
    for (unsigned i = 0; i < NKEEP; i++) fprintf(to, "              %-10s %s\n", KEEP[i].name, KEEP[i].what);
    return to == stderr ? 125 : 0;
}

/* is there such a command? Asked while everything can still be looked at: PATH
 * names folders of the user's own (~/.local/bin), and a command that is nowhere
 * would be one it may not run */
static int exists(const char* name) {
    const char* p = getenv("PATH");
    char b[4096];
    if (strchr(name, '/') || !p) return 1;
    for (;;) {
        size_t n = strcspn(p, ":");
        if (snprintf(b, sizeof(b), "%.*s/%s", n ? (int)n : 1, n ? p : ".", name) < (int)sizeof(b) && access(b, F_OK) == 0) return 1;
        if (!p[n]) return 0;
        p += n + 1;
    }
}

int confine_main(int argc, char** argv) {
    static const char* const SYSTEM[] = { "x/bin", "x/usr", "x/lib", "x/apps", "x/system", "r/etc" };
    enum { NSYS = sizeof(SYSTEM) / sizeof(SYSTEM[0]) };
    const char** paths = (const char**)calloc((size_t)argc + NSYS + 1, sizeof(char*));
    unsigned keep = CONFINE_EXEC;
    int n = 0, c;
    if (!paths) { perror("confine"); return 125; }
    for (int i = 0; i < NSYS; i++) paths[n++] = SYSTEM[i];
    if (argc > 1 && !strcmp(argv[1], "--help")) return usage(stdout);
    while ((c = getopt(argc, argv, "+hk:r:x:w:")) != -1) {
        if (c == 'h') return usage(stdout);
        if (c == '?') return usage(stderr);
        if (c == 'k') {
            for (char* w = strtok(optarg, ","); w; w = strtok(NULL, ",")) {
                unsigned i = 0;
                while (i < NKEEP && strcmp(w, KEEP[i].name)) i++;
                if (i == NKEEP) { fprintf(stderr, "confine: it cannot keep \"%s\": that is not one of the things -h names\n", w); return 125; }
                keep |= KEEP[i].bit;
            }
            continue;
        }
        if (access(optarg, F_OK) != 0) { fprintf(stderr, "confine: %s: %s\n", optarg, strerror(errno)); return 125; }
        char* p = (char*)malloc(strlen(optarg) + 2);
        if (!p) { perror("confine"); return 125; }
        p[0] = (char)c;
        strcpy(p + 1, optarg);
        paths[n++] = p;
    }
    if (optind >= argc) return usage(stderr);
    int known = exists(argv[optind]);
    if (confine(keep, paths) != 0) {
        fprintf(stderr, "confine: %s\n", errno == ENOSYS ? "this system cannot (it is older, or the 32-bit one): nothing was started" : strerror(errno));
        return 125;
    }
    execvp(argv[optind], argv + optind);
    if (errno == EACCES && !known) errno = ENOENT;
    fprintf(stderr, "confine: %s: %s\n", argv[optind], strerror(errno));
    return errno == ENOENT ? 127 : 126;
}
