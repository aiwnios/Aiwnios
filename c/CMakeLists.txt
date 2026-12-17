#-*- vi: set et ft=cmake ts=2 sts=2 sw=2 fenc=utf-8            :vi -*-┐
#─────────────────────────────────────────────────────────────────────┘
# single C-side arch view, mirrored by c/aiwn_arch.h.  DetectArch
# names aarch64 "arm64"; keep that spelling out of the C sources.
set(AIWN_ARCH_AARCH64 0)
set(AIWN_ARCH_X86_64 0)
set(AIWN_ARCH_WASM 0)
set(AIWN_ARCH_RISCV64 0)
set(AIWN_ARCH_E2K 0)
if (ARCH STREQUAL "arm64")
  set(AIWN_ARCH_AARCH64 1)
elseif (ARCH STREQUAL "x86_64")
  set(AIWN_ARCH_X86_64 1)
elseif (ARCH STREQUAL "riscv64")
  set(AIWN_ARCH_RISCV64 1)
elseif (ARCH STREQUAL "e2k")
  set(AIWN_ARCH_E2K 1)
elseif (ARCH STREQUAL "wasm32")
  set(AIWN_ARCH_WASM 1)
else ()
  message(FATAL_ERROR "Unsupported AIWN architecture: ${ARCH}")
endif ()
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/generated.h.in"
               "${CMAKE_CURRENT_BINARY_DIR}/generated.h" @ONLY)
# fail early on a BSD target even if c/ is configured as a standalone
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
  "${CMAKE_CURRENT_SOURCE_DIR}/direct_handoff.c" # Stage 3 direct IR handoff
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
# the CL_* contract is consumed by both the MIR and Cranelift backends,
# so cl_bridge.c is not x86-only.
list(APPEND C_SOURCES cl_bridge.c)

if (AIWN_JVM_EMBED)
  add_library(aiwnios SHARED ${C_SOURCES})
  target_compile_definitions(aiwnios PRIVATE AIWN_JVM_EMBED=1)
  target_link_options(aiwnios PRIVATE "-Wl,-Bsymbolic")
else ()
  add_executable(aiwnios ${C_SOURCES})
endif ()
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
# -fno-ret-protector is a Clang-only flag (OpenBSD's base clang enables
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
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" "${AIWN_AIR_INCLUDE_DIR}")

# selectable code generator.  The cache option is declared in the root
# CMakeLists so the BSD restriction can be checked before any target exists;
# this just validates the value and reports it. AIR is the default.
if (NOT AIWN_BACKEND_UPPER STREQUAL "AIR" AND NOT AIWN_BACKEND_UPPER STREQUAL "CRANELIFT")
  message(FATAL_ERROR "AIWN_BACKEND must be AIR or CRANELIFT, got '${AIWN_BACKEND}'")
endif ()
message(STATUS "AIWN backend: ${AIWN_BACKEND_UPPER}")

if (AIWN_BACKEND_UPPER STREQUAL "AIR")
option(AIWN_JVM_HCRT_PROBE "Enable the x64 HCRT capture hooks used to build JVM images" OFF)
if (AIWN_JVM_HCRT_PROBE)
  add_compile_definitions(AIWN_JVM_HCRT_PROBE=1)
endif ()
if (AIWN_LTO AND AIWN_ARCH_E2K)
  set(_aiwn_backend_lib_type OBJECT)
else ()
  set(_aiwn_backend_lib_type STATIC)
endif ()
add_library(backend_c ${_aiwn_backend_lib_type}
  "${CMAKE_CURRENT_SOURCE_DIR}/backend.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/air/src/air.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/air/src/text.c")
if (AIWN_WASM OR AIWN_WASM_HCRT)
  target_sources(backend_c PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/air/src/wasm.c")
elseif (NOT AIWN_ARCH_E2K)
  target_sources(backend_c PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/air/src/jvm.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/air/src/risc.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/air/src/x64_sysv.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/air/src/x64_win64.c")
endif ()
if (AIWN_ARCH_E2K)
  set(_air_root "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/air")
  include("${_air_root}/cmake/E2kBackend.cmake")
  air_attach_e2k_backend(backend_c)
  target_compile_definitions(backend_c PRIVATE AIR_E2K_ONLY=1)
  # Only the native host needs the Linux entry gate. Keep it separate
  # from C-only warning/ABI flags and from cross-host AIR code emission.
  add_library(aiwn_e2k_gateway OBJECT "${_air_root}/src/e2k_gateway.S")
  air_apply_e2k_options(aiwnios)
  air_apply_e2k_options(aiwn_e2k_gateway)
  target_sources(aiwnios PRIVATE
    e2k_runtime.c
    "${_air_root}/src/e2k_bridge.c"
    "${_air_root}/src/e2k_thunk.c"
    $<TARGET_OBJECTS:aiwn_e2k_gateway>)
endif ()
target_include_directories(backend_c PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}"
  "${AIWN_AIR_INCLUDE_DIR}")
# IPO is inherited from the global AIWN_LTO policy in the top-level CMakeLists.
set_target_properties(backend_c PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS YES)
if (AIWN_WASM_HCRT)
  target_compile_definitions(backend_c PRIVATE AIWN_WASM_HCRT=1)
endif ()
target_compile_options(backend_c PRIVATE
  -fno-exceptions -fno-stack-protector -Wno-unused-parameter
  $<$<C_COMPILER_ID:GNU>:-Wno-psabi>)

# Abseil headers/link closure for the direct flat_hash containers used
# by the MIR egraph and opt-pass tables (VARR/HTAB-native MIR stays compact).
target_link_libraries(backend_c PUBLIC absl::inlined_vector absl::raw_hash_set)
add_library(backend_cxx ${_aiwn_backend_lib_type} "${CMAKE_CURRENT_SOURCE_DIR}/hash.cc")
target_include_directories(backend_cxx PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(backend_cxx PROPERTIES
  CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS ON)
target_compile_options(backend_cxx PRIVATE -fno-exceptions -fno-rtti)
# flat_hash_map is header-only; link the pruned Abseil closure directly (see
# vendor/abseil/CMakeLists.txt).  This keeps the dependency graph honest:
# backend_cxx's link interface names only absl::raw_hash_set, whose pruned
# interface carries the few .cc-bearing libraries actually needed.
target_link_libraries(backend_cxx PUBLIC absl::raw_hash_set absl::inlined_vector)

# vendored mimalloc v3.7.1.  Build the single-file static library and put
# its object straight into the executable so mimalloc's malloc/calloc/realloc/
# free definitions interpose our own C/C++ code *and* dynamically linked
# libraries.  This is a process-wide drop-in override for generic libc malloc
# traffic only: the Aiwnios heap allocator is deliberately left untouched, so
# its CMemUnused header, MSize(), per-task heap dispatch, bounds-check path and
# RWX code-heap backing keep the exact same ABI.
set(MIMALLOC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/mimalloc")
add_library(mimalloc_override OBJECT "${MIMALLOC_DIR}/src/static.c")
target_include_directories(mimalloc_override PRIVATE "${MIMALLOC_DIR}/include")
# the project overrides CMAKE_C_FLAGS_RELEASE with bare -O3 (no
# -DNDEBUG), so mimalloc's decl.h would default to MI_DEBUG=2 -- assertions,
# encoded free lists, padding and guarded pages cost ~30% of bootstrap time.
# Force the release allocator explicitly.
target_compile_definitions(mimalloc_override PRIVATE MI_STATIC_LIB MI_MALLOC_OVERRIDE=1 MI_DEBUG=0)
# GCC 11 from OpenBSD packages emits an undefined `__builtin_thread_pointer`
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
# on NetBSD, libc's pthread_atfork()/arc4random_buf() initialization
# calls malloc before the C runtime is ready; mimalloc's interposer recurses
# into itself and faults.  No in-tree code needs mimalloc, so skip the global
# override on W^X BSD targets and use the system allocator there.
option(AIWN_NO_MIMALLOC "Do not interpose mimalloc over malloc (debug/ASan builds)" OFF)
# on WASM, Emscripten internals allocate through emscripten_builtin_*
# (dlmalloc) while an interposed malloc/free would route to mimalloc; freeing a
# dlmalloc chunk through mimalloc (or vice versa) corrupts the heap.  Use the
# platform allocator there.
# Darwin's allocator is shared with the Cocoa/SDL frameworks.
if (NOT AIWN_OS_BSD_WX AND NOT AIWN_NO_MIMALLOC AND NOT AIWN_WASM AND NOT APPLE)
  target_sources(aiwnios PRIVATE $<TARGET_OBJECTS:mimalloc_override>)
endif ()

if (AIWN_LTO AND AIWN_ARCH_E2K)
  target_compile_options(backend_c PRIVATE $<$<NOT:$<CONFIG:Debug>>:-fwhole>)
  target_compile_options(backend_cxx PRIVATE $<$<NOT:$<CONFIG:Debug>>:-fwhole>)
  target_sources(aiwnios PRIVATE $<TARGET_OBJECTS:backend_c> $<TARGET_OBJECTS:backend_cxx>)
  target_link_libraries(aiwnios PRIVATE absl::raw_hash_set absl::inlined_vector m)
else ()
  target_link_libraries(aiwnios PRIVATE backend_c backend_cxx m)
endif ()
if (WIN32)
  # Ubuntu's MinGW-w64 uses winpthreads for Abseil's thread_identity.cc.
  # Attaching pthread to absl_base guarantees -lpthread appears after
  # libabsl_base.a in CMake's transitive static archive link order.
  if (TARGET absl_base)
    target_link_libraries(absl_base PUBLIC pthread)
  else ()
    target_link_libraries(aiwnios PRIVATE pthread)
  endif ()
endif ()

else ()
# Cranelift backend (native x86_64/arm64/riscv64).
find_program(CARGO_EXECUTABLE cargo REQUIRED)
set(CRANELIFT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../cranelift_backend")
if (NOT AIWN_RUST_TARGET)
  set(AIWN_RUST_TARGET "")
endif ()
set(CRANELIFT_TARGET_DIR "${CRANELIFT_DIR}/target")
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
if (CMAKE_C_COMPILER_TARGET)
  string(APPEND CRANELIFT_CFLAGS " --target=${CMAKE_C_COMPILER_TARGET}")
endif ()
set(CRANELIFT_CARGO_ENV "CC=${CMAKE_C_COMPILER}" "CFLAGS=${CRANELIFT_CFLAGS}")
if (ARCH STREQUAL "arm64" OR (ARCH STREQUAL "riscv64" AND CMAKE_CROSSCOMPILING))
  # this nightly's rustc SIGSEGVs on the host-targeted `-C
  # target-cpu=native` / fat-LTO / incremental combination when cross-building
  # the aarch64 staticlib (see cranelift_backend/.cargo/config.toml).  Disable
  # those for the cross target only; native builds keep the original profile.
  list(APPEND CRANELIFT_CARGO_ENV
    "CARGO_INCREMENTAL=0"
    "CARGO_PROFILE_RELEASE_LTO=off"
    "CARGO_PROFILE_RELEASE_CODEGEN_UNITS=1")
endif ()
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
          "${CRANELIFT_DIR}/src/arch.rs"
          "${CRANELIFT_DIR}/src/hash.rs"
          "${CRANELIFT_DIR}/src/inline.rs"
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
