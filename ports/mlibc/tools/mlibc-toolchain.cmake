# SPDX-License-Identifier: BSD-2-Clause
# mlibc-toolchain.cmake - CMake toolchain file for Banana OS programs built with mlibc:
#
#     cmake -DCMAKE_TOOLCHAIN_FILE=ports/mlibc/tools/mlibc-toolchain.cmake ...
#
# The compilers are banana-mlibc-cc and banana-mlibc-c++ (x86_64 only: the
# 32-bit system has no mlibc): static programs and libraries only. CMAKE_PREFIX_PATH says where the other
# libraries built for Banana OS are; the build machine's own (/usr,
# /usr/local) are never found.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER "${CMAKE_CURRENT_LIST_DIR}/banana-mlibc-cc")
set(CMAKE_CXX_COMPILER "${CMAKE_CURRENT_LIST_DIR}/banana-mlibc-c++")
set(CMAKE_AR ar CACHE FILEPATH "")
set(CMAKE_RANLIB ranlib CACHE FILEPATH "")
# (the build machine's system prefixes are not searched at all; ignoring
#  "/" instead would hide every prefix, CMAKE_PREFIX_PATH's too)
set(CMAKE_SYSTEM_IGNORE_PREFIX_PATH /usr /usr/local)
set(CMAKE_FIND_USE_CMAKE_SYSTEM_PATH FALSE)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# (a program of the build machine's pkg-config would name its libraries)
set(PKG_CONFIG_EXECUTABLE "" CACHE FILEPATH "")
