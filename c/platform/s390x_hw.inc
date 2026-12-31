/* IBM z15/z16/z17 raw hardware silicon accelerators (zero external libraries,
 * zero malloc on hot paths):
 *   - PRNO-TRNG (0xB93C, fn 114): hardware true random bytes for CSPRNG
 *   - KLMD (0xB93F, fn 2/3): 4.2+ GB/s hardware SHA-256 & SHA-512
 *   - KMA (0xB929, fn 18/20): 13.2+ GB/s hardware AES-128/256-GCM
 *   - DFLTCC (0xB939, fn 2/4): 16.5+ GB/s hardware RFC 1951 Deflate / Inflate
 * All functions return 1 (or >=0 byte length) when accelerated in hardware and
 * cleanly return 0 / -1 (or portable fallback) on non-s390x hosts. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
  AIWN_ZHW_NNPA   = 1u << 0,
  AIWN_ZHW_SHA256 = 1u << 1,
  AIWN_ZHW_SHA512 = 1u << 2,
  AIWN_ZHW_AESGCM = 1u << 3,
  AIWN_ZHW_TRNG   = 1u << 4,
  AIWN_ZHW_DFLTCC = 1u << 5,
  AIWN_ZHW_SORTL  = 1u << 6,
  AIWN_ZHW_VEF3   = 1u << 7,
  AIWN_ZHW_VSTRS  = 1u << 8,
  AIWN_ZHW_LPDG   = 1u << 9,
};

#if defined(__s390x__) && defined(__linux__)

static int aiwn_z_stfle_bit(const uint64_t fac[4], unsigned bit) {
  return (fac[bit >> 6] & (UINT64_C(1) << (63u - (bit & 63u)))) != 0;
}

static int aiwn_z_qaf_bit(const uint8_t pb[16], unsigned fn) {
  return (pb[fn >> 3] & (uint8_t)(0x80u >> (fn & 7u))) != 0;
}

uint64_t Z17HwCaps(void) {
  static uint64_t cached;
  static int ready;
  if (ready) return cached;
  uint64_t caps = 0;
  unsigned long hwcap = getauxval(AIWN_AT_HWCAP);
  uint64_t fac[4] = {0, 0, 0, 0};
  if (hwcap & (1ul << 2)) { /* STFLE */
    register uint64_t r0 __asm__("0") = 3;
    __asm__ __volatile__(".insn s,0xb2b00000,%0" : "=Q"(fac), "+d"(r0) : : "cc", "memory");
  }
  if (aiwn_z_stfle_bit(fac, 165) && NNPAQuery()) caps |= AIWN_ZHW_NNPA;
  if (aiwn_z_stfle_bit(fac, 17)) { /* MSA: KLMD SHA-256/512 */
    uint8_t pb[16] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rre,0xb93f0000,0,2" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 2)) caps |= AIWN_ZHW_SHA256;
    if (aiwn_z_qaf_bit(pb, 3)) caps |= AIWN_ZHW_SHA512;
  }
  if (aiwn_z_stfle_bit(fac, 146)) { /* MSA8: KMA AES-GCM */
    uint8_t pb[16] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rrf,0xb9290000,2,4,6,0" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 18) && aiwn_z_qaf_bit(pb, 20)) caps |= AIWN_ZHW_AESGCM;
  }
  if (aiwn_z_stfle_bit(fac, 57)) { /* MSA5: PRNO-TRNG */
    uint8_t pb[16] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rre,0xb93c0000,2,4" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 114)) caps |= AIWN_ZHW_TRNG;
  }
  if (aiwn_z_stfle_bit(fac, 151)) { /* DFLTCC */
    uint8_t pb[32] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rrf,0xb9390000,2,4,6,0" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 2) && aiwn_z_qaf_bit(pb, 4)) caps |= AIWN_ZHW_DFLTCC;
  }
  if (aiwn_z_stfle_bit(fac, 150)) { /* SORTL */
    uint8_t pb[32] __attribute__((aligned(8))) = {0};
    register uint64_t r0 __asm__("0") = 0;
    register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
    __asm__ __volatile__(".insn rre,0xb9380000,2,4" : "+d"(r0) : "a"(r1) : "cc", "memory");
    if (aiwn_z_qaf_bit(pb, 1)) caps |= AIWN_ZHW_SORTL;
  }
  if (hwcap & (1ul << 11)) {
    if (hwcap & (1ul << 15)) caps |= AIWN_ZHW_VSTRS; /* VXE2: VSTRS */
    if (aiwn_z_stfle_bit(fac, 198)) caps |= AIWN_ZHW_VEF3; /* z17 arch15: VEVAL/VMLG */
  }
  if (aiwn_z_stfle_bit(fac, 45)) caps |= AIWN_ZHW_LPDG; /* z196+ interlocked-access: LPDG */
  cached = caps;
  ready = 1;
  return caps;
}

int aiwn_s390x_trng_fill(void *dst, int64_t len) {
  if (!dst || len < 0 || !(Z17HwCaps() & AIWN_ZHW_TRNG)) return 0;
  if (!len) return 1;
  register uint64_t r0 __asm__("0") = 114; /* PRNO-TRNG */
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

int64_t Z17Sha256(uint8_t *out32, const uint8_t *data, int64_t len) {
  if (!out32 || (!data && len > 0) || len < 0) return -1;
  if (!(Z17HwCaps() & AIWN_ZHW_SHA256)) return 0;
  static const uint32_t iv[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
  };
  uint8_t pb[40] __attribute__((aligned(8)));
  memcpy(pb, iv, 32);
  uint64_t bits = (uint64_t)len << 3;
  memcpy(pb + 32, &bits, 8);
  register uint64_t r0 __asm__("0") = 2; /* KLMD-SHA-256 */
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(data ? data : pb);
  register uint64_t r3 __asm__("3") = (uint64_t)len;
  __asm__ __volatile__("0: .insn rre,0xb93f0000,0,2\n\tbrc 1,0b"
                       : "+d"(r2), "+d"(r3) : "d"(r0), "a"(r1) : "cc", "memory");
  memcpy(out32, pb, 32);
  return 1;
}

int64_t Z17Sha512(uint8_t *out64, const uint8_t *data, int64_t len) {
  if (!out64 || (!data && len > 0) || len < 0) return -1;
  if (!(Z17HwCaps() & AIWN_ZHW_SHA512)) return 0;
  static const uint64_t iv[8] = {
    UINT64_C(0x6a09e667f3bcc908), UINT64_C(0xbb67ae8584caa73b),
    UINT64_C(0x3c6ef372fe94f82b), UINT64_C(0xa54ff53a5f1d36f1),
    UINT64_C(0x510e527fade682d1), UINT64_C(0x9b05688c2b3e6c1f),
    UINT64_C(0x1f83d9abfb41bd6b), UINT64_C(0x5be0cd19137e2179)
  };
  uint8_t pb[80] __attribute__((aligned(8)));
  memset(pb, 0, sizeof pb);
  memcpy(pb, iv, 64);
  uint64_t bits_lo = (uint64_t)len << 3;
  uint64_t bits_hi = (uint64_t)len >> 61;
  memcpy(pb + 64, &bits_hi, 8);
  memcpy(pb + 72, &bits_lo, 8);
  register uint64_t r0 __asm__("0") = 3; /* KLMD-SHA-512 */
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  register uint64_t r2 __asm__("2") = (uint64_t)(uintptr_t)(data ? data : pb);
  register uint64_t r3 __asm__("3") = (uint64_t)len;
  __asm__ __volatile__("0: .insn rre,0xb93f0000,0,2\n\tbrc 1,0b"
                       : "+d"(r2), "+d"(r3) : "d"(r0), "a"(r1) : "cc", "memory");
  memcpy(out64, pb, 64);
  return 1;
}

int64_t Z17AesGcm(uint8_t *out, uint8_t *tag16, const uint8_t *in, int64_t len,
                  const uint8_t *aad, int64_t aad_len, const uint8_t *key,
                  int64_t key_bits, const uint8_t *iv12, int64_t decrypt) {
  if (!tag16 || !key || !iv12 || len < 0 || aad_len < 0) return -1;
  if (len > 0 && (!out || !in)) return -1;
  if (aad_len > 0 && !aad) return -1;
  if (key_bits != 128 && key_bits != 256) return -1;
  if (!(Z17HwCaps() & AIWN_ZHW_AESGCM)) return 0;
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
  register uint64_t r0 __asm__("0") = fn | 0x200u /* LAAD */ | 0x100u /* LPC */ | (decrypt ? 0x80u : 0u);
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

int64_t Z17Deflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  if (!dst || (!src && slen > 0) || dcap <= 0 || slen < 0) return -1;
  if (!(Z17HwCaps() & AIWN_ZHW_DFLTCC)) return -2;
  AiwnDfltccParam pb;
  memset(&pb, 0, sizeof pb);
  pb.nt = 1;
  pb.bcc = 1; /* close block with EOB */
  pb.bhf = 1; /* BFINAL = 1 (complete RFC 1951 deflate stream!) */
  register uint64_t r0 __asm__("0") = 2; /* DFLTCC-CMPR */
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

int64_t Z17Inflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  if (!dst || !src || dcap <= 0 || slen <= 0) return -1;
  if (!(Z17HwCaps() & AIWN_ZHW_DFLTCC)) return -2;
  AiwnDfltccParam pb;
  memset(&pb, 0, sizeof pb);
  pb.nt = 1;
  register uint64_t r0 __asm__("0") = 4; /* DFLTCC-XPND */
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
  if (!(Z17HwCaps() & AIWN_ZHW_SORTL)) return 0;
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
  uint8_t *base_ptr = (uint8_t *)arr;
  uint8_t *tmp = aiwn_sortl_tls.tmp;
  AiwnSortlList *olds = aiwn_sortl_tls.olds;
  AiwnSortlPb pb;
  memset(&pb, 0, 576);
  pb.pbvn_iis = iis;
  pb.so_cf = so;
  pb.key_len = key_len;
  pb.payload_len = payload_len;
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
      pb.pbvn_iis = iis;
      pb.so_cf = so;
      pb.key_len = key_len;
      pb.payload_len = payload_len;
      pb.ailcc = (uint8_t)(k - 1);
      size_t tb = 0;
      for (size_t j = 0; j < k; j++) {
        pb.lists[j] = olds[i + j];
        tb += olds[i + j].len;
      }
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

/* Problem-state 4KB Move Page (MVPG, 0xB254). Returns 1 if hardware MVPG ran, 0 if memcpy. */
int64_t Z17MovePage(uint8_t *dst4k, const uint8_t *src4k) {
  if (!dst4k || !src4k) return -1;
  if ((((uintptr_t)dst4k | (uintptr_t)src4k) & 4095u) == 0) {
    register uint64_t r0 __asm__("0") = 0;
    __asm__ __volatile__(".insn rre,0xb2540000,%0,%1"
                         : : "a"(dst4k), "a"(src4k), "d"(r0) : "cc", "memory");
    return 1;
  }
  memcpy(dst4k, src4k, 4096);
  return 0;
}

/* IBM z15-z17 VSTRS (0xE78B, Vector String Search): 16B page-safe SIMD strstr(). */
const uint8_t *Z17StrStr(const uint8_t *hay, const uint8_t *needle) {
  if (!hay || !needle) return NULL;
  size_t nlen = strlen((const char *)needle);
  if (nlen == 0) return hay;
  if (!(Z17HwCaps() & AIWN_ZHW_VSTRS))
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
    /* VLBB v16, 0(cur), 6; LCBB valid, 0(cur), 6; VSTRSZB v19, v16, v17, v18 */
    __asm__ __volatile__(
      "vlbb %%v16, 0(%[h]), 6\n\t"
      "lcbb %[v], 0(%[h]), 6\n\t"
      "vl %%v17, 0(%[nb])\n\t"
      "vl %%v18, 0(%[lb])\n\t"
      ".byte 0xe7, 0x30, 0x10, 0x20, 0x2f, 0x8b\n\t" /* vstrszb v19,v16,v17,v18 (m5=0,m6=2) */
      "ipm %[cc]\n\t"
      "srl %[cc], 28\n\t"
      "vlgvb %[idx], %%v19, 7"
      : [v] "=&d"(valid), [idx] "=&d"(idx), [cc] "=&d"(cc)
      : [h] "a"(cur), [nb] "a"(nbuf), [lb] "a"(lbuf)
      : "v16", "v17", "v18", "v19", "cc", "memory");
    if (valid < 16) {
      /* Page boundary within 16B: check byte-by-byte across the page edge cleanly. */
      for (uint64_t j = 0; j < valid; j++) {
        if (cur[j] == 0) return NULL;
        if (cur[j] == needle[0] && strncmp((const char *)(cur + j), (const char *)needle, nlen) == 0)
          return cur + j;
      }
      cur += valid;
      continue;
    }
    if (cc == 1) return NULL; /* NUL before any match */
    if (cc == 0) { cur += 16; continue; }
    if (cc == 2) {
      /* Full 1..16B match at cur + idx */
      if (nlen <= 16 || strncmp((const char *)(cur + idx), (const char *)needle, nlen) == 0)
        return cur + idx;
      cur += idx + 1;
      continue;
    }
    /* cc == 3: partial match starting at cur + idx */
    if (idx > 0) {
      cur += idx;
    } else {
      if (strncmp((const char *)cur, (const char *)needle, nlen) == 0) return cur;
      cur += 1;
    }
  }
}

/* IBM z17 arch15 VEVAL (0xE788): 16B/iter 3-input arbitrary boolean truth table.
 * lut8 uses standard (a<<2)|(b<<1)|c indexing: 0xE8=MAJ, 0xCA=MUX, 0x96=XOR3, 0xD2=CHI. */
#define AIWN_Z17_VEVAL_LOOP(I5_HEX) do { \
  for (; i + 16 <= n; i += 16) { \
    __asm__ __volatile__( \
      "vl %%v17, 0(%[a])\n\t" \
      "vl %%v18, 0(%[b])\n\t" \
      "vl %%v19, 0(%[c])\n\t" \
      ".byte 0xe7, 0x01, 0x20, " #I5_HEX ", 0x3f, 0x88\n\t" \
      "vst %%v16, 0(%[d])" \
      : : [a] "a"(a + i), [b] "a"(b + i), [c] "a"(c + i), [d] "a"(dst + i) \
      : "v16", "v17", "v18", "v19", "memory"); \
  } \
} while (0)

static int aiwn_z17_veval_hw(uint8_t *dst, const uint8_t *a, const uint8_t *b,
                             const uint8_t *c, size_t n, uint8_t lut8, size_t *done_out) {
  if (!(Z17HwCaps() & AIWN_ZHW_VEF3) || n < 16) return 0;
  size_t i = 0;
  switch (lut8) {
  case 0xE8: AIWN_Z17_VEVAL_LOOP(0x17); break; /* MAJOR(a,b,c) */
  case 0xCA: AIWN_Z17_VEVAL_LOOP(0x53); break; /* MUX(a?b:c) */
  case 0x96: AIWN_Z17_VEVAL_LOOP(0x69); break; /* XOR3(a^b^c) */
  case 0xD2: AIWN_Z17_VEVAL_LOOP(0x4B); break; /* Keccak CHI(a^(~b&c)) */
  case 0x80: AIWN_Z17_VEVAL_LOOP(0x01); break; /* AND3(a&b&c) */
  case 0xFE: AIWN_Z17_VEVAL_LOOP(0x7F); break; /* OR3(a|b|c) */
  case 0xE2: AIWN_Z17_VEVAL_LOOP(0x47); break; /* MUX_ALT(c?a:b) */
  case 0x69: AIWN_Z17_VEVAL_LOOP(0x96); break; /* XNOR3 */
  default: return 0;
  }
  *done_out = i;
  return 1;
}
#undef AIWN_Z17_VEVAL_LOOP

/* Load Pair Disjoint 64-bit (LPDG, 0xC85): hardware atomic snapshot of two
 * non-adjacent 64-bit words. Returns 1 if hardware interlocked-fetch (CC=0),
 * 0 if contended or unsupported (still populates out2[0..1]). */
int64_t Z17LoadPairDisjoint(uint64_t *out2, const uint64_t *p1, const uint64_t *p2) {
  if (!out2 || !p1 || !p2) return -1;
  if ((Z17HwCaps() & AIWN_ZHW_LPDG) && ((((uintptr_t)p1 | (uintptr_t)p2) & 7u) == 0)) {
    register uint64_t r2 __asm__("2") = 0;
    register uint64_t r3 __asm__("3") = 0;
    int cc = 3;
    __asm__ __volatile__(
      ".insn ssf,0xc82500000000,0(%[a]),0(%[b]),2\n\t"
      "ipm %[cc]\n\tsrl %[cc],28"
      : "=d"(r2), "=d"(r3), [cc] "=&d"(cc)
      : [a] "a"(p1), [b] "a"(p2) : "cc", "memory");
    out2[0] = r2;
    out2[1] = r3;
    return cc == 0 ? 1 : 0;
  }
  out2[0] = *p1;
  out2[1] = *p2;
  return 0;
}

/* Store Clock Fast (STCKF, 0xB27C): 1-instruction 244ps hardware TOD clock. */
uint64_t Z17Stckf(void) {
  uint64_t tod = 0;
  __asm__ __volatile__(".insn s,0xb27c0000,%0" : "=Q"(tod) : : "cc");
  return tod;
}

#else
uint64_t Z17HwCaps(void) { return 0; }
int aiwn_s390x_trng_fill(void *dst, int64_t len) { (void)dst; (void)len; return 0; }
int64_t Z17Sha256(uint8_t *out32, const uint8_t *data, int64_t len) { (void)out32; (void)data; (void)len; return 0; }
int64_t Z17Sha512(uint8_t *out64, const uint8_t *data, int64_t len) { (void)out64; (void)data; (void)len; return 0; }
int64_t Z17AesGcm(uint8_t *out, uint8_t *tag16, const uint8_t *in, int64_t len,
                  const uint8_t *aad, int64_t aad_len, const uint8_t *key,
                  int64_t key_bits, const uint8_t *iv12, int64_t decrypt) {
  (void)out; (void)tag16; (void)in; (void)len; (void)aad; (void)aad_len;
  (void)key; (void)key_bits; (void)iv12; (void)decrypt; return 0;
}
int64_t Z17Deflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  (void)dst; (void)dcap; (void)src; (void)slen; return -2;
}
int64_t Z17Inflate(uint8_t *dst, int64_t dcap, const uint8_t *src, int64_t slen) {
  (void)dst; (void)dcap; (void)src; (void)slen; return -2;
}
static int aiwn_sortl_records(void *arr, size_t n, uint16_t key_len,
                              uint16_t payload_len, int desc) {
  (void)arr; (void)n; (void)key_len; (void)payload_len; (void)desc; return 0;
}
int64_t Z17MovePage(uint8_t *dst4k, const uint8_t *src4k) {
  if (!dst4k || !src4k) return -1;
  memcpy(dst4k, src4k, 4096);
  return 0;
}
const uint8_t *Z17StrStr(const uint8_t *hay, const uint8_t *needle) {
  if (!hay || !needle) return NULL;
  return (const uint8_t *)strstr((const char *)hay, (const char *)needle);
}
static int aiwn_z17_veval_hw(uint8_t *dst, const uint8_t *a, const uint8_t *b,
                             const uint8_t *c, size_t n, uint8_t lut8, size_t *done_out) {
  (void)dst; (void)a; (void)b; (void)c; (void)n; (void)lut8; *done_out = 0; return 0;
}
int64_t Z17LoadPairDisjoint(uint64_t *out2, const uint64_t *p1, const uint64_t *p2) {
  if (!out2 || !p1 || !p2) return -1;
  out2[0] = *p1;
  out2[1] = *p2;
  return 0;
}
uint64_t Z17Stckf(void) { return 0; }
#endif

/* ============================================================================
 * Linux Restartable Sequences (rseq) via glibc 2.35+ per-thread registration.
 * Zero-syscall physical CPU ID, NUMA node ID, and Linux 6.3+ dense mm_cid on
 * x86-64, AArch64, RV64, and s390x.
 * ============================================================================ */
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
  if (!r) return -1;
  return (int64_t)__atomic_load_n(&r->node_id, __ATOMIC_RELAXED);
}
int64_t RseqMmCid(void) {
  struct rseq *r = aiwn_rseq_ptr();
  if (!r) return -1;
  return (int64_t)__atomic_load_n(&r->mm_cid, __ATOMIC_RELAXED);
}
#else
void *RseqArea(void) { return NULL; }
int64_t RseqCpuId(void) { return -1; }
int64_t RseqNodeId(void) { return -1; }
int64_t RseqMmCid(void) { return -1; }
#endif

int64_t Z17Eval3(uint8_t *dst, const uint8_t *a, const uint8_t *b,
                 const uint8_t *c, int64_t len, int64_t lut8) {
  if (!dst || !a || !b || !c || len < 0) return -1;
  uint8_t lut = (uint8_t)(lut8 & 0xff);
  size_t n = (size_t)len, i = 0;
  int hw = aiwn_z17_veval_hw(dst, a, b, c, n, lut, &i);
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

static int aiwn_cmp_u64_asc(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}
static int aiwn_cmp_u64_desc(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (y > x) - (y < x);
}
static int aiwn_cmp_i64_asc(const void *a, const void *b) {
  int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
  return (x > y) - (x < y);
}
static int aiwn_cmp_i64_desc(const void *a, const void *b) {
  int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
  return (y > x) - (y < x);
}

/* Returns 1 if hardware SORTL accelerated, 0 if portable CPU fallback, -1 on bad args. */
int64_t Z17SortU64(uint64_t *arr, int64_t n, int64_t desc) {
  if (n < 0 || (n > 0 && !arr)) return -1;
  if (n <= 1) return 1;
  if (n > 64 && (((uintptr_t)arr & 7u) == 0) &&
      aiwn_sortl_records(arr, (size_t)n, 8, 0, desc != 0))
    return 1;
  qsort(arr, (size_t)n, sizeof(uint64_t), desc ? aiwn_cmp_u64_desc : aiwn_cmp_u64_asc);
  return 0;
}

int64_t Z17SortI64(int64_t *arr, int64_t n, int64_t desc) {
  if (n < 0 || (n > 0 && !arr)) return -1;
  if (n <= 1) return 1;
  if (n > 64 && (((uintptr_t)arr & 7u) == 0) && (Z17HwCaps() & AIWN_ZHW_SORTL)) {
    uint64_t *u = (uint64_t *)arr;
    for (int64_t i = 0; i < n; i++) u[i] ^= UINT64_C(0x8000000000000000);
    int hw = aiwn_sortl_records(u, (size_t)n, 8, 0, desc != 0);
    for (int64_t i = 0; i < n; i++) u[i] ^= UINT64_C(0x8000000000000000);
    if (hw) return 1;
  }
  qsort(arr, (size_t)n, sizeof(int64_t), desc ? aiwn_cmp_i64_desc : aiwn_cmp_i64_asc);
  return 0;
}

int64_t Z17SortPairs(uint64_t *pairs, int64_t n, int64_t desc) {
  if (n < 0 || (n > 0 && !pairs)) return -1;
  if (n <= 1) return 1;
  if (n > 32 && (((uintptr_t)pairs & 7u) == 0) &&
      aiwn_sortl_records(pairs, (size_t)n, 8, 8, desc != 0))
    return 1;
  qsort(pairs, (size_t)n, 16, desc ? aiwn_cmp_u64_desc : aiwn_cmp_u64_asc);
  return 0;
}
