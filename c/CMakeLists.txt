#-*- vi: set et ft=cmake ts=2 sts=2 sw=2 fenc=utf-8            :vi -*-┐
#─────────────────────────────────────────────────────────────────────┘
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/generated.h.in"
               "${CMAKE_CURRENT_BINARY_DIR}/generated.h" @ONLY)

set(CMAKE_C_FLAGS_RELEASE "-O3")
set(C_SOURCES
  "${CMAKE_CURRENT_SOURCE_DIR}/aiwn.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/bungis.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/cir.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/cque.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/dbg.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/except.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/ffi_gen.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/fs.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/tui.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/lex.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/logo.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/loader.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/lzw.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/main.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/mem.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/misc.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/multic.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/optpass.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/parser.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/socket.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/sound.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/ulock.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/windows.c")
if (ARCH STREQUAL "x86_64")
  list(APPEND C_SOURCES
    cl_bridge.c)
endif ()

add_executable(aiwnios ${C_SOURCES})
target_compile_options(aiwnios PRIVATE -Wstrict-prototypes -Werror-implicit-function-declaration -fno-exceptions)
set(COMP_OPTS
  -Wno-parentheses
  -Wno-strict-prototypes
  -Wno-pointer-sign
  -Wno-int-conversion
  -Wno-format
  -Wno-compare-distinct-pointer-types
  -Wno-incompatible-pointer-types 
  -Wno-pointer-integer-compare
  -Wno-address-of-packed-member
  -fno-math-errno
  -fno-trapping-math
  -fno-exceptions
  -fno-omit-frame-pointer
  -fno-stack-protector
  -fno-unwind-tables
  -fno-asynchronous-unwind-tables
  -fno-strict-aliasing
  -Wnull-dereference
)
target_compile_definitions(aiwnios PRIVATE _GNU_SOURCE=1)
if (NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
  list(APPEND COMP_OPTS
    -fno-signaling-nans
    -Wno-discarded-qualifiers)
endif ()

if (ARCH STREQUAL "x86_64")
  if (WIN32)
    # Win64 has no red zone (and no CET shadow stack / PLT by default); the
    # corresponding GCC flags are ELF/Linux specific.
    list(APPEND COMP_OPTS -mno-red-zone -Wno-format-security)
  else ()
    list(APPEND COMP_OPTS -mno-shstk -fno-plt -mno-red-zone)
  endif ()
if (CMAKE_SYSTEM_NAME STREQUAL "OpenBSD")
  list(APPEND COMP_OPTS -fno-ret-protector)
endif ()
endif()

target_sources(${PROJECT_NAME} PRIVATE ${C_SOURCES})
target_compile_options(${PROJECT_NAME} PRIVATE ${COMP_OPTS})
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# Cranelift backend (Rust static library) — the only code generator.  Rust is
# mandatory: without cargo there is no backend, so fail loudly instead of
# producing a binary that cannot compile anything.
find_program(CARGO_EXECUTABLE cargo REQUIRED)
set(CRANELIFT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../cranelift_backend")
# A cross build must compile the Rust staticlib for the same target as the C
# sources, otherwise mingw is handed an ELF archive (with host glibc/stdio
# references in its objects).  The toolchain file sets AIWN_RUST_TARGET.
if (NOT AIWN_RUST_TARGET)
  set(AIWN_RUST_TARGET "")
endif ()
if (AIWN_RUST_TARGET)
  set(CRANELIFT_LIB "${CRANELIFT_DIR}/target/${AIWN_RUST_TARGET}/release/libcranelift_backend.a")
else ()
  set(CRANELIFT_LIB "${CRANELIFT_DIR}/target/release/libcranelift_backend.a")
endif ()
# CFLAGS here are consumed by the `cc` crate when it builds mimalloc's C
# sources.  Keep them target-neutral: -fno-plt / -mno-shstk are ELF features.
set(CRANELIFT_CFLAGS "-mno-red-zone -fno-exceptions -fno-omit-frame-pointer -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables")
set(CRANELIFT_CARGO_ENV "CC=${CMAKE_C_COMPILER}" "CFLAGS=${CRANELIFT_CFLAGS}")
if (AIWN_RUST_TARGET)
  # Cargo config env vars use the target triple uppercased with '-' -> '_'.
  string(REPLACE "-" "_" _rust_target_uc "${AIWN_RUST_TARGET}")
  string(TOUPPER "${_rust_target_uc}" _rust_target_uc)
  list(APPEND CRANELIFT_CARGO_ENV
    "CARGO_TARGET_${_rust_target_uc}_LINKER=${CMAKE_C_COMPILER}"
    "CC_${_rust_target_uc}=${CMAKE_C_COMPILER}")
endif ()
set(CRANELIFT_CARGO_ARGS build --release)
if (AIWN_RUST_TARGET)
  list(APPEND CRANELIFT_CARGO_ARGS --target ${AIWN_RUST_TARGET})
endif ()
# Cargo tracks its own sources, but the CMake custom command must also list
# them as dependencies: otherwise editing the vendored Cranelift fork produces
# no rebuild of the staticlib and the C binary silently links the old .a.
file(GLOB_RECURSE CRANELIFT_VENDOR_SOURCES CONFIGURE_DEPENDS
  "${CRANELIFT_DIR}/vendor/cranelift-codegen/src/*.rs"
  "${CRANELIFT_DIR}/vendor/cranelift-codegen/src/*.isle"
  "${CRANELIFT_DIR}/vendor/cranelift-codegen-meta/src/*.rs")
add_custom_command(
  OUTPUT "${CRANELIFT_LIB}"
  COMMAND "${CMAKE_COMMAND}" -E env ${CRANELIFT_CARGO_ENV} "${CARGO_EXECUTABLE}" ${CRANELIFT_CARGO_ARGS}
  WORKING_DIRECTORY "${CRANELIFT_DIR}"
  DEPENDS "${CRANELIFT_DIR}/Cargo.toml"
          "${CRANELIFT_DIR}/Cargo.lock"
          "${CRANELIFT_DIR}/build.rs"
          "${CRANELIFT_DIR}/cbindgen.toml"
          "${CMAKE_CURRENT_SOURCE_DIR}/../rust-toolchain.toml"
          "${CRANELIFT_DIR}/src/lib.rs"
          "${CRANELIFT_DIR}/src/hash.rs"
          "${CRANELIFT_DIR}/.cargo/config.toml"
          ${CRANELIFT_VENDOR_SOURCES}
  COMMENT "Building Cranelift backend")
add_custom_target(cranelift_backend DEPENDS "${CRANELIFT_LIB}")
add_dependencies(aiwnios cranelift_backend)
target_link_libraries(aiwnios PRIVATE "${CRANELIFT_LIB}" m)
if (NOT WIN32)
  # libdl does not exist on Windows (GetProcAddress is in kernel32) and
  # winpthreads is already pulled in by the mingw toolchain itself.
  target_link_libraries(aiwnios PRIVATE dl pthread)
endif ()
