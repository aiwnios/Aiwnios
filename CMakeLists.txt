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
  LANGUAGES C ASM
  DESCRIPTION "HolyC compiler")

# emit the browser WASM HCRT2.BIN from a NATIVE build, so `-b` takes
# seconds instead of minutes.  This is a target-format switch (the generated
# image contains a WASM bundle); the host still executes native code.
option(AIWN_WASM_HCRT "Emit the browser WASM HCRT2.BIN from a native build" OFF)
set(AIWN_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" CACHE PATH
    "Output directory for the aiwnios executable and its runtime files")

# the WASM-only path uses the AIR wasm emitter.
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
  # Enable every WebAssembly proposal the runtime and the AIR wasm emitter
  # rely on so clang emits the best available instruction selection.
  add_compile_options(
    "-O3" "-msimd128" "-mrelaxed-simd" "-mmultivalue" "-mreference-types"
    "-mbulk-memory" "-mnontrapping-fptoint" "-msign-ext" "-mextended-const"
    "-mtail-call" "-mmultimemory" "-matomics" "-pthread")
  add_link_options(
    "SHELL:-pthread" "SHELL:-msimd128" "SHELL:-mrelaxed-simd" "SHELL:-mmultivalue"
    "SHELL:-mreference-types" "SHELL:-mbulk-memory"
    "SHELL:-mnontrapping-fptoint" "SHELL:-msign-ext"
    "SHELL:-mextended-const" "SHELL:-mtail-call" "SHELL:-mmultimemory")
  set(AIWN_BACKEND "AIR" CACHE STRING "Code generator backend (AIR)")
  set(BUILD_HCRT OFF CACHE BOOL "No native bootstrap under Emscripten" FORCE)
else()
  set(AIWN_WASM 0)
endif()

# MSVC is not supported.  Its code generation and ABI assumptions do
# not match the x86-64 backend/runtime contract (and it cannot compile the
# inline-asm paths).  Use clang-cl, which is ABI-compatible with the rest of
# the tree, instead.
if (MSVC OR CMAKE_C_COMPILER_ID STREQUAL "MSVC")
  message(FATAL_ERROR
    "Aiwnios does not support MSVC.  Reconfigure with clang-cl "
    "(e.g. cmake -S . -B build -DCMAKE_C_COMPILER=clang-cl).")
endif ()
if (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD" AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
  message(FATAL_ERROR
    "Aiwnios does not support GCC on FreeBSD.  Reconfigure with Clang "
    "(e.g. -DCMAKE_C_COMPILER=cc).")
endif ()

# Linux builds require real GNU libc (glibc); reject musl outright instead of
# failing later with subtle TLS, signal-stack, or dynamic-linker breakages.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT AIWN_WASM AND NOT ANDROID)
  set(AIWN_GLIBC_SYSROOT "" CACHE PATH
      "Optional glibc sysroot for building on musl hosts (wired via --sysroot and dynamic linker)")
  set(AIWN_GLIBC_DYNAMIC_LINKER "" CACHE FILEPATH
      "Optional glibc dynamic linker (ld-linux-*.so.*) for musl-host builds")
  if (AIWN_GLIBC_SYSROOT)
    add_compile_options("--sysroot=${AIWN_GLIBC_SYSROOT}")
    add_link_options("--sysroot=${AIWN_GLIBC_SYSROOT}"
                     "-Wl,-rpath,${AIWN_GLIBC_SYSROOT}/lib:${AIWN_GLIBC_SYSROOT}/usr/lib:${AIWN_GLIBC_SYSROOT}/lib64:${AIWN_GLIBC_SYSROOT}/usr/lib64")
  endif ()
  if (AIWN_GLIBC_DYNAMIC_LINKER)
    add_link_options("-Wl,--dynamic-linker=${AIWN_GLIBC_DYNAMIC_LINKER}")
  endif ()
  execute_process(
    COMMAND "${CMAKE_C_COMPILER}" -dumpmachine
    OUTPUT_VARIABLE _aiwn_cc_machine
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  include(CheckCSourceCompiles)
  set(_aiwn_saved_req_flags "${CMAKE_REQUIRED_FLAGS}")
  if (AIWN_GLIBC_SYSROOT)
    set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} --sysroot=${AIWN_GLIBC_SYSROOT}")
  endif ()
  check_c_source_compiles(
    "#include <features.h>\n#if !defined(__GLIBC__)\n#error not glibc\n#endif\nint main(void){return 0;}\n"
    AIWN_LINUX_HAS_GLIBC)
  set(CMAKE_REQUIRED_FLAGS "${_aiwn_saved_req_flags}")
  if (_aiwn_cc_machine MATCHES "musl" OR NOT AIWN_LINUX_HAS_GLIBC)
    message(FATAL_ERROR
      "Aiwnios does not support musl libc (detected compiler target: '${_aiwn_cc_machine}').\n"
      "musl is not ABI/behavior-compatible with glibc (TLS, signal stacks, pthreads, dl/malloc),\n"
      "and gcompat runtime shims do not provide a glibc build toolchain.\n"
      "On Alpine or other musl Linux hosts, install a real glibc toolchain/sysroot\n"
      "(for example a Bootlin <arch>-glibc toolchain tarball or a glibc container/chroot)\n"
      "and run:\n"
      "  ./scripts/build-native.sh --cmake --glibc-toolchain /path/to/glibc-toolchain\n"
      "or configure CMake directly with:\n"
      "  cmake -S . -B build-native -DCMAKE_C_COMPILER=/path/to/<arch>-linux-gnu-gcc \\\n"
      "        -DAIWN_GLIBC_SYSROOT=/path/to/sysroot \\\n"
      "        -DAIWN_GLIBC_DYNAMIC_LINKER=/path/to/ld-linux-*.so.*")
  endif ()
endif ()

include (DetectArch)
target_architecture(ARCH)
# MCST lcc's GCC compatibility level does not imply a GCC linker plugin.
# Explicit AIWN_LTO=ON still goes through the toolchain's IPO check.
set(_aiwn_lto_default ON)
if (ARCH STREQUAL "e2k")
  if (CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
      "Aiwnios does not support Clang on e2k. Reconfigure with MCST LCC "
      "(e.g. -DCMAKE_C_COMPILER=lcc).")
  endif ()
  # MCST LCC's LTO is whole-program EIR optimization (-fwhole), not GCC -flto.
  # Apply -fwhole to the aiwnios executable (all of c/ + vendor/air) below so
  # static .a vendor archives remain ordinary ELF objects.
  # Target Elbrus-8SV (E8C2, ISA v5) explicitly and enable aggressive LCC loop
  # unrolling for the host compiler & AIR backend on E2K.
  add_compile_options($<$<COMPILE_LANGUAGE:C>:-march=elbrus-v5>
                      $<$<COMPILE_LANGUAGE:C>:-mtune=elbrus-8c2>
                      $<$<COMPILE_LANGUAGE:C>:-funroll-scale=2.0>)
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
# backend_c, mimalloc_override, the FFI assembly lib (where the property is a
# no-op), and the argtable3/isocline vendor libs.  There are deliberately no
# per-target IPO overrides -- enabling LTO on only a few targets is half-LTO:
# the linker still cannot see/strip the other objects and there is no
# cross-target optimisation, which is the whole point of LTO here.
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
if (AIWN_LTO)
  if (ARCH STREQUAL "e2k")
    message(STATUS "AIWN LTO: MCST LCC -fwhole (whole-program EIR on aiwnios)")
    message(WARNING "Elbrus (e2k) LTO (-fwhole) takes several minutes during final link; pass -DAIWN_LTO=OFF for fast local iteration.")
  elseif (APPLE AND CMAKE_C_COMPILER_ID STREQUAL "AppleClang")
    # AppleClang's native ld understands LTO; ELF linkers are not suitable.
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _aiwn_ipo_ok OUTPUT _aiwn_ipo_err LANGUAGES C)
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
    check_ipo_supported(RESULT _aiwn_ipo_ok OUTPUT _aiwn_ipo_err LANGUAGES C)
    if (NOT _aiwn_ipo_ok)
      message(FATAL_ERROR "AIWN_LTO=ON but IPO is unavailable: ${_aiwn_ipo_err}")
    endif ()
    message(STATUS "AIWN LTO: GCC plugin (${CMAKE_C_COMPILER_ID})")
  endif ()
elseif (CMAKE_C_COMPILER_ID MATCHES "Clang" AND NOT APPLE AND NOT WIN32 AND NOT AIWN_WASM AND NOT CMAKE_EXE_LINKER_FLAGS MATCHES "-fuse-ld=")
  find_program(AIWN_MOLD_EXECUTABLE mold)
  if (AIWN_MOLD_EXECUTABLE)
    add_link_options(-fuse-ld=mold)
    message(STATUS "AIWN linker: mold (Clang, LTO=OFF)")
  endif ()
endif ()

if (APPLE AND NOT ARCH STREQUAL "arm64")
  message(FATAL_ERROR "The macOS port targets Apple Silicon; configure with -DCMAKE_OSX_ARCHITECTURES=arm64.")
endif ()

# one global target-OS switch, mirrored by c/aiwn_arch.h (which relies solely on
# compiler-predefined target/arch macros, with no generated header).
# CMAKE_SYSTEM_NAME is authoritative for a real cross build;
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
# -ffixed-x28 must be visible to *every* C target (aiwnios, AIR, mimalloc,
# vendor libs): x28 holds the HolyC __fsgs[2] TLS pair, so no
# compiler-generated code may allocate it.  Assembler sources are consumed by
# the C compiler driver but do not accept the flag, hence the language filter.
if (ARCH STREQUAL "riscv64")
  # LTO re-optimizes at link time; without the flag on the link line the
  # link-time-generated host code may use s0 (x8) as an ordinary register,
  # breaking the fp chain walked by Misc_Caller/HolyC Caller().
  add_link_options(-fno-omit-frame-pointer)
endif ()

if (ARCH STREQUAL "arm64")
  add_compile_options("$<$<COMPILE_LANGUAGE:C>:-ffixed-x28>")
  # LTO re-optimizes at link time using the linker command's options, which
  # do not inherit add_compile_options().  Without this, GCC allocates x28
  # as an ordinary callee-saved register in link-time-generated code (seen
  # in main()'s inlined arg_parse(): `ubfiz x2,x28,#3,#32`), clobbering the
  # HolyC __fsgs[2] base that __bootstrap_tls() installed in x28.  That
  # corrupts the heap/TLS state and ultimately makes MStrPrint() return
  # NULL during the self-hosted bootstrap.
  add_link_options(-ffixed-x28)
endif ()

set(AIWN_BACKEND "AIR" CACHE STRING "Code generator backend (AIR)")
set_property(CACHE AIWN_BACKEND PROPERTY STRINGS AIR)
string(TOUPPER "${AIWN_BACKEND}" AIWN_BACKEND_UPPER)
if (NOT AIWN_BACKEND_UPPER STREQUAL "AIR")
  message(FATAL_ERROR "AIR is the only supported code generator backend (got '${AIWN_BACKEND}')")
endif ()
if (ARCH STREQUAL "e2k")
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

# Passing -fno-exceptions globally (and to the linker when LTO is enabled) keeps
# GCC LTO + -static on MSYS2/MinGW-w64 from synthesizing _Unwind_SjLj_Resume /
# _Unwind_Resume references during lto1 after libgcc_eh has been scanned.
add_compile_options("$<$<COMPILE_LANGUAGE:C>:-fno-exceptions>")
if (AIWN_LTO)
  add_link_options(-fno-exceptions)
endif ()

set(AIWN_AIR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/air" CACHE PATH "Path to AIR repository")
set(AIWN_AIR_INCLUDE_DIR "${AIWN_AIR_DIR}/include")
if(NOT EXISTS "${AIWN_AIR_INCLUDE_DIR}/air/ir.h")
  message(FATAL_ERROR "Missing AIR submodule. Run: git submodule update --init vendor/air")
endif()
add_subdirectory(c)
# The e2k bridge belongs to AIR, not to the per-ISA assembly libraries.
if (NOT DEFINED EMSCRIPTEN AND NOT ARCH STREQUAL "e2k")
  add_subdirectory(asm)
endif()

set_target_properties(aiwnios
  PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${AIWN_RUNTIME_OUTPUT_DIRECTORY}"
    C_VISIBILITY_PRESET hidden
    C_STANDARD 23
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

  if (ARCH STREQUAL x86_64 OR ARCH STREQUAL arm64 OR ARCH STREQUAL riscv64 OR ARCH STREQUAL e2k OR ARCH STREQUAL s390x)
    if (NOT WIN32)
      if (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
        target_link_directories(aiwnios PUBLIC /usr/local/lib)
      endif ()
      target_link_libraries(aiwnios PRIVATE SDL2::SDL2)
    else ()
      #please dont change this
      target_link_libraries(aiwnios PRIVATE SDL2::SDL2-static)
      # Windows PE defaults to a 1 MiB stack (vs 8 MiB on Linux/macOS); deep
      # HolyC bootstrap recursion overflows 1 MiB under Clang.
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
    $<$<AND:$<COMPILE_LANGUAGE:C>,$<NOT:$<CONFIG:Debug>>>:-fwhole>)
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
# IsValidPtr() in c/mem.c).
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND ARCH STREQUAL "x86_64" AND NOT AIWN_WASM)
  target_link_libraries(aiwnios PRIVATE numa)
endif ()

if (WIN32)
  target_link_libraries(aiwnios PRIVATE shlwapi ws2_32 ntdll bcrypt advapi32 pthread)
  if (CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_link_libraries(aiwnios PRIVATE gcc_eh)
  endif ()
  target_link_options(aiwnios PRIVATE -static)
elseif (HAIKU)
  # Haiku folds pthreads, dlopen, and POSIX clocks into libroot and puts BSD
  # sockets in libnetwork; standalone -lpthread and -lrt libraries do not exist.
  target_link_libraries(aiwnios PRIVATE root be network)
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
  # On native Clang/LLVM builds with ld.lld (Linux, BSD, Windows/MinGW64 Clang;
  # x86_64, aarch64, riscv64, s390x), full-LTO HCRT2.BIN directly through
  # cmake/hcrt_bin.ld (--oformat=binary).
  find_program(AIWN_HCRT_LLD_EXECUTABLE NAMES ld.lld)
  find_program(AIWN_HCRT_PYTHON3 NAMES python3)
  set(_aiwn_hcrt_llvm_lto_default OFF)
  if (CMAKE_C_COMPILER_ID MATCHES "Clang" AND
      NOT APPLE AND
      NOT AIWN_WASM_HCRT AND
      NOT USE_WINE AND
      NOT ARCH STREQUAL "e2k" AND
      NOT ARCH STREQUAL "s390x" AND
      AIWN_HCRT_LLD_EXECUTABLE AND
      AIWN_HCRT_PYTHON3)
    set(_aiwn_hcrt_llvm_lto_default ON)
  endif ()
  option(AIWN_HCRT_LLVM_LTO
    "Full-LTO HCRT2.BIN via AIR LLVM IR + clang -flto + ld.lld linker script"
    ${_aiwn_hcrt_llvm_lto_default})

  if (AIWN_HCRT_LLVM_LTO)
    if (NOT AIWN_HCRT_LLD_EXECUTABLE OR NOT AIWN_HCRT_PYTHON3)
      message(FATAL_ERROR "AIWN_HCRT_LLVM_LTO=ON requires ld.lld and python3")
    endif ()
    set(_aiwn_hcrt_lto_clang "${CMAKE_C_COMPILER}")
    if (NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
      find_program(_aiwn_hcrt_lto_clang NAMES clang REQUIRED)
    endif ()
    set(_lto "${CMAKE_BINARY_DIR}/hcrt_lto")
    set(_ld "${CMAKE_CURRENT_SOURCE_DIR}/cmake/hcrt_bin.ld")
    set(_pt "${CMAKE_CURRENT_SOURCE_DIR}/tools/hcrt_patch_table.py")
    set(_hcrt_arch_flags)
    if (ARCH STREQUAL "x86_64")
      list(APPEND _hcrt_arch_flags -march=native -mno-red-zone)
    elseif (ARCH STREQUAL "aarch64")
      list(APPEND _hcrt_arch_flags -march=native -ffixed-x28)
    elseif (ARCH STREQUAL "s390x")
      set(_hcrt_s390_native OFF)
      if (NOT CMAKE_CROSSCOMPILING AND EXISTS "/proc/cpuinfo")
        file(READ "/proc/cpuinfo" _hcrt_cpuinfo LIMIT 4096)
        if (_hcrt_cpuinfo MATCHES "IBM/S390")
          set(_hcrt_s390_native ON)
        endif ()
      endif ()
      if (_hcrt_s390_native)
        list(APPEND _hcrt_arch_flags -march=native)
      else ()
        list(APPEND _hcrt_arch_flags -march=z13)
      endif ()
    endif ()
    set(_hcrt_target_flags)
    if (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "OpenBSD")
      list(APPEND _hcrt_target_flags --target=${ARCH}-unknown-linux-gnu)
    endif ()
    set(_hcrt_lto_linker "clang-o3")
    set(_hcrt_compile_cmd "${_aiwn_hcrt_lto_clang}" ${_hcrt_target_flags} -O3 -fPIC -fno-plt ${_hcrt_arch_flags} -fno-stack-protector -fno-exceptions -fno-asynchronous-unwind-tables -Wno-override-module -c "${_lto}/hcrt_lto.ll" -o "${_lto}/hcrt_lto_code.o")
    set(_hcrt_lto_cmd "${CMAKE_COMMAND}" -E true)
    message(STATUS "AIWN HCRT2.BIN LLVM LTO: ON (${ARCH}, LTO=${_hcrt_lto_linker}, layout=ld.lld --oformat=binary)")
    add_custom_target(HCRT2.BIN
      ALL
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${_lto}"
      COMMAND "${CMAKE_COMMAND}" -E env "AIWN_HCRT_LLVM_LTO_DIR=${_lto}" $<TARGET_FILE:aiwnios> ${BOOT_FLAGS}
      COMMAND "${AIWN_HCRT_PYTHON3}" "${_pt}" split "${CMAKE_CURRENT_SOURCE_DIR}/HCRT2.BIN" "${_lto}/hdr_prefix.bin" "${_lto}/base_code.bin"
      COMMAND ${_hcrt_compile_cmd}
      COMMAND ${_hcrt_lto_cmd}
      COMMAND sh -c "printf '.section .hcrt.hdr.prefix,\"a\",@progbits\\n.incbin \"%s/hdr_prefix.bin\"\\n.section .hcrt.base,\"ax\",@progbits\\n.incbin \"%s/base_code.bin\"\\n' \"\$1\" \"\$1\" | \"\$2\" \$3 -x assembler -c - -o \"\$1/hcrt_base.o\"" _ "${_lto}" "${_aiwn_hcrt_lto_clang}" "${_hcrt_target_flags}"
      COMMAND sh -c "printf '.section .hcrt.patch,\"a\",@progbits\\n.byte 0\\n' | \"\$2\" \$3 -x assembler -c - -o \"\$1/dummy_patch.o\"" _ "${_lto}" "${_aiwn_hcrt_lto_clang}" "${_hcrt_target_flags}"
      COMMAND "${_aiwn_hcrt_lto_clang}" ${_hcrt_target_flags} -fuse-ld=lld -nostdlib -Wl,--build-id=none "-Wl,-T,${_ld}" -Wl,--export-dynamic -Wl,--no-pie -Wl,-O3 "${_lto}/hcrt_base.o" "${_lto}/hcrt_lto_code.o" "${_lto}/dummy_patch.o" -o "${_lto}/hcrt_pass1.elf"
      COMMAND "${AIWN_HCRT_PYTHON3}" "${_pt}" rewrite "${CMAKE_CURRENT_SOURCE_DIR}/HCRT2.BIN" "${_lto}/hcrt_lto_syms.txt" "${_lto}/hcrt_pass1.elf" "${_lto}/hcrt_patch.bin"
      COMMAND sh -c "printf '.section .hcrt.patch,\"a\",@progbits\\n.incbin \"%s/hcrt_patch.bin\"\\n' \"\$1\" | \"\$2\" \$3 -x assembler -c - -o \"\$1/hcrt_patch.o\"" _ "${_lto}" "${_aiwn_hcrt_lto_clang}" "${_hcrt_target_flags}"
      COMMAND "${_aiwn_hcrt_lto_clang}" ${_hcrt_target_flags} -fuse-ld=lld -nostdlib -Wl,--build-id=none "-Wl,-T,${_ld}" -Wl,--export-dynamic -Wl,--oformat=binary -Wl,--no-pie -Wl,-O3 "${_lto}/hcrt_base.o" "${_lto}/hcrt_lto_code.o" "${_lto}/hcrt_patch.o" -o "${CMAKE_CURRENT_SOURCE_DIR}/HCRT2.BIN"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Src" "${_ld}" "${_pt}" aiwnios
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    )
  else ()
    add_custom_target(HCRT2.BIN
      ALL
      COMMAND ${BUILD_CMD}
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Src" aiwnios
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    )
  endif ()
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
