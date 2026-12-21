# Banana OS (https://github.com/qcom-toolbox/Banana-OS, ports/mlibc): the
# program calls the system through the table it is started with (banana_api.h)
sysdep_supported_options = {
	'posix': true,
	'linux': true,
	'glibc': true,
	'bsd': true,
}

rtld_sources += files(
	'generic/sysdeps.cpp',
)

libc_sources += files(
	'generic/abi_table.c',
	'generic/abi_font.c',
	'generic/entry.cpp',
	'generic/sysdeps.cpp',
	'generic/thread.cpp',
	'generic/files.cpp',
	'generic/process.cpp',
	'generic/signals.cpp',
	'generic/sockets.cpp',
	'generic/ufd.cpp',
)

if not no_headers
	install_headers(
		'include/banana_api.h',
	)
	install_subdir('include/abi-bits', install_dir: get_option('includedir'), follow_symlinks: true)
endif

if not headers_only
	crt = custom_target('crt1',
		build_by_default: true,
		command: c_compiler.cmd_array() + ['-c', '-o', '@OUTPUT@', '@INPUT@'],
		input: 'generic/crt1.S',
		output: 'crt1.o',
		install: true,
		install_dir: get_option('libdir')
	)
endif
