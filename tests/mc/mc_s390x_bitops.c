/* Model checker for the real big-endian (s390x) bit-numbering contract in
 * c/aiwn_asm.h: AIWN_BE_BIT_FLIP plus the Bt/LBt/Btc/Btr/Bts/LBtc/LBtr/LBts
 * wrappers.
 *
 * The __s390x__ branch of c/aiwn_asm.h is portable C11 (a _Generic pointer
 * mapping over byte-addressed atomics), so this harness instantiates that
 * exact branch on every host by defining __s390x__ for the duration of the
 * single include below.  On a real s390x target the branch is already selected
 * by the compiler and the define is skipped.  Nothing else in this file sees
 * the define.
 *
 * Expected bit locations come from an independent oracle that serializes the
 * canonical integer (1 << bit) into big-endian memory and then scans for the
 * set byte.  The oracle never applies the macro's bit ^= (sbytes - 1) << 3
 * rule, so an error in the macro cannot be silently mirrored by the expected
 * answer.
 */
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Instantiate the shipped s390x branch without disturbing any other header. */
#ifndef __s390x__
#  define AIWN_MC_S390X_SIMULATED 1
#  define __s390x__ 1
#endif
#include "aiwn_asm.h"
#ifdef AIWN_MC_S390X_SIMULATED
#  undef __s390x__
#endif

#ifndef AIWN_BE_BIT_FLIP
#  error "c/aiwn_asm.h did not define AIWN_BE_BIT_FLIP for __s390x__"
#endif
#if !defined(Bt) || !defined(LBt) || !defined(Btc) || !defined(Btr) || \
    !defined(Bts) || !defined(LBtc) || !defined(LBtr) || !defined(LBts)
#  error "c/aiwn_asm.h did not define the full s390x bitop wrapper set"
#endif

#define MC_MAX_BYTES 8

/* One 8-byte storage cell viewed through every scalar type the _Generic
 * mapping promises to understand.  All real-macro accesses go through the
 * byte view (char-type aliasing is always allowed); the typed members only
 * supply pointer types with the right alignment. */
typedef union {
  uint8_t bytes[MC_MAX_BYTES];
  int16_t i16;
  uint16_t u16;
  int32_t i32;
  uint32_t u32;
  int64_t i64;
  uint64_t u64;
  long long ll;
  unsigned long long ull;
} Scalar;

/* ---- Independent oracle: big-endian byte layout ------------------------ */

/* Serialize `value` as an `sbytes`-byte big-endian scalar (MSB first). */
static void oracle_store(uint8_t be[MC_MAX_BYTES], int sbytes, uint64_t value) {
  for (int i = 0; i < sbytes; i++)
    be[i] = (uint8_t)(value >> (8 * (sbytes - 1 - i)));
}

/* Byte that holds integer bit `bit` in big-endian memory: serialize the
 * canonical single-bit value, then scan for the byte it landed in.  This is
 * a byte-index reversal discovered from the layout, not the macro formula. */
static int oracle_byte_of_bit(int sbytes, int bit) {
  uint8_t be[MC_MAX_BYTES] = {0};
  oracle_store(be, sbytes, 1ULL << bit);
  for (int i = 0; i < sbytes; i++)
    if (be[i] != 0) return i;
  return -1;
}

/* Read integer bit `bit` out of big-endian memory.  Only meaningful when at
 * most one bit is set (the exhaustive single-bit tests below), because the
 * byte is located by scanning for the nonzero byte. */
static int oracle_bt(const uint8_t *memory, int sbytes, int bit) {
  int byte = oracle_byte_of_bit(sbytes, bit);
  assert(byte >= 0);
  return (memory[byte] >> (bit & 7)) & 1;
}

/* ---- The real _Generic mapping ----------------------------------------- */

#define CHECK_FLIP(ptr, want) assert(AIWN_BE_BIT_FLIP(ptr) == (want))

static void verify_generic_mapping(void) {
  /* 16-bit scalars flip by one byte lane (8 bits). */
  CHECK_FLIP((int16_t *)0, 8);
  CHECK_FLIP((uint16_t *)0, 8);
  CHECK_FLIP((const int16_t *)0, 8);
  CHECK_FLIP((const uint16_t *)0, 8);
  CHECK_FLIP((volatile int16_t *)0, 8);
  CHECK_FLIP((volatile uint16_t *)0, 8);
  CHECK_FLIP((const volatile int16_t *)0, 8);
  CHECK_FLIP((const volatile uint16_t *)0, 8);

  /* 32-bit scalars flip by three byte lanes (24 bits). */
  CHECK_FLIP((int32_t *)0, 24);
  CHECK_FLIP((uint32_t *)0, 24);
  CHECK_FLIP((const int32_t *)0, 24);
  CHECK_FLIP((const uint32_t *)0, 24);
  CHECK_FLIP((volatile int32_t *)0, 24);
  CHECK_FLIP((volatile uint32_t *)0, 24);
  CHECK_FLIP((const volatile int32_t *)0, 24);
  CHECK_FLIP((const volatile uint32_t *)0, 24);

  /* 64-bit scalars flip by seven byte lanes (56 bits). */
  CHECK_FLIP((int64_t *)0, 56);
  CHECK_FLIP((uint64_t *)0, 56);
  CHECK_FLIP((const int64_t *)0, 56);
  CHECK_FLIP((const uint64_t *)0, 56);
  CHECK_FLIP((volatile int64_t *)0, 56);
  CHECK_FLIP((volatile uint64_t *)0, 56);
  CHECK_FLIP((const volatile int64_t *)0, 56);
  CHECK_FLIP((const volatile uint64_t *)0, 56);
  CHECK_FLIP((long long *)0, 56);
  CHECK_FLIP((unsigned long long *)0, 56);
  CHECK_FLIP((const long long *)0, 56);
  CHECK_FLIP((const unsigned long long *)0, 56);
  CHECK_FLIP((volatile long long *)0, 56);
  CHECK_FLIP((volatile unsigned long long *)0, 56);
  CHECK_FLIP((const volatile long long *)0, 56);
  CHECK_FLIP((const volatile unsigned long long *)0, 56);

  /* Everything else keeps the raw, unflipped byte-indexed behaviour. */
  CHECK_FLIP((uint8_t *)0, 0);
  CHECK_FLIP((char *)0, 0);
  CHECK_FLIP((void *)0, 0);

  printf("[S390X-BITOPS-MC] Real AIWN_BE_BIT_FLIP _Generic mapping "
         "(16-bit->8, 32-bit->24, 64-bit->56, all qualifiers, default->0): PASS.\n");
}

/* ---- Exercise the real wrappers at every scalar width ------------------- */

#define DEFINE_REAL_DISPATCH(fn, op)                      \
  static int64_t fn(Scalar *s, int sbytes, int bit) {     \
    switch (sbytes) {                                    \
      case 1: return op(&s->bytes[0], bit);               \
      case 2: return op(&s->i16, bit);                    \
      case 4: return op(&s->i32, bit);                    \
      default:                                           \
        assert(sbytes == 8);                             \
        return op(&s->i64, bit);                          \
    }                                                    \
  }

DEFINE_REAL_DISPATCH(real_bt, Bt)
DEFINE_REAL_DISPATCH(real_lbt, LBt)
DEFINE_REAL_DISPATCH(real_btc, Btc)
DEFINE_REAL_DISPATCH(real_btr, Btr)
DEFINE_REAL_DISPATCH(real_bts, Bts)
DEFINE_REAL_DISPATCH(real_lbtc, LBtc)
DEFINE_REAL_DISPATCH(real_lbtr, LBtr)
DEFINE_REAL_DISPATCH(real_lbts, LBts)

static uint64_t verify_width(int sbytes) {
  const int nbits = sbytes * 8;
  uint64_t checks = 0;
  for (int bit = 0; bit < nbits; bit++) {
    uint8_t be[MC_MAX_BYTES] = {0};
    oracle_store(be, sbytes, 1ULL << bit);

    /* Read-only ops report the oracle bit for every probe and leave the
     * memory image untouched. */
    Scalar s;
    memset(&s, 0, sizeof s);
    memcpy(s.bytes, be, (size_t)sbytes);
    for (int probe = 0; probe < nbits; probe++) {
      int want = oracle_bt(be, sbytes, probe);
      assert(real_bt(&s, sbytes, probe) == want);
      assert(real_lbt(&s, sbytes, probe) == want);
      checks += 2;
    }
    assert(memcmp(s.bytes, be, (size_t)sbytes) == 0);

    /* Set/clear/toggle ops return the previous bit and end with exactly the
     * oracle bit changed. */
    memset(&s, 0, sizeof s);
    assert(real_bts(&s, sbytes, bit) == 0);
    assert(real_bts(&s, sbytes, bit) == 1);
    assert(memcmp(s.bytes, be, (size_t)sbytes) == 0);
    assert(real_btr(&s, sbytes, bit) == 1);
    assert(real_btr(&s, sbytes, bit) == 0);
    assert(s.u64 == 0);
    assert(real_btc(&s, sbytes, bit) == 0);
    assert(memcmp(s.bytes, be, (size_t)sbytes) == 0);
    assert(real_btc(&s, sbytes, bit) == 1);
    assert(s.u64 == 0);

    memset(&s, 0, sizeof s);
    assert(real_lbts(&s, sbytes, bit) == 0);
    assert(real_lbts(&s, sbytes, bit) == 1);
    assert(memcmp(s.bytes, be, (size_t)sbytes) == 0);
    assert(real_lbtr(&s, sbytes, bit) == 1);
    assert(real_lbtr(&s, sbytes, bit) == 0);
    assert(s.u64 == 0);
    assert(real_lbtc(&s, sbytes, bit) == 0);
    assert(memcmp(s.bytes, be, (size_t)sbytes) == 0);
    assert(real_lbtc(&s, sbytes, bit) == 1);
    assert(s.u64 == 0);
    checks += 12;
  }
  printf("[S390X-BITOPS-MC] %d-byte scalar: %llu real-macro checks against "
         "the BE byte oracle: PASS.\n",
         sbytes, (unsigned long long)checks);
  return checks;
}

/* The macro must agree with ordinary integer bit semantics on multi-bit
 * values, not just single-bit images. */
static void verify_canonical_values(void) {
  static const uint64_t patterns[] = {
      0x0123456789ABCDEFULL, 0xA5A5A5A5A5A5A5A5ULL,
      0x8000000000000001ULL, 0xFFFFFFFFFFFFFFFFULL,
  };
  for (int si = 0; si < 4; si++) {
    const int sbytes = 1 << si;
    const int nbits = sbytes * 8;
    const uint64_t mask = nbits == 64 ? ~0ULL : (1ULL << nbits) - 1;
    for (size_t p = 0; p < sizeof patterns / sizeof patterns[0]; p++) {
      const uint64_t value = patterns[p] & mask;
      Scalar s;
      memset(&s, 0, sizeof s);
      oracle_store(s.bytes, sbytes, value);
      for (int bit = 0; bit < nbits; bit++)
        assert(real_bt(&s, sbytes, bit) == (int)((value >> bit) & 1));
    }
  }
  printf("[S390X-BITOPS-MC] Canonical integer bit semantics for multi-bit "
         "values (1/2/4/8B): PASS.\n");
}

/* The _Generic mapping must be self-consistent across scalar widths: bit
 * 32+bit of an int64_t is the same memory bit as bit `bit` of an int32_t,
 * and bit 16+bit of an int32_t is bit `bit` of an int16_t. */
static void verify_cross_width_consistency(void) {
  for (int bit = 0; bit < 32; bit++)
    assert(oracle_byte_of_bit(8, 32 + bit) == oracle_byte_of_bit(4, bit));
  for (int bit = 0; bit < 16; bit++)
    assert(oracle_byte_of_bit(4, 16 + bit) == oracle_byte_of_bit(2, bit));

  Scalar s;
  for (int bit = 0; bit < 32; bit++) {
    memset(&s, 0, sizeof s);
    assert(Bts(&s.i64, 32 + bit) == 0);
    assert(Bt(&s.i32, bit) == 1);
    assert(LBtr(&s.i32, bit) == 1);
    assert(s.u64 == 0);
  }
  for (int bit = 0; bit < 16; bit++) {
    memset(&s, 0, sizeof s);
    assert(Bts(&s.i32, 16 + bit) == 0);
    assert(Bt(&s.i16, bit) == 1);
    assert(LBtr(&s.i16, bit) == 1);
    assert(s.u64 == 0);
  }
  printf("[S390X-BITOPS-MC] Cross-width _Generic view consistency "
         "(int64<->int32<->int16): PASS.\n");
}

/* ---- Concurrent mutual exclusion through the real macros --------------- */

typedef struct {
  Scalar word;
  uint64_t shared_sum;
  int iters;
} BeLockState;

static void count_locked(BeLockState *st, int bit) {
  /* Bit 0 is the only bit that protects shared_sum; the other bits exercise
   * independent lanes of the same scalar. */
  if (bit == 0) st->shared_sum += 1;
}

static void *worker_real_i64(void *arg) {
  BeLockState *st = (BeLockState *)arg;
  for (int i = 0; i < st->iters; i++) {
    int a = i & 15;
    while (LBts(&st->word.i64, 32 + a)) sched_yield();
    count_locked(st, a);
    assert(LBtr(&st->word.i64, 32 + a) == 1);
  }
  return NULL;
}

static void *worker_real_i32(void *arg) {
  BeLockState *st = (BeLockState *)arg;
  for (int i = 0; i < st->iters; i++) {
    int a = i & 15;
    while (LBts(&st->word.i32, a)) sched_yield();
    count_locked(st, a);
    assert(LBtr(&st->word.i32, a) == 1);
  }
  return NULL;
}

static void *worker_real_i64_low(void *arg) {
  BeLockState *st = (BeLockState *)arg;
  for (int i = 0; i < st->iters; i++) {
    int a = i & 15;
    while (LBts(&st->word.i64, a)) sched_yield();
    count_locked(st, a);
    assert(LBtr(&st->word.i64, a) == 1);
  }
  return NULL;
}

/* Independent byte-level lock at the oracle location: this is the raw
 * "HolyC indexes bytes" side of the contract, with no flip formula. */
static void *worker_oracle_byte(void *arg) {
  BeLockState *st = (BeLockState *)arg;
  for (int i = 0; i < st->iters; i++) {
    int a = i & 15;
    int byte = oracle_byte_of_bit(8, a);
    assert(byte >= 0);
    uint8_t *at = &st->word.bytes[byte];
    uint8_t mask = (uint8_t)(1u << (a & 7));
    while (__atomic_fetch_or(at, mask, __ATOMIC_SEQ_CST) & mask) sched_yield();
    count_locked(st, a);
    assert((__atomic_fetch_and(at, (uint8_t)~mask, __ATOMIC_SEQ_CST) & mask) != 0);
  }
  return NULL;
}

static void run_two_thread_mutex(void *(*fn0)(void *), void *(*fn1)(void *),
                                 const char *label) {
  BeLockState st = {.word = {{0}}, .shared_sum = 0, .iters = 16000};
  pthread_t t0, t1;
  assert(pthread_create(&t0, NULL, fn0, &st) == 0);
  assert(pthread_create(&t1, NULL, fn1, &st) == 0);
  assert(pthread_join(t0, NULL) == 0);
  assert(pthread_join(t1, NULL) == 0);
  assert(st.word.u64 == 0);
  assert(st.shared_sum == 2000); /* 16000 / 16 * 2 threads */
  printf("[S390X-BITOPS-MC] Concurrent BE %s mutex (32000 ops): PASS.\n",
         label);
}

static void verify_concurrent_mutex(void) {
  /* Both threads go through the real macros but reach the same byte from
   * different scalar pointer types (int64_t* flips 56, int32_t* flips 24). */
  run_two_thread_mutex(worker_real_i64, worker_real_i32,
                       "int64* vs int32* real-macro");
  /* Real int64_t* macro vs the independent byte-level oracle side. */
  run_two_thread_mutex(worker_real_i64_low, worker_oracle_byte,
                       "int64* real-macro vs byte oracle");
}

int main(void) {
  verify_generic_mapping();
  uint64_t checks = 0;
  for (int si = 0; si < 4; si++) checks += verify_width(1 << si);
  verify_canonical_values();
  verify_cross_width_consistency();
  verify_concurrent_mutex();
  printf("[S390X-BITOPS-MC] Real c/aiwn_asm.h __s390x__ AIWN_BE_BIT_FLIP "
         "contract: PASS (%llu oracle checks).\n",
         (unsigned long long)checks);
  return 0;
}
