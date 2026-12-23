# SPDX-License-Identifier: GPL-3.0-or-later
# The libraries LibJS uses, for Banana OS: compiled from the same sources as
# the reference's (sources.json), under the names find_package() gives them.
# ICU's own build would first need its tools built for the build machine; of
# it, the engine takes the two libraries and the data file as it is shipped.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG")
add_compile_options(-ffunction-sections -fdata-sections $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>)
file(READ "${PROJECT_SOURCE_DIR}/sources.json" sources)
foreach(name simdutf fast_float zmij icu)
    string(JSON directory GET "${sources}" ${name} directory)
    set(${name}_source "${LIBJS_SOURCES}/${directory}")
endforeach()

add_library(simdutf STATIC "${simdutf_source}/src/simdutf.cpp")
target_include_directories(simdutf PRIVATE "${simdutf_source}/src" PUBLIC "${simdutf_source}/include")
add_library(simdutf::simdutf ALIAS simdutf)

add_library(zmij STATIC "${zmij_source}/zmij.cc")
target_include_directories(zmij PUBLIC "${zmij_source}")
add_library(zmij::zmij ALIAS zmij)

add_library(fast_float INTERFACE)
target_include_directories(fast_float INTERFACE "${fast_float_source}/include")
add_library(FastFloat::fast_float ALIAS fast_float)

# ICU: no files read, no libraries opened; its data (every locale) is in the program
enable_language(ASM)
file(GLOB icu_data "${icu_source}/source/data/in/icudt*l.dat")
string(REGEX REPLACE ".*/(icudt[0-9]+)l\\.dat$" "\\1_dat" icu_symbol "${icu_data}")
file(CONFIGURE OUTPUT icudata.S CONTENT [[
.section .rodata
.balign 16
.globl @icu_symbol@
.type @icu_symbol@,@object
@icu_symbol@:
.incbin "@icu_data@"
.size @icu_symbol@,.-@icu_symbol@
.section .note.GNU-stack,"",@progbits
]] @ONLY)
foreach(part common i18n)
    string(TOUPPER ${part} upper)
    file(GLOB files CONFIGURE_DEPENDS "${icu_source}/source/${part}/*.cpp")
    add_library(icu-${part} STATIC ${files})
    target_include_directories(icu-${part} PUBLIC "${icu_source}/source/common" "${icu_source}/source/i18n")
    target_compile_definitions(icu-${part} PRIVATE U_STATIC_IMPLEMENTATION U_${upper}_IMPLEMENTATION
        UCONFIG_NO_FILE_IO=1 U_ENABLE_DYLOAD=0 U_HAVE_MMAP=0)
endforeach()
target_sources(icu-common PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/icudata.S")
add_library(ICU::uc ALIAS icu-common)
add_library(ICU::data ALIAS icu-common)
add_library(ICU::i18n ALIAS icu-i18n)
