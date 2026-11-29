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
  "${CMAKE_CURRENT_SOURCE_DIR}/direct_handoff.c" # AIWN: Stage 3 direct IR handoff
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

# AIWN: selectable code generator.  MIR is the default; CRANELIFT builds the
# original Rust backend for A/B comparison.  Both implement the same CL_*
# contract consumed by c/cl_bridge.c, so no C source changes are needed.
set(AIWN_BACKEND "MIR" CACHE STRING "Code generator: MIR or CRANELIFT")
set_property(CACHE AIWN_BACKEND PROPERTY STRINGS MIR CRANELIFT)
string(TOUPPER "${AIWN_BACKEND}" AIWN_BACKEND_UPPER)
if (NOT AIWN_BACKEND_UPPER STREQUAL "MIR" AND NOT AIWN_BACKEND_UPPER STREQUAL "CRANELIFT")
  message(FATAL_ERROR "AIWN_BACKEND must be MIR or CRANELIFT, got '${AIWN_BACKEND}'")
endif ()
message(STATUS "AIWN backend: ${AIWN_BACKEND_UPPER}")

if (AIWN_BACKEND_UPPER STREQUAL "MIR")
# AIWN: MIR backend.  MIR is a small C JIT library vendored under vendor/mir.
# c/backend.c implements the CL_* contract used by c/cl_bridge.c; c/hash.cc is
# a C++ wrapper over Abseil's flat_hash_map (FxHash + arena-owned keys).
set(MIR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/mir")
# AIWN: vendored MIR is compiled as C++ (the C API stays extern "C").  Its
# VARR/HTAB containers are MIR's own compact macros again: the Absl-backed
# experiment regressed bootstrap time by ~20% at commit e7e34b4.
add_library(backend_c STATIC
  "${CMAKE_CURRENT_SOURCE_DIR}/backend.c"
  "${MIR_DIR}/mir.cc"
  "${MIR_DIR}/mir-gen.cc")
target_include_directories(backend_c PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}" "${MIR_DIR}")
# IPO is inherited from the global AIWN_LTO policy in the top-level CMakeLists.
set_target_properties(backend_c PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS YES
  CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS ON)
# AIWN: the vendored MIR sources are C translated to C++; -fpermissive keeps
# the many implicit void* conversions legal while the C API stays unchanged.
target_compile_options(backend_c PRIVATE
  -fno-exceptions -fno-stack-protector -Wno-unused-parameter
  $<$<COMPILE_LANGUAGE:CXX>:-fpermissive>
  $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)

# AIWN: Abseil headers/link closure for the direct flat_hash containers used
# by the MIR egraph and opt-pass tables (VARR/HTAB-native MIR stays compact).
target_link_libraries(backend_c PUBLIC absl::inlined_vector absl::raw_hash_set)
add_library(backend_cxx STATIC "${CMAKE_CURRENT_SOURCE_DIR}/hash.cc")
target_include_directories(backend_cxx PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(backend_cxx PROPERTIES
  CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS ON)
target_compile_options(backend_cxx PRIVATE -fno-exceptions -fno-rtti)
# flat_hash_map is header-only; link the pruned Abseil closure directly (see
# vendor/abseil/CMakeLists.txt).  This keeps the dependency graph honest:
# backend_cxx's link interface names only absl::raw_hash_set, whose pruned
# interface carries the few .cc-bearing libraries actually needed.
target_link_libraries(backend_cxx PUBLIC absl::raw_hash_set absl::inlined_vector)

# AIWN: vendored mimalloc v3.7.1.  Build the single-file static library and put
# its object straight into the executable so mimalloc's malloc/calloc/realloc/
# free definitions interpose our own C/C++ code *and* dynamically linked
# libraries.  This is a process-wide drop-in override for generic libc malloc
# traffic only: the Aiwnios heap allocator is deliberately left untouched, so
# its CMemUnused header, MSize(), per-task heap dispatch, bounds-check path and
# RWX code-heap backing keep the exact same ABI.
set(MIMALLOC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/mimalloc")
add_library(mimalloc_override OBJECT "${MIMALLOC_DIR}/src/static.c")
target_include_directories(mimalloc_override PRIVATE "${MIMALLOC_DIR}/include")
# AIWN: the project overrides CMAKE_C_FLAGS_RELEASE with bare -O3 (no
# -DNDEBUG), so mimalloc's decl.h would default to MI_DEBUG=2 -- assertions,
# encoded free lists, padding and guarded pages cost ~30% of bootstrap time.
# Force the release allocator explicitly.
target_compile_definitions(mimalloc_override PRIVATE MI_STATIC_LIB MI_MALLOC_OVERRIDE=1 MI_DEBUG=0)
set_target_properties(mimalloc_override PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS YES
  POSITION_INDEPENDENT_CODE ON)
target_compile_options(mimalloc_override PRIVATE -fno-exceptions -Wno-unused-parameter)
# $<TARGET_OBJECTS> forces the object into the link even though no aiwnios
# source references an mi_* symbol directly -- required for ELF interposition.
target_sources(aiwnios PRIVATE $<TARGET_OBJECTS:mimalloc_override>)

target_link_libraries(aiwnios PRIVATE backend_c backend_cxx m)

else ()
# AIWN: original Cranelift backend, retained for A/B comparison.  Restored
# from the pre-MIR CMake rules; the Rust staticlib is built with cargo.
find_program(CARGO_EXECUTABLE cargo REQUIRED)
set(CRANELIFT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../cranelift_backend")
if (NOT AIWN_RUST_TARGET)
  set(AIWN_RUST_TARGET "")
endif ()
if (AIWN_RUST_TARGET)
  set(CRANELIFT_LIB "${CRANELIFT_DIR}/target/${AIWN_RUST_TARGET}/release/libcranelift_backend.a")
else ()
  set(CRANELIFT_LIB "${CRANELIFT_DIR}/target/release/libcranelift_backend.a")
endif ()
set(CRANELIFT_CFLAGS "-mno-red-zone -fno-exceptions -fno-omit-frame-pointer -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables")
set(CRANELIFT_CARGO_ENV "CC=${CMAKE_C_COMPILER}" "CFLAGS=${CRANELIFT_CFLAGS}")
if (AIWN_RUST_TARGET)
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
          "${CRANELIFT_DIR}/src/inline.rs"
          ${CRANELIFT_VENDOR_SOURCES}
  COMMENT "Building Cranelift backend")
add_custom_target(cranelift_backend DEPENDS "${CRANELIFT_LIB}")
add_dependencies(aiwnios cranelift_backend)
target_link_libraries(aiwnios PRIVATE "${CRANELIFT_LIB}" m)
endif ()

if (NOT WIN32)
  # libdl does not exist on Windows (GetProcAddress is in kernel32) and
  # winpthreads is already pulled in by the mingw toolchain itself.
  target_link_libraries(aiwnios PRIVATE dl pthread)
endif ()
