# Cross-configure aiwnios for NetBSD/amd64 (W^X PROT_MPROTECT/MAP_REMAPDUP
# dual RX/RW code mapping).
#
#   cmake -S . -B build-nbsd \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/netbsd-amd64.cmake \
#     -DAIWN_BSD_SYSROOT=/path/to/netbsd-amd64-sysroot \
#     -DSDL2_DIR=/path/to/sysroot/usr/pkg/lib/cmake/SDL2 \
#     -DAIWN_SKIP_BOOTSTRAP=ON
#   cmake --build build-nbsd --target aiwnios
#
# The compiler must be a clang that knows the NetBSD target.  Headers come
# from AIWN_BSD_SYSROOT (a NetBSD amd64 base+comp sysroot).  MIR is the only
# backend on this target: -DAIWN_BACKEND=CRANELIFT is a configure error.
set(CMAKE_SYSTEM_NAME NetBSD)
set(CMAKE_SYSTEM_PROCESSOR amd64)

if (NOT DEFINED AIWN_BSD_CLANG)
  set(AIWN_BSD_CLANG clang)
endif ()
set(CMAKE_C_COMPILER   "${AIWN_BSD_CLANG}")
set(CMAKE_CXX_COMPILER "${AIWN_BSD_CLANG}++")
set(CMAKE_ASM_COMPILER "${AIWN_BSD_CLANG}")

set(CMAKE_C_COMPILER_TARGET   x86_64-unknown-netbsd)
set(CMAKE_CXX_COMPILER_TARGET x86_64-unknown-netbsd)
set(CMAKE_ASM_COMPILER_TARGET x86_64-unknown-netbsd)

if (AIWN_BSD_SYSROOT)
  set(CMAKE_SYSROOT "${AIWN_BSD_SYSROOT}")
  set(CMAKE_FIND_ROOT_PATH "${AIWN_BSD_SYSROOT}")
endif ()
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

if (NOT DEFINED AIWN_OS)
  set(AIWN_OS NETBSD CACHE STRING "Target OS override")
endif ()
if (NOT DEFINED AIWN_SKIP_BOOTSTRAP)
  set(AIWN_SKIP_BOOTSTRAP ON CACHE BOOL "Cross binary cannot bootstrap on the host")
endif ()
if (NOT DEFINED AIWN_LTO)
  set(AIWN_LTO OFF CACHE BOOL "Link-time optimisation")
endif ()
