/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * rdp [-u user] [-d domain] host[:port] - a Remote Desktop client, in
 * ring 3. The protocol is the kernel's own client (kernel/rdpclient.c),
 * compiled into this app; it reaches the network through the app's
 * sockets and gets the keyboard as scancodes from its window
 * (win_raw_keys). Asks for the password without showing it, then goes on
 * in the background (as the kernel's command did) while its window is open.
 */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include "rdpclient.h"

static void usage(void) {
    fputs("usage: rdp [-u user] [-d domain] host[:port]\n"
          "       connect to a Remote Desktop server (default port 3389). It opens a\n"
          "       window on the desktop - run `startx` first. NLA is used if a password\n"
          "       is given. The password is asked next, and not shown.\n", stderr);
}

/* a line from the terminal, not shown; -1 at its end */
static int read_secret(const char* prompt, char* buf, int cap) {
    struct termios t, was;
    int tty = isatty(0) && tcgetattr(0, &was) == 0;
    fputs(prompt, stdout);
    fflush(stdout);
    if (tty) { t = was; t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL); tcsetattr(0, TCSANOW, &t); }
    int n = 0, ok = 0;
    for (;;) {
        char c;
        if (read(0, &c, 1) != 1) break;
        if (c == '\n' || c == '\r') { ok = 1; break; }
        if (n < cap - 1) buf[n++] = c;
    }
    buf[n] = 0;
    if (tty) tcsetattr(0, TCSANOW, &was);
    fputc('\n', stdout);
    return ok || n ? n : -1;
}

int main(int argc, char** argv) {
    rdp_params_t p;
    memset(&p, 0, sizeof(p));
    const char* host = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-u") && i + 1 < argc) snprintf(p.user, sizeof(p.user), "%s", argv[++i]);
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) snprintf(p.domain, sizeof(p.domain), "%s", argv[++i]);
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(); return 0; }
        else if (argv[i][0] != '-' && !host) host = argv[i];
        else { usage(); return 2; }
    }
    if (!host) { usage(); return 2; }
    snprintf(p.host, sizeof(p.host), "%s", host);
    p.port = 3389;
    char* colon = strchr(p.host, ':');
    if (colon) {
        *colon = 0;
        long v = strtol(colon + 1, NULL, 10);
        if (v > 0 && v < 65536) p.port = (uint16_t)v;
    }
    if (!p.user[0]) {
        const char* u = getenv("USER");
        snprintf(p.user, sizeof(p.user), "%s", u && *u ? u : "banana");
    }
    char pw[128];
    if (read_secret("Password (empty for none): ", pw, sizeof(pw)) < 0) return 1;
    snprintf(p.password, sizeof(p.password), "%s", pw);
    memset(pw, 0, sizeof(pw));
    p.nla = p.password[0] ? 1 : 0;

    printf("rdp: connecting to %s:%u as %s...\n", p.host, p.port, p.user);
    fflush(stdout);
    /* the window goes on by itself: the shell gets its prompt back */
    pid_t child = fork();
    if (child > 0) { memset(&p, 0, sizeof(p)); return 0; }
    if (child == 0) setsid();
    int r = rdpclient_run(&p);
    memset(&p, 0, sizeof(p));
    return r ? 1 : 0;
}
