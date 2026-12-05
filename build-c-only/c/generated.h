#pragma once
#define AIWNIOS_INSTALL_DIR "/usr/local"

/* AIWN: target architecture, configured once by CMake (DetectArch reports
   aarch64 as "arm64").  c/aiwn_arch.h is the single C/C++ view of this. */
#define AIWN_ARCH_X86_64 1
#define AIWN_ARCH_AARCH64 0
#define AIWN_ARCH_WASM    0

/* AIWN: target OS, configured once by CMake.  The #ifndef guards let the
   BSD compile-emulation harness (tests/bsd_emu.sh) predefine these from the
   command line without editing the generated file. */
#ifndef AIWN_OS_OPENBSD
#define AIWN_OS_OPENBSD 0
#endif
#ifndef AIWN_OS_NETBSD
#define AIWN_OS_NETBSD 0
#endif
