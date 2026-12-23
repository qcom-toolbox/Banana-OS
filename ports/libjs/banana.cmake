# SPDX-License-Identifier: GPL-3.0-or-later
# LibJS for Banana OS: what replaces upstream's helpers when CMakeLists.txt is
# configured with mlibc's toolchain file.

# In sections, for the linker to leave out what nothing calls.
add_compile_options(-ffunction-sections -fdata-sections)

# Rust: one library for all the crates LibJS links (rust/Cargo.toml), so that
# they share one std and are optimized together. Upstream's import_rust_crate()
# makes a library of each, with a std of its own.
set(rust_directory "${CMAKE_BINARY_DIR}/rust/${RUST_TARGET_TRIPLE}/release")
set(rust_library "${rust_directory}/libbanana_libjs.a")
string(REPLACE "-" "_" rust_target "${RUST_TARGET_TRIPLE}")
string(TOUPPER "${rust_target}" rust_target_upper)
list(JOIN RUSTC_TARGET_CPU_FLAGS " " rust_flags)
string(APPEND rust_flags " -Crelocation-model=pic -Ctarget-feature=+crt-static -Clink-self-contained=no")
add_custom_command(OUTPUT "${rust_library}"
    COMMAND ${CMAKE_COMMAND} -E env
        "CARGO_TARGET_${rust_target_upper}_RUSTFLAGS=${rust_flags}"
        "CARGO_TARGET_${rust_target_upper}_LINKER=${CMAKE_C_COMPILER}"
        "CC_${rust_target}=${CMAKE_C_COMPILER}" "CXX_${rust_target}=${CMAKE_CXX_COMPILER}" "AR_${rust_target}=${CMAKE_AR}"
        LADYBIRD_LINKS_AK=1 "LLVM_LIBC_INCLUDE_DIR=${LLVM_LIBC_INCLUDE_DIR}/llvm-libc"
        "${RUST_CARGO}" build --release --locked "--target=${RUST_TARGET_TRIPLE}"
            --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.toml" --target-dir "${CMAKE_BINARY_DIR}/rust"
    DEPENDS rust/Cargo.toml rust/Cargo.lock rust-toolchain.toml
    DEPFILE "${rust_directory}/libbanana_libjs.d"
    COMMENT "Building LibJS's Rust half"
    JOB_POOL cargo
)
add_custom_target(banana-rust DEPENDS "${rust_library}")

function(import_rust_crate)
    cmake_parse_arguments(PARSE_ARGV 0 ARG "PANIC_UNWIND;NO_DEFAULT_FEATURES"
        "MANIFEST_PATH;CRATE_NAME;FFI_OUTPUT_DIR;FFI_HEADER" "FEATURES;FFI_HEADERS;KEEP_SYMBOLS;ENVIRONMENT")
    set(headers "")
    if(ARG_FFI_HEADER)
        _rust_crate_sync_ffi_headers(CRATE_NAME ${ARG_CRATE_NAME} CARGO_OUTPUT "${rust_library}" DEPENDS banana-rust
            FFI_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}" FFI_HEADERS ${ARG_FFI_HEADER} OUTPUT_VAR headers)
    endif()
    add_custom_target(${ARG_CRATE_NAME}-build DEPENDS ${headers})
    add_dependencies(${ARG_CRATE_NAME}-build banana-rust)
    add_library(${ARG_CRATE_NAME} STATIC IMPORTED GLOBAL)
    set_target_properties(${ARG_CRATE_NAME} PROPERTIES IMPORTED_LOCATION "${rust_library}"
        INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(${ARG_CRATE_NAME} ${ARG_CRATE_NAME}-build)
endfunction()
