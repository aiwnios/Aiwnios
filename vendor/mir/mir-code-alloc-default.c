/* This file is a part of MIR project.
   Copyright (C) 2018-2024 Vladimir Makarov <vmakarov.gcc@gmail.com>.
*/

#include <stdlib.h>
#include "mir-code-alloc.h"

#if defined(__OpenBSD__) || defined(__NetBSD__)
/* AIWN: W^X forbids RWX mmap on both BSDs.  Use the runtime's dual RW/RX
   alias mapping; MIR sees only the executable alias, and _MIR_set_code writes
   through MemGetWritePtr(). */
#ifdef __cplusplus
extern "C" {
#endif
extern void *AiwnMapCodePair(size_t len, void **rw);
extern void AiwnUnmapCodePair(void *exec, size_t len);
#ifdef __cplusplus
}
#endif
#endif

#ifdef __GNUC__
#define CODE_ALLOC_UNUSED __attribute__ ((unused))
#else
#define CODE_ALLOC_UNUSED
#endif

#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>

static inline int get_native_mem_protect_flags (MIR_mem_protect_t prot) {
  return prot == PROT_WRITE_EXEC ?
#if defined(__riscv)
    (PROT_WRITE | PROT_READ | PROT_EXEC)
#else
    (PROT_WRITE | PROT_EXEC)
#endif
    : (PROT_READ | PROT_EXEC);
}

#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

#if !defined(MIR_BOOTSTRAP) || !defined(__APPLE__) || !defined(__aarch64__)
int default_mem_protect (void *addr, size_t len, MIR_mem_protect_t prot,
                         void *user_data CODE_ALLOC_UNUSED) {
  int native_prot = get_native_mem_protect_flags (prot);
  /* AIWN: code pages are mapped RWX up front (see default_mem_map) and the
     generator patches relocations in place, so protection flips are
     unnecessary and would only slow the JIT down. */
#if !defined(__APPLE__) || !defined(__aarch64__)
  return 0;
#elif defined(AIWN_MIR_APPLE_JIT)
  /* AIWN: SetWriteNP() in c/platform/mem_posix.inc caches the thread's JIT
     write-protect mode and wraps compile_impl/_MIR_set_code.  Calling
     pthread_jit_write_protect_np() directly here would desync that cache and
     lock MAP_JIT mid-compile.  Only flush the icache on PROT_READ. */
  if (native_prot & PROT_READ) sys_icache_invalidate (addr, len);
  return 0;
#else
  if ((native_prot & PROT_WRITE) && pthread_jit_write_protect_supported_np ())
    pthread_jit_write_protect_np (FALSE);
  if (native_prot & PROT_READ) {
    if (pthread_jit_write_protect_supported_np ()) pthread_jit_write_protect_np (TRUE);
    sys_icache_invalidate (addr, len);
  } else if (0) {
    if (mprotect (addr, len, native_prot) != 0) {
      perror ("mem_protect");
      fprintf (stderr, "good bye!\n");
      exit (1);
    }
  }
  return 0;
#endif
}

#else /* MIR_BOOTSTRAP && __APPLE__ && __aarch64__ */
/* In bootstrap mode on Apple Silicon these are provided by the native binary.  Declaration is needed so the
   struct initializer and import_resolver can reference it — the MIR linker resolves it via import_resolver.  */
int default_mem_protect (void *addr, size_t len, MIR_mem_protect_t prot, void *user_data);
#endif

static int default_mem_unmap (void *addr, size_t len, void *user_data CODE_ALLOC_UNUSED) {
#if defined(__OpenBSD__) || defined(__NetBSD__)
  /* AIWN: unmap both aliases and drop the pair-table entry. */
  AiwnUnmapCodePair (addr, len);
  return 0;
#else
  return munmap (addr, len);
#endif
}

static void *default_mem_map (size_t len, void *user_data CODE_ALLOC_UNUSED) {
#if defined(__APPLE__) && defined(__aarch64__)
  return mmap (NULL, len, PROT_EXEC | PROT_WRITE | PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT,
               -1, 0);
#elif defined(__OpenBSD__) || defined(__NetBSD__)
  /* AIWN: dual RW/RX aliases registered with the runtime's pair table. */
  void *rw = NULL;
  void *rx = AiwnMapCodePair (len, &rw);
  return rx != NULL ? rx : MAP_FAILED;
#else
  /* AIWN: RWX from the start -- no W^X flip needed when relocations land. */
  return mmap (NULL, len, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
}

#else /* _WIN32 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static int default_mem_protect (void *addr, size_t len, MIR_mem_protect_t prot, void *user_data CODE_ALLOC_UNUSED) {
  /* AIWN: pages are already RWX; no protection flip on Windows either. */
  (void) addr; (void) len; (void) prot;
  return 0;
}

static int default_mem_unmap (void *addr, size_t len, void *user_data CODE_ALLOC_UNUSED) {
  return VirtualFree (addr, len, MEM_RELEASE) ? 0 : -1;
}

static void *default_mem_map (size_t len, void *user_data CODE_ALLOC_UNUSED) {
  /* AIWN: RWX from the start. */
  return VirtualAlloc (NULL, len, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
}
#endif /* _WIN32 */

static struct MIR_code_alloc default_code_alloc = {
  .mem_map = default_mem_map,
  .mem_unmap = default_mem_unmap,
  .mem_protect = default_mem_protect,
  .user_data = NULL,
  .aiwn_no_prot_p = 0 /* AIWN: flipped on by MIR_gen_set_code_sink */
};
