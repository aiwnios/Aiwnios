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

if (ARCH STREQUAL x86_64)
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

add_subdirectory(vendor)

target_compile_options(aiwnios PRIVATE -g3 )#-Dnullptr=NULL -D_Thread_local=__thread --save-temps --useComputedGoto)

# LTO is configured globally above; no per-target IPO flags here.

if (CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
  target_link_libraries(aiwnios PRIVATE procstat)
endif ()
# `numa` is Linux-only; the C code guards every NUMA call with __linux__.
target_link_libraries(aiwnios PRIVATE m)
if (NOT WIN32)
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
