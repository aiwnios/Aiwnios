#-*- vi: set et ft=cmake ts=2 sts=2 sw=2 fenc=utf-8            :vi -*-┐
#─────────────────────────────────────────────────────────────────────┘
# Target architecture and OS predicates live in c/aiwn_arch.h via compiler
# predefined macros (zero generated config headers).
set(AIWN_ARCH_AARCH64 0)
set(AIWN_ARCH_X86_64 0)
set(AIWN_ARCH_WASM 0)
set(AIWN_ARCH_RISCV64 0)
set(AIWN_ARCH_E2K 0)
set(AIWN_ARCH_S390X 0)
if (ARCH STREQUAL "arm64")
  set(AIWN_ARCH_AARCH64 1)
elseif (ARCH STREQUAL "x86_64")
  set(AIWN_ARCH_X86_64 1)
elseif (ARCH STREQUAL "riscv64")
  set(AIWN_ARCH_RISCV64 1)
elseif (ARCH STREQUAL "e2k")
  set(AIWN_ARCH_E2K 1)
elseif (ARCH STREQUAL "s390x")
  set(AIWN_ARCH_S390X 1)
elseif (ARCH STREQUAL "wasm32")
  set(AIWN_ARCH_WASM 1)
else ()
  message(FATAL_ERROR "Unsupported AIWN architecture: ${ARCH}")
endif ()

set(CMAKE_C_FLAGS_RELEASE "-O3")
set(C_SOURCES
  "${CMAKE_CURRENT_SOURCE_DIR}/aiwn.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/cir.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/cque.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/ffi_gen.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/fs.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/hash.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/lex.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/loader.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/main.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/mem.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/multic.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/optpass.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/parser.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/runtime.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/socket.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/tui.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/windows.c")

add_executable(aiwnios ${C_SOURCES})
target_compile_options(aiwnios PRIVATE -Wstrict-prototypes -Werror-implicit-function-declaration -fno-exceptions)
set(COMP_OPTS
  -Wno-pointer-sign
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
file(READ "${CMAKE_SOURCE_DIR}/img/aiwnios_logo.bmp" _aiwn_logo_hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _aiwn_logo_inc "${_aiwn_logo_hex}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/aiwnios_logo_data.inc" "${_aiwn_logo_inc}\n")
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
  # register is needed.  The AIR backend emits RV64IMAFDC; -fno-plt keeps
  # PLT stubs out of the code heap's direct-call paths.
  list(APPEND COMP_OPTS -fno-plt)
elseif (ARCH STREQUAL "s390x")
  # Linux s390x ELF: access registers a0:a1 hold the TLS thread pointer, so
  # Fs/Gs are TLS-relative slots (c/multic.c).  -fno-plt keeps PLT stubs out
  # of direct JIT/AOT call paths (GCC only; Clang ignores -fno-plt on s390x).
  if (NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    list(APPEND COMP_OPTS -fno-plt)
  endif ()
  set(_aiwn_s390x_native OFF)
  if (NOT CMAKE_CROSSCOMPILING AND EXISTS "/proc/cpuinfo")
    file(READ "/proc/cpuinfo" _aiwn_cpuinfo LIMIT 4096)
    if (_aiwn_cpuinfo MATCHES "IBM/S390")
      set(_aiwn_s390x_native ON)
    endif ()
  endif ()
  if (_aiwn_s390x_native)
    set(_aiwn_s390x_march -march=native)
  else ()
    set(_aiwn_s390x_march -march=z13)
  endif ()
  list(APPEND COMP_OPTS ${_aiwn_s390x_march})
  find_library(AIWN_ZDNN_LIB zdnn)
  if (AIWN_ZDNN_LIB)
    target_link_libraries(${PROJECT_NAME} PRIVATE ${AIWN_ZDNN_LIB})
  endif ()
endif()

if (UNIX AND NOT APPLE AND NOT AIWN_WASM AND NOT AIWN_WASM_HCRT)
  find_library(AIWN_CUDA_LIB cuda PATHS /usr/lib/wsl/lib /opt/cuda/lib64 /usr/local/cuda/lib64)
  if (AIWN_CUDA_LIB)
    get_filename_component(_aiwn_cuda_dir "${AIWN_CUDA_LIB}" DIRECTORY)
    target_link_libraries(${PROJECT_NAME} PRIVATE "${AIWN_CUDA_LIB}" "-Wl,-rpath,${_aiwn_cuda_dir}")
  endif ()
  find_program(AIWN_PTXAS_BIN ptxas PATHS /opt/cuda/bin /usr/local/cuda/bin)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  set(_aiwn_rt_cubin "${CMAKE_CURRENT_BINARY_DIR}/cuda_runtime_sass.cubin")
  set(_aiwn_rt_inc   "${CMAKE_CURRENT_BINARY_DIR}/cuda_runtime_sass.inc")
  if (AIWN_PTXAS_BIN AND Python3_Interpreter_FOUND AND
      (CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$"))
    add_custom_command(
      OUTPUT "${_aiwn_rt_inc}"
      COMMAND "${AIWN_PTXAS_BIN}"
              --gpu-name sm_86
              --opt-level 3
              --register-usage-level 10
              --allow-expensive-optimizations true
              --fmad true
              --device-stack-protector false
              --warn-on-spills
              --warn-on-local-memory-usage
              "${CMAKE_CURRENT_SOURCE_DIR}/platform/cuda_runtime.ptx"
              -o "${_aiwn_rt_cubin}"
      COMMAND "${Python3_EXECUTABLE}" -c
              "import sys; d=open(sys.argv[1],'rb').read(); q=chr(34); bs=chr(92); lines=[q+''.join(f'{bs}{b:03o}' for b in d[i:i+64])+q for i in range(0,len(d),64)] or [q+q]; open(sys.argv[2],'w').write(chr(10).join(lines)+chr(10))"
              "${_aiwn_rt_cubin}" "${_aiwn_rt_inc}"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/platform/cuda_runtime.ptx"
      COMMENT "Compiling cuda_runtime.ptx -> native sm_86 SASS cubin (ptxas -O3 --register-usage-level=10)"
      VERBATIM)
    add_custom_target(aiwn_cuda_runtime_sass DEPENDS "${_aiwn_rt_inc}")
    add_dependencies(${PROJECT_NAME} aiwn_cuda_runtime_sass)
    target_compile_definitions(${PROJECT_NAME} PRIVATE AIWN_CUDA_HAS_SASS_CUBIN=1)
  endif ()
endif()

if (AIWN_WASM)
  target_sources(${PROJECT_NAME} PRIVATE wasm_state.c
                 aiwn_wasm_bundle.c wasm_disasm.c)
endif ()
if (AIWN_WASM_HCRT)
  target_sources(${PROJECT_NAME} PRIVATE aiwn_wasm_bundle.c)
  target_compile_definitions(${PROJECT_NAME} PRIVATE AIWN_WASM_HCRT=1)
endif ()
target_compile_options(${PROJECT_NAME} PRIVATE ${COMP_OPTS})
target_include_directories(${PROJECT_NAME} PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}"
  "${CMAKE_SOURCE_DIR}" "${AIWN_AIR_INCLUDE_DIR}" "${AIWN_AIR_DIR}/src")

# AIR is the sole code generator backend.
if (NOT AIWN_BACKEND_UPPER STREQUAL "AIR")
  message(FATAL_ERROR "AIWN_BACKEND must be AIR, got '${AIWN_BACKEND}'")
endif ()
message(STATUS "AIWN backend: ${AIWN_BACKEND_UPPER}")

if (AIWN_LTO AND AIWN_ARCH_E2K)
  set(_aiwn_backend_lib_type OBJECT)
else ()
  set(_aiwn_backend_lib_type STATIC)
endif ()
add_library(backend_c ${_aiwn_backend_lib_type}
  "${CMAKE_CURRENT_SOURCE_DIR}/backend.c"
  "${AIWN_AIR_DIR}/src/abi_profile.c"
  "${AIWN_AIR_DIR}/src/air.c"
  "${AIWN_AIR_DIR}/src/cpu.c"
  "${AIWN_AIR_DIR}/src/pgo.c"
  "${AIWN_AIR_DIR}/src/sched.c"
  "${AIWN_AIR_DIR}/src/slp.c"
  "${AIWN_AIR_DIR}/src/text.c")
# Compile only the AIR backend(s) needed by the active target ISA/OS.
if (AIWN_WASM)
  target_sources(backend_c PRIVATE "${AIWN_AIR_DIR}/src/wasm.c")
  target_compile_definitions(backend_c PRIVATE
    AIR_NO_X64_SYSV=1 AIR_NO_X64_WIN64=1 AIR_NO_RISC=1 AIR_NO_S390X=1)
elseif (NOT AIWN_ARCH_E2K)
  target_sources(backend_c PRIVATE
    "${AIWN_AIR_DIR}/src/tier.c"
    "${AIWN_AIR_DIR}/src/llvm_emit.c")
  if (AIWN_WASM_HCRT)
    target_sources(backend_c PRIVATE "${AIWN_AIR_DIR}/src/wasm.c")
  else ()
    target_compile_definitions(backend_c PRIVATE AIR_NO_WASM=1)
  endif ()
  if (AIWN_ARCH_X86_64 AND WIN32)
    target_sources(backend_c PRIVATE
      "${AIWN_AIR_DIR}/src/x64_opcode_rows.c"
      "${AIWN_AIR_DIR}/src/x64_win64.c")
    target_compile_definitions(backend_c PRIVATE
      AIR_NO_X64_SYSV=1 AIR_NO_RISC=1 AIR_NO_S390X=1)
  elseif (AIWN_ARCH_X86_64)
    target_sources(backend_c PRIVATE
      "${AIWN_AIR_DIR}/src/x64_opcode_rows.c"
      "${AIWN_AIR_DIR}/src/x64_sysv.c")
    target_compile_definitions(backend_c PRIVATE
      AIR_NO_X64_WIN64=1 AIR_NO_RISC=1 AIR_NO_S390X=1)
  elseif (AIWN_ARCH_AARCH64 OR AIWN_ARCH_RISCV64)
    target_sources(backend_c PRIVATE "${AIWN_AIR_DIR}/src/risc.c")
    target_compile_definitions(backend_c PRIVATE
      AIR_NO_X64_SYSV=1 AIR_NO_X64_WIN64=1 AIR_NO_S390X=1)
  elseif (AIWN_ARCH_S390X)
    target_sources(backend_c PRIVATE "${AIWN_AIR_DIR}/src/s390x.c")
    target_compile_definitions(backend_c PRIVATE
      AIR_NO_X64_SYSV=1 AIR_NO_X64_WIN64=1 AIR_NO_RISC=1)
  else ()
    target_sources(backend_c PRIVATE
      "${AIWN_AIR_DIR}/src/risc.c"
      "${AIWN_AIR_DIR}/src/s390x.c"
      "${AIWN_AIR_DIR}/src/x64_opcode_rows.c"
      "${AIWN_AIR_DIR}/src/x64_sysv.c"
      "${AIWN_AIR_DIR}/src/x64_win64.c")
  endif ()
endif ()
if (NOT AIWN_WASM AND NOT AIWN_ARCH_E2K)
  # Assemblair is a required AIR component (Bazel: @air//:assemblair_holyc_host).
  include("${AIWN_AIR_DIR}/tools/assemblair/AssemblairSources.cmake")
  if (EXISTS "${AIWN_AIR_DIR}/tools/assemblair/ias_x64.c")
    set(_aiwn_ias_x64 "${AIWN_AIR_DIR}/tools/assemblair/ias_x64.c")
  else ()
    set(_aiwn_ias_x64 "${AIWN_AIR_DIR}/c23/ias/ias_x64.c")
  endif ()
  target_sources(backend_c PRIVATE
    "${AIWN_AIR_DIR}/tools/assemblair/holyc_host.c"
    "${AIWN_AIR_DIR}/tools/assemblair/contract.c"
    ${ASSEMBLAIR_INLINE_SOURCES}
    "${_aiwn_ias_x64}")
  target_include_directories(${PROJECT_NAME} PRIVATE "${AIWN_AIR_DIR}/tools/assemblair")
  target_compile_definitions(${PROJECT_NAME} PRIVATE AIWN_HAVE_ASSEMBLAIR=1)
endif ()
if (AIWN_ARCH_E2K)
  set(_air_root "${AIWN_AIR_DIR}")
  include("${_air_root}/cmake/E2kBackend.cmake")
  air_attach_e2k_backend(backend_c)
  target_sources(backend_c PRIVATE "${_air_root}/src/tier.c")
  target_compile_definitions(backend_c PRIVATE
    AIR_E2K_ONLY=1
    AIR_NO_X64_SYSV=1 AIR_NO_X64_WIN64=1 AIR_NO_RISC=1 AIR_NO_S390X=1 AIR_NO_WASM=1)
  # Only the native host needs the Linux entry gate. Keep it separate
  # from C-only warning/ABI flags and from cross-host AIR code emission.
  add_library(aiwn_e2k_gateway OBJECT "${_air_root}/src/e2k_gateway.S")
  air_apply_e2k_options(aiwnios)
  air_apply_e2k_options(aiwn_e2k_gateway)
  # Expose AIR's private E2K headers (e2k_bridge.h, e2k_encode.h, e2k_thunk.h)
  # from AIWN_AIR_DIR so both default vendor/air and custom -DAIWN_AIR_DIR builds
  # resolve headers without extra -DCMAKE_C_FLAGS.
  target_include_directories(aiwnios PRIVATE "${_air_root}/src")
  target_include_directories(backend_c PRIVATE "${_air_root}/src")
  target_sources(aiwnios PRIVATE
    e2k_runtime.c
    "${_air_root}/src/e2k_bridge.c"
    "${_air_root}/src/e2k_thunk.c"
    $<TARGET_OBJECTS:aiwn_e2k_gateway>)
  foreach (_eml_lib eml_algebra_mt eml_vector_mt eml_tensor_mt)
    find_library(_aiwn_${_eml_lib} ${_eml_lib})
    if (_aiwn_${_eml_lib})
      target_link_libraries(aiwnios PRIVATE "${_aiwn_${_eml_lib}}")
    endif ()
  endforeach ()
endif ()
target_include_directories(backend_c PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}"
  "${CMAKE_SOURCE_DIR}" "${AIWN_AIR_INCLUDE_DIR}" "${AIWN_AIR_DIR}/src")
# IPO is inherited from the global AIWN_LTO policy in the top-level CMakeLists.
set_target_properties(backend_c PROPERTIES
  C_STANDARD 23 C_STANDARD_REQUIRED YES C_EXTENSIONS YES)
if (AIWN_WASM_HCRT)
  target_compile_definitions(backend_c PRIVATE AIWN_WASM_HCRT=1)
endif ()
target_compile_options(backend_c PRIVATE
  -fno-exceptions -fno-stack-protector -Wno-unused-parameter
  $<$<C_COMPILER_ID:GNU>:-Wno-psabi>)
if (ARCH STREQUAL "s390x")
  target_compile_options(backend_c PRIVATE ${_aiwn_s390x_march})
endif ()
if (AIWN_WASM)
  # A `static` helper declared but never defined becomes an undefined symbol in
  # WASM objects (e.g. a native-only tier bridge referenced from shared
  # lowering code); catch it at compile time instead of at wasm-ld.
  target_compile_options(backend_c PRIVATE -Werror=undefined-internal)
endif ()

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
  C_STANDARD 23 C_STANDARD_REQUIRED YES C_EXTENSIONS YES
  POSITION_INDEPENDENT_CODE ON)
target_compile_options(mimalloc_override PRIVATE -fno-exceptions -Wno-unused-parameter)
# $<TARGET_OBJECTS> forces the object into the link even though no aiwnios
# source references an mi_* symbol directly -- required for ELF interposition.
# on NetBSD, libc's pthread_atfork()/arc4random_buf() initialization
# calls malloc before the C runtime is ready; mimalloc's interposer recurses
# into itself and faults.  No in-tree code needs mimalloc, so skip the global
# override on W^X BSD targets and use the system allocator there.
option(AIWN_NO_MIMALLOC "Do not interpose mimalloc over malloc (debug/ASan builds)" OFF)
# Auto-disable mimalloc interposition whenever AddressSanitizer is active so
# ASan's allocator intercepts malloc/free without symbol conflicts.
string(TOUPPER "${CMAKE_BUILD_TYPE}" _aiwn_bt_upper)
set(_aiwn_all_cflags "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${_aiwn_bt_upper}} ${CMAKE_EXE_LINKER_FLAGS}")
if (_aiwn_all_cflags MATCHES "-fsanitize=[^ ]*address")
  set(AIWN_NO_MIMALLOC ON)
  message(STATUS "AIWN mimalloc: auto-disabled because AddressSanitizer is enabled")
endif ()
# on WASM, Emscripten internals allocate through emscripten_builtin_*
# (dlmalloc) while an interposed malloc/free would route to mimalloc; freeing a
# dlmalloc chunk through mimalloc (or vice versa) corrupts the heap.  Use the
# platform allocator there.
# Darwin's allocator is shared with the Cocoa/SDL frameworks.
if (NOT AIWN_OS_BSD_WX AND NOT AIWN_NO_MIMALLOC AND NOT AIWN_WASM AND NOT APPLE AND NOT HAIKU)
  target_sources(aiwnios PRIVATE $<TARGET_OBJECTS:mimalloc_override>)
endif ()

if (AIWN_LTO AND AIWN_ARCH_E2K)
  target_compile_options(backend_c PRIVATE $<$<NOT:$<CONFIG:Debug>>:-fwhole>)
  target_sources(aiwnios PRIVATE $<TARGET_OBJECTS:backend_c>)
  target_link_libraries(aiwnios PRIVATE m)
else ()
  target_link_libraries(aiwnios PRIVATE backend_c m)
endif ()
if (WIN32)
  target_link_libraries(aiwnios PRIVATE pthread)
endif ()

if (AIWN_WASM)
  set_target_properties(aiwnios PROPERTIES SUFFIX ".html")
endif ()

if (NOT WIN32)
  # libdl does not exist on Windows (GetProcAddress is in kernel32) or on
  # OpenBSD/NetBSD (dlopen(3) lives in libc there); winpthreads is already
  # pulled in by the mingw toolchain itself. Darwin supplies both through
  # libSystem, so do not pass ELF library names to the Mach-O linker.
  if (CMAKE_SYSTEM_NAME STREQUAL "Haiku" OR HAIKU)
    # Haiku includes pthreads and dlopen in libroot and sockets in libnetwork.
    target_link_libraries(aiwnios PRIVATE root be network)
  elseif (NOT APPLE)
    if (NOT AIWN_OS_BSD_WX)
      target_link_libraries(aiwnios PRIVATE dl)
    endif ()
    target_link_libraries(aiwnios PRIVATE pthread)
  endif ()
endif ()
