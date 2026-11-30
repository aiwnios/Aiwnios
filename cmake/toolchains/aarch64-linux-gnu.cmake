# Cross-build aiwnios for aarch64-linux (AAPCS64, x28 reserved for HolyC TLS).
#
#   cmake -S . -B build-a64 \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/aarch64-linux-gnu.cmake \
#     -DAIWN_SKIP_BOOTSTRAP=ON -DAIWN_RUST_TARGET=aarch64-unknown-linux-gnu
#   cmake --build build-a64 --target aiwnios
#
# SDL2 is not packaged for aarch64 in the Arch repos: cross-build it from
# source and point CMAKE_PREFIX_PATH at its install tree (see
# AARCH64_PORT_PLAN.md).  The first stage uses -DAIWN_SKIP_BOOTSTRAP=ON;
# bootstraps are run under qemu-user after the binary links.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER   aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)
set(CMAKE_ASM_COMPILER aarch64-linux-gnu-gcc)

# AIWN: ARMv8-A is the minimum target.  Nothing in the emitted code may rely
# on LSE atomics (ARMv8.1), CRC/crypto extensions or later SIMD features.
# Host runs on a newer CPU must still execute the ARMv8-A baseline binary.
set(CMAKE_C_FLAGS_INIT   "-march=armv8-a")
set(CMAKE_CXX_FLAGS_INIT "-march=armv8-a")
set(CMAKE_ASM_FLAGS_INIT "-march=armv8-a")

# Probe without running: cross-built test programs cannot execute on the host.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
# BOTH (not ONLY) so an out-of-tree cross-built SDL2/prefix passed via
# -DCMAKE_PREFIX_PATH is found as-is instead of being re-rooted under
# /usr/aarch64-linux-gnu.
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)

# Rust must build the staticlib for the same target as the C sources.
set(AIWN_RUST_TARGET aarch64-unknown-linux-gnu)
