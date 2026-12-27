/* SPDX-License-Identifier: BSD-2-Clause */
/* java, javac, jar, jshell... - the commands of the Java package: each starts
 * the JDK program of its name (ports/openjdk/programs.sh), JAVA_HOME/bin/NAME.
 * JAVA_HOME: the environment variable, else the first of /usr/java/jdk (the
 * java package), /jdk, /mnt/jdk, ~/jdk or a drive that has a JDK. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char g_prog[512];

static int has(const char* home, const char* name) {
    if (!home || !*home) return 0;
    snprintf(g_prog, sizeof(g_prog), "%s/bin/%s", home, name);
    return access(g_prog, X_OK) == 0;
}

int main(int argc, char** argv) {
    (void)argc;
    static const char* const homes[] = { "/usr/java/jdk", "/jdk", "/mnt/jdk", "/home/banana/jdk", "/mnt/usb/jdk", "/mnt/virtio/jdk", "/mnt/sata/jdk", NULL };
    const char* name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    if (!strncmp(name, "app-", 4)) name = "java";
    const char* home = getenv("JAVA_HOME");
    for (int i = 0; !has(home, name); i++) {
        if (!(home = homes[i])) {
            fprintf(stderr, "%s: no JDK found: JAVA_HOME, or /usr/java/jdk with bin/%s (the java package: pkg install java.bpk)\n", name, name);
            return 1;
        }
    }
    argv[0] = g_prog;
    execv(g_prog, argv);
    fprintf(stderr, "%s: %s: %s\n", name, g_prog, strerror(errno));
    return 1;
}
