# Cross-build aiwnios.exe for Win64 with the Arch mingw-w64 toolchain.
#
#   cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake \
#         -DAIWN_MINGW_SDL2_DIR=/path/to/SDL2/x86_64-w64-mingw32/lib/cmake/SDL2
#   cmake --build build-win
#
# SDL2 is not packaged for mingw in the Arch repos; the official prebuilt
# "SDL2-devel-<ver>-mingw.tar.gz" from libsdl.org provides the CMake config
# expected by the root CMakeLists.txt (SDL2::SDL2-static).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

if (AIWN_CLANG)
  set(CMAKE_C_COMPILER   clang)
  set(CMAKE_CXX_COMPILER clang++)
  set(CMAKE_ASM_COMPILER clang)
  set(CMAKE_C_COMPILER_TARGET   x86_64-w64-mingw32)
  set(CMAKE_CXX_COMPILER_TARGET x86_64-w64-mingw32)
  set(CMAKE_ASM_COMPILER_TARGET x86_64-w64-mingw32)
  set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
else ()
  set(CMAKE_C_COMPILER   x86_64-w64-mingw32-gcc)
  set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)
  set(CMAKE_ASM_COMPILER x86_64-w64-mingw32-gcc)
endif ()
set(CMAKE_RC_COMPILER  x86_64-w64-mingw32-windres)

# Compile-only probes: a cross-built test executable cannot be linked/run on
# the Linux host.  DetectArch only needs compiler output anyway.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# Search the mingw sysroot for headers/libraries/packages, but keep host
# programs (cargo, cmake -E, wine) findable.
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Cargo must build the staticlib for the very same target as the C sources.
set(AIWN_RUST_TARGET x86_64-pc-windows-gnu)

# Point this at the mingw SDL2 CMake config directory.
set(AIWN_MINGW_SDL2_DIR "" CACHE PATH "Directory containing mingw SDL2Config.cmake")
if (AIWN_MINGW_SDL2_DIR)
  set(SDL2_DIR "${AIWN_MINGW_SDL2_DIR}")
endif ()
