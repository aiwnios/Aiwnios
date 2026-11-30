#-*- vi: set et ft=cmake ts=2 sts=2 sw=2 fenc=utf-8            :vi -*-┐
#─────────────────────────────────────────────────────────────────────┘
cmake_minimum_required(VERSION 3.16 FATAL_ERROR)

option(BUILD_HCRT "Build kernel" ON)
option(USE_BYTECODE "Use bytecode" OFF)
# Bootstrap under the fault handler (`aiwnios -db`) so a crash prints a
# backtrace rather than dying silently.  OFF gives the plain `aiwnios -b`.
option(AIWN_BOOT_DEBUG "Run the bootstrap with -db" ON)
if (DEFINED EMSCRIPTEN)
	set (USE_BYTECODE ON)
	set(BUILD_HCRT OFF)
endif()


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

# AIWN: MSVC is not supported.  Its code generation and ABI assumptions do
# not match the x86-64 backend/runtime contract (and it cannot compile the
# inline-asm paths).  Use clang-cl, which is ABI-compatible with the rest of
# the tree, instead.
if (MSVC OR CMAKE_C_COMPILER_ID STREQUAL "MSVC" OR CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  message(FATAL_ERROR
    "Aiwnios does not support MSVC.  Reconfigure with clang-cl "
    "(e.g. cmake -S . -B build -DCMAKE_C_COMPILER=clang-cl "
    "-DCMAKE_CXX_COMPILER=clang-cl).")
endif ()

# AIWN: the C++ hash table (c/hash.cc) uses Abseil's flat_hash_map.  Keep the
# C++ side on the same compiler family as C: an LTO link cannot mix gcc and
# clang objects.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
# AIWN: one global LTO policy.  CMAKE_INTERPROCEDURAL_OPTIMIZATION is set here,
# before any target is created, so *every* target inherits it: aiwnios,
# backend_c, backend_cxx, mimalloc_override, the FFI assembly lib (where the
# property is a no-op), Abseil and the argtable3/isocline vendor libs.  There
# are deliberately no per-target IPO overrides -- enabling LTO on only a few
# targets is half-LTO: the linker still cannot see/strip the other objects and
# there is no cross-target optimisation, which is the whole point of LTO here.
option(AIWN_LTO "Link-time-optimise every compiled target" ON)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ${AIWN_LTO})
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
  if (CMAKE_C_COMPILER_ID MATCHES "Clang")
    # Clang emits LLVM bitcode: GNU ld.bfd does not understand it, so an
    # LTO-aware linker is mandatory.  CMake's own IPO support check would also
    # fail with bfd, hence the explicit toolchain selection here.
    find_program(AIWN_MOLD_EXECUTABLE mold)
    find_program(AIWN_LLD_EXECUTABLE lld)
    if (AIWN_MOLD_EXECUTABLE)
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
endif ()

include (DetectArch)
target_architecture(ARCH)

# AIWN: one global target-OS switch, mirrored by c/aiwn_arch.h and written into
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

# AIWN: one global arch switch.  DetectArch reports aarch64 as "arm64".
# -ffixed-x28 must be visible to *every* C/C++ target (aiwnios, MIR, Abseil,
# mimalloc, vendor libs): x28 holds the HolyC __fsgs[2] TLS pair, so no
# compiler-generated code may allocate it.  Assembler sources are consumed by
# the C compiler driver but do not accept the flag, hence the language filter.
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

# AIWN: the original Rust/Cranelift backend cannot honour OpenBSD/NetBSD's
# mandatory W^X dual mapping (its code sink assumes one RWX address for both
# writing and executing).  MIR is the only backend on those targets.  Declare
# the option here so the error is emitted at configure time, before any cargo
# rules, backend source or link artifact is created.
set(AIWN_BACKEND "MIR" CACHE STRING "Code generator: MIR or CRANELIFT")
set_property(CACHE AIWN_BACKEND PROPERTY STRINGS MIR CRANELIFT)
string(TOUPPER "${AIWN_BACKEND}" AIWN_BACKEND_UPPER)
if (AIWN_OS_BSD_WX AND AIWN_BACKEND_UPPER STREQUAL "CRANELIFT")
  message(FATAL_ERROR
    "AIWN_BACKEND=CRANELIFT is not supported on ${AIWN_OS_UPPER}: "
    "OpenBSD/NetBSD enforce W^X and the runtime's dual RX/RW mapping is "
    "available only to the MIR backend. Reconfigure with "
    "-DAIWN_BACKEND=MIR (the default on these targets).")
endif ()

# AIWN: Abseil is vendored unmodified; add it before c/ so absl:: targets
# exist when the backend targets are declared.
add_subdirectory(vendor/abseil)

add_subdirectory(c)
if (NOT DEFINED EMSCRIPTEN)
  add_subdirectory(asm)
endif()

set_target_properties(aiwnios
  PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    C_VISIBILITY_PRESET hidden
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS YES)

target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")


find_package(SDL2 REQUIRED)
if (NOT SDL2_FOUND)
  message(FATAL_ERROR "Please install SDL2")
endif ()
target_include_directories(aiwnios PUBLIC ${SDL2_INCLUDE_DIRS})

if (ARCH STREQUAL x86_64 OR ARCH STREQUAL arm64)
  if (NOT WIN32)
    if (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
      target_link_directories(aiwnios PUBLIC /usr/local/lib)
    endif ()
    target_link_libraries(aiwnios PRIVATE SDL2::SDL2)
  else ()
    #please dont change this
    target_link_libraries(aiwnios PRIVATE SDL2::SDL2-static)
  endif ()
else ()
  message(FATAL_ERROR "kys")
endif ()

# AIWN: OpenBSD's ld.so only searches /usr/lib (there is no ld.so.conf), and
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

target_compile_options(aiwnios PRIVATE -g3 )#-Dnullptr=NULL -D_Thread_local=__thread --save-temps --useComputedGoto)

# LTO is configured globally above; no per-target IPO flags here.

if (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
  target_link_libraries(aiwnios PRIVATE procstat)
endif ()
target_link_libraries(aiwnios PRIVATE m)
# AIWN: libnuma is only used by c/mem.c's Linux/x86_64 IsValidPtr() fast path.
# AArch64 takes the native msync() fallback, and the BSDs have no libnuma at
# all, so avoid both the link dependency and any stub library (see
# AARCH64_PORT_PLAN.md and c/mem.c:1453-1466).
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND ARCH STREQUAL "x86_64")
  target_link_libraries(aiwnios PRIVATE numa)
endif ()

if (WIN32)
  # Rust's windows-gnu std additionally pulls in the registry/user-profile
  # APIs, on top of the system libs the C side already needs.
  # `synchronization` provides WaitOnAddress/WakeByAddress* used by Rust std.
  target_link_libraries(aiwnios PRIVATE shlwapi winmm ws2_32 ntdll bcrypt advapi32 userenv synchronization -static)
else()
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
  # AIWN: -c currently hangs in FreshOnce.HC while the direct-IR handoff is
  # being debugged.  -dFc makes it fast-fail under the fault handler instead of
  # wedging the bootstrap target.
  set(REGISTRY_CMD aiwnios -dFc FreshOnce.HC)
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
