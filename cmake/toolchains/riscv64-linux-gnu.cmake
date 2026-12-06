# Cross-build aiwnios for riscv64-linux (RISC-V SysV psABI).
#
#   cmake -S . -B build-riscv64 \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/riscv64-linux-gnu.cmake \
#     -DAIWN_BACKEND=MIR -DAIWN_SKIP_BOOTSTRAP=ON
#   cmake --build build-riscv64 --target aiwnios
#
# Select MIR or CRANELIFT explicitly; see README.MD for qemu-user verification.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR riscv64)

if (AIWN_CLANG)
  set(CMAKE_C_COMPILER   clang)
  set(CMAKE_CXX_COMPILER clang++)
  set(CMAKE_ASM_COMPILER clang)
  set(CMAKE_C_COMPILER_TARGET   riscv64-linux-gnu)
  set(CMAKE_CXX_COMPILER_TARGET riscv64-linux-gnu)
  set(CMAKE_ASM_COMPILER_TARGET riscv64-linux-gnu)
  set(_aiwn_riscv_sysroot_probe riscv64-linux-gnu-gcc)
else ()
  set(CMAKE_C_COMPILER   riscv64-linux-gnu-gcc)
  set(CMAKE_CXX_COMPILER riscv64-linux-gnu-g++)
  set(CMAKE_ASM_COMPILER riscv64-linux-gnu-gcc)
  set(_aiwn_riscv_sysroot_probe riscv64-linux-gnu-gcc)
endif ()

# RV64IMAFDC is the MIR generator's minimum (see vendor/mir/mir-gen.cc).
# The scripts use `fcvt.d.l`, `fmv.x.d`, LR/SC and compressed instructions.
set(CMAKE_C_FLAGS_INIT   "-march=rv64imafdc -mabi=lp64d")
set(CMAKE_CXX_FLAGS_INIT "-march=rv64imafdc -mabi=lp64d")
set(CMAKE_ASM_FLAGS_INIT "-march=rv64imafdc -mabi=lp64d")

# Probe without running: cross-built test programs cannot execute on the host.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

if (NOT AIWN_RISCV_SYSROOT)
  execute_process(COMMAND ${_aiwn_riscv_sysroot_probe} -print-sysroot
    OUTPUT_VARIABLE _aiwn_riscv_sysroot OUTPUT_STRIP_TRAILING_WHITESPACE)
  set(AIWN_RISCV_SYSROOT "${_aiwn_riscv_sysroot}" CACHE PATH
      "riscv64-linux glibc sysroot" FORCE)
endif ()
set(CMAKE_FIND_ROOT_PATH "${AIWN_RISCV_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
# BOTH (not ONLY): an out-of-tree SDL2 sysroot passed with -DCMAKE_PREFIX_PATH
# must be found verbatim instead of being re-rooted under the glibc sysroot.
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)

# Ensure Cargo builds the staticlib for the guest rather than the host.
set(AIWN_RUST_TARGET "riscv64gc-unknown-linux-gnu")
