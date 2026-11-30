# Cross-configure aiwnios for OpenBSD/amd64 (W^X dual RX/RW code mapping).
#
#   cmake -S . -B build-obsd \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/openbsd-amd64.cmake \
#     -DAIWN_BSD_SYSROOT=/path/to/openbsd-amd64-sysroot \
#     -DSDL2_DIR=/path/to/sysroot/usr/local/lib/cmake/SDL2 \
#     -DAIWN_SKIP_BOOTSTRAP=ON
#   cmake --build build-obsd --target aiwnios
#
# The compiler must be a clang that knows the OpenBSD target.  Headers come
# from AIWN_BSD_SYSROOT (an OpenBSD amd64 base+comp sysroot); without one the
# configure will still work but compiling system headers will not.  MIR is the
# only backend on this target: -DAIWN_BACKEND=CRANELIFT is a configure error
# (see the root CMakeLists.txt).
set(CMAKE_SYSTEM_NAME OpenBSD)
set(CMAKE_SYSTEM_PROCESSOR amd64)

if (NOT DEFINED AIWN_BSD_CLANG)
  set(AIWN_BSD_CLANG clang)
endif ()
set(CMAKE_C_COMPILER   "${AIWN_BSD_CLANG}")
set(CMAKE_CXX_COMPILER "${AIWN_BSD_CLANG}++")
set(CMAKE_ASM_COMPILER "${AIWN_BSD_CLANG}")

set(CMAKE_C_COMPILER_TARGET   x86_64-unknown-openbsd)
set(CMAKE_CXX_COMPILER_TARGET x86_64-unknown-openbsd)
set(CMAKE_ASM_COMPILER_TARGET x86_64-unknown-openbsd)

if (AIWN_BSD_SYSROOT)
  set(CMAKE_SYSROOT "${AIWN_BSD_SYSROOT}")
  set(CMAKE_FIND_ROOT_PATH "${AIWN_BSD_SYSROOT}")
endif ()
# BOTH: an explicitly supplied CMAKE_PREFIX_PATH/SDL2_DIR must not be re-rooted
# under the sysroot by CMake.
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

if (NOT DEFINED AIWN_OS)
  set(AIWN_OS OPENBSD CACHE STRING "Target OS override")
endif ()
if (NOT DEFINED AIWN_SKIP_BOOTSTRAP)
  set(AIWN_SKIP_BOOTSTRAP ON CACHE BOOL "Cross binary cannot bootstrap on the host")
endif ()
# BSD ld.lld/mold are not guaranteed at link time here; LTO can be enabled
# explicitly once a matching linker is available in the sysroot.
if (NOT DEFINED AIWN_LTO)
  set(AIWN_LTO OFF CACHE BOOL "Link-time optimisation")
endif ()
