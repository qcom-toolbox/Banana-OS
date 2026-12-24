# SPDX-License-Identifier: BSD-2-Clause
# vcpkg triplet: the libraries Ladybird needs, for Banana OS (64-bit): static,
# built with banana-mlibc-cc / banana-mlibc-c++ (ports/mlibc/tools/mlibc-toolchain.cmake).
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_BUILD_TYPE release)
get_filename_component(_banana_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${_banana_root}/ports/mlibc/tools/mlibc-toolchain.cmake")
# mlibc's headers are in every object built with them (struct layouts, the
# numbers of constants), but vcpkg knows only this file, the toolchain file
# and the compiler: a package built with other headers would be taken from its
# cache. So their contents count as part of each package's ABI. (Not linux/,
# asm/ and asm-generic/: the build machine's copy of Linux's, which only add.)
file(GLOB_RECURSE _mlibc_headers "${_banana_root}/ports/mlibc/build/sysroot/include/*")
list(FILTER _mlibc_headers EXCLUDE REGEX "/include/(linux|asm|asm-generic)/")
set(VCPKG_HASH_ADDITIONAL_FILES "${_mlibc_headers}")
# (the toolchain hides the build machine's pkg-config; vcpkg points it at
#  the libraries built here)
set(VCPKG_CMAKE_CONFIGURE_OPTIONS "-DPKG_CONFIG_EXECUTABLE=/usr/bin/pkg-config")
# A cross build, though the build machine is x86_64 Linux too: Banana OS
# programs do not run there, so configure scripts and meson must not try.
# (only --host: vcpkg puts the value into a shell command, where ; ends it,
#  and some ports quote it as one argument; configure guesses --build.
#  OpenSSL's Configure is not autoconf and takes no --host)
if(NOT PORT STREQUAL "openssl")
    set(VCPKG_MAKE_BUILD_TRIPLET "--host=x86_64-banana-linux-gnu")
endif()
# (meson's find_library links -lfoo alone: banana-mlibc-cc looks in LIBRARY_PATH)
if(DEFINED CURRENT_INSTALLED_DIR)
    set(ENV{LIBRARY_PATH} "${CURRENT_INSTALLED_DIR}/lib")
endif()
set(VCPKG_MESON_CROSS_FILE "${CMAKE_CURRENT_LIST_DIR}/../banana-meson-cross.ini")
set(VCPKG_MESON_NATIVE_FILE "${CMAKE_CURRENT_LIST_DIR}/../banana-meson-native.ini")

# libdbus (the desktop backends Ladybird has on Linux; no bus in Banana OS,
# so they find none): its port refuses a static C runtime, which on Linux
# means nothing
if(PORT STREQUAL "dbus")
    set(VCPKG_CRT_LINKAGE dynamic)
endif()
