#pragma once
#include <stdint.h>
#ifdef _WIN32
extern void Misc_ForceYield(void);
#endif
#if defined(__e2k__) || defined(__e2k) || defined(__s390x__)
// HolyC indexes a bit string, not a single machine word. Byte operations
// also cover packed, unaligned fields and the last byte of a mapped page.
// lcc performs an arithmetic right shift, including for negative indices.
static inline int64_t Bt(const void *p, int64_t bit) {
  const uint8_t *at = (const uint8_t *)p + (bit >> 3);
  return (__atomic_load_n(at, __ATOMIC_RELAXED) >> (bit & 7)) & 1;
}
static inline int64_t LBt(const void *p, int64_t bit) {
  const uint8_t *at = (const uint8_t *)p + (bit >> 3);
  return (__atomic_load_n(at, __ATOMIC_SEQ_CST) >> (bit & 7)) & 1;
}
static inline int64_t Btc(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  uint8_t old = *at;
  *at = old ^ mask;
  return !!(old & mask);
}
static inline int64_t Btr(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  uint8_t old = *at;
  *at = old & ~mask;
  return !!(old & mask);
}
static inline int64_t Bts(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  uint8_t old = *at;
  *at = old | mask;
  return !!(old & mask);
}
static inline int64_t LBtc(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  return !!(__atomic_fetch_xor(at, mask, __ATOMIC_SEQ_CST) & mask);
}
static inline int64_t LBtr(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  return !!(__atomic_fetch_and(at, (uint8_t)~mask, __ATOMIC_SEQ_CST) & mask);
}
static inline int64_t LBts(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  return !!(__atomic_fetch_or(at, mask, __ATOMIC_SEQ_CST) & mask);
}
#elif !defined(__x86_64__)
extern int64_t Bt(void *ptr, int64_t);
extern int64_t Btc(void *ptr, int64_t);
extern int64_t Btr(void *ptr, int64_t);
extern int64_t Bts(void *ptr, int64_t);
extern int64_t LBt(void *ptr, int64_t);
extern int64_t LBtc(void *ptr, int64_t);
extern int64_t LBtr(void *ptr, int64_t);
extern int64_t LBts(void *ptr, int64_t);
#else
#  define __BITOPR(inst, mem, idx)                                             \
    ({                                                                         \
      _Bool __ret = 0;                                                         \
      asm(#inst "\t%[Idx],%[Mem]"                                              \
          : "=@ccc"(__ret)                                                     \
          : [Idx] "r"(idx), [Mem] "m"(*(char const(*)[(idx) / 8 + 1])(mem))    \
          : "cc");                                                             \
      __ret;                                                                   \
    })
#  define __BITOPW(inst, mem, idx)                                             \
    ({                                                                         \
      _Bool __ret = 0;                                                         \
      asm(#inst "\t%[Idx],%[Mem]"                                              \
          : "=@ccc"(__ret), [Mem] "+m"(*(char (*)[(idx) / 8 + 1])(mem))        \
          : [Idx] "r"(idx)                                                     \
          : "cc");                                                             \
      __ret;                                                                   \
    })
#  define Bt(x, y)   __BITOPR(bt, (x), (y))
#  define LBt(x, y)  __BITOPR(lock bt, (x), (y))
#  define Btc(x, y)  __BITOPW(btc, (x), (y))
#  define Btr(x, y)  __BITOPW(btr, (x), (y))
#  define Bts(x, y)  __BITOPW(bts, (x), (y))
#  define LBtc(x, y) __BITOPW(lock btc, (x), (y))
#  define LBtr(x, y) __BITOPW(lock btr, (x), (y))
#  define LBts(x, y) __BITOPW(lock bts, (x), (y))
#endif

#define Bsr(x)                                                                 \
  ({                                                                           \
    int64_t __x = (int64_t)(x);                                                \
    __x ? __builtin_popcountll(-2) - __builtin_clzll(__x) : -1;                \
  })
#define Bsf(x)                                                                 \
  ({                                                                           \
    int64_t __x = (int64_t)(x);                                                \
    __x ? __builtin_ctzll(__x) : -1;                                           \
  })

extern void *Misc_BP(void);
extern void *Misc_Caller(int64_t c);
extern void AIWNIOS_setcontext(void *);
extern int64_t AIWNIOS_getcontext(void *);
extern int64_t AIWNIOS_makecontext(void *, void *, void *);
extern int64_t FFI_CALL_TOS_0(void *fptr);
extern int64_t FFI_CALL_TOS_1(void *fptr, int64_t);
extern int64_t FFI_CALL_TOS_2(void *fptr, int64_t, int64_t);
extern int64_t FFI_CALL_TOS_3(void *fptr, int64_t, int64_t, int64_t);
extern int64_t FFI_CALL_TOS_4(void *fptr, int64_t, int64_t, int64_t, int64_t);
extern int64_t FFI_CALL_TOS_CUSTOM_BP(uint64_t bp, void *fp, uint64_t ip);
extern int64_t TempleOS_CallN(void (*fptr)(void), int64_t argc, int64_t *argv);
extern int64_t TempleOS_Call(void (*fptr)(void));
extern int64_t TempleOS_CallVaArgs(void (*fptr)(void), int64_t argc,
                                   int64_t *argv);

#if defined(__EMSCRIPTEN__)
int64_t FFI_CALL_TOS_0_FEW_INSTS(void *fptr, int64_t iterations);
void AiwnWasmPause(void);
#  define PAUSE AiwnWasmPause()
#elif defined(__e2k__) || defined(__e2k)
// No RV64 instruction bytes in an e2k spin loop. Keep the compiler barrier
// without entering the kernel; synchronization comes from the lock atomics.
#  define PAUSE __atomic_signal_fence(__ATOMIC_ACQ_REL)
#elif defined(_M_ARM64) || defined(__aarch64__)
#  define PAUSE asm("yield ");
#elif defined(__x86_64__)
#  define PAUSE asm("pause ");
#elif defined(__s390x__)
#  define PAUSE __atomic_signal_fence(__ATOMIC_ACQ_REL)
#else
#  define PAUSE asm(".4byte 0x100000f");
#endif
