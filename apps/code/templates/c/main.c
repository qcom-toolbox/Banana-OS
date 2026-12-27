/* @NAME@ - press F5 to compile and run it */
#include <stdio.h>
#include <string.h>

int main(void) {
    char name[128];
    printf("Hello from C!\nWhat is your name? ");
    fflush(stdout);
    if (fgets(name, sizeof(name), stdin)) {
        name[strcspn(name, "\n")] = 0;
        printf("Nice to meet you, %s.\n", name);
    }
    return 0;
}
