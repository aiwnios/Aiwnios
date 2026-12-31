#pragma once
#include "aiwn_arch.h"
#include <stdint.h>
#ifdef _WIN32
extern void Misc_ForceYield(void);
#endif
#if defined(__e2k__) || defined(__e2k) || defined(__s390x__)
// HolyC indexes a bit string, not a single machine word. Byte operations
// also cover packed, unaligned fields and the last byte of a mapped page.
// lcc performs an arithmetic right shift, including for negative indices.
static inline int64_t aiwn_bt_raw(const void *p, int64_t bit) {
  const uint8_t *at = (const uint8_t *)p + (bit >> 3);
  return (__atomic_load_n(at, __ATOMIC_RELAXED) >> (bit & 7)) & 1;
}
static inline int64_t aiwn_lbt_raw(const void *p, int64_t bit) {
  const uint8_t *at = (const uint8_t *)p + (bit >> 3);
  return (__atomic_load_n(at, __ATOMIC_SEQ_CST) >> (bit & 7)) & 1;
}
static inline int64_t aiwn_btc_raw(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  uint8_t old = *at;
  *at = old ^ mask;
  return !!(old & mask);
}
static inline int64_t aiwn_btr_raw(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  uint8_t old = *at;
  *at = old & ~mask;
  return !!(old & mask);
}
static inline int64_t aiwn_bts_raw(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  uint8_t old = *at;
  *at = old | mask;
  return !!(old & mask);
}
static inline int64_t aiwn_lbtc_raw(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  return !!(__atomic_fetch_xor(at, mask, __ATOMIC_SEQ_CST) & mask);
}
static inline int64_t aiwn_lbtr_raw(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  return !!(__atomic_fetch_and(at, (uint8_t)~mask, __ATOMIC_SEQ_CST) & mask);
}
static inline int64_t aiwn_lbts_raw(void *p, int64_t bit) {
  uint8_t *at = (uint8_t *)p + (bit >> 3), mask = 1u << (bit & 7);
  return !!(__atomic_fetch_or(at, mask, __ATOMIC_SEQ_CST) & mask);
}
#  if defined(__s390x__)
// On big-endian s390x, HolyC's air_emit_bitop() flips the byte lane within
// 2/4/8-byte scalars (`bit ^= (sbytes - 1) << 3`) so bit 0 addresses the
// scalar's LSB (matching 64-bit word atomics in PickArenaMT/mem_arena_lock).
// Mirror the exact same scalar-width rule in C via C11 _Generic so C and
// HolyC share true mutual exclusion on hc->locked_flags / hc->arena_lock while
// raw void*/uint8_t* bit arrays stay unflipped byte-indexed.
#    define AIWN_BE_BIT_FLIP(p)                                                \
      _Generic((p),                                                            \
          int16_t *: 8, uint16_t *: 8, const int16_t *: 8,                     \
          const uint16_t *: 8, volatile int16_t *: 8, volatile uint16_t *: 8,  \
          const volatile int16_t *: 8, const volatile uint16_t *: 8,           \
          int32_t *: 24, uint32_t *: 24, const int32_t *: 24,                  \
          const uint32_t *: 24, volatile int32_t *: 24,                        \
          volatile uint32_t *: 24, const volatile int32_t *: 24,               \
          const volatile uint32_t *: 24, int64_t *: 56, uint64_t *: 56,        \
          const int64_t *: 56, const uint64_t *: 56, volatile int64_t *: 56,   \
          volatile uint64_t *: 56, const volatile int64_t *: 56,               \
          const volatile uint64_t *: 56, long long *: 56,                      \
          unsigned long long *: 56, const long long *: 56,                     \
          const unsigned long long *: 56, volatile long long *: 56,            \
          volatile unsigned long long *: 56, const volatile long long *: 56,   \
          const volatile unsigned long long *: 56, default: 0)
#    define Bt(p, b)   aiwn_bt_raw((p), (int64_t)(b) ^ AIWN_BE_BIT_FLIP(p))
#    define LBt(p, b)  aiwn_lbt_raw((p), (int64_t)(b) ^ AIWN_BE_BIT_FLIP(p))
#    define Btc(p, b)  aiwn_btc_raw((p), (int64_t)(b) ^ AIWN_BE_BIT_FLIP(p))
#    define Btr(p, b)  aiwn_btr_raw((p), (int64_t)(b) ^ AIWN_BE_BIT_FLIP(p))
#    define Bts(p, b)  aiwn_bts_raw((p), (int64_t)(b) ^ AIWN_BE_BIT_FLIP(p))
#    define LBtc(p, b) aiwn_lbtc_raw((p), (int64_t)(b) ^ AIWN_BE_BIT_FLIP(p))
#    define LBtr(p, b) aiwn_lbtr_raw((p), (int64_t)(b) ^ AIWN_BE_BIT_FLIP(p))
#    define LBts(p, b) aiwn_lbts_raw((p), (int64_t)(b) ^ AIWN_BE_BIT_FLIP(p))
#  else
#    define Bt(p, b)   aiwn_bt_raw((p), (b))
#    define LBt(p, b)  aiwn_lbt_raw((p), (b))
#    define Btc(p, b)  aiwn_btc_raw((p), (b))
#    define Btr(p, b)  aiwn_btr_raw((p), (b))
#    define Bts(p, b)  aiwn_bts_raw((p), (b))
#    define LBtc(p, b) aiwn_lbtc_raw((p), (b))
#    define LBtr(p, b) aiwn_lbtr_raw((p), (b))
#    define LBts(p, b) aiwn_lbts_raw((p), (b))
#  endif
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

#if AIWN_ARCH_WASM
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
/* IBM Z Primer v5 p. 46 / FAQ #2: BCR 14,0 fast 1-cycle serialization. */
#  define PAUSE __asm__ __volatile__("bcr 14,0" ::: "memory")
#else
#  define PAUSE asm(".4byte 0x100000f");
#endif
