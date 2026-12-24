/* SPDX-License-Identifier: BSD-2-Clause */
/* eithertest LIBRARY: loads the library for either C library (lib.cpp) and
 * runs its test. Built with the SDK's C library and with mlibc (build.sh). */
#include <dlfcn.h>
#include <stdio.h>

#ifndef WHO
#define WHO "the SDK's C library"
#endif

int main(int argc, char** argv) {
    /* a library that lacks something is an error of dlopen in both */
    for (int i = 2; i < argc; i++) {
        void* bad = dlopen(argv[i], RTLD_NOW | RTLD_GLOBAL);
        const char* e = bad ? NULL : dlerror();
        printf("%s: %s\n", argv[i], bad ? "LOADED" : e ? e : "no error text");
    }
    void* lib = dlopen(argc > 1 ? argv[1] : "libeithertest.so", RTLD_NOW | RTLD_GLOBAL);
    if (!lib) { printf("eithertest: %s\n", dlerror()); return 1; }
    int (*test)(const char*) = (int (*)(const char*))dlsym(lib, "either_test");
    if (!test) { printf("eithertest: %s\n", dlerror()); return 1; }
    return test(WHO) != 0;
}
