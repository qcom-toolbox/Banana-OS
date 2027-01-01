# Banana OS (https://github.com/qcom-toolbox/Banana-OS, ports/mlibc): the
# program calls the system through the table it is started with (banana_api.h)
sysdep_supported_options = {
	'posix': true,
	'linux': true,
	'glibc': true,
	'bsd': true,
}

# the dynamic linker (ld.so, a shared build) has only what it uses and its
# own table of stubs; in the static library it is libc's own sysdeps
if library_type == 'shared'
	rtld_sources += files(
		'generic/rtld.cpp',
		'generic/rtld_table.c',
	)
else
	rtld_sources += files(
		'generic/sysdeps.cpp',
	)
endif

libc_sources += files(
	'generic/abi_table.c',
	'generic/abi_cancel.c',
	'generic/cancel.cpp',
	'generic/abi_font.c',
	'generic/entry.cpp',
	'generic/sysdeps.cpp',
	'generic/thread.cpp',
	'generic/files.cpp',
	'generic/process.cpp',
	'generic/signals.cpp',
	'generic/misc.cpp',
	'generic/sockets.cpp',
	'generic/resolve.cpp',
	'generic/ufd.cpp',
	# (build.sh: from extra/)
	'generic/extra_aio.c',
	'generic/extra_confine.c',
	'generic/extra_crypt.c',
	'generic/extra_glibc.c',
	'generic/extra_iconv.c',
	'generic/extra_ipc.c',
	'generic/extra_libintl.c',
	'generic/extra_linuxcall.c',
	'generic/extra_ndbm.c',
	'generic/extra_syscall.c',
	'generic/extra_uchar16.c',
	'generic/extra_xsi.c',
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

if not headers_only and library_type == 'shared'
	scrt = custom_target('Scrt1',
		build_by_default: true,
		command: c_compiler.cmd_array() + ['-c', '-o', '@OUTPUT@', '@INPUT@'],
		input: 'generic/Scrt1.S',
		output: 'Scrt1.o',
		install: true,
		install_dir: get_option('libdir')
	)
endif
