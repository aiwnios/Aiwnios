/* Cross-architecture hardware silicon accelerators (zero external libraries,
 * zero malloc on hot paths, runtime CPU-feature gated so older CPUs never fault):
 *
 *   x86-64 (runtime CPUID gated):
 *     - SHA-NI (sha,sse4.1): hardware SHA-256 (HwSha256)
 *     - AES-NI + PCLMULQDQ (aes,pclmul,ssse3): hardware AES-128/256-GCM (HwAesGcm)
 *
 *   IBM Z / s390x (runtime HWCAP + STFLE + QAF gated):
 *     - PRNO-TRNG (0xB93C, fn 114): hardware true random bytes for CSPRNG
 *     - KLMD (0xB93F): SHA-256 (2), SHA-512 (3), SHA3-256 (33), SHA3-512 (35),
 *       SHAKE128 (36), SHAKE256 (37)
 *     - KMAC (0xB91E): HMAC-SHA-256 (113), HMAC-SHA-384 (114), HMAC-SHA-512 (115)
 *     - KMA (0xB929): AES-128/256-GCM (18/20)
 *     - PCC (0xB92C): X25519 scalar multiply (80)
 *     - KDSA (0xB93A): Ed25519 sign (40) & verify (32)
 *     - DFLTCC (0xB939): RFC 1951 Deflate (2) & Inflate (4)
 *     - SORTL-SFLR (0xB938, fn 1): NIS=128 hardware sort/merge
 *     - VSTRS (0xE78B), VEVAL (0xE788), MVPG (0xB254), LPDG (0xC85),
 *       STCKF (0xB27C), PLO-CSDSG (0xEE, fn 17)
 *
 *   Linux (all arches with glibc >= 2.35 <sys/rseq.h>):
 *     - RseqArea / RseqCpuId / RseqNodeId / RseqMmCid
 */
#include <stddef.h>
#include <stdint.h>
#include "air/sort.h"

typedef struct { uint64_t k, v; } AiwnU64Pair;
#define AIWN_U64_LT(a, b) ((a) < (b))
#define AIWN_U64_GT(a, b) ((a) > (b))
#define AIWN_I64_LT(a, b) ((a) < (b))
#define AIWN_I64_GT(a, b) ((a) > (b))
#define AIWN_PAIR_LT(a, b) ((a).k < (b).k)
#define AIWN_PAIR_GT(a, b) ((a).k > (b).k)
AIR_DEFINE_SORT(aiwn_sort_u64_asc,  uint64_t,    AIWN_U64_LT)
AIR_DEFINE_SORT(aiwn_sort_u64_desc, uint64_t,    AIWN_U64_GT)
AIR_DEFINE_SORT(aiwn_sort_i64_asc,  int64_t,     AIWN_I64_LT)
AIR_DEFINE_SORT(aiwn_sort_i64_desc, int64_t,     AIWN_I64_GT)
AIR_DEFINE_SORT(aiwn_sort_pair_asc, AiwnU64Pair, AIWN_PAIR_LT)
AIR_DEFINE_SORT(aiwn_sort_pair_desc,AiwnU64Pair, AIWN_PAIR_GT)
#undef AIWN_U64_LT
#undef AIWN_U64_GT
#undef AIWN_I64_LT
#undef AIWN_I64_GT
#undef AIWN_PAIR_LT
#undef AIWN_PAIR_GT
#include <stdlib.h>
#include <string.h>

enum {
  AIWN_HW_NNPA   = 1u << 0,
  AIWN_HW_SHA256 = 1u << 1,
  AIWN_HW_SHA512 = 1u << 2,
  AIWN_HW_AESGCM = 1u << 3,
  AIWN_HW_TRNG   = 1u << 4,
  AIWN_HW_DFLTCC = 1u << 5,
  AIWN_HW_SORTL  = 1u << 6,
  AIWN_HW_VEF3   = 1u << 7,
  AIWN_HW_VSTRS  = 1u << 8,
  AIWN_HW_LPDG   = 1u << 9,
  AIWN_HW_SHA3   = 1u << 10,
  AIWN_HW_HMAC   = 1u << 11,
  AIWN_HW_X25519 = 1u << 12,
  AIWN_HW_ED25519= 1u << 13,
  AIWN_HW_PLO    = 1u << 14,
};

/* ============================================================================
 * 1. x86-64 Hardware Crypto: SHA-NI (SHA-256) + AES-NI/PCLMULQDQ (AES-GCM)
 * ============================================================================ */
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#  include <cpuid.h>
#  undef _IMMINTRIN_H_INCLUDED
#  include <immintrin.h>

uint64_t HwCaps(void) {
  static uint64_t cached;
  static int ready;
  if (ready) return cached;
  uint64_t caps = 0;
  unsigned a = 0, b = 0, c = 0, d = 0;
  if (__get_cpuid(1, &a, &b, &c, &d)) {
    /* SSSE3 (bit 9), PCLMULQDQ (bit 1), AES-NI (bit 25) */
    if ((c & (1u << 9)) && (c & (1u << 1)) && (c & (1u << 25)))
      caps |= AIWN_HW_AESGCM;
    unsigned a7 = 0, b7 = 0, c7 = 0, d7 = 0;
    if ((c & (1u << 19)) && __get_cpuid_count(7, 0, &a7, &b7, &c7, &d7)) {
      /* SSE4.1 (ECX bit 19) + SHA-NI (EBX bit 29) */
      if (b7 & (1u << 29)) caps |= AIWN_HW_SHA256;
    }
  }
  cached = caps;
  ready = 1;
  return caps;
}

__attribute__((target("sha,sse4.1")))
static void aiwn_x64_sha256_blocks(uint32_t state[8], const uint8_t *data, size_t nblocks) {
  static const uint32_t K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
  };
  const __m128i shuf = _mm_set_epi64x(0x0c0d0e0f08090a0bLL, 0x0405060700010203LL);
  __m128i tmp = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)&state[0]), 0xB1);
  __m128i state1 = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i *)&state[4]), 0x1B);
  __m128i state0 = _mm_alignr_epi8(tmp, state1, 8);
  state1 = _mm_blend_epi16(state1, tmp, 0xF0);

  for (size_t b = 0; b < nblocks; b++, data += 64) {
    __m128i abef_save = state0, cdgh_save = state1;
    __m128i msg0 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 0)), shuf);
    __m128i msg1 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 16)), shuf);
    __m128i msg2 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 32)), shuf);
    __m128i msg3 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(data + 48)), shuf);
    __m128i msg;

#define AIWN_SHA256_RND4(M, KIDX) do { \
  msg = _mm_add_epi32((M), _mm_loadu_si128((const __m128i *)&K[KIDX])); \
  state1 = _mm_sha256rnds2_epu32(state1, state0, msg); \
  msg = _mm_shuffle_epi32(msg, 0x0E); \
  state0 = _mm_sha256rnds2_epu32(state0, state1, msg); \
} while (0)
#define AIWN_SHA256_SCHED(M0, M1, M2, M3) do { \
  M0 = _mm_sha256msg1_epu32(M0, M1); \
  M0 = _mm_add_epi32(M0, _mm_alignr_epi8(M3, M2, 4)); \
  M0 = _mm_sha256msg2_epu32(M0, M3); \
} while (0)

    AIWN_SHA256_RND4(msg0, 0);
    AIWN_SHA256_RND4(msg1, 4);  AIWN_SHA256_SCHED(msg0, msg1, msg2, msg3);
    AIWN_SHA256_RND4(msg2, 8);  AIWN_SHA256_SCHED(msg1, msg2, msg3, msg0);
    AIWN_SHA256_RND4(msg3, 12); AIWN_SHA256_SCHED(msg2, msg3, msg0, msg1);
    AIWN_SHA256_RND4(msg0, 16); AIWN_SHA256_SCHED(msg3, msg0, msg1, msg2);
    AIWN_SHA256_RND4(msg1, 20); AIWN_SHA256_SCHED(msg0, msg1, msg2, msg3);
    AIWN_SHA256_RND4(msg2, 24); AIWN_SHA256_SCHED(msg1, msg2, msg3, msg0);
    AIWN_SHA256_RND4(msg3, 28); AIWN_SHA256_SCHED(msg2, msg3, msg0, msg1);
    AIWN_SHA256_RND4(msg0, 32); AIWN_SHA256_SCHED(msg3, msg0, msg1, msg2);
    AIWN_SHA256_RND4(msg1, 36); AIWN_SHA256_SCHED(msg0, msg1, msg2, msg3);
    AIWN_SHA256_RND4(msg2, 40); AIWN_SHA256_SCHED(msg1, msg2, msg3, msg0);
    AIWN_SHA256_RND4(msg3, 44); AIWN_SHA256_SCHED(msg2, msg3, msg0, msg1);
    AIWN_SHA256_RND4(msg0, 48); AIWN_SHA256_SCHED(msg3, msg0, msg1, msg2);
    AIWN_SHA256_RND4(msg1, 52);
    AIWN_SHA256_RND4(msg2, 56);
    AIWN_SHA256_RND4(msg3, 60);
#undef AIWN_SHA256_RND4
#undef AIWN_SHA256_SCHED
    state0 = _mm_add_epi32(state0, abef_save);
    state1 = _mm_add_epi32(state1, cdgh_save);
  }
  tmp = _mm_shuffle_epi32(state0, 0x1B);
  state1 = _mm_shuffle_epi32(state1, 0xB1);
  state0 = _mm_blend_epi16(tmp, state1, 0xF0);
  state1 = _mm_alignr_epi8(state1, tmp, 8);
  _mm_storeu_si128((__m128i *)&state[0], state0);
  _mm_storeu_si128((__m128i *)&state[4], state1);
}

int64_t HwSha256(uint8_t *out32, const uint8_t *data, int64_t len) {
  if (!out32 || (!data && len > 0) || len < 0) return -1;
  if (!(HwCaps() & AIWN_HW_SHA256)) return 0;
  uint32_t h[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
  };
  size_t ulen = (size_t)len, full = ulen >> 6;
  if (full) aiwn_x64_sha256_blocks(h, data, full);
  uint8_t tail[128];
  size_t rem = ulen & 63u;
  memset(tail, 0, sizeof tail);
  if (rem) memcpy(tail, data + (full << 6), rem);
  tail[rem] = 0x80u;
  size_t pad_blks = (rem >= 56u) ? 2u : 1u;
  uint64_t bits = (uint64_t)ulen << 3;
  size_t len_off = pad_blks * 64u - 8u;
  for (int i = 0; i < 8; i++) tail[len_off + (size_t)i] = (uint8_t)(bits >> (56 - i * 8));
  aiwn_x64_sha256_blocks(h, tail, pad_blks);
  for (int i = 0; i < 8; i++) {
    out32[i * 4 + 0] = (uint8_t)(h[i] >> 24);
    out32[i * 4 + 1] = (uint8_t)(h[i] >> 16);
    out32[i * 4 + 2] = (uint8_t)(h[i] >> 8);
    out32[i * 4 + 3] = (uint8_t)(h[i]);
  }
  return 1;
}

__attribute__((target("aes,pclmul,ssse3")))
static inline __m128i aiwn_aes128_exp(__m128i k, __m128i kg) {
  kg = _mm_shuffle_epi32(kg, 0xff);
  k = _mm_xor_si128(k, _mm_slli_si128(k, 4));
  k = _mm_xor_si128(k, _mm_slli_si128(k, 4));
  k = _mm_xor_si128(k, _mm_slli_si128(k, 4));
  return _mm_xor_si128(k, kg);
}

__attribute__((target("aes,pclmul,ssse3")))
static void aiwn_aes_keyexp(__m128i rk[15], const uint8_t *key, int key_bits) {
  rk[0] = _mm_loadu_si128((const __m128i *)key);
  if (key_bits == 128) {
    rk[1]  = aiwn_aes128_exp(rk[0], _mm_aeskeygenassist_si128(rk[0], 0x01));
    rk[2]  = aiwn_aes128_exp(rk[1], _mm_aeskeygenassist_si128(rk[1], 0x02));
    rk[3]  = aiwn_aes128_exp(rk[2], _mm_aeskeygenassist_si128(rk[2], 0x04));
    rk[4]  = aiwn_aes128_exp(rk[3], _mm_aeskeygenassist_si128(rk[3], 0x08));
    rk[5]  = aiwn_aes128_exp(rk[4], _mm_aeskeygenassist_si128(rk[4], 0x10));
    rk[6]  = aiwn_aes128_exp(rk[5], _mm_aeskeygenassist_si128(rk[5], 0x20));
    rk[7]  = aiwn_aes128_exp(rk[6], _mm_aeskeygenassist_si128(rk[6], 0x40));
    rk[8]  = aiwn_aes128_exp(rk[7], _mm_aeskeygenassist_si128(rk[7], 0x80));
    rk[9]  = aiwn_aes128_exp(rk[8], _mm_aeskeygenassist_si128(rk[8], 0x1B));
    rk[10] = aiwn_aes128_exp(rk[9], _mm_aeskeygenassist_si128(rk[9], 0x36));
  } else {
    rk[1] = _mm_loadu_si128((const __m128i *)(key + 16));
#define AIWN_AES256_STEP(I, RCON) do { \
  __m128i t1 = rk[(I) - 2], t2 = _mm_shuffle_epi32(_mm_aeskeygenassist_si128(rk[(I) - 1], RCON), 0xff); \
  t1 = _mm_xor_si128(t1, _mm_slli_si128(t1, 4)); \
  t1 = _mm_xor_si128(t1, _mm_slli_si128(t1, 4)); \
  t1 = _mm_xor_si128(t1, _mm_slli_si128(t1, 4)); \
  rk[I] = _mm_xor_si128(t1, t2); \
  if ((I) < 14) { \
    __m128i t3 = rk[(I) - 1], t4 = _mm_shuffle_epi32(_mm_aeskeygenassist_si128(rk[I], 0), 0xaa); \
    t3 = _mm_xor_si128(t3, _mm_slli_si128(t3, 4)); \
    t3 = _mm_xor_si128(t3, _mm_slli_si128(t3, 4)); \
    t3 = _mm_xor_si128(t3, _mm_slli_si128(t3, 4)); \
    rk[(I) + 1] = _mm_xor_si128(t3, t4); \
  } \
} while (0)
    AIWN_AES256_STEP(2, 0x01); AIWN_AES256_STEP(4, 0x02);
    AIWN_AES256_STEP(6, 0x04); AIWN_AES256_STEP(8, 0x08);
    AIWN_AES256_STEP(10, 0x10); AIWN_AES256_STEP(12, 0x20);
    AIWN_AES256_STEP(14, 0x40);
#undef AIWN_AES256_STEP
  }
}

__attribute__((target("aes,pclmul,ssse3")))
static inline __m128i aiwn_aes_enc_blk(const __m128i rk[15], int nr, __m128i b) {
  b = _mm_xor_si128(b, rk[0]);
  for (int i = 1; i < nr; i++) b = _mm_aesenc_si128(b, rk[i]);
  return _mm_aesenclast_si128(b, rk[nr]);
}

/* Reflected GF(2^128) multiply (NIST SP 800-38D GHASH) via PCLMULQDQ. */
__attribute__((target("aes,pclmul,ssse3")))
static inline __m128i aiwn_ghash_mul(__m128i a, __m128i b) {
  __m128i tmp3 = _mm_clmulepi64_si128(a, b, 0x00);
  __m128i tmp4 = _mm_clmulepi64_si128(a, b, 0x10);
  __m128i tmp5 = _mm_clmulepi64_si128(a, b, 0x01);
  __m128i tmp6 = _mm_clmulepi64_si128(a, b, 0x11);
  tmp4 = _mm_xor_si128(tmp4, tmp5);
  tmp5 = _mm_slli_si128(tmp4, 8);
  tmp4 = _mm_srli_si128(tmp4, 8);
  tmp3 = _mm_xor_si128(tmp3, tmp5);
  tmp6 = _mm_xor_si128(tmp6, tmp4);

  __m128i tmp7 = _mm_srli_epi32(tmp3, 31);
  __m128i tmp8 = _mm_srli_epi32(tmp6, 31);
  tmp3 = _mm_slli_epi32(tmp3, 1);
  tmp6 = _mm_slli_epi32(tmp6, 1);
  __m128i tmp9 = _mm_srli_si128(tmp7, 12);
  tmp8 = _mm_slli_si128(tmp8, 4);
  tmp7 = _mm_slli_si128(tmp7, 4);
  tmp3 = _mm_or_si128(tmp3, tmp7);
  tmp6 = _mm_or_si128(tmp6, tmp8);
  tmp6 = _mm_or_si128(tmp6, tmp9);

  tmp7 = _mm_slli_epi32(tmp3, 31);
  tmp8 = _mm_slli_epi32(tmp3, 30);
  tmp9 = _mm_slli_epi32(tmp3, 25);
  tmp7 = _mm_xor_si128(tmp7, tmp8);
  tmp7 = _mm_xor_si128(tmp7, tmp9);
  tmp8 = _mm_srli_si128(tmp7, 4);
  tmp7 = _mm_slli_si128(tmp7, 12);
  tmp3 = _mm_xor_si128(tmp3, tmp7);

  __m128i tmp2 = _mm_srli_epi32(tmp3, 1);
  tmp4 = _mm_srli_epi32(tmp3, 2);
  tmp5 = _mm_srli_epi32(tmp3, 7);
  tmp2 = _mm_xor_si128(tmp2, tmp4);
  tmp2 = _mm_xor_si128(tmp2, tmp5);
  tmp2 = _mm_xor_si128(tmp2, tmp8);
  tmp3 = _mm_xor_si128(tmp3, tmp2);
  return _mm_xor_si128(tmp6, tmp3);
}

__attribute__((target("aes,pclmul,ssse3")))
static void aiwn_x64_aes_gcm(uint8_t *out, uint8_t *tag16, const uint8_t *in, size_t len,
                             const uint8_t *aad, size_t aad_len, const uint8_t *key,
                             int key_bits, const uint8_t *iv12, int decrypt) {
  const __m128i bswap = _mm_set_epi8(0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15);
  const __m128i one = _mm_set_epi32(0, 0, 0, 1);
  __m128i rk[15];
  int nr = (key_bits == 256) ? 14 : 10;
  aiwn_aes_keyexp(rk, key, key_bits);

  __m128i H = _mm_shuffle_epi8(aiwn_aes_enc_blk(rk, nr, _mm_setzero_si128()), bswap);
  uint8_t j0_b[16];
  memcpy(j0_b, iv12, 12);
  j0_b[12] = 0; j0_b[13] = 0; j0_b[14] = 0; j0_b[15] = 1;
  __m128i j0 = _mm_loadu_si128((const __m128i *)j0_b);
  __m128i s_tag = aiwn_aes_enc_blk(rk, nr, j0);
  __m128i ctr = _mm_add_epi32(_mm_shuffle_epi8(j0, bswap), one);
  __m128i acc = _mm_setzero_si128();

  size_t off = 0;
  for (; off + 16 <= aad_len; off += 16) {
    __m128i blk = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(aad + off)), bswap);
    acc = aiwn_ghash_mul(_mm_xor_si128(acc, blk), H);
  }
  if (off < aad_len) {
    uint8_t pad[16] = {0};
    memcpy(pad, aad + off, aad_len - off);
    acc = aiwn_ghash_mul(_mm_xor_si128(acc, _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)pad), bswap)), H);
  }

  off = 0;
  for (; off + 16 <= len; off += 16) {
    __m128i ks = aiwn_aes_enc_blk(rk, nr, _mm_shuffle_epi8(ctr, bswap));
    ctr = _mm_add_epi32(ctr, one);
    __m128i ib = _mm_loadu_si128((const __m128i *)(in + off));
    __m128i ob = _mm_xor_si128(ib, ks);
    _mm_storeu_si128((__m128i *)(out + off), ob);
    __m128i ct = decrypt ? ib : ob;
    acc = aiwn_ghash_mul(_mm_xor_si128(acc, _mm_shuffle_epi8(ct, bswap)), H);
  }
  if (off < len) {
    size_t rem = len - off;
    __m128i ks = aiwn_aes_enc_blk(rk, nr, _mm_shuffle_epi8(ctr, bswap));
    uint8_t ksb[16], ctb[16] = {0};
    _mm_storeu_si128((__m128i *)ksb, ks);
    for (size_t i = 0; i < rem; i++) {
      uint8_t ib = in[off + i];
      uint8_t ob = ib ^ ksb[i];
      out[off + i] = ob;
      ctb[i] = decrypt ? ib : ob;
    }
    acc = aiwn_ghash_mul(_mm_xor_si128(acc, _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)ctb), bswap)), H);
  }

  __m128i lenblk = _mm_set_epi64x((long long)((uint64_t)aad_len << 3), (long long)((uint64_t)len << 3));
  acc = aiwn_ghash_mul(_mm_xor_si128(acc, lenblk), H);
  _mm_storeu_si128((__m128i *)tag16, _mm_xor_si128(_mm_shuffle_epi8(acc, bswap), s_tag));
}

int64_t HwAesGcm(uint8_t *out, uint8_t *tag16, const uint8_t *in, int64_t len,
                 const uint8_t *aad, int64_t aad_len, const uint8_t *key,
                 int64_t key_bits, const uint8_t *iv12, int64_t decrypt) {
  if (!tag16 || !key || !iv12 || len < 0 || aad_len < 0) return -1;
  if (len > 0 && (!out || !in)) return -1;
  if (aad_len > 0 && !aad) return -1;
  if (key_bits != 128 && key_bits != 256) return -1;
  if (!(HwCaps() & AIWN_HW_AESGCM)) return 0;
  aiwn_x64_aes_gcm(out, tag16, in, (size_t)len, aad, (size_t)aad_len,
                   key, (int)key_bits, iv12, decrypt != 0);
  return 1;
}

int aiwn_s390x_trng_fill(void *dst, int64_t len) { (void)dst; (void)len; return 0; }
int64_t HwSha512(uint8_t *out64, const uint8_t *data, int64_t len) { (void)out64; (void)data; (void)len; return 0; }
int64_t HwSha3(uint8_t *out, int64_t olen, const uint8_t *data, int64_t len, int64_t mode) {
  (void)out; (void)olen; (void)data; (void)len; (void)mode; return 0;
}
int64_t HwHmacSha2(uint8_t *out, const uint8_t *key, int64_t klen,
                   const uint8_t *msg, int64_t mlen, int64_t bits) {
  (void)out; (void)key; (void)klen; (void)msg; (void)mlen; (void)bits; return 0;
}
int64_t HwX25519(uint8_t *out32, const uint8_t *scalar32, const uint8_t *base32) {
  (void)out32; (void)scalar32; (void)base32; return 0;
}
int64_t HwEd25519Sign(uint8_t *sig64, const uint8_t *seed32, const uint8_t *msg, int64_t len) {
  (void)sig64; (void)seed32; (void)msg; (void)len; return 0;
}
int64_t HwEd25519Verify(const uint8_t *pub32, const uint8_t *msg, int64_t len, const uint8_t *sig64) {
  (void)pub32; (void)msg; (void)len; (void)sig64; return 0;
}
int64_t HwDeflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  (void)dst; (void)dcap; (void)src; (void)slen; return -2;
}
int64_t HwInflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  (void)dst; (void)dcap; (void)src; (void)slen; return -2;
}
static int aiwn_sortl_records(void *arr, size_t n, uint16_t key_len, uint16_t payload_len, int desc) {
  (void)arr; (void)n; (void)key_len; (void)payload_len; (void)desc; return 0;
}
int64_t HwMovePage(uint8_t *dst4k, const uint8_t *src4k) {
  if (!dst4k || !src4k) return -1;
  memcpy(dst4k, src4k, 4096);
  return 0;
}
const uint8_t *HwStrStr(const uint8_t *hay, const uint8_t *needle) {
  if (!hay || !needle) return NULL;
  return (const uint8_t *)strstr((const char *)hay, (const char *)needle);
}
static int aiwn_veval_hw(uint8_t *dst, const uint8_t *a, const uint8_t *b,
                         const uint8_t *c, size_t n, uint8_t lut8, size_t *done_out) {
  (void)dst; (void)a; (void)b; (void)c; (void)n; (void)lut8; *done_out = 0; return 0;
}
int64_t HwLoadPairDisjoint(uint64_t *out2, const uint64_t *p1, const uint64_t *p2) {
  if (!out2 || !p1 || !p2) return -1;
  out2[0] = *p1; out2[1] = *p2;
  return 0;
}
int64_t HwPloCasDoubleStore(void *lock_word, uint64_t *cmp_ptr, uint64_t expected,
                            uint64_t rep_val, uint64_t *st1_ptr, uint64_t st1_val,
                            uint64_t *st2_ptr, uint64_t st2_val) {
  (void)lock_word; (void)cmp_ptr; (void)expected; (void)rep_val;
  (void)st1_ptr; (void)st1_val; (void)st2_ptr; (void)st2_val;
  return -2;
}
uint64_t HwTodClock(void) { return 0; }
int64_t HwUpdateTree(uint64_t *tree16, int64_t leaf_idx, uint64_t *io_kv2) {
  if (!tree16 || !io_kv2 || leaf_idx <= 0) return -1;
  uint64_t k = io_kv2[0], v = io_kv2[1], idx = (uint64_t)leaf_idx >> 1;
  while (idx > 0) {
    uint64_t *node = tree16 + idx * 2;
    if (k < node[0]) { uint64_t tk = node[0], tv = node[1]; node[0] = k; node[1] = v; k = tk; v = tv; }
    else if (k == node[0]) { io_kv2[0] = k; io_kv2[1] = v; return 2; }
    idx >>= 1;
  }
  io_kv2[0] = k; io_kv2[1] = v;
  return 0;
}

/* ============================================================================
 * 2. IBM Z / s390x Hardware Silicon Accelerators (z13..z17 arch15)
 * ============================================================================ */
#elif defined(__s390x__) && defined(__linux__)

static int aiwn_z_stfle_bit(const uint64_t fac[4], unsigned bit) {
  return (fac[bit >> 6] & (UINT64_C(1) << (63u - (bit & 63u)))) != 0;
}

static int aiwn_z_qaf_bit(const uint8_t pb[16], unsigned fn) {
  return (pb[fn >> 3] & (uint8_t)(0x80u >> (fn & 7u))) != 0;
}

static int aiwn_s390x_real_silicon(void) {
  static int cached = -1;
  int c = __atomic_load_n(&cached, __ATOMIC_ACQUIRE);
  if (__builtin_expect(c >= 0, 1)) return c;
  c = 0;
  /* Real IBM Z Linux s390x kernels (LPAR, z/VM, KVM) expose STSI hardware data
   * in /proc/sysinfo ("Manufacturer: IBM"), whereas qemu-s390x user-mode has no
   * /proc/sysinfo (while synthesizing a fake /proc/cpuinfo) and qemu-system-s390x
   * TCG reports "Manufacturer: QEMU". */
  FILE *fp = fopen("/proc/sysinfo", "rb");
  if (fp) {
    char buf[256];
    size_t n = fread(buf, 1, sizeof(buf) - 1u, fp);
    fclose(fp);
    buf[n] = '\0';
    if (strstr(buf, "IBM") != NULL && strstr(buf, "QEMU") == NULL) c = 1;
  }
  __atomic_store_n(&cached, c, __ATOMIC_RELEASE);
  return c;
}

uint64_t HwCaps(void) {
  static uint64_t cached;
  static int ready;
  if (ready) return cached;
  if (!aiwn_s390x_real_silicon()) {
    cached = 0;
    ready = 1;
    return 0;
  }
  uint64_t caps = 0;
  unsigned long hwcap = getauxval(AIWN_AT_HWCAP);
  uint64_t fac[4] = {0, 0, 0, 0};
  if (hwcap & (1ul << 2)) { /* STFLE */
    register uint64_t r0 __asm__("0") = 3;
    __asm__ __volatile__(".insn s,0xb2b00000,%0" : "=Q"(fac), "+d"(r0) : : "cc", "memory");
  }
  if (aiwn_z_stfle_bit(fac, 165) && NNPAQuery()) caps |= AIWN_HW_NNPA;
  if (aiwn_z_stfle_bit(fac, 17)) { /* MSA: KLMD SHA-2 / SHA3 / SHAKE */
    uint8_t pb[16] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rre,0xb93f0000,0,2" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 2)) caps |= AIWN_HW_SHA256;
    if (aiwn_z_qaf_bit(pb, 3)) caps |= AIWN_HW_SHA512;
    if (aiwn_z_qaf_bit(pb, 33) && aiwn_z_qaf_bit(pb, 35) &&
        aiwn_z_qaf_bit(pb, 36) && aiwn_z_qaf_bit(pb, 37))
      caps |= AIWN_HW_SHA3;
    /* KMAC: HMAC-SHA-256/384/512 (MSA4 bit 77 + MSA11) */
    if (aiwn_z_stfle_bit(fac, 77)) {
      memset(pb, 0, sizeof pb);
      r0 = 0;
      __asm__ __volatile__(".insn rre,0xb91e0000,0,2" : "+d"(r0) : "a"(r1) : "cc", "memory");
      if (aiwn_z_qaf_bit(pb, 113) && aiwn_z_qaf_bit(pb, 114) && aiwn_z_qaf_bit(pb, 115))
        caps |= AIWN_HW_HMAC;
    }
  }
  if (aiwn_z_stfle_bit(fac, 146)) { /* MSA8: KMA AES-GCM */
    uint8_t pb[16] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rrf,0xb9290000,2,4,6,0" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 18) && aiwn_z_qaf_bit(pb, 20)) caps |= AIWN_HW_AESGCM;
  }
  if (aiwn_z_stfle_bit(fac, 57)) { /* MSA5: PRNO-TRNG */
    uint8_t pb[16] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rre,0xb93c0000,2,4" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 114)) caps |= AIWN_HW_TRNG;
  }
  if (aiwn_z_stfle_bit(fac, 155)) { /* MSA9: PCC X25519 + KDSA Ed25519 */
    uint8_t pb[16] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rre,0xb92c0000,0,0" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 80)) caps |= AIWN_HW_X25519;
    memset(pb, 0, sizeof pb);
    r0 = 0;
    __asm__ __volatile__(".insn rre,0xb93a0000,0,2" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 32) && aiwn_z_qaf_bit(pb, 40)) caps |= AIWN_HW_ED25519;
  }
  if (aiwn_z_stfle_bit(fac, 151)) { /* DFLTCC */
    uint8_t pb[32] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rrf,0xb9390000,2,4,6,0" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 2) && aiwn_z_qaf_bit(pb, 4)) caps |= AIWN_HW_DFLTCC;
  }
  if (aiwn_z_stfle_bit(fac, 150)) { /* SORTL */
    uint8_t pb[32] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rre,0xb9380000,2,4" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 1)) caps |= AIWN_HW_SORTL;
  }
  if (hwcap & (1ul << 11)) {
    if (hwcap & (1ul << 15)) caps |= AIWN_HW_VSTRS;
    if (aiwn_z_stfle_bit(fac, 198)) caps |= AIWN_HW_VEF3;
  }
  if (aiwn_z_stfle_bit(fac, 45)) caps |= AIWN_HW_LPDG;
  { /* PLO fn 17 (CSDSG) test-function probe */
    register uint64_t r0 __asm__("0") = 17u | 0x100u;
    int cc = 3;
    __asm__ __volatile__("plo 0,0(%%r15),0,0(%%r15)\n\tipm %0\n\tsrl %0,28"
                         : "=d"(cc) : "d"(r0) : "cc");
    if (cc == 0) caps |= AIWN_HW_PLO;
  }
  cached = caps;
  ready = 1;
  return caps;
}

int aiwn_s390x_trng_fill(void *dst, int64_t len) {
  if (!dst || len < 0 || !(HwCaps() & AIWN_HW_TRNG)) return 0;
  if (!len) return 1;
  register uint64_t r0 __asm__("0") = 114;
  register uint64_t r1 __asm__("1") = 0;
  register uint64_t r2 __asm__("2") = 0;
  register uint64_t r3 __asm__("3") = 0;
  register uint64_t r4 __asm__("4") = (uint64_t)(uintptr_t)dst;
  register uint64_t r5 __asm__("5") = (uint64_t)len;
  __asm__ __volatile__("0: .insn rre,0xb93c0000,2,4\n\tbrc 1,0b"
                       : "+d"(r4), "+d"(r5)
                       : "d"(r0), "a"(r1), "d"(r2), "d"(r3)
                       : "cc", "memory");
  return 1;
}

int64_t HwSha256(uint8_t *out32, const uint8_t *data, int64_t len) {
  if (!out32 || (!data && len > 0) || len < 0) return -1;
  if (!(HwCaps() & AIWN_HW_SHA256)) return 0;
  static const uint32_t iv[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
  };
  uint8_t pb[40] __attribute__((aligned(8)));
  memcpy(pb, iv, 32);
  uint64_t bits = (uint64_t)len << 3;
  memcpy(pb + 32, &bits, 8);
  register uint64_t r0 __asm__("0") = 2;
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(data ? data : pb);
  register uint64_t r3 __asm__("3") = (uint64_t)len;
  __asm__ __volatile__("0: .insn rre,0xb93f0000,0,2\n\tbrc 1,0b"
                       : "+d"(r2), "+d"(r3) : "d"(r0), "a"(r1) : "cc", "memory");
  memcpy(out32, pb, 32);
  return 1;
}

int64_t HwSha512(uint8_t *out64, const uint8_t *data, int64_t len) {
  if (!out64 || (!data && len > 0) || len < 0) return -1;
  if (!(HwCaps() & AIWN_HW_SHA512)) return 0;
  static const uint64_t iv[8] = {
    UINT64_C(0x6a09e667f3bcc908), UINT64_C(0xbb67ae8584caa73b),
    UINT64_C(0x3c6ef372fe94f82b), UINT64_C(0xa54ff53a5f1d36f1),
    UINT64_C(0x510e527fade682d1), UINT64_C(0x9b05688c2b3e6c1f),
    UINT64_C(0x1f83d9abfb41bd6b), UINT64_C(0x5be0cd19137e2179)
  };
  uint8_t pb[80] __attribute__((aligned(8)));
  memset(pb, 0, sizeof pb);
  memcpy(pb, iv, 64);
  uint64_t bits_lo = (uint64_t)len << 3, bits_hi = (uint64_t)len >> 61;
  memcpy(pb + 64, &bits_hi, 8);
  memcpy(pb + 72, &bits_lo, 8);
  register uint64_t r0 __asm__("0") = 3;
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(data ? data : pb);
  register uint64_t r3 __asm__("3") = (uint64_t)len;
  __asm__ __volatile__("0: .insn rre,0xb93f0000,0,2\n\tbrc 1,0b"
                       : "+d"(r2), "+d"(r3) : "d"(r0), "a"(r1) : "cc", "memory");
  memcpy(out64, pb, 64);
  return 1;
}

/* mode: 0=SHA3-256 (32B), 1=SHA3-512 (64B), 2=SHAKE128 (olen), 3=SHAKE256 (olen) */
int64_t HwSha3(uint8_t *out, int64_t olen, const uint8_t *data, int64_t len, int64_t mode) {
  if (!out || olen < 0 || (!data && len > 0) || len < 0) return -1;
  if (!(HwCaps() & AIWN_HW_SHA3)) return 0;
  uint8_t pb[200] __attribute__((aligned(8)));
  memset(pb, 0, sizeof pb);
  if (mode == 0 || mode == 1) {
    int64_t want = (mode == 0) ? 32 : 64;
    if (olen < want) return -1;
    register uint64_t r0 __asm__("0") = (mode == 0) ? 33u : 35u;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(data ? data : pb);
    register uint64_t r3 __asm__("3") = (uint64_t)len;
    __asm__ __volatile__("0: .insn rre,0xb93f0000,0,2\n\tbrc 1,0b"
                         : "+d"(r2), "+d"(r3) : "d"(r0), "a"(r1) : "cc", "memory");
    memcpy(out, pb, (size_t)want);
    return 1;
  }
  if (mode == 2 || mode == 3) {
    register uint64_t r0 __asm__("0") = (mode == 2) ? 36u : 37u;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)out;
    register uint64_t r3 __asm__("3") = (uint64_t)olen;
    register uint64_t r4 __asm__("4") = (uint64_t)(uintptr_t)(data ? data : pb);
    register uint64_t r5 __asm__("5") = (uint64_t)len;
    __asm__ __volatile__("0: .insn rre,0xb93f0000,2,4\n\tbrc 1,0b"
                         : "+d"(r0), "+d"(r2), "+d"(r3), "+d"(r4), "+d"(r5)
                         : "a"(r1) : "cc", "memory");
    return 1;
  }
  return -1;
}

/* Hardware HMAC-SHA-256/384/512 via KMAC (0xB91E, MSA11 fn 113/114/115). */
int64_t HwHmacSha2(uint8_t *out, const uint8_t *key, int64_t klen,
                   const uint8_t *msg, int64_t mlen, int64_t bits) {
  if (!out || (!key && klen > 0) || klen < 0 || (!msg && mlen > 0) || mlen < 0) return -1;
  if (!(HwCaps() & AIWN_HW_HMAC)) return 0;
  if (bits == 256) {
    uint8_t pb[104] __attribute__((aligned(8)));
    memset(pb, 0, sizeof pb);
    uint64_t imbl = (uint64_t)mlen << 3;
    memcpy(pb + 32, &imbl, 8);
    if (klen > 64) {
      if (HwSha256(pb + 40, key, klen) != 1) return 0;
    } else if (klen > 0) {
      memcpy(pb + 40, key, (size_t)klen);
    }
    register uint64_t r0 __asm__("0") = 113u; /* KMAC-HMAC-SHA-256 (IKP=0,IIMP=0) */
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(msg ? msg : pb);
    register uint64_t r3 __asm__("3") = (uint64_t)mlen;
    __asm__ __volatile__("0: .insn rre,0xb91e0000,0,2\n\tbrc 1,0b"
                         : "+d"(r0), "+d"(r2), "+d"(r3) : "a"(r1) : "cc", "memory");
    memcpy(out, pb, 32);
    return 1;
  }
  if (bits == 384 || bits == 512) {
    if (klen > 128) return 0; /* let caller hash >128B key via SHA-384/512 */
    uint8_t pb[208] __attribute__((aligned(8)));
    memset(pb, 0, sizeof pb);
    uint64_t imbl_lo = (uint64_t)mlen << 3;
    uint64_t imbl_hi = (uint64_t)mlen >> 61;
    memcpy(pb + 64, &imbl_hi, 8);
    memcpy(pb + 72, &imbl_lo, 8);
    if (klen > 0) memcpy(pb + 80, key, (size_t)klen);
    register uint64_t r0 __asm__("0") = (bits == 384) ? 114u : 115u;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(msg ? msg : pb);
    register uint64_t r3 __asm__("3") = (uint64_t)mlen;
    __asm__ __volatile__("0: .insn rre,0xb91e0000,0,2\n\tbrc 1,0b"
                         : "+d"(r0), "+d"(r2), "+d"(r3) : "a"(r1) : "cc", "memory");
    memcpy(out, pb, (bits == 384) ? 48u : 64u);
    return 1;
  }
  return -1;
}

int64_t HwAesGcm(uint8_t *out, uint8_t *tag16, const uint8_t *in, int64_t len,
                 const uint8_t *aad, int64_t aad_len, const uint8_t *key,
                 int64_t key_bits, const uint8_t *iv12, int64_t decrypt) {
  if (!tag16 || !key || !iv12 || len < 0 || aad_len < 0) return -1;
  if (len > 0 && (!out || !in)) return -1;
  if (aad_len > 0 && !aad) return -1;
  if (key_bits != 128 && key_bits != 256) return -1;
  if (!(HwCaps() & AIWN_HW_AESGCM)) return 0;
  uint8_t pb[112] __attribute__((aligned(8)));
  memset(pb, 0, sizeof pb);
  uint32_t one = 1;
  uint64_t aad_bits = (uint64_t)aad_len << 3, pt_bits = (uint64_t)len << 3;
  memcpy(pb + 12, &one, 4);
  memcpy(pb + 48, &aad_bits, 8);
  memcpy(pb + 56, &pt_bits, 8);
  memcpy(pb + 64, iv12, 12);
  memcpy(pb + 76, &one, 4);
  memcpy(pb + 80, key, (size_t)(key_bits >> 3));
  uint64_t fn = (key_bits == 256) ? 20u : 18u;
  register uint64_t r0 __asm__("0") = fn | 0x200u | 0x100u | (decrypt ? 0x80u : 0u);
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(out ? out : pb);
  register uint64_t r3 __asm__("3") = (uint64_t)len;
  register uint64_t r4 __asm__("4") = (uint64_t)(uintptr_t)(in ? in : pb);
  register uint64_t r5 __asm__("5") = (uint64_t)len;
  register uint64_t r6 __asm__("6") = (uint64_t)(uintptr_t)(aad ? aad : pb);
  register uint64_t r7 __asm__("7") = (uint64_t)aad_len;
  __asm__ __volatile__("0: .insn rrf,0xb9290000,2,4,6,0\n\tbrc 1,0b"
                       : "+d"(r2), "+d"(r3), "+d"(r4), "+d"(r5), "+d"(r6), "+d"(r7)
                       : "d"(r0), "a"(r1) : "cc", "memory");
  memcpy(tag16, pb + 16, 16);
  return 1;
}

static _Thread_local uint8_t aiwn_ecc_pb[4096] __attribute__((aligned(8)));

/* Hardware X25519 (RFC 7748) via PCC fn 80 (Scalar-Multiply-X25519). */
int64_t HwX25519(uint8_t *out32, const uint8_t *scalar32, const uint8_t *base32) {
  if (!out32 || !scalar32 || !base32) return -1;
  if (!(HwCaps() & AIWN_HW_X25519)) return 0;
  uint8_t *pb = aiwn_ecc_pb;
  memset(pb, 0, 128);
  /* RFC 7748 inputs are little-endian; PCC expects big-endian right-aligned. */
  for (int i = 0; i < 32; i++) {
    pb[32 + i] = base32[31 - i];
    pb[64 + i] = scalar32[31 - i];
  }
  pb[32] &= 0x7fu; /* clear MSB of u-coordinate per RFC 7748 */
  pb[64] = (uint8_t)((pb[64] & 0x7fu) | 0x40u); /* clamp scalar MSB */
  pb[95] &= 0xf8u;                              /* clamp scalar LSB */
  /* Reduce u >= p (2^255 - 19): since MSB was cleared, u < 2^255 so at most 1 subtraction. */
  int ge_p = 1;
  for (int i = 0; i < 31; i++) if (pb[32 + i] != (i == 0 ? 0x7fu : 0xffu)) { ge_p = 0; break; }
  if (ge_p && pb[63] >= 0xedu) {
    uint8_t low = (uint8_t)(pb[63] - 0xedu);
    memset(pb + 32, 0, 31);
    pb[63] = low;
  }
  int all_zero = 1;
  for (int i = 0; i < 32; i++) if (pb[32 + i]) { all_zero = 0; break; }
  if (all_zero) { memset(out32, 0, 32); return 1; }

  register uint64_t r0 __asm__("0") = 80u; /* PCC-Scalar-Multiply-X25519 */
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  int cc = 3;
  __asm__ __volatile__("0: .insn rre,0xb92c0000,0,0\n\tbrc 1,0b\n\tipm %[cc]\n\tsrl %[cc],28"
                       : [cc] "=&d"(cc) : "d"(r0), "a"(r1) : "cc", "memory");
  if (cc != 0) return 0;
  for (int i = 0; i < 32; i++) out32[i] = pb[31 - i];
  return 1;
}

/* Hardware Ed25519 Sign (KDSA fn 40) & Verify (KDSA fn 32).
 * KDSA takes the 32-byte private seed K in raw RFC 8032 byte order, while
 * R, S, and public key Q are big-endian (32-byte reversed from RFC 8032). */
int64_t HwEd25519Sign(uint8_t *sig64, const uint8_t *seed32, const uint8_t *msg, int64_t len) {
  if (!sig64 || !seed32 || (!msg && len > 0) || len < 0) return -1;
  if (!(HwCaps() & AIWN_HW_ED25519)) return 0;
  uint8_t *pb = aiwn_ecc_pb;
  memset(pb, 0, 128);
  memcpy(pb + 64, seed32, 32);
  register uint64_t r0 __asm__("0") = 40u; /* KDSA-EdDSA-Sign-Ed25519 */
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(msg ? msg : pb);
  register uint64_t r3 __asm__("3") = (uint64_t)len;
  int cc = 3;
  __asm__ __volatile__("0: .insn rre,0xb93a0000,0,2\n\tbrc 1,0b\n\tipm %[cc]\n\tsrl %[cc],28"
                       : [cc] "=&d"(cc), "+d"(r2), "+d"(r3) : "d"(r0), "a"(r1) : "cc", "memory");
  if (cc != 0) return 0;
  for (int i = 0; i < 32; i++) {
    sig64[i]      = pb[31 - i];
    sig64[32 + i] = pb[63 - i];
  }
  return 1;
}

/* Returns 1=valid, 0=invalid, -2=hw unavailable. */
int64_t HwEd25519Verify(const uint8_t *pub32, const uint8_t *msg, int64_t len, const uint8_t *sig64) {
  if (!pub32 || !sig64 || (!msg && len > 0) || len < 0) return -1;
  if (!(HwCaps() & AIWN_HW_ED25519)) return -2;
  uint8_t *pb = aiwn_ecc_pb;
  memset(pb, 0, 128);
  for (int i = 0; i < 32; i++) {
    pb[i]      = sig64[31 - i];
    pb[32 + i] = sig64[63 - i];
    pb[64 + i] = pub32[31 - i];
  }
  register uint64_t r0 __asm__("0") = 32u; /* KDSA-EdDSA-Verify-Ed25519 */
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(msg ? msg : pb);
  register uint64_t r3 __asm__("3") = (uint64_t)len;
  int cc = 3;
  __asm__ __volatile__("0: .insn rre,0xb93a0000,0,2\n\tbrc 1,0b\n\tipm %[cc]\n\tsrl %[cc],28"
                       : [cc] "=&d"(cc), "+d"(r2), "+d"(r3) : "d"(r0), "a"(r1) : "cc", "memory");
  return cc == 0 ? 1 : 0;
}

typedef struct {
  uint16_t pbvn;
  uint8_t mvn, ribm;
  unsigned reserved32 : 31, cf : 1;
  uint8_t reserved64[8];
  unsigned nt : 1, res129 : 1, cvt : 1, res131 : 1, htt : 1, bcf : 1, bcc : 1, bhf : 1;
  unsigned res136 : 2, dhtgc : 1, res139 : 5;
  unsigned res144 : 5, sbb : 3;
  uint8_t oesc;
  unsigned res160 : 12, ifs : 4;
  uint16_t ifl;
  uint8_t res192[20];
  uint16_t hl;
  unsigned res368 : 1;
  uint16_t ho : 15;
  uint32_t cv;
  unsigned eobs : 15, res431 : 1;
  uint8_t eobl : 4;
  unsigned res436 : 12;
  unsigned res448 : 4;
  uint16_t cdhtl : 12;
  uint8_t res464[6];
  uint8_t cdht[288];
  uint8_t res_pad[32];
  uint8_t csb[1152];
} AiwnDfltccParam;

static _Thread_local uint8_t aiwn_dfltcc_hist[32768] __attribute__((aligned(4096)));

int64_t HwDeflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  if (!dst || (!src && slen > 0) || dcap <= 0 || slen < 0) return -1;
  if (!(HwCaps() & AIWN_HW_DFLTCC)) return -2;
  AiwnDfltccParam pb;
  memset(&pb, 0, sizeof pb);
  pb.nt = 1; pb.bcc = 1; pb.bhf = 1;
  register uint64_t r0 __asm__("0") = 2;
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)&pb;
  register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)dst;
  register uint64_t r3 __asm__("3") = (uint64_t)dcap;
  register uint64_t r4 __asm__("4") = (uint64_t)(uintptr_t)(src ? src : dst);
  register uint64_t r5 __asm__("5") = (uint64_t)slen;
  register uint64_t r6 __asm__("6") = (uint64_t)(uintptr_t)aiwn_dfltcc_hist;
  int cc;
  __asm__ __volatile__("0: .insn rrf,0xb9390000,2,4,6,0\n\tbrc 1,0b\n\tipm %[cc]\n\tsrl %[cc],28"
                       : [cc] "=&d"(cc), "+d"(r2), "+d"(r3), "+d"(r4), "+d"(r5)
                       : "d"(r0), "a"(r1), "a"(r6) : "cc", "memory");
  if (cc != 0 || r5 != 0) return -1;
  return (int64_t)((uint64_t)dcap - r3 + (pb.sbb ? 1u : 0u));
}

int64_t HwInflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  if (!dst || !src || dcap <= 0 || slen <= 0) return -1;
  if (!(HwCaps() & AIWN_HW_DFLTCC)) return -2;
  AiwnDfltccParam pb;
  memset(&pb, 0, sizeof pb);
  pb.nt = 1;
  register uint64_t r0 __asm__("0") = 4;
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)&pb;
  register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)dst;
  register uint64_t r3 __asm__("3") = (uint64_t)dcap;
  register uint64_t r4 __asm__("4") = (uint64_t)(uintptr_t)src;
  register uint64_t r5 __asm__("5") = (uint64_t)slen;
  register uint64_t r6 __asm__("6") = (uint64_t)(uintptr_t)aiwn_dfltcc_hist;
  int cc;
  __asm__ __volatile__("0: .insn rrf,0xb9390000,2,4,6,0\n\tbrc 1,0b\n\tipm %[cc]\n\tsrl %[cc],28"
                       : [cc] "=&d"(cc), "+d"(r2), "+d"(r3), "+d"(r4), "+d"(r5)
                       : "d"(r0), "a"(r1), "a"(r6) : "cc", "memory");
  if (cc != 0) return -1;
  return (int64_t)((uint64_t)dcap - r3);
}

typedef struct { uint64_t addr, len; } AiwnSortlList;
typedef struct __attribute__((aligned(8))) {
  uint8_t pbvn_iis, pbvn_fmt, mvn, rsv0[4], so_cf;
  uint8_t rsv1[2]; uint16_t key_len;
  uint8_t rsv2[2]; uint16_t payload_len;
  uint8_t rsv3[16];
  uint8_t ribm, ailcc, rsv4[6];
  uint8_t eilcl_f, eiln, rsv5[4], iilf, iiln, rsv6[8];
  uint64_t crrb_origin;
  uint8_t csb[512];
  AiwnSortlList lists[128];
} AiwnSortlPb;

static _Thread_local uint8_t aiwn_sortl_crrb[4096] __attribute__((aligned(4096)));
static _Thread_local struct {
  uint8_t *tmp;
  size_t tmp_cap;
  AiwnSortlList *olds;
  size_t olds_cap;
} aiwn_sortl_tls;

static inline int aiwn_sortl_exec(uint64_t fc_mm, void *pb,
                                  uint64_t *o1a, uint64_t *o1l,
                                  uint64_t *o2a, uint64_t *o2l) {
  register uint64_t r0 __asm__("0") = fc_mm;
  register void *r1 __asm__("1") = pb;
  register uint64_t r2 __asm__("2") = o1a ? *o1a : 0;
  register uint64_t r3 __asm__("3") = o1l ? *o1l : 0;
  register uint64_t r4 __asm__("4") = o2a ? *o2a : 0;
  register uint64_t r5 __asm__("5") = o2l ? *o2l : 0;
  int cc;
  __asm__ __volatile__("0: .insn rre,0xb9380000,%[o1],%[o2]\n\tbrc 1,0b\n\tipm %[cc]\n\tsrl %[cc],28"
                       : [o1] "+r"(r2), "+r"(r3), [o2] "+r"(r4), "+r"(r5), [cc] "=&d"(cc)
                       : "d"(r0), "a"(r1) : "cc", "memory");
  if (o1a) *o1a = r2;
  if (o1l) *o1l = r3;
  if (o2a) *o2a = r4;
  if (o2l) *o2l = r5;
  return cc;
}

static int aiwn_sortl_ensure(size_t bytes, size_t max_runs) {
  if (bytes > aiwn_sortl_tls.tmp_cap) {
    size_t want = (bytes + 4095u) & ~(size_t)4095u;
    void *p = NULL;
    if (posix_memalign(&p, 4096, want) != 0) return 0;
    free(aiwn_sortl_tls.tmp);
    aiwn_sortl_tls.tmp = (uint8_t *)p;
    aiwn_sortl_tls.tmp_cap = want;
  }
  if (max_runs > aiwn_sortl_tls.olds_cap) {
    size_t want = (max_runs + 255u) & ~(size_t)255u;
    void *p = NULL;
    if (posix_memalign(&p, 4096, want * sizeof(AiwnSortlList)) != 0) return 0;
    free(aiwn_sortl_tls.olds);
    aiwn_sortl_tls.olds = (AiwnSortlList *)p;
    aiwn_sortl_tls.olds_cap = want;
  }
  return 1;
}

static int aiwn_sortl_records(void *arr, size_t n, uint16_t key_len,
                              uint16_t payload_len, int desc) {
  if (!(HwCaps() & AIWN_HW_SORTL)) return 0;
  size_t rec = (size_t)key_len + (size_t)payload_len;
  size_t total_bytes = n * rec;
  if (!aiwn_sortl_ensure(total_bytes, n + 16)) return 0;
  static int cached_nis;
  static uint8_t cached_iis;
  if (!cached_nis) {
    uint8_t qaf[32] __attribute__((aligned(8))) = {0};
    aiwn_sortl_exec(0, qaf, NULL, NULL, NULL, NULL);
    if (qaf[16] & 0x08u) { cached_nis = 128; cached_iis = 0x08u; }
    else if (qaf[16] & 0x10u) { cached_nis = 64; cached_iis = 0x10u; }
    else { cached_nis = 32; cached_iis = 0x20u; }
  }
  int nis = cached_nis;
  uint8_t iis = cached_iis, so = desc ? 0x80u : 0x00u;
  uint8_t *base_ptr = (uint8_t *)arr, *tmp = aiwn_sortl_tls.tmp;
  AiwnSortlList *olds = aiwn_sortl_tls.olds;
  AiwnSortlPb pb;
  memset(&pb, 0, 576);
  pb.pbvn_iis = iis; pb.so_cf = so; pb.key_len = key_len; pb.payload_len = payload_len;
  pb.crrb_origin = (uint64_t)(uintptr_t)aiwn_sortl_crrb;
  int active = (n < (size_t)nis) ? (int)n : nis;
  pb.ailcc = (uint8_t)(active - 1);
  size_t q = n / (size_t)active, r = n % (size_t)active, off = 0;
  for (int i = 0; i < active; i++) {
    size_t cnt = q + ((size_t)i < r ? 1u : 0u);
    pb.lists[i].addr = (uint64_t)(uintptr_t)(base_ptr + off * rec);
    pb.lists[i].len = cnt * rec;
    off += cnt;
  }
  uint64_t o1a = (uint64_t)(uintptr_t)tmp, o1l = total_bytes;
  uint64_t o2a = (uint64_t)(uintptr_t)olds, o2l = (n + 16) * sizeof(AiwnSortlList);
  if (aiwn_sortl_exec(1, &pb, &o1a, &o1l, &o2a, &o2l) != 0) return 0;
  size_t nruns = (size_t)((o2a - (uint64_t)(uintptr_t)olds) / sizeof(AiwnSortlList));
  uint8_t *src = tmp, *dst = base_ptr;
  while (nruns > 1) {
    size_t out_runs = 0;
    uint8_t *dp = dst;
    for (size_t i = 0; i < nruns; i += (size_t)nis) {
      size_t k = (nruns - i > (size_t)nis) ? (size_t)nis : (nruns - i);
      if (k == 1) {
        size_t bytes = olds[i].len;
        memcpy(dp, (void *)(uintptr_t)olds[i].addr, bytes);
        olds[out_runs].addr = (uint64_t)(uintptr_t)dp;
        olds[out_runs].len = bytes;
        dp += bytes;
        out_runs++;
        continue;
      }
      memset(&pb, 0, 576);
      pb.pbvn_iis = iis; pb.so_cf = so; pb.key_len = key_len; pb.payload_len = payload_len;
      pb.ailcc = (uint8_t)(k - 1);
      size_t tb = 0;
      for (size_t j = 0; j < k; j++) { pb.lists[j] = olds[i + j]; tb += olds[i + j].len; }
      uint64_t a1 = (uint64_t)(uintptr_t)dp, l1 = tb, a2 = 0, l2 = 0;
      if (aiwn_sortl_exec(0x81, &pb, &a1, &l1, &a2, &l2) != 0) return 0;
      olds[out_runs].addr = (uint64_t)(uintptr_t)dp;
      olds[out_runs].len = tb;
      dp += tb;
      out_runs++;
    }
    nruns = out_runs;
    uint8_t *sw = src; src = dst; dst = sw;
  }
  if (src != base_ptr) memcpy(base_ptr, src, total_bytes);
  return 1;
}

int64_t HwMovePage(uint8_t *dst4k, const uint8_t *src4k) {
  if (!dst4k || !src4k) return -1;
  if (aiwn_s390x_real_silicon() && (((uintptr_t)dst4k | (uintptr_t)src4k) & 4095u) == 0) {
    register uint64_t r0 __asm__("0") = 0;
    __asm__ __volatile__(".insn rre,0xb2540000,%0,%1"
                         : : "a"(dst4k), "a"(src4k), "d"(r0) : "cc", "memory");
    return 1;
  }
  memcpy(dst4k, src4k, 4096);
  return 0;
}

const uint8_t *HwStrStr(const uint8_t *hay, const uint8_t *needle) {
  if (!hay || !needle) return NULL;
  size_t nlen = strlen((const char *)needle);
  if (nlen == 0) return hay;
  if (!(HwCaps() & AIWN_HW_VSTRS))
    return (const uint8_t *)strstr((const char *)hay, (const char *)needle);
  uint8_t nbuf[16] __attribute__((aligned(16))) = {0};
  size_t k = nlen < 16 ? nlen : 16;
  memcpy(nbuf, needle, k);
  uint8_t lbuf[16] __attribute__((aligned(16))) = {0};
  lbuf[7] = (uint8_t)k;
  const uint8_t *cur = hay;
  for (;;) {
    uint64_t valid = 0, idx = 16;
    int cc = 0;
    __asm__ __volatile__(
      "vlbb %%v16, 0(%[h]), 6\n\t"
      "lcbb %[v], 0(%[h]), 6\n\t"
      "vl %%v17, 0(%[nb])\n\t"
      "vl %%v18, 0(%[lb])\n\t"
      ".byte 0xe7, 0x30, 0x10, 0x20, 0x2f, 0x8b\n\t"
      "ipm %[cc]\n\tsrl %[cc], 28\n\tvlgvb %[idx], %%v19, 7"
      : [v] "=&d"(valid), [idx] "=&d"(idx), [cc] "=&d"(cc)
      : [h] "a"(cur), [nb] "a"(nbuf), [lb] "a"(lbuf)
      : "v16", "v17", "v18", "v19", "cc", "memory");
    if (valid < 16) {
      for (uint64_t j = 0; j < valid; j++) {
        if (cur[j] == 0) return NULL;
        if (cur[j] == needle[0] && strncmp((const char *)(cur + j), (const char *)needle, nlen) == 0)
          return cur + j;
      }
      cur += valid;
      continue;
    }
    if (cc == 1) return NULL;
    if (cc == 0) { cur += 16; continue; }
    if (cc == 2) {
      if (nlen <= 16 || strncmp((const char *)(cur + idx), (const char *)needle, nlen) == 0)
        return cur + idx;
      cur += idx + 1;
      continue;
    }
    if (idx > 0) cur += idx;
    else {
      if (strncmp((const char *)cur, (const char *)needle, nlen) == 0) return cur;
      cur += 1;
    }
  }
}

#define AIWN_VEVAL_LOOP(I5_HEX) do { \
  for (; i + 16 <= n; i += 16) { \
    __asm__ __volatile__( \
      "vl %%v17, 0(%[a])\n\tvl %%v18, 0(%[b])\n\tvl %%v19, 0(%[c])\n\t" \
      ".byte 0xe7, 0x01, 0x20, " #I5_HEX ", 0x3f, 0x88\n\tvst %%v16, 0(%[d])" \
      : : [a] "a"(a + i), [b] "a"(b + i), [c] "a"(c + i), [d] "a"(dst + i) \
      : "v16", "v17", "v18", "v19", "memory"); \
  } \
} while (0)

static int aiwn_veval_hw(uint8_t *dst, const uint8_t *a, const uint8_t *b,
                         const uint8_t *c, size_t n, uint8_t lut8, size_t *done_out) {
  if (!(HwCaps() & AIWN_HW_VEF3) || n < 16) return 0;
  size_t i = 0;
  switch (lut8) {
  case 0xE8: AIWN_VEVAL_LOOP(0x17); break;
  case 0xCA: AIWN_VEVAL_LOOP(0x53); break;
  case 0x96: AIWN_VEVAL_LOOP(0x69); break;
  case 0xD2: AIWN_VEVAL_LOOP(0x4B); break;
  case 0x80: AIWN_VEVAL_LOOP(0x01); break;
  case 0xFE: AIWN_VEVAL_LOOP(0x7F); break;
  case 0xE2: AIWN_VEVAL_LOOP(0x47); break;
  case 0x69: AIWN_VEVAL_LOOP(0x96); break;
  default: return 0;
  }
  *done_out = i;
  return 1;
}
#undef AIWN_VEVAL_LOOP

int64_t HwLoadPairDisjoint(uint64_t *out2, const uint64_t *p1, const uint64_t *p2) {
  if (!out2 || !p1 || !p2) return -1;
  if ((HwCaps() & AIWN_HW_LPDG) && ((((uintptr_t)p1 | (uintptr_t)p2) & 7u) == 0)) {
    register uint64_t r2 __asm__("2") = 0;
    register uint64_t r3 __asm__("3") = 0;
    int cc = 3;
    __asm__ __volatile__(
      ".insn ssf,0xc82500000000,0(%[a]),0(%[b]),2\n\tipm %[cc]\n\tsrl %[cc],28"
      : "=d"(r2), "=d"(r3), [cc] "=&d"(cc)
      : [a] "a"(p1), [b] "a"(p2) : "cc", "memory");
    out2[0] = r2; out2[1] = r3;
    return cc == 0 ? 1 : 0;
  }
  out2[0] = *p1; out2[1] = *p2;
  return 0;
}

/* PLO fn 17 (Compare-and-Swap-and-Double-Store 64-bit): atomic lock-free
 * multi-pointer update (e.g. doubly-linked CQue) serialized by lock_word.
 * Returns 1 if swap+stores succeeded (CC=0), 0 if *cmp_ptr != expected (CC=1). */
int64_t HwPloCasDoubleStore(void *lock_word, uint64_t *cmp_ptr, uint64_t expected,
                            uint64_t rep_val, uint64_t *st1_ptr, uint64_t st1_val,
                            uint64_t *st2_ptr, uint64_t st2_val) {
  if (!lock_word || !cmp_ptr || !st1_ptr || !st2_ptr) return -1;
  if (!(HwCaps() & AIWN_HW_PLO)) return -2;
  struct __attribute__((aligned(8))) {
    uint64_t rsv0, cmp_val, rsv1, rep_val;
    uint64_t rsv2, rsv3, rsv4, op3_val;
    uint32_t rsv5, op4_alet; uint64_t op4_addr;
    uint64_t rsv6, op5_val;
    uint32_t rsv7, op6_alet; uint64_t op6_addr;
  } pl;
  memset(&pl, 0, sizeof pl);
  pl.cmp_val  = expected;
  pl.rep_val  = rep_val;
  pl.op3_val  = st1_val;
  pl.op4_addr = (uint64_t)(uintptr_t)st1_ptr;
  pl.op5_val  = st2_val;
  pl.op6_addr = (uint64_t)(uintptr_t)st2_ptr;
  register uint64_t r0 __asm__("0") = 17u; /* CSDSG */
  register void *r1 __asm__("1") = lock_word;
  int cc = 3;
  __asm__ __volatile__(
    "plo 0,0(%[cp]),0,0(%[pl])\n\tipm %[cc]\n\tsrl %[cc],28"
    : [cc] "=&d"(cc)
    : "d"(r0), "a"(r1), [cp] "a"(cmp_ptr), [pl] "a"(&pl)
    : "cc", "memory");
  return cc == 0 ? 1 : 0;
}

uint64_t HwTodClock(void) {
  uint64_t tod = 0;
  __asm__ __volatile__(".insn s,0xb27c0000,%0" : "=Q"(tod) : : "cc");
  return tod;
}

/* UPDATE TREE (UPT, 0x0102): 64-bit hardware tournament-tree walk from
 * leaf_idx toward root (nodes[1], tree16 aligned to 16B, 16B {key,val} nodes,
 * 63-bit unsigned keys). Updates io_kv2[0..1] to the unique max winner.
 * Returns 1 if hardware UPT ran (CC=1), 2 if equal key hit (CC=0), 0 if sw. */
int64_t HwUpdateTree(uint64_t *tree16, int64_t leaf_idx, uint64_t *io_kv2) {
  if (!tree16 || !io_kv2 || leaf_idx <= 0) return -1;
  if (aiwn_s390x_real_silicon() && (((uintptr_t)tree16 & 15u) == 0) && ((io_kv2[0] >> 63) == 0)) {
    register uint64_t r0 __asm__("0") = io_kv2[0];
    register uint64_t r1 __asm__("1") = io_kv2[1];
    register uint64_t r2 __asm__("2") = 0;
    register uint64_t r3 __asm__("3") = 0;
    register uint64_t r4 __asm__("4") = (uint64_t)(uintptr_t)tree16;
    register uint64_t r5 __asm__("5") = (uint64_t)leaf_idx << 4;
    int cc = 3;
    __asm__ __volatile__(
      "0: .insn e,0x0102\n\t"
      "   ipm %[cc]\n\tsrl %[cc],28"
      : "+d"(r0), "+d"(r1), "=d"(r2), "=d"(r3), "+d"(r5), [cc] "=&d"(cc)
      : "a"(r4) : "cc", "memory");
    io_kv2[0] = r0;
    io_kv2[1] = r1;
    return (cc == 0) ? 2 : 1;
  }
  uint64_t k = io_kv2[0], v = io_kv2[1];
  uint64_t idx = (uint64_t)leaf_idx >> 1;
  while (idx > 0) {
    uint64_t *node = tree16 + idx * 2;
    if (k < node[0]) {
      uint64_t tk = node[0], tv = node[1];
      node[0] = k; node[1] = v;
      k = tk; v = tv;
    } else if (k == node[0]) {
      io_kv2[0] = k; io_kv2[1] = v;
      return 2;
    }
    idx >>= 1;
  }
  io_kv2[0] = k; io_kv2[1] = v;
  return 0;
}

/* Transparent hardware UPT (0x0102) 16-way tournament-tree merge for QSortI64 /
 * HwSortU64 / HwSortI64 when SORTL is unavailable (z10..z14) and keys fit in
 * 63-bit unsigned space (0 .. 0x7ffffffffffffffd). */
static inline void aiwn_upt_run(uint64_t *tree16, uint64_t leaf_idx,
                                uint64_t *key_io, uint64_t *val_io) {
  register uint64_t r0 __asm__("0") = *key_io;
  register uint64_t r1 __asm__("1") = *val_io;
  register uint64_t r2 __asm__("2") = 0;
  register uint64_t r3 __asm__("3") = 0;
  register uint64_t r4 __asm__("4") = (uint64_t)(uintptr_t)tree16;
  register uint64_t r5 __asm__("5") = leaf_idx << 4;
  __asm__ __volatile__(
    "0: .insn e,0x0102\n\t"
    "   jz 0b"
    : "+d"(r0), "+d"(r1), "=d"(r2), "=d"(r3), "+d"(r5)
    : "a"(r4) : "cc", "memory");
  *key_io = r0;
  *val_io = r1;
}
static int aiwn_upt_sort_u64(uint64_t *arr, size_t n, int desc) {
  if (!aiwn_s390x_real_silicon()) return 0;
  const uint64_t k_max = UINT64_C(0x7fffffffffffffff);
  for (size_t i = 0; i < n; i++)
    if (arr[i] >= k_max - 1u) return 0;
  uint64_t *tmp = (uint64_t *)malloc(n * sizeof(uint64_t));
  if (!tmp) return 0;
  size_t pos[16], end[16], base = 0;
  for (unsigned r = 0; r < 16u; r++) {
    size_t cnt = n / 16u + (r < (n & 15u) ? 1u : 0u);
    pos[r] = base;
    end[r] = base + cnt;
    if (desc) aiwn_sort_u64_desc(arr + base, cnt);
    else      aiwn_sort_u64_asc(arr + base, cnt);
    base += cnt;
  }
  uint64_t tree[32] __attribute__((aligned(16)));
  for (unsigned i = 0; i < 16u; i++) {
    tree[i * 2u] = k_max;
    tree[i * 2u + 1u] = 0;
  }
  uint64_t win_k = 0, win_r = 0;
  for (unsigned r = 0; r < 16u; r++) {
    uint64_t v = arr[pos[r]++];
    win_k = desc ? (v + 1u) : ((k_max - 1u) - v);
    win_r = r;
    aiwn_upt_run(tree, 16u + r, &win_k, &win_r);
  }
  for (size_t out = 0; out < n; out++) {
    tmp[out] = desc ? (win_k - 1u) : ((k_max - 1u) - win_k);
    uint64_t r = win_r;
    uint64_t nk = 0, nr = r;
    if (pos[r] < end[r]) {
      uint64_t v = arr[pos[r]++];
      nk = desc ? (v + 1u) : ((k_max - 1u) - v);
    }
    aiwn_upt_run(tree, 16u + r, &nk, &nr);
    win_k = nk;
    win_r = nr;
  }
  memcpy(arr, tmp, n * sizeof(uint64_t));
  free(tmp);
  return 1;
}

/* ============================================================================
 * 3. Portable Fallbacks (AArch64, RV64, E2K, WASM, BSD/macOS/Windows)
 * ============================================================================ */
#else
uint64_t HwCaps(void) { return 0; }
int aiwn_s390x_trng_fill(void *dst, int64_t len) { (void)dst; (void)len; return 0; }
int64_t HwSha256(uint8_t *out32, const uint8_t *data, int64_t len) { (void)out32; (void)data; (void)len; return 0; }
int64_t HwSha512(uint8_t *out64, const uint8_t *data, int64_t len) { (void)out64; (void)data; (void)len; return 0; }
int64_t HwSha3(uint8_t *out, int64_t olen, const uint8_t *data, int64_t len, int64_t mode) {
  (void)out; (void)olen; (void)data; (void)len; (void)mode; return 0;
}
int64_t HwHmacSha2(uint8_t *out, const uint8_t *key, int64_t klen,
                   const uint8_t *msg, int64_t mlen, int64_t bits) {
  (void)out; (void)key; (void)klen; (void)msg; (void)mlen; (void)bits; return 0;
}
int64_t HwAesGcm(uint8_t *out, uint8_t *tag16, const uint8_t *in, int64_t len,
                 const uint8_t *aad, int64_t aad_len, const uint8_t *key,
                 int64_t key_bits, const uint8_t *iv12, int64_t decrypt) {
  (void)out; (void)tag16; (void)in; (void)len; (void)aad; (void)aad_len;
  (void)key; (void)key_bits; (void)iv12; (void)decrypt; return 0;
}
int64_t HwX25519(uint8_t *out32, const uint8_t *scalar32, const uint8_t *base32) {
  (void)out32; (void)scalar32; (void)base32; return 0;
}
int64_t HwEd25519Sign(uint8_t *sig64, const uint8_t *seed32, const uint8_t *msg, int64_t len) {
  (void)sig64; (void)seed32; (void)msg; (void)len; return 0;
}
int64_t HwEd25519Verify(const uint8_t *pub32, const uint8_t *msg, int64_t len, const uint8_t *sig64) {
  (void)pub32; (void)msg; (void)len; (void)sig64; return -2;
}
int64_t HwDeflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  (void)dst; (void)dcap; (void)src; (void)slen; return -2;
}
int64_t HwInflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  (void)dst; (void)dcap; (void)src; (void)slen; return -2;
}
static int aiwn_sortl_records(void *arr, size_t n, uint16_t key_len, uint16_t payload_len, int desc) {
  (void)arr; (void)n; (void)key_len; (void)payload_len; (void)desc; return 0;
}
int64_t HwMovePage(uint8_t *dst4k, const uint8_t *src4k) {
  if (!dst4k || !src4k) return -1;
  memcpy(dst4k, src4k, 4096);
  return 0;
}
const uint8_t *HwStrStr(const uint8_t *hay, const uint8_t *needle) {
  if (!hay || !needle) return NULL;
  return (const uint8_t *)strstr((const char *)hay, (const char *)needle);
}
static int aiwn_veval_hw(uint8_t *dst, const uint8_t *a, const uint8_t *b,
                         const uint8_t *c, size_t n, uint8_t lut8, size_t *done_out) {
  (void)dst; (void)a; (void)b; (void)c; (void)n; (void)lut8; *done_out = 0; return 0;
}
int64_t HwLoadPairDisjoint(uint64_t *out2, const uint64_t *p1, const uint64_t *p2) {
  if (!out2 || !p1 || !p2) return -1;
  out2[0] = *p1; out2[1] = *p2;
  return 0;
}
int64_t HwPloCasDoubleStore(void *lock_word, uint64_t *cmp_ptr, uint64_t expected,
                            uint64_t rep_val, uint64_t *st1_ptr, uint64_t st1_val,
                            uint64_t *st2_ptr, uint64_t st2_val) {
  (void)lock_word; (void)cmp_ptr; (void)expected; (void)rep_val;
  (void)st1_ptr; (void)st1_val; (void)st2_ptr; (void)st2_val;
  return -2;
}
uint64_t HwTodClock(void) { return 0; }
int64_t HwUpdateTree(uint64_t *tree16, int64_t leaf_idx, uint64_t *io_kv2) {
  if (!tree16 || !io_kv2 || leaf_idx <= 0) return -1;
  uint64_t k = io_kv2[0], v = io_kv2[1], idx = (uint64_t)leaf_idx >> 1;
  while (idx > 0) {
    uint64_t *node = tree16 + idx * 2;
    if (k < node[0]) { uint64_t tk = node[0], tv = node[1]; node[0] = k; node[1] = v; k = tk; v = tv; }
    else if (k == node[0]) { io_kv2[0] = k; io_kv2[1] = v; return 2; }
    idx >>= 1;
  }
  io_kv2[0] = k; io_kv2[1] = v;
  return 0;
}
#endif

/* ============================================================================
 * 4. Shared Portable Wrappers (HwEval3, HwSort*, Linux rseq)
 * ============================================================================ */
int64_t HwEval3(uint8_t *dst, const uint8_t *a, const uint8_t *b,
                const uint8_t *c, int64_t len, int64_t lut8) {
  if (!dst || !a || !b || !c || len < 0) return -1;
  uint8_t lut = (uint8_t)(lut8 & 0xff);
  size_t n = (size_t)len, i = 0;
  int hw = aiwn_veval_hw(dst, a, b, c, n, lut, &i);
  for (; i < n; i++) {
    uint8_t va = a[i], vb = b[i], vc = c[i], r = 0;
    if (lut & 0x01) r |= (uint8_t)(~va & ~vb & ~vc);
    if (lut & 0x02) r |= (uint8_t)(~va & ~vb &  vc);
    if (lut & 0x04) r |= (uint8_t)(~va &  vb & ~vc);
    if (lut & 0x08) r |= (uint8_t)(~va &  vb &  vc);
    if (lut & 0x10) r |= (uint8_t)( va & ~vb & ~vc);
    if (lut & 0x20) r |= (uint8_t)( va & ~vb &  vc);
    if (lut & 0x40) r |= (uint8_t)( va &  vb & ~vc);
    if (lut & 0x80) r |= (uint8_t)( va &  vb &  vc);
    dst[i] = r;
  }
  return hw;
}

int64_t HwPopCnt(uint64_t x) {
  return (int64_t)__builtin_popcountll(x);
}

int64_t HwBitCount(const uint8_t *bits, int64_t nbytes) {
  if ((!bits && nbytes > 0) || nbytes < 0) return -1;
  uint64_t total = 0;
  size_t i = 0, n = (size_t)nbytes;
  for (; i + 8 <= n; i += 8) {
    uint64_t w;
    memcpy(&w, bits + i, 8);
    total += (uint64_t)__builtin_popcountll(w);
  }
  for (; i < n; i++) total += (uint64_t)__builtin_popcount((unsigned)bits[i]);
  return (int64_t)total;
}

typedef struct AiwnQueNode {
  struct AiwnQueNode *next, *last;
} AiwnQueNode;

#if defined(__s390x__)
static uint64_t aiwn_holy_que_plo_token;
static inline int aiwn_holy_plo_cssg(uint64_t *cmp_ptr, uint64_t expected,
                                     uint64_t rep_val, uint64_t *st_ptr,
                                     uint64_t st_val) {
  struct __attribute__((aligned(8))) {
    uint64_t rsv0, cmp_val, rsv1, rep_val;
    uint64_t rsv2, rsv3, rsv4, op3_val;
    uint32_t rsv5, op4_alet;
    uint64_t op4_addr;
  } pl = {0};
  pl.cmp_val  = expected;
  pl.rep_val  = rep_val;
  pl.op3_val  = st_val;
  pl.op4_addr = (uint64_t)(uintptr_t)st_ptr;
  register uint64_t r0 __asm__("0") = 13u; /* PLO CSSG */
  register void *r1 __asm__("1") = &aiwn_holy_que_plo_token;
  int cc = 3;
  __asm__ __volatile__("plo 0,0(%[cp]),0,0(%[pl])\n\tipm %[cc]\n\tsrl %[cc],28"
                       : [cc] "=&d"(cc)
                       : "d"(r0), "a"(r1), [cp] "a"(cmp_ptr), [pl] "a"(&pl)
                       : "cc", "memory");
  return cc == 0;
}
#endif

/* Compiler-lowered standard HolyC QueIns/QueRem (PLO CSSG on s390x; preserves
 * Src/CQue.HC semantics without overwriting entry->next/last on QueRem). */
void AiwnHolyQueIns(void *entry_p, void *pred_p) {
  AiwnQueNode *entry = (AiwnQueNode *)entry_p, *pred = (AiwnQueNode *)pred_p;
#if defined(__s390x__)
  if (((uintptr_t)pred & 7u) == 0) {
    for (;;) {
      AiwnQueNode *n = pred->next;
      if (((uintptr_t)n & 7u) != 0) break;
      entry->last = pred;
      entry->next = n;
      if (aiwn_holy_plo_cssg((uint64_t *)&pred->next, (uint64_t)(uintptr_t)n,
                             (uint64_t)(uintptr_t)entry, (uint64_t *)&n->last,
                             (uint64_t)(uintptr_t)entry))
        return;
    }
  }
#endif
  AiwnQueNode *n = pred->next;
  entry->last = pred;
  entry->next = n;
  pred->next = entry;
  n->last = entry;
}

void AiwnHolyQueRem(void *entry_p) {
  AiwnQueNode *entry = (AiwnQueNode *)entry_p;
#if defined(__s390x__)
  for (;;) {
    AiwnQueNode *n = entry->next, *l = entry->last;
    if ((((uintptr_t)n | (uintptr_t)l) & 7u) != 0) break;
    if (aiwn_holy_plo_cssg((uint64_t *)&l->next, (uint64_t)(uintptr_t)entry,
                           (uint64_t)(uintptr_t)n, (uint64_t *)&n->last,
                           (uint64_t)(uintptr_t)l))
      return;
  }
#endif
  AiwnQueNode *n = entry->next, *l = entry->last;
  l->next = n;
  n->last = l;
}

/* Exact-signature DolNet/Crypto.HC & DolNet/MlKem.HC compiler-lowered wrappers
 * (only invoked when block_lower.inc verifies HwCaps() has the matching ISA). */
void AiwnDolSha256(const uint8_t *data, int64_t len, uint8_t *out32) {
  (void)HwSha256(out32, data, len);
}
void AiwnDolSha512(const uint8_t *data, int64_t len, uint8_t *out64) {
  (void)HwSha512(out64, data, len);
}
void AiwnDolSha3_256(const uint8_t *in, int64_t ilen, uint8_t *out32) {
  (void)HwSha3(out32, 32, in, ilen, 0);
}
void AiwnDolSha3_512(const uint8_t *in, int64_t ilen, uint8_t *out64) {
  (void)HwSha3(out64, 64, in, ilen, 1);
}
void AiwnDolShake256(const uint8_t *in, int64_t ilen, uint8_t *out, int64_t olen) {
  (void)HwSha3(out, olen, in, ilen, 3);
}
void AiwnDolHmacSha256(const uint8_t *key, int64_t klen, const uint8_t *msg,
                       int64_t mlen, uint8_t *out32) {
  (void)HwHmacSha2(out32, key, klen, msg, mlen, 256);
}
void AiwnDolAes128GcmEnc(const uint8_t *key16, const uint8_t *iv12,
                         const uint8_t *aad, int64_t alen, const uint8_t *pt,
                         int64_t plen, uint8_t *ct, uint8_t *tag16) {
  (void)HwAesGcm(ct, tag16, pt, plen, aad, alen, key16, 128, iv12, 0);
}
int64_t AiwnDolAes128GcmDec(const uint8_t *key16, const uint8_t *iv12,
                            const uint8_t *aad, int64_t alen, const uint8_t *ct,
                            int64_t clen, const uint8_t *tag16, uint8_t *pt) {
  uint8_t calc[16];
  if (HwAesGcm(pt, calc, ct, clen, aad, alen, key16, 128, iv12, 1) != 1)
    return 0;
  uint8_t diff = 0;
  for (int i = 0; i < 16; i++) diff |= (uint8_t)(calc[i] ^ tag16[i]);
  if (diff) {
    if (clen > 0) memset(pt, 0, (size_t)clen);
    return 0;
  }
  return 1;
}
void AiwnDolX25519(uint8_t *out32, const uint8_t *scalar32, const uint8_t *point32) {
  (void)HwX25519(out32, scalar32, point32);
}
void AiwnDolEd25519Sign(const uint8_t *seed32, const uint8_t *pub32,
                        const uint8_t *msg, int64_t mlen, uint8_t *sig64) {
  (void)pub32;
  (void)HwEd25519Sign(sig64, seed32, msg, mlen);
}

/* Native C/SIMD fast paths for compiler-lowered Mat4x4MulXYZ & Mat4x4MulMat4x4Equ.
 * On IBM z15/z16/z17 (s390x), uses native 4-wide BFP32 (float) VX SIMD (VFMASB,
 * 2x FP32 throughput + 1-cycle shorter pipeline per IBM Z Primer v5 p. 11). */
void AiwnMat4x4MulXYZ(const int64_t *r, int64_t *_x, int64_t *_y, int64_t *_z) {
#if defined(__s390x__) && (defined(__VX__) || defined(__VEC__) || (defined(__ARCH__) && __ARCH__ >= 11))
  typedef float aiwn_v4f __attribute__((vector_size(16)));
  const float inv = 1.0f / 4294967296.0f;
  float xx = (float)*_x, yy = (float)*_y, zz = (float)*_z;
  aiwn_v4f c0 = {(float)r[0], (float)r[4], (float)r[8],  0.0f};
  aiwn_v4f c1 = {(float)r[1], (float)r[5], (float)r[9],  0.0f};
  aiwn_v4f c2 = {(float)r[2], (float)r[6], (float)r[10], 0.0f};
  aiwn_v4f c3 = {(float)r[3], (float)r[7], (float)r[11], 0.0f};
  aiwn_v4f res = (c0 * xx + c1 * yy + c2 * zz + c3) * inv;
  *_x = (int64_t)res[0];
  *_y = (int64_t)res[1];
  *_z = (int64_t)res[2];
#else
  const double inv_scale = 1.0 / 4294967296.0;
  double xx = (double)*_x, yy = (double)*_y, zz = (double)*_z;
  double x1 = ((double)r[0] * xx + (double)r[1] * yy + (double)r[2] * zz + (double)r[3]) * inv_scale;
  double y1 = ((double)r[4] * xx + (double)r[5] * yy + (double)r[6] * zz + (double)r[7]) * inv_scale;
  double z1 = ((double)r[8] * xx + (double)r[9] * yy + (double)r[10] * zz + (double)r[11]) * inv_scale;
  *_x = (int64_t)x1;
  *_y = (int64_t)y1;
  *_z = (int64_t)z1;
#endif
}

int64_t *AiwnMat4x4MulMat4x4Equ(int64_t *dst, const int64_t *m1, const int64_t *m2) {
#if defined(__s390x__) && (defined(__VX__) || defined(__VEC__) || (defined(__ARCH__) && __ARCH__ >= 11))
  typedef float aiwn_v4f __attribute__((vector_size(16)));
  const float inv = 1.0f / 4294967296.0f;
  aiwn_v4f b0 = {(float)m2[0],  (float)m2[1],  (float)m2[2],  (float)m2[3]};
  aiwn_v4f b1 = {(float)m2[4],  (float)m2[5],  (float)m2[6],  (float)m2[7]};
  aiwn_v4f b2 = {(float)m2[8],  (float)m2[9],  (float)m2[10], (float)m2[11]};
  aiwn_v4f b3 = {(float)m2[12], (float)m2[13], (float)m2[14], (float)m2[15]};
  for (int j = 0; j < 4; j++) {
    aiwn_v4f row = (b0 * (float)m1[4 * j + 0] + b1 * (float)m1[4 * j + 1] +
                    b2 * (float)m1[4 * j + 2] + b3 * (float)m1[4 * j + 3]) * inv;
    dst[4 * j + 0] = (int64_t)row[0];
    dst[4 * j + 1] = (int64_t)row[1];
    dst[4 * j + 2] = (int64_t)row[2];
    dst[4 * j + 3] = (int64_t)row[3];
  }
  return dst;
#else
  const double inv_scale = 1.0 / 4294967296.0;
  double a[16], b[16];
  for (int i = 0; i < 16; i++) { a[i] = (double)m1[i]; b[i] = (double)m2[i]; }
  for (int j = 0; j < 4; j++) {
    for (int i = 0; i < 4; i++) {
      double s = a[4 * j + 0] * b[i + 0] + a[4 * j + 1] * b[i + 4] +
                 a[4 * j + 2] * b[i + 8] + a[4 * j + 3] * b[i + 12];
      dst[i + 4 * j] = (int64_t)(s * inv_scale);
    }
  }
  return dst;
#endif
}

int64_t HwSortU64(uint64_t *arr, int64_t n, int64_t desc) {
  if (n < 0 || (n > 0 && !arr)) return -1;
  if (n <= 1) return 1;
  if (n > 64 && (((uintptr_t)arr & 7u) == 0) &&
      aiwn_sortl_records(arr, (size_t)n, 8, 0, desc != 0))
    return 1;
#if defined(__s390x__) && defined(__linux__)
  if (n >= 256 && aiwn_upt_sort_u64(arr, (size_t)n, desc != 0))
    return 1;
#endif
  if (desc) aiwn_sort_u64_desc(arr, (size_t)n);
  else      aiwn_sort_u64_asc(arr, (size_t)n);
  return 0;
}

int64_t HwSortI64(int64_t *arr, int64_t n, int64_t desc) {
  if (n < 0 || (n > 0 && !arr)) return -1;
  if (n <= 1) return 1;
  if (n > 64 && (((uintptr_t)arr & 7u) == 0) && (HwCaps() & AIWN_HW_SORTL)) {
    uint64_t *u = (uint64_t *)arr;
    for (int64_t i = 0; i < n; i++) u[i] ^= UINT64_C(0x8000000000000000);
    int hw = aiwn_sortl_records(u, (size_t)n, 8, 0, desc != 0);
    for (int64_t i = 0; i < n; i++) u[i] ^= UINT64_C(0x8000000000000000);
    if (hw) return 1;
  }
#if defined(__s390x__) && defined(__linux__)
  if (n >= 256) {
    /* Non-negative 63-bit signed values fit directly in UPT's 63-bit key space. */
    int nonneg = 1;
    for (int64_t i = 0; i < n; i++)
      if (arr[i] < 0) { nonneg = 0; break; }
    if (nonneg && aiwn_upt_sort_u64((uint64_t *)arr, (size_t)n, desc != 0))
      return 1;
  }
#endif
  if (desc) aiwn_sort_i64_desc(arr, (size_t)n);
  else      aiwn_sort_i64_asc(arr, (size_t)n);
  return 0;
}

int64_t HwSortPairs(uint64_t *pairs, int64_t n, int64_t desc) {
  if (n < 0 || (n > 0 && !pairs)) return -1;
  if (n <= 1) return 1;
  if (n > 32 && (((uintptr_t)pairs & 7u) == 0) &&
      aiwn_sortl_records(pairs, (size_t)n, 8, 8, desc != 0))
    return 1;
  if (desc) aiwn_sort_pair_desc((AiwnU64Pair *)pairs, (size_t)n);
  else      aiwn_sort_pair_asc((AiwnU64Pair *)pairs, (size_t)n);
  return 0;
}

/* SIMD-accelerated depth-buffered horizontal & vertical spans for GrHLine / GrVLine.
 * Handles solid (c0==c1), checkerboard dither (c0!=c1), ROPB_EQU/ROPB_MONO, and ROPB_XOR
 * across x86-64 (SSE2/AVX2), AArch64 (NEON), s390x (VX), RV64, E2K, and WASM SIMD128. */
#if defined(__GNUC__) || defined(__clang__)
#  if !defined(__e2k__) || (defined(__iset__) && __iset__ >= 5)
typedef int32_t  aiwn_gr_v4i32 __attribute__((vector_size(16)));
typedef uint32_t aiwn_gr_v4u32 __attribute__((vector_size(16)));
typedef uint64_t aiwn_gr_v2u64 __attribute__((vector_size(16)));
typedef uint8_t  aiwn_gr_v16u8 __attribute__((vector_size(16)));
#    define AIWN_GR_HAVE_V4I32 1
#  endif
#endif

#if defined(__s390x__) && (defined(__VX__) || defined(__VEC__) || (defined(__ARCH__) && __ARCH__ >= 11))
#  define AIWN_GR_S390X_VX 1
#else
#  define AIWN_GR_S390X_VX 0
#endif

/* Branchless 16-pixel-wide depth-tested span rasterizer (shared by GrDepthHLineSpan & GrFillTri0Fast).
 * Handles solid (b0==b1), checkerboard dither (b0!=b1), probability dither (prob_u16 >= 0 via
 * 16-lane vectorized LCG PRNG, eliminating millions of per-pixel RandU16 calls!), ROPB_EQU/MONO, and XOR. */
/* Pre-rolled 4 KiB L1D-resident random threshold table for 3-instruction SIMD
 * probability dithering (VL + VCHLB + VSEL on s390x VX; MOVDQU + PCMPGTB + VSEL
 * on x86-64/NEON): eliminates 30+ LCG/pack/TLS ops per scanline! */
static uint8_t aiwn_gr_rand_tbl[4096 + 32] __attribute__((aligned(64)));
static int aiwn_gr_rand_ready;
static _Thread_local uint32_t aiwn_gr_rand_off;

static void aiwn_gr_init_rand_tbl(void) {
  if (LIKELY(aiwn_gr_rand_ready)) return;
  uint32_t x = 0x9e3779b9u;
  for (size_t i = 0; i < sizeof(aiwn_gr_rand_tbl); i++) {
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    aiwn_gr_rand_tbl[i] = (uint8_t)(x >> 24);
  }
  aiwn_gr_rand_ready = 1;
}

#ifdef AIWN_GR_HAVE_V4I32
/* Pack 4 x v4i32 (0 / -1 masks) into 1 x v16u8 byte mask with ZERO scalar extracts. */
static inline aiwn_gr_v16u8 aiwn_gr_pack_mask16(aiwn_gr_v4i32 p0, aiwn_gr_v4i32 p1,
                                                aiwn_gr_v4i32 p2, aiwn_gr_v4i32 p3) {
#if AIWN_GR_S390X_VX
  aiwn_gr_v16u8 t0, t1, out;
  __asm__("vpkf %[t0], %[p0], %[p1]\n\t"
          "vpkf %[t1], %[p2], %[p3]\n\t"
          "vpkh %[out], %[t0], %[t1]"
          : [t0] "=&v"(t0), [t1] "=&v"(t1), [out] "=v"(out)
          : [p0] "v"(p0), [p1] "v"(p1), [p2] "v"(p2), [p3] "v"(p3));
  return out;
#else
  return (aiwn_gr_v16u8){
    (uint8_t)p0[0], (uint8_t)p0[1], (uint8_t)p0[2], (uint8_t)p0[3],
    (uint8_t)p1[0], (uint8_t)p1[1], (uint8_t)p1[2], (uint8_t)p1[3],
    (uint8_t)p2[0], (uint8_t)p2[1], (uint8_t)p2[2], (uint8_t)p2[3],
    (uint8_t)p3[0], (uint8_t)p3[1], (uint8_t)p3[2], (uint8_t)p3[3]
  };
#endif
}

/* Extract high 32-bit signed depths from 2 x v2u64 fixed-point Z vectors in 1 cycle. */
static inline aiwn_gr_v4i32 aiwn_gr_hi32_pack(aiwn_gr_v2u64 a, aiwn_gr_v2u64 b) {
#if AIWN_GR_S390X_VX
  static const aiwn_gr_v16u8 perm_hi = {
    0, 1, 2, 3, 8, 9, 10, 11, 16, 17, 18, 19, 24, 25, 26, 27
  };
  aiwn_gr_v4i32 out;
  __asm__("vperm %[out], %[a], %[b], %[pm]"
          : [out] "=v"(out)
          : [a] "v"(a), [b] "v"(b), [pm] "v"(perm_hi));
  return out;
#elif defined(__clang__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  aiwn_gr_v4i32 va = (aiwn_gr_v4i32)a, vb = (aiwn_gr_v4i32)b;
  return __builtin_shufflevector(va, vb, 1, 3, 5, 7);
#else
  return (aiwn_gr_v4i32){
    (int32_t)(a[0] >> 32), (int32_t)(a[1] >> 32),
    (int32_t)(b[0] >> 32), (int32_t)(b[1] >> 32)
  };
#endif
}
#endif

/* Specialized zero-branch 16-wide + 4-wide SIMD depth-tested span for lit 3D triangles
 * (ROPB_EQU + probability dither): 3-insn VL+VCHLB+VSEL dithering, 1-insn VPERM Z-extract! */
static inline int64_t aiwn_depth_hline_prob(uint8_t * restrict dst, int32_t * restrict depth,
                                            int64_t count, uint64_t uz, uint64_t udz,
                                            uint8_t b0, uint8_t b1, uint32_t prob_u16) {
  if (count <= 0) return 0;
  if (UNLIKELY(!aiwn_gr_rand_ready)) aiwn_gr_init_rand_tbl();
  uint8_t prob8 = (uint8_t)(prob_u16 >> 8);
  int is_solid = (b0 == b1) || (prob8 == 0u) || (prob_u16 >= 0xff00u);
  uint8_t solid_c = (prob_u16 >= 0xff00u) ? b1 : b0;
  uint32_t roff = aiwn_gr_rand_off;
  int64_t res = 0, i = 0;

#ifdef AIWN_GR_HAVE_V4I32
  const aiwn_gr_v4i32 zero = {0, 0, 0, 0};
  const aiwn_gr_v16u8 vc0 = {b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0};
  const aiwn_gr_v16u8 vc1 = {b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1};
  const aiwn_gr_v16u8 vsol = {solid_c,solid_c,solid_c,solid_c,solid_c,solid_c,solid_c,solid_c,
                              solid_c,solid_c,solid_c,solid_c,solid_c,solid_c,solid_c,solid_c};
  const aiwn_gr_v16u8 vprob8 = {prob8,prob8,prob8,prob8,prob8,prob8,prob8,prob8,
                                prob8,prob8,prob8,prob8,prob8,prob8,prob8,prob8};
  aiwn_gr_v4i32 cnt_acc = {0, 0, 0, 0};

  if (count >= 4) {
    /* Only 2 v2u64 registers (3 adds, ZERO multiplies!) for BOTH 16-wide and 4-wide loops! */
    uint64_t u1 = uz + udz, u2 = u1 + udz, u3 = u2 + udz;
    aiwn_gr_v2u64 z0 = {uz, u1};
    aiwn_gr_v2u64 z1 = {u2, u3};
    const aiwn_gr_v2u64 step4 = {udz * 4u, udz * 4u};

    if (is_solid) {
      for (; i + 16 <= count; i += 16) {
        aiwn_gr_v4i32 dv0 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 dv1 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 dv2 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 dv3 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 c0, c1, c2, c3;
        memcpy(&c0, depth + i + 0,  16); memcpy(&c1, depth + i + 4,  16);
        memcpy(&c2, depth + i + 8,  16); memcpy(&c3, depth + i + 12, 16);
        aiwn_gr_v4i32 p0 = (dv0 >= zero) & (dv0 <= c0);
        aiwn_gr_v4i32 p1 = (dv1 >= zero) & (dv1 <= c1);
        aiwn_gr_v4i32 p2 = (dv2 >= zero) & (dv2 <= c2);
        aiwn_gr_v4i32 p3 = (dv3 >= zero) & (dv3 <= c3);
        aiwn_gr_v4i32 u0 = (p0 & dv0) | (~p0 & c0);
        aiwn_gr_v4i32 u1v = (p1 & dv1) | (~p1 & c1);
        aiwn_gr_v4i32 u2v = (p2 & dv2) | (~p2 & c2);
        aiwn_gr_v4i32 u3v = (p3 & dv3) | (~p3 & c3);
        memcpy(depth + i + 0,  &u0, 16); memcpy(depth + i + 4,  &u1v, 16);
        memcpy(depth + i + 8,  &u2v, 16); memcpy(depth + i + 12, &u3v, 16);
        aiwn_gr_v16u8 m16 = aiwn_gr_pack_mask16(p0, p1, p2, p3);
        aiwn_gr_v16u8 dp;
        memcpy(&dp, dst + i, 16);
        dp = (m16 & vsol) | (~m16 & dp);
        memcpy(dst + i, &dp, 16);
        cnt_acc -= (p0 + p1 + p2 + p3);
      }
      for (; i + 4 <= count; i += 4) {
        aiwn_gr_v4i32 dv0 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 c0; memcpy(&c0, depth + i, 16);
        aiwn_gr_v4i32 p0 = (dv0 >= zero) & (dv0 <= c0);
        aiwn_gr_v4i32 u0 = (p0 & dv0) | (~p0 & c0);
        memcpy(depth + i, &u0, 16);
        if (p0[0]) dst[i + 0] = solid_c;
        if (p0[1]) dst[i + 1] = solid_c;
        if (p0[2]) dst[i + 2] = solid_c;
        if (p0[3]) dst[i + 3] = solid_c;
        cnt_acc -= p0;
      }
    } else {
      for (; i + 16 <= count; i += 16) {
        aiwn_gr_v4i32 dv0 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 dv1 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 dv2 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 dv3 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 c0, c1, c2, c3;
        memcpy(&c0, depth + i + 0,  16); memcpy(&c1, depth + i + 4,  16);
        memcpy(&c2, depth + i + 8,  16); memcpy(&c3, depth + i + 12, 16);
        aiwn_gr_v4i32 p0 = (dv0 >= zero) & (dv0 <= c0);
        aiwn_gr_v4i32 p1 = (dv1 >= zero) & (dv1 <= c1);
        aiwn_gr_v4i32 p2 = (dv2 >= zero) & (dv2 <= c2);
        aiwn_gr_v4i32 p3 = (dv3 >= zero) & (dv3 <= c3);
        aiwn_gr_v4i32 u0 = (p0 & dv0) | (~p0 & c0);
        aiwn_gr_v4i32 u1v = (p1 & dv1) | (~p1 & c1);
        aiwn_gr_v4i32 u2v = (p2 & dv2) | (~p2 & c2);
        aiwn_gr_v4i32 u3v = (p3 & dv3) | (~p3 & c3);
        memcpy(depth + i + 0,  &u0, 16); memcpy(depth + i + 4,  &u1v, 16);
        memcpy(depth + i + 8,  &u2v, 16); memcpy(depth + i + 12, &u3v, 16);
        aiwn_gr_v16u8 m16 = aiwn_gr_pack_mask16(p0, p1, p2, p3);
        aiwn_gr_v16u8 rv;
        memcpy(&rv, aiwn_gr_rand_tbl + (roff & 4095u), 16);
        roff += 16u;
        aiwn_gr_v16u8 dm = (aiwn_gr_v16u8)(rv < vprob8);
        aiwn_gr_v16u8 pat = (dm & vc1) | (~dm & vc0);
        aiwn_gr_v16u8 dp;
        memcpy(&dp, dst + i, 16);
        dp = (m16 & pat) | (~m16 & dp);
        memcpy(dst + i, &dp, 16);
        cnt_acc -= (p0 + p1 + p2 + p3);
      }
      for (; i + 4 <= count; i += 4) {
        aiwn_gr_v4i32 dv0 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
        aiwn_gr_v4i32 c0; memcpy(&c0, depth + i, 16);
        aiwn_gr_v4i32 p0 = (dv0 >= zero) & (dv0 <= c0);
        aiwn_gr_v4i32 u0 = (p0 & dv0) | (~p0 & c0);
        memcpy(depth + i, &u0, 16);
        const uint8_t *rt = aiwn_gr_rand_tbl + (roff & 4095u);
        roff += 4u;
        if (p0[0]) dst[i + 0] = (rt[0] < prob8) ? b1 : b0;
        if (p0[1]) dst[i + 1] = (rt[1] < prob8) ? b1 : b0;
        if (p0[2]) dst[i + 2] = (rt[2] < prob8) ? b1 : b0;
        if (p0[3]) dst[i + 3] = (rt[3] < prob8) ? b1 : b0;
        cnt_acc -= p0;
      }
    }
    uz = z0[0];
    res += (int64_t)cnt_acc[0] + (int64_t)cnt_acc[1] + (int64_t)cnt_acc[2] + (int64_t)cnt_acc[3];
  }
#endif
  for (; i < count; i++) {
    int32_t d = (int32_t)(uz >> 32);
    uint8_t col = is_solid ? solid_c : ((aiwn_gr_rand_tbl[roff++ & 4095u] < prob8) ? b1 : b0);
    if (d >= 0 && d <= depth[i]) {
      depth[i] = d;
      dst[i] = col;
      res++;
    }
    uz += udz;
  }
  aiwn_gr_rand_off = roff + 13u; /* decorrelate across scanlines */
  return res;
}

static inline int64_t aiwn_depth_hline_fast(uint8_t * restrict dst, int32_t * restrict depth,
                                            int64_t count, uint64_t uz, uint64_t udz,
                                            uint8_t b0, uint8_t b1, int is_xor,
                                            int prob_dither, uint32_t prob_u16) {
  if (count <= 0) return 0;
  if (!is_xor && (prob_dither || b0 == b1))
    return aiwn_depth_hline_prob(dst, depth, count, uz, udz, b0, b1,
                                 prob_dither ? prob_u16 : 0u);
  if (UNLIKELY(!aiwn_gr_rand_ready)) aiwn_gr_init_rand_tbl();
  uint8_t prob8 = (uint8_t)(prob_u16 >> 8);
  uint32_t roff = aiwn_gr_rand_off;
  int64_t res = 0, i = 0;
#ifdef AIWN_GR_HAVE_V4I32
  const aiwn_gr_v4i32 zero = {0, 0, 0, 0};
  const aiwn_gr_v16u8 vc0 = {b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0};
  const aiwn_gr_v16u8 vc1 = {b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1};
  const aiwn_gr_v16u8 pat16_chk = {b0,b1,b0,b1,b0,b1,b0,b1,b0,b1,b0,b1,b0,b1,b0,b1};
  const aiwn_gr_v16u8 vprob8 = {prob8,prob8,prob8,prob8,prob8,prob8,prob8,prob8,
                                prob8,prob8,prob8,prob8,prob8,prob8,prob8,prob8};
  aiwn_gr_v4i32 cnt_acc = {0, 0, 0, 0};
  if (count >= 16) {
    uint64_t u1 = uz + udz, u2 = u1 + udz, u3 = u2 + udz;
    aiwn_gr_v2u64 z0 = {uz, u1}, z1 = {u2, u3};
    const aiwn_gr_v2u64 step4 = {udz * 4u, udz * 4u};
    for (; i + 16 <= count; i += 16) {
      aiwn_gr_v4i32 dv0 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
      aiwn_gr_v4i32 dv1 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
      aiwn_gr_v4i32 dv2 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
      aiwn_gr_v4i32 dv3 = aiwn_gr_hi32_pack(z0, z1); z0 += step4; z1 += step4;
      aiwn_gr_v4i32 c0, c1, c2, c3;
      memcpy(&c0, depth + i + 0,  16); memcpy(&c1, depth + i + 4,  16);
      memcpy(&c2, depth + i + 8,  16); memcpy(&c3, depth + i + 12, 16);
      aiwn_gr_v4i32 p0 = (dv0 >= zero) & (dv0 <= c0);
      aiwn_gr_v4i32 p1 = (dv1 >= zero) & (dv1 <= c1);
      aiwn_gr_v4i32 p2 = (dv2 >= zero) & (dv2 <= c2);
      aiwn_gr_v4i32 p3 = (dv3 >= zero) & (dv3 <= c3);
      aiwn_gr_v4i32 u0 = (p0 & dv0) | (~p0 & c0);
      aiwn_gr_v4i32 u1v = (p1 & dv1) | (~p1 & c1);
      aiwn_gr_v4i32 u2v = (p2 & dv2) | (~p2 & c2);
      aiwn_gr_v4i32 u3v = (p3 & dv3) | (~p3 & c3);
      memcpy(depth + i + 0,  &u0, 16); memcpy(depth + i + 4,  &u1v, 16);
      memcpy(depth + i + 8,  &u2v, 16); memcpy(depth + i + 12, &u3v, 16);
      aiwn_gr_v16u8 m16 = aiwn_gr_pack_mask16(p0, p1, p2, p3);
      aiwn_gr_v16u8 pat = pat16_chk;
      if (prob_dither) {
        aiwn_gr_v16u8 rv; memcpy(&rv, aiwn_gr_rand_tbl + (roff & 4095u), 16); roff += 16u;
        aiwn_gr_v16u8 dm = (aiwn_gr_v16u8)(rv < vprob8);
        pat = (dm & vc1) | (~dm & vc0);
      }
      aiwn_gr_v16u8 dp; memcpy(&dp, dst + i, 16);
      aiwn_gr_v16u8 np = is_xor ? (dp ^ pat) : pat;
      dp = (m16 & np) | (~m16 & dp);
      memcpy(dst + i, &dp, 16);
      cnt_acc -= (p0 + p1 + p2 + p3);
    }
    uz = z0[0];
    res += (int64_t)cnt_acc[0] + (int64_t)cnt_acc[1] + (int64_t)cnt_acc[2] + (int64_t)cnt_acc[3];
  }
#endif
  uint8_t cur_c = b0, cxor = (uint8_t)(b0 ^ b1);
  for (; i < count; i++) {
    uint8_t col = prob_dither ? ((aiwn_gr_rand_tbl[roff++ & 4095u] < prob8) ? b1 : b0) : cur_c;
    if (!prob_dither) cur_c ^= cxor;
    int32_t d = (int32_t)(uz >> 32);
    if (d >= 0 && d <= depth[i]) {
      depth[i] = d;
      dst[i] = is_xor ? (uint8_t)(dst[i] ^ col) : col;
      res++;
    }
    uz += udz;
  }
  if (prob_dither) aiwn_gr_rand_off = roff + 13u;
  return res;
}

static inline int64_t aiwn_solid_hline_fast(uint8_t * restrict dst, int64_t count,
                                            uint8_t b0, uint8_t b1, int is_xor,
                                            int prob_dither, uint32_t prob_u16) {
  if (count <= 0) return 0;
  if (prob_dither) {
    if (prob_u16 == 0u) { b1 = b0; prob_dither = 0; }
    else if (prob_u16 >= 0xff00u) { b0 = b1; prob_dither = 0; }
  }
  if (!is_xor && !prob_dither && b0 == b1) {
    memset(dst, b0, (size_t)count);
    return count;
  }
  if (prob_dither && UNLIKELY(!aiwn_gr_rand_ready)) aiwn_gr_init_rand_tbl();
  uint8_t prob8 = (uint8_t)(prob_u16 >> 8);
  uint32_t roff = aiwn_gr_rand_off;
  int64_t i = 0;
#ifdef AIWN_GR_HAVE_V4I32
  const aiwn_gr_v16u8 pat16_chk = {b0,b1,b0,b1,b0,b1,b0,b1,b0,b1,b0,b1,b0,b1,b0,b1};
  if (prob_dither && count >= 16) {
    const aiwn_gr_v16u8 vc0 = {b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0,b0};
    const aiwn_gr_v16u8 vc1 = {b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1,b1};
    const aiwn_gr_v16u8 vprob8 = {prob8,prob8,prob8,prob8,prob8,prob8,prob8,prob8,
                                  prob8,prob8,prob8,prob8,prob8,prob8,prob8,prob8};
    for (; i + 16 <= count; i += 16) {
      aiwn_gr_v16u8 rv; memcpy(&rv, aiwn_gr_rand_tbl + (roff & 4095u), 16); roff += 16u;
      aiwn_gr_v16u8 dm = (aiwn_gr_v16u8)(rv < vprob8);
      aiwn_gr_v16u8 pat = (dm & vc1) | (~dm & vc0);
      if (is_xor) { aiwn_gr_v16u8 dp; memcpy(&dp, dst + i, 16); pat ^= dp; }
      memcpy(dst + i, &pat, 16);
    }
  } else if (!prob_dither) {
    if (!is_xor) {
      for (; i + 16 <= count; i += 16) memcpy(dst + i, &pat16_chk, 16);
    } else {
      for (; i + 16 <= count; i += 16) {
        aiwn_gr_v16u8 dp; memcpy(&dp, dst + i, 16); dp ^= pat16_chk; memcpy(dst + i, &dp, 16);
      }
    }
  }
#endif
  uint8_t cur_c = b0, cxor = (uint8_t)(b0 ^ b1);
  for (; i < count; i++) {
    uint8_t col = prob_dither ? ((aiwn_gr_rand_tbl[roff++ & 4095u] < prob8) ? b1 : b0) : cur_c;
    if (!prob_dither) cur_c ^= cxor;
    dst[i] = is_xor ? (uint8_t)(dst[i] ^ col) : col;
  }
  if (prob_dither) aiwn_gr_rand_off = roff + 13u;
  return count;
}

int64_t GrDepthHLineSpan(uint8_t *dst, int32_t *depth, int64_t count,
                         int64_t z, int64_t dz, uint64_t color_flags) {
  if (count <= 0 || !dst || !depth) return 0;
  return aiwn_depth_hline_fast(dst, depth, count, (uint64_t)z, (uint64_t)dz,
                               (uint8_t)(color_flags & 0xffu),
                               (uint8_t)((color_flags >> 8) & 0xffu),
                               (int)((color_flags >> 16) & 1u),
                               (int)((color_flags >> 17) & 1u),
                               (uint32_t)((color_flags >> 24) & 0xffffu));
}

static inline int64_t aiwn_fill_tri0_core(uint8_t * restrict body, int32_t * restrict depth,
                                          int64_t w_int, int64_t width, int64_t height,
                                          uint8_t c0, uint8_t c1, int dither, int is_xor,
                                          int prob_dither, uint32_t prob16,
                                          const int32_t *p1, const int32_t *p2, const int32_t *p4) {
  int64_t ax = p1[0], ay = p1[1], az = p1[2];
  int64_t bx = p2[0], by = p2[1], bz = p2[2];
  int64_t cx = p4[0], cy = p4[1], cz = p4[2];
  if (by < ay) { int64_t t; t=ax;ax=bx;bx=t; t=ay;ay=by;by=t; t=az;az=bz;bz=t; }
  if (cy < ay) { int64_t t; t=ax;ax=cx;cx=t; t=ay;ay=cy;cy=t; t=az;az=cz;cz=t; }
  if (cy < by) { int64_t t; t=bx;bx=cx;cx=t; t=by;by=cy;cy=t; t=bz;bz=cz;cz=t; }
  if (cy < 0 || ay >= height) return 0;
  int64_t minx = ax < bx ? (ax < cx ? ax : cx) : (bx < cx ? bx : cx);
  int64_t maxx = ax > bx ? (ax > cx ? ax : cx) : (bx > cx ? bx : cx);
  if (maxx < 0 || minx >= width) return 0;

  int64_t area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
  int64_t dz_dx = 0;
  if (depth && area != 0) {
    int64_t num = (bz - az) * (cy - ay) - (cz - az) * (by - ay);
#if defined(__SIZEOF_INT128__)
    dz_dx = (int64_t)(((__int128)num << 32) / (__int128)area);
#else
    dz_dx = (int64_t)(((uint64_t)num << 32) / (int64_t)area);
#endif
  }

  int64_t dy_total = cy - ay;
  int64_t res = 0;
  if (dy_total == 0) {
    if (ay < 0 || ay >= height) return 0;
    int64_t xL = minx, xR = maxx;
    int64_t zL = (ax == minx) ? az : (bx == minx ? bz : cz);
    int64_t zR = (ax == maxx) ? az : (bx == maxx ? bz : cz);
    int64_t dx = xR - xL;
    int64_t dz = (depth && dx > 0) ? (((zR - zL) << 32) / dx) : 0;
    int64_t z0 = (int64_t)((uint64_t)zL << 32);
    if (xL < 0) { z0 += (-xL) * dz; xL = 0; }
    if (xR >= width) xR = width - 1;
    if (xL <= xR) {
      int64_t off = ay * w_int + xL;
      uint8_t s0 = c0, s1 = (dither || prob_dither) ? c1 : c0;
      if (dither && !prob_dither && ((xL ^ ay) & 1)) { s0 = c1; s1 = c0; }
      res += depth ? aiwn_depth_hline_fast(body + off, depth + off, xR - xL + 1, (uint64_t)z0, (uint64_t)dz, s0, s1, is_xor, prob_dither, prob16)
                   : aiwn_solid_hline_fast(body + off, xR - xL + 1, s0, s1, is_xor, prob_dither, prob16);
    }
    return res;
  }

  int64_t dx_ac = ((cx - ax) << 32) / dy_total;
  int64_t dz_ac = depth ? (((cz - az) << 32) / dy_total) : 0;
  int64_t x_ac = (int64_t)((uint64_t)ax << 32);
  int64_t z_ac = (int64_t)((uint64_t)az << 32);

#define AIWN_TRI_SCANLINE(Y, X1, X2, Z1, Z2) do {                              \
    int64_t xl_ = (X1) >> 32, xr_ = (X2) >> 32;                                \
    int64_t zl_ = (Z1), zr_ = (Z2);                                            \
    if (xr_ < xl_) { int64_t t_; t_=xl_;xl_=xr_;xr_=t_; t_=zl_;zl_=zr_;zr_=t_; }\
    if (xr_ >= 0 && xl_ < width) {                                             \
      int64_t dz_ = dz_dx;                                                     \
      int64_t zs_ = zl_;                                                       \
      if (xl_ < 0) { zs_ += (-xl_) * dz_; xl_ = 0; }                           \
      if (xr_ >= width) xr_ = width - 1;                                       \
      int64_t off_ = (Y) * w_int + xl_;                                        \
      uint8_t s0_ = c0, s1_ = (dither || prob_dither) ? c1 : c0;               \
      if (dither && !prob_dither && ((xl_ ^ (Y)) & 1)) { s0_ = c1; s1_ = c0; } \
      res += depth ? aiwn_depth_hline_fast(body + off_, depth + off_,          \
                                           xr_ - xl_ + 1, (uint64_t)zs_,       \
                                           (uint64_t)dz_, s0_, s1_, is_xor,    \
                                           prob_dither, prob16)                \
                   : aiwn_solid_hline_fast(body + off_, xr_ - xl_ + 1,         \
                                           s0_, s1_, is_xor,                   \
                                           prob_dither, prob16);               \
    }                                                                          \
  } while (0)

  int64_t dy1 = by - ay;
  if (dy1 > 0) {
    int64_t dx_ab = ((bx - ax) << 32) / dy1;
    int64_t dz_ab = depth ? (((bz - az) << 32) / dy1) : 0;
    int64_t x_ab = x_ac, z_ab = z_ac;
    int64_t y_start = ay, y_end = by;
    if (y_start < 0) {
      int64_t skip = -y_start;
      if (skip > dy1) skip = dy1;
      y_start += skip;
      x_ac += dx_ac * skip; z_ac += dz_ac * skip;
      x_ab += dx_ab * skip; z_ab += dz_ab * skip;
    }
    if (y_end > height) y_end = height;
    for (int64_t y = y_start; y < y_end; y++) {
      AIWN_TRI_SCANLINE(y, x_ac, x_ab, z_ac, z_ab);
      x_ac += dx_ac; z_ac += dz_ac;
      x_ab += dx_ab; z_ab += dz_ab;
    }
    if (y_end < by) {
      int64_t rem = by - y_end;
      x_ac += dx_ac * rem; z_ac += dz_ac * rem;
    }
  }

  int64_t dy2 = cy - by;
  if (dy2 > 0) {
    int64_t dx_bc = ((cx - bx) << 32) / dy2;
    int64_t dz_bc = depth ? (((cz - bz) << 32) / dy2) : 0;
    int64_t x_bc = (int64_t)((uint64_t)bx << 32);
    int64_t z_bc = (int64_t)((uint64_t)bz << 32);
    int64_t y_start = by, y_end = cy;
    if (y_start < 0) {
      int64_t skip = -y_start;
      if (skip > dy2) return res;
      y_start += skip;
      x_ac += dx_ac * skip; z_ac += dz_ac * skip;
      x_bc += dx_bc * skip; z_bc += dz_bc * skip;
    }
    if (y_end >= height) y_end = height - 1;
    for (int64_t y = y_start; y <= y_end; y++) {
      AIWN_TRI_SCANLINE(y, x_ac, x_bc, z_ac, z_bc);
      x_ac += dx_ac; z_ac += dz_ac;
      x_bc += dx_bc; z_bc += dz_bc;
    }
  } else if (by >= 0 && by < height) {
    int64_t x_b = (int64_t)((uint64_t)bx << 32);
    int64_t z_b = (int64_t)((uint64_t)bz << 32);
    AIWN_TRI_SCANLINE(by, x_ac, x_b, z_ac, z_b);
  }
#undef AIWN_TRI_SCANLINE
  return res;
}

int64_t GrFillTri0Fast(uint8_t *body, int32_t *depth, uint64_t dims_color,
                       const int32_t *p1, const int32_t *p2, const int32_t *p4) {
  if (!body || !p1 || !p2 || !p4) return 0;
  int64_t w_int   = (int64_t)(dims_color & 0x7ffu);
  int64_t width   = (int64_t)((dims_color >> 11) & 0x7ffu);
  int64_t height  = (int64_t)((dims_color >> 22) & 0x7ffu);
  uint8_t c0      = (uint8_t)((dims_color >> 33) & 0xffu);
  uint8_t c1      = (uint8_t)((dims_color >> 41) & 0xffu);
  int dither      = (int)((dims_color >> 49) & 1u);
  int is_xor      = (int)((dims_color >> 50) & 1u);
  int prob_dither = (int)((dims_color >> 51) & 1u);
  uint32_t p12    = (uint32_t)((dims_color >> 52) & 0xfffu);
  uint32_t prob16 = (p12 << 4) | (p12 >> 8);
  if (width <= 0 || height <= 0 || w_int < width) return 0;
  return aiwn_fill_tri0_core(body, depth, w_int, width, height, c0, c1,
                             dither, is_xor, prob_dither, prob16, p1, p2, p4);
}

/* Fused whole-mesh lighting + 16-wide SIMD rasterizer for Gr3Mesh:
 * Eliminates all per-triangle HolyC DCLighting + GrFillTri0 call overhead across all arches.
 * dims_tri: bits 0..11=w_int, 12..23=width, 24..35=height, 36..63=tri_cnt.
 * ls points to dc->ls (CD3I32 {int32_t x,y,z}). */
int64_t Gr3MeshFast(uint8_t *body, int32_t *depth, uint64_t dims_tri,
                    const int32_t *verts, const int32_t *tris, const int32_t *ls) {
  if (!body || !verts || !tris || !ls) return 0;
  int64_t w_int   = (int64_t)(dims_tri & 0xfffu);
  int64_t width   = (int64_t)((dims_tri >> 12) & 0xfffu);
  int64_t height  = (int64_t)((dims_tri >> 24) & 0xfffu);
  int64_t tri_cnt = (int64_t)(dims_tri >> 36);
  if (width <= 0 || height <= 0 || w_int < width || tri_cnt <= 0) return 0;
  int64_t lsx = ls[0], lsy = ls[1], lsz = ls[2];
  int64_t res = 0;
  for (int64_t ti = 0; ti < tri_cnt; ti++) {
    uint32_t col_rop = (uint32_t)tris[ti * 4 + 0];
    const int32_t *p1 = verts + (size_t)tris[ti * 4 + 1] * 3u;
    const int32_t *p2 = verts + (size_t)tris[ti * 4 + 2] * 3u;
    const int32_t *p3 = verts + (size_t)tris[ti * 4 + 3] * 3u;
    /* Exact DCLighting (Src/GrDC.HC:56): */
    int64_t v1x = (int64_t)p1[0] - p2[0], v1y = (int64_t)p1[1] - p2[1], v1z = (int64_t)p1[2] - p2[2];
    int64_t v2x = (int64_t)p3[0] - p2[0], v2y = (int64_t)p3[1] - p2[1], v2z = (int64_t)p3[2] - p2[2];
    float vnx = (float)(v1y * v2z - v1z * v2y);
    float vny = (float)(v1z * v2x - v1x * v2z);
    float vnz = (float)(v1x * v2y - v1y * v2x);
    float n2 = vnx * vnx + vny * vny + vnz * vnz;
    int64_t lum = 0;
    if (n2 > 0.0f) {
      float inv_d = 65536.0f / sqrtf(n2);
      int64_t nx = (int64_t)(vnx * inv_d);
      int64_t ny = (int64_t)(vny * inv_d);
      int64_t nz = (int64_t)(vnz * inv_d);
      lum = (nx * lsx + ny * lsy + nz * lsz) >> 16;
    }
    uint32_t rop = (col_rop >> 8) & 0xffu;
    uint32_t base_c = col_rop & 0xffu;
    if (rop & 0x20u /* ROPBF_TWO_SIDED */) {
      lum = (lum >= 0) ? (lum << 1) : ((-lum) << 1);
    } else {
      lum += 65536;
    }
    if (rop & 0x10u /* ROPBF_HALF_RANGE_COLOR */) {
      lum >>= 1;
      if (base_c >= 8u) { base_c -= 8u; lum += 65536; }
    }
    uint8_t c0, c1;
    uint32_t prob16;
    if (lum < 65536) {
      c0 = 0u; /* BLACK */
      c1 = (uint8_t)base_c;
      prob16 = lum <= 0 ? 0u : (uint32_t)lum;
    } else {
      c0 = (uint8_t)base_c;
      c1 = (uint8_t)(base_c ^ 8u);
      int64_t rem = lum - 65536;
      prob16 = rem >= 65535 ? 65535u : (uint32_t)rem;
    }
    res += aiwn_fill_tri0_core(body, depth, w_int, width, height, c0, c1,
                               0, 0, 1, prob16, p1, p2, p3);
  }
  return res;
}

/* Fused 80x60 text layer (GrUpdateTextBG + GrUpdateTextFG) in 1 C/SIMD pass:
 * Eliminates 4,800 HolyC GrRopEquU8NoClipping calls & 38,400 table loads/frame.
 * On IBM z17 (arch15 MI4), uses 1-insn BDEPG (0xB96D) to expand 8 glyph bits into
 * 8 byte-masks with ZERO lookup table memory traffic! */
static inline uint64_t aiwn_expand_8bits_mask(uint8_t bits) {
  uint64_t mask;
#if defined(__s390x__) && defined(__ARCH__) && __ARCH__ >= 15
  /* IBM z17 MI4 BDEPG (0xB96D) + LRVG byte-swap for big-endian pixel order! */
  uint64_t dep = 0, pat = UINT64_C(0x0101010101010101);
  __asm__(".insn rrf,0xb96d0000,%[o],%[v],%[m],0"
          : [o] "=d"(dep) : [v] "d"((uint64_t)bits), [m] "d"(pat));
  mask = __builtin_bswap64((dep << 8) - dep);
#elif defined(__BMI2__) && defined(__x86_64__)
  uint64_t dep = __builtin_ia32_pdep_di((uint64_t)bits, UINT64_C(0x0101010101010101));
  mask = (dep << 8) - dep;
#else
  uint64_t x = (uint64_t)bits;
  x = (x | (x << 28)) & UINT64_C(0x0000000f0000000f);
  x = (x | (x << 14)) & UINT64_C(0x0003000300030003);
  x = (x | (x << 7))  & UINT64_C(0x0101010101010101);
  mask = (x << 8) - x;
#  if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  mask = __builtin_bswap64(mask);
#  endif
#endif
  return mask;
}

void GrUpdateTextLayerFast(uint8_t *body, int64_t w_int, const uint32_t *text_base,
                           const uint64_t *font, const uint64_t *to_8_colors,
                           uint64_t flags_cols_rows) {
  if (!body || !text_base || !font || !to_8_colors) return;
  int64_t num_cols = (int64_t)(flags_cols_rows & 0xffffu);
  int64_t num_rows = (int64_t)((flags_cols_rows >> 16) & 0xffffu);
  int blink_flag   = (int)((flags_cols_rows >> 32) & 1u);
  uint8_t *dst_end = body + w_int * (num_rows * 8) - 7 * w_int - 8;
  int has_shifted = 0;
  for (int64_t row = 0; row < num_rows; row++) {
    const uint32_t *srow = text_base + row * num_cols;
    uint8_t *drow = body + row * 8 * w_int;
    for (int64_t col = 0; col < num_cols; col++) {
      uint32_t cur = srow[col];
      uint32_t attr = (cur >> 8) & 0xffu;
      if (cur & 0x70000000u) { /* ATTRF_SEL | ATTRF_INVERT | ATTRF_BLINK */
        if (cur & 0x40000000u) attr ^= 0xffu;
        if (cur & 0x20000000u) attr = ((attr << 4) | (attr >> 4)) & 0xffu;
        if ((cur & 0x10000000u) && blink_flag) attr = ((attr << 4) | (attr >> 4)) & 0xffu;
      }
      uint64_t bg = to_8_colors[attr >> 4];
      uint8_t *cell = drow + col * 8;
      if (UNLIKELY((cur >> 16) & 0x3ffu)) {
        has_shifted = 1;
        for (int y = 0; y < 8; y++) memcpy(cell + y * w_int, &bg, 8);
        continue;
      }
      uint64_t fg = to_8_colors[attr & 15u];
      uint64_t glyph = font[cur & 0xffu];
      if (cur & 0x80000000u) glyph |= UINT64_C(0xff00000000000000); /* ATTRF_UNDERLINE */
      if (glyph == 0u) {
        for (int y = 0; y < 8; y++) memcpy(cell + y * w_int, &bg, 8);
      } else {
        for (int y = 0; y < 8; y++) {
          uint64_t mask = aiwn_expand_8bits_mask((uint8_t)(glyph >> (y * 8)));
          uint64_t px8 = (bg & ~mask) | (fg & mask);
          memcpy(cell + y * w_int, &px8, 8);
        }
      }
    }
  }
  if (UNLIKELY(has_shifted)) {
    for (int64_t row = 0; row < num_rows; row++) {
      const uint32_t *srow = text_base + row * num_cols;
      uint8_t *drow = body + row * 8 * w_int;
      for (int64_t col = 0; col < num_cols; col++) {
        uint32_t cur = srow[col];
        int64_t sh = (int64_t)((cur >> 16) & 0x3ffu);
        if (!sh) continue;
        int64_t sx = sh & 0x1f; if (sx & 0x10) sx |= ~0x1f;
        int64_t sy = sh >> 5;   if (sy & 0x10) sy |= ~0x1f;
        uint8_t *cell = drow + col * 8 + sy * w_int + sx;
        if (cell < body || cell >= dst_end) continue;
        uint32_t attr = (cur >> 8) & 0xffu;
        if (cur & 0x70000000u) {
          if (cur & 0x40000000u) attr ^= 0xffu;
          if (cur & 0x20000000u) attr = ((attr << 4) | (attr >> 4)) & 0xffu;
          if ((cur & 0x10000000u) && blink_flag) attr = ((attr << 4) | (attr >> 4)) & 0xffu;
        }
        uint64_t fg = to_8_colors[attr & 15u];
        uint64_t glyph = font[cur & 0xffu];
        if (cur & 0x80000000u) glyph |= UINT64_C(0xff00000000000000);
        for (int y = 0; y < 8; y++) {
          uint64_t mask = aiwn_expand_8bits_mask((uint8_t)(glyph >> (y * 8)));
          uint64_t cur8; memcpy(&cur8, cell + y * w_int, 8);
          cur8 = (cur8 & ~mask) | (fg & mask);
          memcpy(cell + y * w_int, &cur8, 8);
        }
      }
    }
  }
}

int64_t GrDepthVLineSpan(uint8_t *dst, int32_t *depth, int64_t count,
                         int64_t z, int64_t dz, uint64_t stride_color_flags) {
  if (count <= 0 || !dst || !depth) return 0;
  uint64_t uz = (uint64_t)z, udz = (uint64_t)dz;
  uint8_t b0 = (uint8_t)(stride_color_flags & 0xffu);
  uint8_t b1 = (uint8_t)((stride_color_flags >> 8) & 0xffu);
  int64_t is_xor = (int64_t)((stride_color_flags >> 16) & 1u);
  int64_t stride = (int64_t)((int64_t)stride_color_flags >> 24);
  uint8_t cur_c = b0, cxor = (uint8_t)(b0 ^ b1);
  int64_t res = 0;
  if (udz == 0u) {
    int32_t d = (int32_t)(uz >> 32);
    if (d < 0) return 0;
    if (!is_xor) {
      for (int64_t i = 0; i < count; i++) {
        if (d <= *depth) { *depth = d; *dst = cur_c; res++; }
        dst += stride; depth += stride; cur_c ^= cxor;
      }
    } else {
      for (int64_t i = 0; i < count; i++) {
        if (d <= *depth) { *depth = d; *dst ^= cur_c; res++; }
        dst += stride; depth += stride; cur_c ^= cxor;
      }
    }
    return res;
  }
  if (!is_xor) {
    for (int64_t i = 0; i < count; i++) {
      int32_t d = (int32_t)(uz >> 32);
      if (d >= 0 && d <= *depth) { *depth = d; *dst = cur_c; res++; }
      dst += stride; depth += stride; uz += udz; cur_c ^= cxor;
    }
  } else {
    for (int64_t i = 0; i < count; i++) {
      int32_t d = (int32_t)(uz >> 32);
      if (d >= 0 && d <= *depth) { *depth = d; *dst ^= cur_c; res++; }
      dst += stride; depth += stride; uz += udz; cur_c ^= cxor;
    }
  }
  return res;
}

/* Hardware-accelerated StrFirstOcc & StrUtil:
 * - On IBM Z (s390x): uses native TR (0xDC, 256B/insn in-place 256-byte LUT)
 *   for TO_UPPER / TO_LOWER / SAFE_DOLLAR and page-safe EXRL+TRT (0xDD,
 *   256B/insn 256-byte LUT scan) for StrFirstOcc & SUF_REM_LEADING.
 * - On x86-64 / AArch64 / RV64 / WASM: uses SIMD strchr/strpbrk, zero-copy
 *   fast paths for TO_UPPER/TO_LOWER/REM_TRAILING, and single-pass fused loop. */
static inline int aiwn_str_is_ws(uint8_t c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0x1fu;
}

#if defined(__s390x__)
static const uint8_t *aiwn_z_trt_scan(const uint8_t *cur,
                                      const uint8_t tbl[256],
                                      uint8_t *hit_out) {
  for (;;) {
    size_t rem_page = 4096u - ((uintptr_t)cur & 4095u);
    size_t chunk = rem_page < 256u ? rem_page : 256u;
    register uint64_t r1 __asm__("1") = 0;
    register uint64_t r2 __asm__("2") = 0;
    int cc = 0;
    __asm__ __volatile__(
      "exrl %[lm1], 1f\n\t"
      "ipm %[cc]\n\tsrl %[cc], 28\n\t"
      "j 2f\n\t"
      "1: trt 0(1, %[s]), 0(%[t])\n\t"
      "2:"
      : "+d"(r1), "+d"(r2), [cc] "=&d"(cc)
      : [lm1] "d"(chunk - 1u), [s] "a"(cur), [t] "a"(tbl)
      : "cc", "memory");
    if (cc != 0) {
      *hit_out = (uint8_t)(r2 & 0xffu);
      return (const uint8_t *)(uintptr_t)r1;
    }
    cur += chunk;
  }
}

static void aiwn_z_tr_inplace(uint8_t *s, size_t len, const uint8_t tbl[256]) {
  while (len >= 256u) {
    __asm__ __volatile__("tr 0(256, %[s]), 0(%[t])"
                         : : [s] "a"(s), [t] "a"(tbl) : "memory");
    s += 256u;
    len -= 256u;
  }
  if (len > 0u) {
    __asm__ __volatile__(
      "exrl %[lm1], 1f\n\tj 2f\n\t1: tr 0(1, %[s]), 0(%[t])\n\t2:"
      : : [lm1] "d"(len - 1u), [s] "a"(s), [t] "a"(tbl) : "memory");
  }
}
#endif

uint8_t *AiwnStrFirstOcc(const uint8_t *src, const uint8_t *marker) {
  if (!src || !marker || !marker[0]) return NULL;
  if (!marker[1])
    return (uint8_t *)strchr((const char *)src, (int)marker[0]);
#if defined(__s390x__)
  uint8_t tbl[256];
  memset(tbl, 0, sizeof tbl);
  tbl[0] = 1u;
  for (const uint8_t *m = marker; *m; m++) tbl[*m] = 2u;
  uint8_t hit = 0;
  const uint8_t *pos = aiwn_z_trt_scan(src, tbl, &hit);
  return (hit == 2u) ? (uint8_t *)pos : NULL;
#else
  return (uint8_t *)strpbrk((const char *)src, (const char *)marker);
#endif
}

uint8_t *AiwnStrUtil(uint8_t *s, int64_t flags) {
  if (!s) return NULL;
  const uint64_t f = (uint64_t)flags;
  enum {
    F_REM_CTRL   = 0x001u,
    F_REM_LEAD   = 0x002u,
    F_REM_TRAIL  = 0x004u,
    F_REM_SPACES = 0x008u,
    F_SINGLE_SP  = 0x010u,
    F_TO_UPPER   = 0x020u,
    F_TO_LOWER   = 0x040u,
    F_S2T        = 0x080u,
    F_SAFE_DOL   = 0x400u,
  };
  /* Zero-copy in-place fast path when no filtering/shifting flags are active. */
  if (!(f & (F_REM_CTRL | F_REM_LEAD | F_REM_SPACES | F_SINGLE_SP | F_S2T))) {
    size_t len = strlen((const char *)s);
    if ((f & F_REM_TRAIL) && len > 0u) {
      uint8_t *dst = s + len;
      while (dst != s && (!*dst || aiwn_str_is_ws(*dst))) *dst-- = 0;
      len = (size_t)(dst - s) + (*dst ? 1u : 0u);
    }
    if (f & (F_TO_UPPER | F_TO_LOWER | F_SAFE_DOL)) {
#if defined(__s390x__)
      static uint8_t tr_up[256], tr_lo[256], tr_sd[256];
      static int tr_init;
      if (!tr_init) {
        for (unsigned c = 0; c < 256u; c++) {
          tr_up[c] = (c >= 'a' && c <= 'z') ? (uint8_t)(c - 32u) : (uint8_t)c;
          tr_lo[c] = (c >= 'A' && c <= 'Z') ? (uint8_t)(c + 32u) : (uint8_t)c;
          tr_sd[c] = (c >= 31u && c != '$' && c != 127u) ? (uint8_t)c : (uint8_t)'.';
        }
        tr_init = 1;
      }
      if ((f & (F_TO_UPPER | F_TO_LOWER | F_SAFE_DOL)) == F_TO_UPPER) {
        aiwn_z_tr_inplace(s, len, tr_up);
        return s;
      }
      if ((f & (F_TO_UPPER | F_TO_LOWER | F_SAFE_DOL)) == F_TO_LOWER) {
        aiwn_z_tr_inplace(s, len, tr_lo);
        return s;
      }
      if ((f & (F_TO_UPPER | F_TO_LOWER | F_SAFE_DOL)) == F_SAFE_DOL) {
        aiwn_z_tr_inplace(s, len, tr_sd);
        return s;
      }
#endif
      if (f & F_TO_UPPER) {
        for (size_t i = 0; i < len; i++) {
          uint8_t c = s[i];
          if ((unsigned)(c - 'a') < 26u) s[i] = (uint8_t)(c - 32u);
        }
      }
      if (f & F_TO_LOWER) {
        for (size_t i = 0; i < len; i++) {
          uint8_t c = s[i];
          if ((unsigned)(c - 'A') < 26u) s[i] = (uint8_t)(c + 32u);
        }
      }
      if (f & F_SAFE_DOL) {
        for (size_t i = 0; i < len; i++) {
          uint8_t c = s[i];
          if (c < 31u || c == '$' || c == 127u) s[i] = '.';
        }
      }
    }
    return s;
  }

  /* General single-pass fused filter + transform. */
  const uint8_t *src = s;
  if (f & F_REM_LEAD) {
#if defined(__s390x__)
    static uint8_t trt_nonws[256];
    static int trt_init;
    if (!trt_init) {
      for (unsigned c = 0; c < 256u; c++)
        trt_nonws[c] = aiwn_str_is_ws((uint8_t)c) ? 0u : 1u;
      trt_init = 1;
    }
    uint8_t hit = 0;
    src = aiwn_z_trt_scan(src, trt_nonws, &hit);
#else
    while (aiwn_str_is_ws(*src)) src++;
#endif
  }
  uint8_t *dst = s;
  const int rem_sp = (f & F_REM_SPACES) != 0;
  const int sgl_sp = (f & F_SINGLE_SP) != 0;
  const int rem_ct = (f & F_REM_CTRL) != 0;
  const int do_up  = (f & F_TO_UPPER) != 0;
  const int do_lo  = (f & F_TO_LOWER) != 0;
  const int do_sd  = (f & F_SAFE_DOL) != 0;
  const int do_xform = do_up | do_lo | do_sd;
  uint8_t ch;
  while ((ch = *src++) != 0) {
    if (aiwn_str_is_ws(ch)) {
      if (!rem_sp) {
        if (sgl_sp) {
          *dst++ = ' ';
          while ((ch = *src++) != 0 && aiwn_str_is_ws(ch)) {}
          src--;
        } else {
          *dst++ = ch;
        }
      }
    } else if (!rem_ct || ch >= 0x1fu) {
      if (do_xform) {
        if (do_up && (unsigned)(ch - 'a') < 26u) ch = (uint8_t)(ch - 32u);
        if (do_lo && (unsigned)(ch - 'A') < 26u) ch = (uint8_t)(ch + 32u);
        if (do_sd && (ch < 31u || ch == '$' || ch == 127u)) ch = '.';
      }
      *dst++ = ch;
    }
  }
  *dst = 0;
  if (f & F_REM_TRAIL) {
    while (dst != s && (!*dst || aiwn_str_is_ws(*dst))) *dst-- = 0;
  }
  if (do_sd && !(rem_sp) && (f & (F_SINGLE_SP | F_REM_LEAD | F_REM_CTRL | F_REM_TRAIL))) {
    /* Ensure whitespace bytes kept as '\t'/'\n'/'\r' (< 31) become '.' under SUF_SAFE_DOLLAR. */
    for (uint8_t *p = s; *p; p++)
      if (*p < 31u || *p == '$' || *p == 127u) *p = '.';
  }
  if ((f & F_S2T) && *s) {
    const uint8_t *sp = s;
    uint8_t *dp = s;
    int64_t col = 0;
    for (;;) {
      const uint8_t *sp2 = sp;
      while (*sp2 == ' ') sp2++;
      int64_t scnt = (int64_t)(sp2 - sp);
      while (col + scnt >= 8) {
        int64_t sc2 = 8 - col;
        *dp++ = (sc2 == 1) ? (uint8_t)' ' : (uint8_t)'\t';
        scnt -= sc2;
        col = 0;
      }
      if (*sp2 == '\t') {
        if (scnt == 1 && col == 7) *dp++ = ' ';
        *dp++ = '\t';
        col = 0;
      } else {
        while (scnt-- > 0) {
          *dp++ = ' ';
          if (++col == 8) col = 0;
        }
        if (*sp2) {
          *dp++ = *sp2;
          if (++col == 8) col = 0;
        } else {
          break;
        }
      }
      sp = sp2 + 1;
    }
    *dp = 0;
  }
  return s;
}

#if defined(__linux__) && defined(__GLIBC__) && defined(__has_include)
#  if __has_include(<sys/rseq.h>)
#    include <sys/rseq.h>
#    define AIWN_HAVE_RSEQ 1
#  endif
#endif

#if defined(AIWN_HAVE_RSEQ)
static inline struct rseq *aiwn_rseq_ptr(void) {
  if (__rseq_size < 32u) return NULL;
#  if defined(__x86_64__)
  char *tp;
  __asm__("movq %%fs:0, %0" : "=r"(tp));
#  elif defined(__e2k__)
  char *tp;
  __asm__("addd 0, %%g13, %0" : "=r"(tp));
#  else
  char *tp = (char *)__builtin_thread_pointer();
#  endif
  return (struct rseq *)(tp + __rseq_offset);
}
void *RseqArea(void) { return (void *)aiwn_rseq_ptr(); }
int64_t RseqCpuId(void) {
  struct rseq *r = aiwn_rseq_ptr();
  if (!r) return -1;
  int32_t id = (int32_t)__atomic_load_n(&r->cpu_id, __ATOMIC_RELAXED);
  return id >= 0 ? (int64_t)id : -1;
}
int64_t RseqNodeId(void) {
  struct rseq *r = aiwn_rseq_ptr();
  if (!r || __rseq_size < 32u) return -1;
  uint32_t v = 0;
  memcpy(&v, (const char *)r + 24, sizeof v);
  return (int64_t)v;
}
int64_t RseqMmCid(void) {
  struct rseq *r = aiwn_rseq_ptr();
  if (!r || __rseq_size < 32u) return -1;
  uint32_t v = 0;
  memcpy(&v, (const char *)r + 28, sizeof v);
  return (int64_t)v;
}
#else
void *RseqArea(void) { return NULL; }
int64_t RseqCpuId(void) { return -1; }
int64_t RseqNodeId(void) { return -1; }
int64_t RseqMmCid(void) { return -1; }
#endif
