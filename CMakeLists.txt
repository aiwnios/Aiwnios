#-*- vi: set et ft=cmake ts=2 sts=2 sw=2 fenc=utf-8            :vi -*-┐
#─────────────────────────────────────────────────────────────────────┘
cmake_minimum_required(VERSION 3.16 FATAL_ERROR)

option(BUILD_HCRT "Build kernel" ON)
# Bootstrap under the fault handler (`aiwnios -db`) so a crash prints a
# backtrace rather than dying silently.  OFF gives the plain `aiwnios -b`.
option(AIWN_BOOT_DEBUG "Run the bootstrap with -db" ON)

if (CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_CURRENT_BINARY_DIR)
  message(FATAL_ERROR "MAY NOT BUILD FROM ROOT")
endif ()


if (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
  set(CMAKE_INSTALL_PREFIX "/usr/local")
elseif (NOT WIN32)
  set(CMAKE_INSTALL_PREFIX "/usr")
endif ()

set(default_build_type "Release")
if ((NOT CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE MATCHES "None")
    AND NOT CMAKE_CONFIGURATION_TYPES)
  message(STATUS "Setting build type to '${default_build_type}' as none was specified.")
  set(CMAKE_BUILD_TYPE "${default_build_type}"
    CACHE STRING "Choose the type of build." FORCE)
  set_property(CACHE CMAKE_BUILD_TYPE
    PROPERTY
      STRINGS "Debug" "Release" "MinSizeRel" "RelWithDebInfo")
endif ()

set(CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

project(aiwnios
  LANGUAGES C CXX ASM
  DESCRIPTION "HolyC compiler")

# emit the browser WASM HCRT2.BIN from a NATIVE build, so `-b` takes
# seconds instead of minutes.  This is a target-format switch (the generated
# image contains a WASM bundle); the host still executes native code.
option(AIWN_WASM_HCRT "Emit the browser WASM HCRT2.BIN from a native build" OFF)
set(AIWN_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" CACHE PATH
    "Output directory for the aiwnios executable and its runtime files")

# the WASM-only path uses the MIR or Cranelift wasm emitter.
# AIWN_WASM is only a target/config marker; wasm32 is a first-class arch/OS
# switch below.  W^X stays scoped to the BSD targets.  Must run after
# project(), before add_subdirectory(c).
if (DEFINED EMSCRIPTEN OR CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  if (AIWN_WASM_HCRT)
    message(FATAL_ERROR "AIWN_WASM_HCRT requires a native host build")
  endif ()
  set(AIWN_WASM 1)
  # HolyC/C structs embed 64-bit pointers (see c/hc_ir_mirror.h's
  # layout assertions), so wasm32's 32-bit pointers are ABI-incompatible.
  # MEMORY64 gives i64 pointers and keeps the layout mirrors valid.
  add_compile_options("--target=wasm64")
  add_link_options("SHELL:--target=wasm64")
  # Enable every WebAssembly proposal the runtime and the MIR emitter rely on,
  # so clang itself emits the best available instruction selection (the aux
  # modules produced by vendor/mir/mir-gen-wasm.c already use SIMD128, bulk
  # memory, reference types, multimemory and exnref directly).
  add_compile_options(
    "-O3" "-msimd128" "-mrelaxed-simd" "-mmultivalue" "-mreference-types"
    "-mbulk-memory" "-mnontrapping-fptoint" "-msign-ext" "-mextended-const"
    "-mtail-call" "-mmultimemory"
    "-matomics" "-mbulk-memory" "-pthread")
  add_link_options(
    "SHELL:-pthread" "SHELL:-msimd128" "SHELL:-mrelaxed-simd" "SHELL:-mmultivalue"
    "SHELL:-mreference-types" "SHELL:-mbulk-memory"
    "SHELL:-mnontrapping-fptoint" "SHELL:-msign-ext"
    "SHELL:-mextended-const" "SHELL:-mtail-call" "SHELL:-mmultimemory")
  set(AIWN_BACKEND "AIR" CACHE STRING "Code generator: AIR or CRANELIFT")
  set(BUILD_HCRT OFF CACHE BOOL "No native bootstrap under Emscripten" FORCE)
else()
  set(AIWN_WASM 0)
endif()

# MSVC is not supported.  Its code generation and ABI assumptions do
# not match the x86-64 backend/runtime contract (and it cannot compile the
# inline-asm paths).  Use clang-cl, which is ABI-compatible with the rest of
# the tree, instead.
if (MSVC OR CMAKE_C_COMPILER_ID STREQUAL "MSVC" OR CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  message(FATAL_ERROR
    "Aiwnios does not support MSVC.  Reconfigure with clang-cl "
    "(e.g. cmake -S . -B build -DCMAKE_C_COMPILER=clang-cl "
    "-DCMAKE_CXX_COMPILER=clang-cl).")
endif ()
if (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD" AND
    (CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID STREQUAL "GNU"))
  message(FATAL_ERROR
    "Aiwnios does not support GCC on FreeBSD.  Reconfigure with Clang "
    "(e.g. -DCMAKE_C_COMPILER=cc -DCMAKE_CXX_COMPILER=c++).")
endif ()

# the C++ hash table (c/hash.cc) uses Abseil's flat_hash_map.  Keep the
# C++ side on the same compiler family as C: an LTO link cannot mix gcc and
# clang objects.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
include (DetectArch)
target_architecture(ARCH)
# MCST lcc's GCC compatibility level does not imply a GCC linker plugin.
# Explicit AIWN_LTO=ON still goes through the toolchain's IPO check.
set(_aiwn_lto_default ON)
if (ARCH STREQUAL "e2k")
  if (CMAKE_C_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
      "Aiwnios does not support Clang on e2k. Reconfigure with MCST LCC "
      "(e.g. -DCMAKE_C_COMPILER=lcc -DCMAKE_CXX_COMPILER=l++).")
  endif ()
  # MCST LCC's LTO is whole-program EIR optimization (-fwhole), not GCC -flto.
  # Apply -fwhole to the aiwnios executable (all of c/ + vendor/air) below so
  # static .a vendor archives remain ordinary ELF objects.
  set(_aiwn_lto_default ON)
  # Target Elbrus-8SV (E8C2, ISA v5) explicitly and enable aggressive LCC loop
  # unrolling for the host compiler & AIR backend on E2K.
  add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-march=elbrus-v5>
                      $<$<COMPILE_LANGUAGE:C,CXX>:-mtune=elbrus-8c2>
                      $<$<COMPILE_LANGUAGE:C,CXX>:-funroll-scale=2.0>)
  set(AIR_EXPERIMENTAL_E2K_UNROLL ON CACHE BOOL "Compile the opt-in counted-loop unroller")
  set(AIWN_E2K_CONFIG_PROFILE "stock" CACHE STRING "E2K policy defaults (see c/e2kconfig.h)")
  set_property(CACHE AIWN_E2K_CONFIG_PROFILE PROPERTY STRINGS stock aligned-aot-trial)
  if (AIWN_E2K_CONFIG_PROFILE STREQUAL "aligned-aot-trial")
    if (NOT AIR_EXPERIMENTAL_E2K_UNROLL OR NOT AIR_EXPERIMENTAL_E2K_PACKED)
      message(FATAL_ERROR "aligned-aot-trial needs the counted-unroll and packed AIR build flags")
    endif ()
    add_compile_definitions(AIWN_E2K_CONFIG_PROFILE=AIWN_E2K_CFG_ALIGNED_AOT_TRIAL)
  elseif (NOT AIWN_E2K_CONFIG_PROFILE STREQUAL "stock")
    message(FATAL_ERROR "Invalid AIWN_E2K_CONFIG_PROFILE (use stock or aligned-aot-trial)")
  endif ()
endif ()
# one global LTO policy.  CMAKE_INTERPROCEDURAL_OPTIMIZATION is set here,
# before any target is created, so *every* target inherits it: aiwnios,
# backend_c, backend_cxx, mimalloc_override, the FFI assembly lib (where the
# property is a no-op), Abseil and the argtable3/isocline vendor libs.  There
# are deliberately no per-target IPO overrides -- enabling LTO on only a few
# targets is half-LTO: the linker still cannot see/strip the other objects and
# there is no cross-target optimisation, which is the whole point of LTO here.
option(AIWN_LTO "Link-time-optimise every compiled target" ${_aiwn_lto_default})
if (AIWN_LTO AND CMAKE_SYSTEM_NAME STREQUAL "OpenBSD" AND CMAKE_C_COMPILER_ID MATCHES "Clang")
  find_program(_aiwn_llvm_ar NAMES llvm-ar)
  if (NOT _aiwn_llvm_ar)
    message(STATUS "AIWN LTO: disabled on OpenBSD (llvm-ar not installed)")
    set(AIWN_LTO OFF)
  endif ()
endif ()
if (ARCH STREQUAL "e2k")
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
else ()
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ${AIWN_LTO})
endif ()
if (NOT CMAKE_CXX_COMPILER_ID STREQUAL CMAKE_C_COMPILER_ID)
  if (AIWN_LTO)
    message(FATAL_ERROR
      "C and C++ compilers differ (${CMAKE_C_COMPILER_ID} / ${CMAKE_CXX_COMPILER_ID}); "
      "LTO cannot link objects from different compiler families. "
      "Configure with matching C/C++ compilers, or -DAIWN_LTO=OFF.")
  else ()
    message(WARNING
      "C and C++ compilers differ (${CMAKE_C_COMPILER_ID} / ${CMAKE_CXX_COMPILER_ID})")
  endif ()
endif ()
if (AIWN_LTO)
  if (ARCH STREQUAL "e2k")
    message(STATUS "AIWN LTO: MCST LCC -fwhole (whole-program EIR on aiwnios)")
  elseif (APPLE AND CMAKE_C_COMPILER_ID STREQUAL "AppleClang")
    # AppleClang's native ld understands LTO; ELF linkers are not suitable.
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _aiwn_ipo_ok OUTPUT _aiwn_ipo_err LANGUAGES C CXX)
    if (NOT _aiwn_ipo_ok)
      message(FATAL_ERROR "AIWN_LTO=ON but AppleClang IPO is unavailable: ${_aiwn_ipo_err}")
    endif ()
  elseif (AIWN_WASM)
    add_compile_options(-flto=full)
    add_link_options(-flto=full)
    message(STATUS "AIWN LTO: full (Emscripten wasm-ld)")
  elseif (CMAKE_C_COMPILER_ID MATCHES "Clang")
    # Clang emits LLVM bitcode: GNU ld.bfd does not understand it, so an
    # LTO-aware linker is mandatory.  CMake's own IPO support check would also
    # fail with bfd, hence the explicit toolchain selection here.
    find_program(AIWN_MOLD_EXECUTABLE mold)
    find_program(AIWN_LLD_EXECUTABLE NAMES lld ld.lld)
    if (AIWN_MOLD_EXECUTABLE AND NOT APPLE AND NOT WIN32)
      set(_aiwn_lto_linker mold)
    elseif (AIWN_LLD_EXECUTABLE)
      set(_aiwn_lto_linker lld)
    else ()
      message(FATAL_ERROR "AIWN_LTO=ON with Clang requires LLD or mold")
    endif ()
    add_compile_options(-flto=full)
    add_link_options(-flto=full -fuse-ld=${_aiwn_lto_linker})
    message(STATUS "AIWN LTO: full, via ${_aiwn_lto_linker}")
  else ()
    # GCC's LTO is driven by its lto1 + linker plugin.  Verify it really
    # exists instead of assuming it; a missing plugin produces slim LTO
    # objects that the linker cannot consume.
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _aiwn_ipo_ok OUTPUT _aiwn_ipo_err LANGUAGES C CXX)
    if (NOT _aiwn_ipo_ok)
      message(FATAL_ERROR "AIWN_LTO=ON but IPO is unavailable: ${_aiwn_ipo_err}")
    endif ()
    message(STATUS "AIWN LTO: GCC plugin (${CMAKE_C_COMPILER_ID})")
  endif ()
elseif (CMAKE_C_COMPILER_ID MATCHES "Clang" AND NOT APPLE AND NOT WIN32 AND NOT AIWN_WASM)
  find_program(AIWN_MOLD_EXECUTABLE mold)
  if (AIWN_MOLD_EXECUTABLE)
    add_link_options(-fuse-ld=mold)
    message(STATUS "AIWN linker: mold (Clang, LTO=OFF)")
  endif ()
endif ()

option(AIWN_JVM_EMBED "Build the experimental in-process JVM compiler library" OFF)
if (AIWN_JVM_EMBED)
  if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT ARCH STREQUAL "x86_64"
      OR AIWN_WASM_HCRT OR (DEFINED AIWN_BACKEND AND NOT AIWN_BACKEND STREQUAL "AIR"))
    message(FATAL_ERROR "AIWN_JVM_EMBED requires native Linux x86_64 and the AIR build")
  endif ()
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(AIWN_SKIP_BOOTSTRAP ON)
  set(AIWN_NO_MIMALLOC ON)
endif ()
if (APPLE AND NOT ARCH STREQUAL "arm64")
  message(FATAL_ERROR "The macOS port targets Apple Silicon; configure with -DCMAKE_OSX_ARCHITECTURES=arm64.")
endif ()

# one global target-OS switch, mirrored by c/aiwn_arch.h and written into
# c/generated.h.  CMAKE_SYSTEM_NAME is authoritative for a real cross build;
# AIWN_OS is an explicit override used for host-emulation/configure checks
# (`-DAIWN_OS=OPENBSD|NETBSD`).  OpenBSD and NetBSD use a dual RX/RW mapping
# for JIT code (W^X), which is the reason the backend restriction below exists.
set(AIWN_OS "" CACHE STRING "Target OS override: empty, NATIVE, OPENBSD or NETBSD")
set_property(CACHE AIWN_OS PROPERTY STRINGS "" NATIVE OPENBSD NETBSD)
string(TOUPPER "${AIWN_OS}" AIWN_OS_UPPER)
if (AIWN_OS_UPPER STREQUAL "")
  if (CMAKE_SYSTEM_NAME STREQUAL "OpenBSD")
    set(AIWN_OS_UPPER OPENBSD)
  elseif (CMAKE_SYSTEM_NAME STREQUAL "NetBSD")
    set(AIWN_OS_UPPER NETBSD)
  else ()
    set(AIWN_OS_UPPER NATIVE)
  endif ()
endif ()
if (NOT AIWN_OS_UPPER MATCHES "^(NATIVE|OPENBSD|NETBSD)$")
  message(FATAL_ERROR "AIWN_OS must be NATIVE, OPENBSD or NETBSD, got '${AIWN_OS}'")
endif ()
if (AIWN_OS_UPPER STREQUAL OPENBSD)
  set(AIWN_OS_OPENBSD 1)
  set(AIWN_OS_NETBSD 0)
elseif (AIWN_OS_UPPER STREQUAL NETBSD)
  set(AIWN_OS_OPENBSD 0)
  set(AIWN_OS_NETBSD 1)
else ()
  set(AIWN_OS_OPENBSD 0)
  set(AIWN_OS_NETBSD 0)
endif ()
if (AIWN_OS_OPENBSD OR AIWN_OS_NETBSD)
  set(AIWN_OS_BSD_WX ON)
else ()
  set(AIWN_OS_BSD_WX OFF)
endif ()
message(STATUS "AIWN target OS: ${AIWN_OS_UPPER} (W^X dual mapping: ${AIWN_OS_BSD_WX})")

# one global arch switch.  DetectArch reports aarch64 as "arm64".
# -ffixed-x28 must be visible to *every* C/C++ target (aiwnios, MIR, Abseil,
# mimalloc, vendor libs): x28 holds the HolyC __fsgs[2] TLS pair, so no
# compiler-generated code may allocate it.  Assembler sources are consumed by
# the C compiler driver but do not accept the flag, hence the language filter.
if (ARCH STREQUAL "riscv64")
  # LTO re-optimizes at link time; without the flag on the link line the
  # link-time-generated host code may use s0 (x8) as an ordinary register,
  # breaking the fp chain walked by Misc_Caller/HolyC Caller().
  add_link_options(-fno-omit-frame-pointer)
endif ()

if (ARCH STREQUAL "arm64")
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-ffixed-x28>")
  # LTO re-optimizes at link time using the linker command's options, which
  # do not inherit add_compile_options().  Without this, GCC allocates x28
  # as an ordinary callee-saved register in link-time-generated code (seen
  # in main()'s inlined arg_parse(): `ubfiz x2,x28,#3,#32`), clobbering the
  # HolyC __fsgs[2] base that __bootstrap_tls() installed in x28.  That
  # corrupts the heap/TLS state and ultimately makes MStrPrint() return
  # NULL during the self-hosted bootstrap.
  add_link_options(-ffixed-x28)
endif ()

# the original Rust/Cranelift backend cannot honour OpenBSD/NetBSD's
# mandatory W^X dual mapping (its code sink assumes one RWX address for both
# writing and executing).  MIR is the only backend on those targets.  Declare
# the option here so the error is emitted at configure time, before any cargo
# rules, backend source or link artifact is created.
set(AIWN_BACKEND "AIR" CACHE STRING "Code generator: AIR or CRANELIFT")
set_property(CACHE AIWN_BACKEND PROPERTY STRINGS AIR CRANELIFT)
string(TOUPPER "${AIWN_BACKEND}" AIWN_BACKEND_UPPER)
if ((AIWN_WASM OR AIWN_WASM_HCRT) AND AIWN_BACKEND_UPPER STREQUAL "CRANELIFT")
  message(FATAL_ERROR
    "AIWN_BACKEND=CRANELIFT is not supported on WebAssembly (WASM64): "
    "reconfigure with -DAIWN_BACKEND=AIR (the default).")
endif ()
if (AIWN_WASM_HCRT AND NOT AIWN_BACKEND_UPPER STREQUAL "AIR")
  message(FATAL_ERROR "AIWN_WASM_HCRT requires -DAIWN_BACKEND=AIR")
endif ()
if (ARCH STREQUAL "e2k")
  if (NOT AIWN_BACKEND_UPPER STREQUAL "AIR")
    message(FATAL_ERROR "e2k requires -DAIWN_BACKEND=AIR; Cranelift has no e2k backend.")
  endif ()
  if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR AIWN_OS_BSD_WX OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "e2k requires the 64-bit Linux ABI.")
  endif ()
  if (AIWN_WASM_HCRT)
    message(FATAL_ERROR "The e2k build emits native AIR code, not a WASM HCRT.")
  endif ()
endif ()
if (ARCH STREQUAL "riscv64" AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "RV64 is currently supported on Linux only.")
endif ()
if (AIWN_OS_BSD_WX AND AIWN_BACKEND_UPPER STREQUAL "CRANELIFT")
  message(FATAL_ERROR
    "AIWN_BACKEND=CRANELIFT is not supported on ${AIWN_OS_UPPER}: "
    "OpenBSD/NetBSD enforce W^X and the runtime's dual RX/RW mapping is "
    "available only to the AIR backend. Reconfigure with "
    "-DAIWN_BACKEND=AIR (the default on these targets).")
endif ()

# no C++ exceptions or RTTI anywhere in aiwnios, MIR, or vendored Abseil.
# Passing -fno-exceptions globally (and to the linker when LTO is enabled) keeps
# GCC LTO + -static on MSYS2/MinGW-w64 from synthesizing _Unwind_SjLj_Resume /
# _Unwind_Resume references during lto1 after libgcc_eh has been scanned.
add_compile_options(
  "$<$<COMPILE_LANGUAGE:C,CXX>:-fno-exceptions>"
  "$<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>")
if (AIWN_LTO)
  add_link_options(-fno-exceptions)
endif ()

# WASM uses vendored MIR, which depends on the trimmed Abseil
# flat_hash_set/flat_hash_map closure (mir-gen.cc, c/hash.cc).  Keep it.
add_subdirectory(vendor/abseil)

set(AIWN_AIR_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/air/include")
if(NOT EXISTS "${AIWN_AIR_INCLUDE_DIR}/air/ir.h")
  message(FATAL_ERROR "Missing AIR submodule. Run: git submodule update --init vendor/air")
endif()
add_subdirectory(c)
# The e2k bridge belongs to AIR, not to the per-ISA assembly libraries.
if (NOT DEFINED EMSCRIPTEN AND NOT ARCH STREQUAL "e2k")
  add_subdirectory(asm)
endif()

# Phase 0 scaffold target.  Built by default in the WASM configuration
# so `emcmake cmake` + `emmake make aiwn_wasm_hello` proves the toolchain and
# the wasm32 arch/OS switches work before the full runtime is ported.
if (AIWN_WASM)
  add_executable(aiwn_wasm_hello "${CMAKE_CURRENT_SOURCE_DIR}/wasm/experiments/hello.c")
  set_target_properties(aiwn_wasm_hello PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    SUFFIX ".html")
  target_link_options(aiwn_wasm_hello PRIVATE
    "SHELL:-sWASM=1"
    "SHELL:-sUSE_SDL=2"
    "SHELL:-sALLOW_MEMORY_GROWTH=1"
    "SHELL:-sGROWABLE_ARRAYBUFFERS=2"
    "SHELL:-sMEMORY_GROWTH_GEOMETRIC_STEP=1"
    "SHELL:-lidbfs.js"
    "SHELL:-Wl,--export-table"
    "SHELL:-Wl,--growable-table"
    "SHELL:-sEXPORTED_RUNTIME_METHODS=['FS','IDBFS','ccall','cwrap','HEAPU8','wasmTable']")
  target_compile_options(aiwn_wasm_hello PRIVATE "--use-port=sdl2")
endif()

set_target_properties(aiwnios
  PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${AIWN_RUNTIME_OUTPUT_DIRECTORY}"
    C_VISIBILITY_PRESET hidden
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS YES)

target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")


if (AIWN_WASM)
  # Emscripten supplies SDL2 via -sUSE_SDL=2 (see link options below); there
  # is no host SDL2 CMake package in a wasm cross build.
  target_compile_options(aiwnios PRIVATE "--use-port=sdl2")
  target_link_options(aiwnios PRIVATE
    "SHELL:--profiling-funcs"
    "SHELL:-sWASM=1"
    "SHELL:-sUSE_SDL=2"
    "SHELL:-sALLOW_MEMORY_GROWTH=1"
    # WebGL rejects uploads backed by growable SharedArrayBuffer objects.
    # Keep memory.grow, but refresh JS views onto fixed-length buffers.
    "SHELL:-sGROWABLE_ARRAYBUFFERS=0"
    "SHELL:-sMEMORY_GROWTH_GEOMETRIC_STEP=1"
    # the HolyC compiler bootstrap recurses deeply (parser, expression
    # trees); the default wasm stack (~128 KiB) overflows into static data and
    # corrupts globals such as ThreadFs.  Native gets an 8 MiB stack, so give
    # the wasm build a generous one (memory64 reserves only address space).
    "SHELL:-sSTACK_SIZE=67108864"
    # the bootstrap (and the serialised-module AOT pass) grows the wasm
    # heap well past 2 GiB; without a larger declared maximum memory.grow
    # fails and the legacy allocator reports PAG-OOM.
    "SHELL:-sMAXIMUM_MEMORY=8589934592"
    "SHELL:-sINITIAL_MEMORY=268435456"
    # the vendored mimalloc static library is a native target; on wasm the
    # libc allocator is emscripten's, so select its mimalloc implementation
    # instead of building one.  The HolyC heap (__AIWNIOS_MAlloc) sits on top.
    "SHELL:-sMALLOC=mimalloc"
    # real JSPI (no polyfill).  HolyC tasks own independent wasm stacks;
    # Yield() suspends the whole stack through a WebAssembly.Suspending import
    # and the scheduler resumes it later by resolving the parked promise.
    "SHELL:-sJSPI=1"
    "SHELL:-sJSPI_EXPORTS=EMMainLoop"
    # real WASM threads + shared memory.  Size the pthread pool to the
    # host's logical core count (1 detached IRQ clock pthread + mp_cnt - 1
    # TempleOS worker cores; core 0 stays on the main thread).
    "SHELL:-sPTHREAD_POOL_SIZE=navigator.hardwareConcurrency"
    "SHELL:-sSHARED_MEMORY=1"
    "SHELL:-lidbfs.js"
    "SHELL:-Wl,--export-table"
    "SHELL:-Wl,--growable-table"
    "SHELL:-Wl,--export=__stack_pointer"
    "SHELL:--pre-js ${CMAKE_CURRENT_SOURCE_DIR}/wasm/runtime_glue.js"
    "SHELL:--post-js ${CMAKE_CURRENT_SOURCE_DIR}/wasm/worker_bundle_hook.js"
    "SHELL:-sEXPORTED_RUNTIME_METHODS=['FS','IDBFS','ccall','cwrap','HEAPU8','wasmTable','wasmMemory','stackAlloc','stackSave','stackRestore']"
    "SHELL:-sEXPORTED_FUNCTIONS=['_main','_AiwnWasmRunText','_AiwnWasmFfiTrampoline','_AiwnWasmTaskSwitch','_AiwnWasmBootContext','_AiwnWasmSetFsTask','_AiwnWasmClockAddress','_AiwnWasmPollFlagAddr','_AiwnWasmTouchYield']")

  set_property(TARGET aiwnios APPEND PROPERTY LINK_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/wasm/runtime_glue.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/wasm/worker_bundle_hook.js")
else ()
  find_package(SDL2 REQUIRED)
  if (NOT SDL2_FOUND)
    message(FATAL_ERROR "Please install SDL2")
  endif ()
  target_include_directories(aiwnios PUBLIC ${SDL2_INCLUDE_DIRS})
  if (APPLE AND SDL2_FRAMEWORK_PARENT_PATH)
    # The official SDL2.framework uses @rpath; make SDK/framework installs
    # runnable from the build directory as well as Homebrew dylib installs.
    set_property(TARGET aiwnios APPEND PROPERTY BUILD_RPATH
      "${SDL2_FRAMEWORK_PARENT_PATH}")
  endif ()

  if (ARCH STREQUAL x86_64 OR ARCH STREQUAL arm64 OR ARCH STREQUAL riscv64 OR ARCH STREQUAL e2k)
    if (NOT WIN32)
      if (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
        target_link_directories(aiwnios PUBLIC /usr/local/lib)
      endif ()
      target_link_libraries(aiwnios PRIVATE SDL2::SDL2)
    else ()
      #please dont change this
      target_link_libraries(aiwnios PRIVATE SDL2::SDL2-static)
      # Windows PE defaults to a 1 MiB stack (vs 8 MiB on Linux/macOS); deep
      # HolyC bootstrap / MIR egraph recursion overflows 1 MiB under Clang.
      target_link_options(aiwnios PRIVATE "-Wl,--stack,16777216")
    endif ()
  else ()
    message(FATAL_ERROR "No native SDL2 target for ${ARCH}")
  endif ()
endif ()

# OpenBSD's ld.so only searches /usr/lib (there is no ld.so.conf), and
# NetBSD's SDL2/X11 libraries live outside its default search path too.  Record
# the package/X11 directories so a native BSD build runs without LD_LIBRARY_PATH.
if (AIWN_OS_OPENBSD)
  # DT_RPATH (not DT_RUNPATH) is inherited by SDL2's transitive X11 deps.
  target_link_options(aiwnios PRIVATE "-Wl,--disable-new-dtags"
    "-Wl,-rpath,/usr/local/lib" "-Wl,-rpath,/usr/X11R6/lib")
elseif (AIWN_OS_NETBSD)
  # pkgsrc SDL2 needs X11 libs from /usr/X11R7/lib and libffi/epoll-shim from
  # /usr/pkg/lib, neither of which is in the default linker search path.
  target_link_directories(aiwnios PRIVATE /usr/pkg/lib /usr/X11R7/lib)
  target_link_options(aiwnios PRIVATE "-Wl,--disable-new-dtags"
    "-Wl,-rpath,/usr/pkg/lib" "-Wl,-rpath,/usr/X11R7/lib")
endif ()

add_subdirectory(vendor)

# MCST LCC -fwhole forbids debug info (-g3) in Release LTO builds.
if (AIWN_LTO AND ARCH STREQUAL "e2k")
  target_compile_options(aiwnios PRIVATE
    $<$<CONFIG:Debug>:-g3>
    $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<NOT:$<CONFIG:Debug>>>:-fwhole>)
  target_link_options(aiwnios PRIVATE
    $<$<NOT:$<CONFIG:Debug>>:-O3>
    $<$<NOT:$<CONFIG:Debug>>:-fwhole>)
else ()
  target_compile_options(aiwnios PRIVATE -g3)
endif ()

if (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
  target_link_libraries(aiwnios PRIVATE procstat)
endif ()
if (NOT AIWN_WASM)
  target_link_libraries(aiwnios PRIVATE m)
endif ()
# libnuma is only used by c/mem.c's Linux/x86_64 IsValidPtr() fast path.
# AArch64 takes the native msync() fallback, and the BSDs have no libnuma at
# all, so avoid both the link dependency and any stub library (see
# AARCH64_PORT_PLAN.md and c/mem.c:1453-1466).
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND ARCH STREQUAL "x86_64" AND NOT AIWN_WASM)
  target_link_libraries(aiwnios PRIVATE numa)
endif ()

if (WIN32)
  # Rust's windows-gnu std additionally pulls in the registry/user-profile
  # APIs, on top of the system libs the C side already needs.
  # `synchronization` provides WaitOnAddress/WakeByAddress* used by Rust std.
  target_link_libraries(aiwnios PRIVATE shlwapi winmm ws2_32 ntdll bcrypt advapi32 userenv synchronization pthread)
  if (CMAKE_C_COMPILER_ID STREQUAL "GNU")
    # GCC LTO + -static on MSYS2/MinGW-w64 can emit _Unwind_SjLj_Resume /
    # _Unwind_Resume references from libstdc++.a after libgcc_eh is scanned.
    target_link_libraries(aiwnios PRIVATE gcc_eh)
  endif ()
  target_link_options(aiwnios PRIVATE -static)
elseif(NOT AIWN_WASM AND NOT APPLE)
  target_link_libraries(aiwnios PRIVATE pthread)
endif()

# The bootstrap steps run the freshly built compiler.  When cross-compiling a
# Windows binary on a non-Windows host they must go through an emulator (wine).
# Set -DAIWN_SKIP_BOOTSTRAP=ON to build only aiwnios.exe (useful while porting).
option(AIWN_SKIP_BOOTSTRAP "Skip the HCRT2.BIN / Registry.HC.Z bootstrap targets" OFF)
if (BUILD_HCRT AND NOT DEFINED EMSCRIPTEN AND NOT AIWN_SKIP_BOOTSTRAP)
  set(USE_WINE NO)
  if (WIN32 AND NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
    find_program(WINE_EXECUTABLE wine REQUIRED)
    set(USE_WINE YES)
  endif ()

  # `-db` runs the bootstrap under the fault handler (-d lets an external
  # debugger own faults), so a crash prints a backtrace instead of dying
  # silently.  Set -DAIWN_BOOT_DEBUG=OFF to go back to plain `-b`.
  set(BOOT_FLAGS -db)
  if (NOT AIWN_BOOT_DEBUG)
    set(BOOT_FLAGS -b)
  endif ()
  set(BUILD_CMD aiwnios ${BOOT_FLAGS})
  # -c currently hangs in FreshOnce.HC while the direct-IR handoff is
  # being debugged.  -dFc makes it fast-fail under the fault handler instead of
  # wedging the bootstrap target.
  set(REGISTRY_CMD aiwnios -dFc FreshOnce.HC)
  if (AIWN_WASM_HCRT)
    # A WASM image cannot be loaded natively just to rebuild the registry.
    set(REGISTRY_CMD "${CMAKE_COMMAND}" -E echo "skip Registry.HC.Z for WASM HCRT")
  endif ()
  if (USE_WINE)
    list(PREPEND BUILD_CMD "${WINE_EXECUTABLE}")
    list(PREPEND REGISTRY_CMD "${WINE_EXECUTABLE}")
  endif ()
  add_custom_target(HCRT2.BIN
    ALL
    COMMAND ${BUILD_CMD}
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Src" aiwnios
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  add_custom_target(Registry.HC.Z
    ALL
    COMMAND ${REGISTRY_CMD}
    DEPENDS HCRT2.BIN aiwnios
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  # for dumb people
  add_custom_command(
    TARGET HCRT2.BIN Registry.HC.Z
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E cmake_echo_color --green "BUILD SUCCESSFULLY COMPLETED!!!!!")
endif ()

add_subdirectory(misc)


# vim: set expandtab ts=2 sw=2 :
