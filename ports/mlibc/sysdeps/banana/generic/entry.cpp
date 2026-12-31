// SPDX-License-Identifier: MIT
// Banana OS starts a program at _banana_start(api, argc, argv) (crt1.S): the
// system's call table, then the arguments - the environment follows argv's
// NULL. A system that reads crt1.S's abi note gives no table (api: NULL):
// the program's own is used then (abi_table.c, generated from
// abi/syscalls.list), whose stubs make each call by its number. mlibc's start wants the System V stack (argc, argv, NULL, envp, NULL,
// the auxiliary vector): it is made here, on this stack. The kernel has
// relocated the program already (static PIE); mlibc finds its program
// headers itself (__ehdr_start), so the auxiliary vector is empty.
// first: its field names (si_addr...) are macros in <signal.h>
#include <banana_api.h>
#include <stdint.h>
#include <stdlib.h>
#include <mlibc/elf/startup.h>

extern "C" void __dlapi_enter(uintptr_t *);
extern char **environ;

extern "C" {
extern banana_api_t __banana_own;      // abi_table.c
const banana_api_t *__banana = &__banana_own;   // (the system's, if it gives one: the starts below)
extern char __banana_release[16];      // its os_version (hidden there)
[[gnu::visibility("default")]] int __banana_tableless;   // 1: the system gave no table (docs/ABI.md)
}

// the program's own table: the release the kernel's would have said
static void own_table() {
	char *release = __banana_release;
	int fd = __banana_own.open("/proc/sys/kernel/osrelease", BANANA_O_READ);
	long n = fd >= 0 ? __banana_own.read(fd, release, sizeof(__banana_release) - 1) : -1;
	if (fd >= 0)
		__banana_own.close(fd);
	while (n > 0 && (release[n - 1] == '\n' || release[n - 1] == ' '))
		n--;
	release[n > 0 ? n : 0] = 0;
}

// (built for users: the system need not move /home/banana for it -
// unless BANANA_LEGACY=1 asks, as the SDK's start does)
static void say_modern(const banana_api_t *api, char **envp) {
	if (api->version < 35 || api->size <= __builtin_offsetof(banana_api_t, auth) || !api->auth)
		return;
	for (char **e = envp; e && *e; e++)
		if (!__builtin_strcmp(*e, "BANANA_LEGACY=1"))
			return;
	api->auth(BANANA_AUTH_MODERN, nullptr, nullptr, nullptr);
}

// ABI 2 (crt1.S's note): the kernel started the program with the System V
// stack - argc, argv, envp, the auxiliary vector - and gave it no table.
extern "C" [[noreturn, gnu::visibility("default")]] void __mlibc_banana_start(uintptr_t *sp,
		int (*main_fn)(int argc, char *argv[], char *env[])) {
	own_table();
	__banana = &__banana_own;
	__banana_tableless = 1;
	int argc = (int)sp[0];
	say_modern(__banana, reinterpret_cast<char **>(sp + 1 + argc + 1));

	__dlapi_enter(sp);

	auto result = main_fn(mlibc::entry_stack.argc, mlibc::entry_stack.argv, environ);
	exit(result);
}

// an older kernel: _banana_start(api, argc, argv) - its table (or, ABI 1,
// none), then the arguments, the environment after argv's NULL; mlibc's
// start wants the System V stack, made here
extern "C" [[noreturn]] void __mlibc_banana_entry(const banana_api_t *api, int argc, char **argv,
		int (*main_fn)(int argc, char *argv[], char *env[])) {
	if (!api) {
		own_table();
		api = &__banana_own;
		__banana_tableless = 1;
	}
	__banana = api;
	if (api->magic != BANANA_API_MAGIC)
		__builtin_trap();
	int nenv = 0;
	char **envp = nullptr;
	if (argv && !argv[argc] && argv[argc + 1]) {
		envp = argv + argc + 1;
		while (envp[nenv])
			nenv++;
	}
	size_t words = 1 + (size_t)argc + 1 + (size_t)nenv + 1 + 2 + 2;
	uintptr_t *stack = static_cast<uintptr_t *>(__builtin_alloca(words * sizeof(uintptr_t)));
	size_t k = 0;
	stack[k++] = (uintptr_t)argc;
	for (int i = 0; i < argc; i++)
		stack[k++] = (uintptr_t)argv[i];
	stack[k++] = 0;
	for (int i = 0; i < nenv; i++)
		stack[k++] = (uintptr_t)envp[i];
	stack[k++] = 0;
	stack[k++] = 6;            // AT_PAGESZ
	stack[k++] = 4096;
	stack[k++] = 0;            // AT_NULL
	stack[k++] = 0;

	say_modern(api, envp);

	__dlapi_enter(stack);

	auto result = main_fn(mlibc::entry_stack.argc, mlibc::entry_stack.argv, environ);
	exit(result);
}
