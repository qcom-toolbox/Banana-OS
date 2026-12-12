# SPDX-License-Identifier: BSD-2-Clause
cmake_minimum_required(VERSION 3.25)
project(skiatest CXX C)
set(CMAKE_CXX_STANDARD 20)
find_package(unofficial-skia CONFIG REQUIRED)
add_executable(skiatest main.cpp)
target_link_libraries(skiatest PRIVATE unofficial::skia::skia)
