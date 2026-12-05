#-*- vi: set et ft=cmake ts=2 sts=2 sw=2 fenc=utf-8            :vi -*-┐
#─────────────────────────────────────────────────────────────────────┘
# AIWN: single C-side arch view, mirrored by c/aiwn_arch.h.  DetectArch
# names aarch64 "arm64"; keep that spelling out of the C sources.
if (ARCH STREQUAL "arm64")
  set(AIWN_ARCH_AARCH64 1)
  set(AIWN_ARCH_X86_64 0)
  set(AIWN_ARCH_WASM 0)
  set(AIWN_ARCH_RISCV64 0)
elseif (ARCH STREQUAL "x86_64")
  set(AIWN_ARCH_AARCH64 0)
  set(AIWN_ARCH_X86_64 1)
  set(AIWN_ARCH_WASM 0)
  set(AIWN_ARCH_RISCV64 0)
elseif (ARCH STREQUAL "riscv64")
  set(AIWN_ARCH_AARCH64 0)
  set(AIWN_ARCH_X86_64 0)
  set(AIWN_ARCH_WASM 0)
  set(AIWN_ARCH_RISCV64 1)
elseif (ARCH STREQUAL "wasm32")
  # AIWN: WebAssembly is a Harvard-architecture target: code and data live in
  # separate address spaces, function pointers are table indices and there are
  # no physical registers, segment offsets or dual code mappings.  All of
  # those capabilities are switched off for wasm32.
  set(AIWN_ARCH_AARCH64 0)
  set(AIWN_ARCH_X86_64 0)
  set(AIWN_ARCH_WASM 1)
  set(AIWN_ARCH_RISCV64 0)
else ()
  message(FATAL_ERROR "Unsupported AIWN architecture: ${ARCH}")
endif ()
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/generated.h.in"
               "${CMAKE_CURRENT_BINARY_DIR}/generated.h" @ONLY)
# AIWN: fail early on a BSD target even if c/ is configured as a standalone
# subdirectory; the root CMakeLists emits the same error before any target is
# created.  MIR is the only backend that uses MemGetWritePtr/MemGetExecPtr for
# every JIT write and relocation patch.
if (AIWN_OS_BSD_WX)
  string(TOUPPER "${AIWN_BACKEND}" AIWN_BACKEND_UPPER)
  if (AIWN_BACKEND_UPPER STREQUAL "CRANELIFT")
    message(FATAL_ERROR
      "AIWN_BACKEND=CRANELIFT is not supported on ${AIWN_OS_UPPER}: "
      "OpenBSD/NetBSD W^X requires the MIR backend's dual RX/RW mapping.")
  endif ()
endif ()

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
# AIWN: the CL_* contract is consumed by both the MIR and Cranelift backends,
# so cl_bridge.c is not x86-only.
list(APPEND C_SOURCES cl_bridge.c)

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
# AIWN: -fno-ret-protector is a Clang-only flag (OpenBSD's base clang enables
# the return-address protector by default).  GCC 11 from packages rejects it,
# and GCC's stack protector is already disabled by -fno-stack-protector above.
if (CMAKE_SYSTEM_NAME STREQUAL "OpenBSD" AND CMAKE_C_COMPILER_ID MATCHES "Clang")
  list(APPEND COMP_OPTS -fno-ret-protector)
endif ()
elseif (ARCH STREQUAL "arm64")
  # AAPCS64: x28 is the HolyC TLS pointer (__fsgs[2], see c/multic.c).  It is
  # not a platform register on Linux (unlike x18 on Darwin), but it is
  # callee-saved, so no generated code may clobber it.  -ffixed-x28 is also
  # applied globally from the root CMakeLists for every C/C++ target.
  if (NOT APPLE)
    list(APPEND COMP_OPTS -fno-plt)
  endif ()
elseif (ARCH STREQUAL "riscv64")
  # RISC-V SysV: tp is the thread pointer, reserved by the toolchain for
  # __thread.  Fs/Gs are TLS-relative slots (c/multic.c), so no extra fixed
  # register is needed.  The MIR generator emits RV64IMAFDC; -fno-plt keeps
  # PLT stubs out of the code heap's direct-call paths.
  list(APPEND COMP_OPTS -fno-plt)
endif()

target_sources(${PROJECT_NAME} PRIVATE ${C_SOURCES})
if (AIWN_WASM)
  target_sources(${PROJECT_NAME} PRIVATE wasm_state.c wasm_misc.c
                 aiwn_wasm_bundle.c wasm_disasm.c)
endif ()
if (AIWN_WASM_HCRT)
  target_sources(${PROJECT_NAME} PRIVATE wasm_hcrt_native.c aiwn_wasm_bundle.c)
  target_compile_definitions(${PROJECT_NAME} PRIVATE AIWN_WASM_HCRT=1)
endif ()
target_compile_options(${PROJECT_NAME} PRIVATE ${COMP_OPTS})
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# AIWN: selectable code generator.  The cache option is declared in the root
# CMakeLists so the BSD restriction can be checked before any target exists;
# this just validates the value and reports it.  MIR is the default; CRANELIFT
# builds the original Rust backend for A/B comparison on Linux/Windows only.
if (NOT AIWN_BACKEND_UPPER STREQUAL "MIR" AND NOT AIWN_BACKEND_UPPER STREQUAL "CRANELIFT")
  message(FATAL_ERROR "AIWN_BACKEND must be MIR or CRANELIFT, got '${AIWN_BACKEND}'")
endif ()
message(STATUS "AIWN backend: ${AIWN_BACKEND_UPPER}")

if (AIWN_BACKEND_UPPER STREQUAL "MIR")
# AIWN: MIR backend.  MIR is a small C JIT library vendored under vendor/mir.
# On wasm32 its generator is mir-gen-wasm.c (WebAssembly module emitter).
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
if (AIWN_WASM OR APPLE)
  # Clang cannot accept the MIR sources' implicit pointer conversions in C++.
  # Use the C-native HTAB mid-end; the separate Abseil bridge remains C++.
  set_source_files_properties("${MIR_DIR}/mir.cc" "${MIR_DIR}/mir-gen.cc"
    PROPERTIES LANGUAGE C COMPILE_OPTIONS "-x;c")
  target_compile_definitions(backend_c PRIVATE AIWN_MIR_C_ONLY=1)
endif ()
if (APPLE AND ARCH STREQUAL "arm64")
  target_compile_definitions(backend_c PRIVATE AIWN_MIR_APPLE_JIT=1)
endif ()
# AIWN: the vendored MIR sources are C translated to C++; -fpermissive keeps
# the many implicit void* conversions legal while the C API stays unchanged.
if (AIWN_WASM_HCRT)
  target_compile_definitions(backend_c PRIVATE AIWN_WASM_HCRT=1
    AIWN_MIR_WASM_EMIT=1 AIWN_MIR_WASM_NATIVE_JIT=1)
endif ()
target_compile_options(backend_c PRIVATE
  -fno-exceptions -fno-stack-protector -Wno-unused-parameter
  $<$<C_COMPILER_ID:GNU>:-Wno-psabi>
  $<$<CXX_COMPILER_ID:GNU>:-Wno-psabi>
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
# AIWN: GCC 11 from OpenBSD packages emits an undefined `__builtin_thread_pointer`
# symbol for x86_64 (base clang does not).  mimalloc auto-enables that builtin
# for GCC >= 11; disable it so the FS:0 TLS-slot fallback is used instead.
if (AIWN_OS_BSD_WX AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
  target_compile_definitions(mimalloc_override PRIVATE MI_USE_BUILTIN_THREAD_POINTER=0)
endif ()
set_target_properties(mimalloc_override PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS YES
  POSITION_INDEPENDENT_CODE ON)
target_compile_options(mimalloc_override PRIVATE -fno-exceptions -Wno-unused-parameter)
# $<TARGET_OBJECTS> forces the object into the link even though no aiwnios
# source references an mi_* symbol directly -- required for ELF interposition.
# AIWN: on NetBSD, libc's pthread_atfork()/arc4random_buf() initialization
# calls malloc before the C runtime is ready; mimalloc's interposer recurses
# into itself and faults.  No in-tree code needs mimalloc, so skip the global
# override on W^X BSD targets and use the system allocator there.
option(AIWN_NO_MIMALLOC "Do not interpose mimalloc over malloc (debug/ASan builds)" OFF)
# AIWN: on WASM, Emscripten internals allocate through emscripten_builtin_*
# (dlmalloc) while an interposed malloc/free would route to mimalloc; freeing a
# dlmalloc chunk through mimalloc (or vice versa) corrupts the heap.  Use the
# platform allocator there.
# Darwin's allocator is shared with the Cocoa/SDL frameworks.
if (NOT AIWN_OS_BSD_WX AND NOT AIWN_NO_MIMALLOC AND NOT AIWN_WASM AND NOT APPLE)
  target_sources(aiwnios PRIVATE $<TARGET_OBJECTS:mimalloc_override>)
endif ()

target_link_libraries(aiwnios PRIVATE backend_c backend_cxx m)

else ()
# AIWN: Cranelift backend (native x86_64/arm64/riscv64, native WASM HCRT emitter,
# or wasm64 Emscripten in-browser JIT).
find_program(CARGO_EXECUTABLE cargo REQUIRED)
set(CRANELIFT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../cranelift_backend")
if (AIWN_WASM AND NOT AIWN_RUST_TARGET)
  set(AIWN_RUST_TARGET "wasm64-unknown-unknown")
endif ()
if (NOT AIWN_RUST_TARGET)
  set(AIWN_RUST_TARGET "")
endif ()
if (AIWN_WASM_HCRT OR AIWN_WASM)
  set(CRANELIFT_TARGET_DIR "${CMAKE_CURRENT_BINARY_DIR}/cranelift-target")
else ()
  set(CRANELIFT_TARGET_DIR "${CRANELIFT_DIR}/target")
endif ()
if (AIWN_RUST_TARGET)
  set(CRANELIFT_LIB "${CRANELIFT_TARGET_DIR}/${AIWN_RUST_TARGET}/release/libcranelift_backend.a")
else ()
  set(CRANELIFT_LIB "${CRANELIFT_TARGET_DIR}/release/libcranelift_backend.a")
endif ()
set(CRANELIFT_CFLAGS "-fno-exceptions -fno-omit-frame-pointer -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables")
if (ARCH STREQUAL "x86_64")
  string(APPEND CRANELIFT_CFLAGS " -mno-red-zone")
elseif (ARCH STREQUAL "arm64")
  # Any C compiled by cc inside the crate must keep x28 free for HolyC TLS.
  string(APPEND CRANELIFT_CFLAGS " -ffixed-x28")
endif ()
set(CRANELIFT_CARGO_ENV "CC=${CMAKE_C_COMPILER}" "CFLAGS=${CRANELIFT_CFLAGS}")
if (AIWN_WASM)
  set(CRANELIFT_CARGO_ENV
    "CARGO_INCREMENTAL=0"
    "CARGO_PROFILE_RELEASE_LTO=off"
    "CARGO_PROFILE_RELEASE_CODEGEN_UNITS=1"
    "CARGO_PROFILE_RELEASE_OPT_LEVEL=s")
elseif (ARCH STREQUAL "arm64" OR (ARCH STREQUAL "riscv64" AND CMAKE_CROSSCOMPILING))
  # AIWN: this nightly's rustc SIGSEGVs on the host-targeted `-C
  # target-cpu=native` / fat-LTO / incremental combination when cross-building
  # the aarch64 staticlib (see cranelift_backend/.cargo/config.toml).  Disable
  # those for the cross target only; native builds keep the original profile.
  list(APPEND CRANELIFT_CARGO_ENV
    "CARGO_INCREMENTAL=0"
    "CARGO_PROFILE_RELEASE_LTO=off"
    "CARGO_PROFILE_RELEASE_CODEGEN_UNITS=1")
endif ()
if (AIWN_RUST_TARGET AND NOT AIWN_WASM)
  string(REPLACE "-" "_" _rust_target_uc "${AIWN_RUST_TARGET}")
  string(TOUPPER "${_rust_target_uc}" _rust_target_uc)
  list(APPEND CRANELIFT_CARGO_ENV
    "CARGO_TARGET_${_rust_target_uc}_LINKER=${CMAKE_C_COMPILER}"
    "CC_${_rust_target_uc}=${CMAKE_C_COMPILER}")
endif ()
set(CRANELIFT_CARGO_ARGS build --release)
if (AIWN_WASM)
  list(APPEND CRANELIFT_CARGO_ARGS -Z build-std=std,panic_abort --features wasm-hcrt --target-dir "${CRANELIFT_TARGET_DIR}")
elseif (AIWN_WASM_HCRT)
  list(APPEND CRANELIFT_CARGO_ARGS --features wasm-hcrt --target-dir "${CRANELIFT_TARGET_DIR}")
endif ()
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
          "${CRANELIFT_DIR}/src/wasm_export.rs"
          ${CRANELIFT_VENDOR_SOURCES}
  COMMENT "Building Cranelift backend")
add_custom_target(cranelift_backend DEPENDS "${CRANELIFT_LIB}")
add_dependencies(aiwnios cranelift_backend)
target_link_libraries(aiwnios PRIVATE "${CRANELIFT_LIB}" m)
endif ()

if (AIWN_WASM)
  set_target_properties(aiwnios PROPERTIES SUFFIX ".html")
endif ()

if (NOT WIN32)
  # libdl does not exist on Windows (GetProcAddress is in kernel32) or on
  # OpenBSD/NetBSD (dlopen(3) lives in libc there); winpthreads is already
  # pulled in by the mingw toolchain itself. Darwin supplies both through
  # libSystem, so do not pass ELF library names to the Mach-O linker.
  if (NOT APPLE)
    if (NOT AIWN_OS_BSD_WX)
      target_link_libraries(aiwnios PRIVATE dl)
    endif ()
    target_link_libraries(aiwnios PRIVATE pthread)
  endif ()
endif ()
