/* SPDX-License-Identifier: BSD-2-Clause */
/* /bin/meson: python3 /usr/share/meson/meson.py, with the same arguments */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char** argv) {
    char** a = calloc((size_t)argc + 2, sizeof(*a));
    if (!a) return 1;
    a[0] = "python3";
    a[1] = "/usr/share/meson/meson.py";
    if (argc > 1) memcpy(a + 2, argv + 1, (size_t)(argc - 1) * sizeof(*a));
    execv("/bin/python3", a);
    perror("meson: /bin/python3");
    return 127;
}
