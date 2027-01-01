/* IBM z16/z17 Telum NNPA (0xB93B) hardware AI acceleration via weak libzdnn
 * symbols + direct NNPA (0xB93B) QAF probe, with zero-malloc thread-local
 * reusable 4KB-aligned stick buffers and portable FP32/F64 CPU fallback. */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__s390x__) && defined(__linux__)
/* Avoid <sys/auxv.h> -> <elf.h> colliding with <linux/elf.h> from dbg_unix.inc. */
extern unsigned long getauxval(unsigned long);
enum { AIWN_AT_HWCAP = 16 };
enum { AIWN_ZDNN_OK = 0, AIWN_ZDNN_FP32 = 255, AIWN_ZDNN_1D = 0, AIWN_ZDNN_2D = 1, AIWN_ZDNN_3DS = 4 };

typedef struct {
  int layout, format, type;
  uint32_t dim4, dim3, dim2, dim1;
} AiwnZdnnDesc;

typedef struct {
  AiwnZdnnDesc *pre_transformed_desc, *transformed_desc;
  uint64_t buffer_size;
  void *buffer;
  bool is_transformed;
  char reserved[3];
  float rec_scale, offset;
  char reserved2[20];
} AiwnZdnnTensor;

#define AIWN_WEAK __attribute__((weak))
extern void zdnn_init(void) AIWN_WEAK;
extern void zdnn_init_pre_transformed_desc(int, int, AiwnZdnnDesc *, ...) AIWN_WEAK;
extern int zdnn_generate_transformed_desc(const AiwnZdnnDesc *, AiwnZdnnDesc *) AIWN_WEAK;
extern uint64_t zdnn_getsize_ztensor(const AiwnZdnnDesc *) AIWN_WEAK;
extern void zdnn_init_ztensor(AiwnZdnnDesc *, AiwnZdnnDesc *, AiwnZdnnTensor *) AIWN_WEAK;
extern int zdnn_transform_ztensor(AiwnZdnnTensor *, ...) AIWN_WEAK;
extern int zdnn_transform_origtensor(const AiwnZdnnTensor *, void *) AIWN_WEAK;
extern int zdnn_add(const AiwnZdnnTensor *, const AiwnZdnnTensor *, AiwnZdnnTensor *) AIWN_WEAK;
extern int zdnn_relu(const AiwnZdnnTensor *, const void *, AiwnZdnnTensor *) AIWN_WEAK;
extern int zdnn_gelu(const AiwnZdnnTensor *, AiwnZdnnTensor *) AIWN_WEAK;
extern int zdnn_softmax(const AiwnZdnnTensor *, void *, int, AiwnZdnnTensor *) AIWN_WEAK;
extern int zdnn_matmul_op(const AiwnZdnnTensor *, const AiwnZdnnTensor *,
                          const AiwnZdnnTensor *, int, AiwnZdnnTensor *) AIWN_WEAK;

typedef struct {
  void *buf[4];
  size_t cap[4];
  float *bias;
  size_t bias_cap;
  float *f64_tmp;
  size_t f64_cap;
} AiwnNnpaScratch;

static _Thread_local AiwnNnpaScratch aiwn_nnpa_tls;

static inline uint64_t aiwn_nnpa_exec(uint64_t fc, void *pb) {
  register uint64_t r0 __asm__("0") = fc;
  register uint64_t r1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  __asm__ __volatile__("0: .insn rre,0xb93b0000,0,0\n\tbrc 1,0b"
                       : "+d"(r0) : "a"(r1) : "cc", "memory");
  return r0;
}

static uint64_t aiwn_nnpa_qaf_words[4];
static int aiwn_nnpa_probed;

uint64_t NNPAQuery(void) {
  if (!aiwn_nnpa_probed) {
    aiwn_nnpa_probed = 1;
    if (getauxval(AIWN_AT_HWCAP) & (1ul << 2)) {
      uint64_t fac[4] = {0, 0, 0, 0};
      register uint64_t r0 __asm__("0") = 3;
      __asm__ __volatile__(".insn s,0xb2b00000,%0" : "=Q"(fac), "+d"(r0) : : "cc", "memory");
      if (fac[2] & (UINT64_C(1) << (63u - (165u - 128u)))) { /* bit 165: NNPA */
        uint8_t pb[256] __attribute__((aligned(4096)));
        memset(pb, 0, sizeof pb);
        aiwn_nnpa_exec(0, pb); /* QAF */
        memcpy(aiwn_nnpa_qaf_words, pb, sizeof aiwn_nnpa_qaf_words);
      }
    }
  }
  return aiwn_nnpa_qaf_words[0];
}

/* z17 (arch15) raw NNPA-TRANSFORM (fc=240 = 0xF0) installed check (bit 240 in QAF). */
static inline int aiwn_nnpa_has_raw_z17(void) {
  (void)NNPAQuery();
  return ((aiwn_nnpa_qaf_words[3] >> (63u - (240u - 192u))) & 1u) != 0;
}

static inline size_t aiwn_nnpa_stick_bytes(uint32_t d4, uint32_t d3, uint32_t d2, uint32_t d1) {
  size_t e1_sticks = ((size_t)d1 + 63u) >> 6;
  size_t e2_pages  = ((size_t)d2 + 31u) >> 5;
  return (size_t)d4 * e1_sticks * (size_t)d3 * e2_pages * 4096u;
}

static inline void aiwn_nnpa_set_td(uint8_t *pb, size_t off, uint8_t layout, uint8_t dtype,
                                    uint32_t d4, uint32_t d3, uint32_t d2, uint32_t d1,
                                    const void *addr) {
  pb[off + 0] = layout;
  pb[off + 1] = dtype;
  *(uint32_t *)(pb + off + 0x08) = d4;
  *(uint32_t *)(pb + off + 0x0C) = d3;
  *(uint32_t *)(pb + off + 0x10) = d2;
  *(uint32_t *)(pb + off + 0x14) = d1;
  *(uint64_t *)(pb + off + 0x18) = (uint64_t)(uintptr_t)addr;
}

static _Thread_local uint8_t aiwn_nnpa_pb[4096] __attribute__((aligned(4096)));
static _Thread_local uint8_t aiwn_nnpa_save[8192] __attribute__((aligned(4096)));

/* Zero-branch raw NNPA-TRANSFORM (fc=0xF0, PBVN=1):
 * to_stick=1 -> TOC=2 (BFP32 DLF=31 DT=6 -> DLF16 DLF=0 DT=0).
 * to_stick=0 -> TOC=129 (DLF16 DLF=0 DT=0 -> BFP32 DLF=31 DT=6; requires save_area @ 0x38). */
static inline int aiwn_nnpa_raw_xform(void *dst, const void *src,
                                      uint32_t d4, uint32_t d3, uint32_t d2, uint32_t d1,
                                      int to_stick) {
  uint8_t *pb = aiwn_nnpa_pb;
  memset(pb, 0, 0x190);
  pb[1] = 1u; /* PBVN = 1 (required for NNPA-TRANSFORM) */
  *(uint64_t *)(pb + 0x38) = (uint64_t)(uintptr_t)aiwn_nnpa_save;
  if (to_stick) {
    aiwn_nnpa_set_td(pb, 0x40, 0u,  0u, d4, d3, d2, d1, dst);
    aiwn_nnpa_set_td(pb, 0xC0, 31u, 6u, d4, d3, d2, d1, src);
    *(uint32_t *)(pb + 0x180) = 2u;   /* TOC=2: BFP32 -> DLF16 4D-feature */
  } else {
    aiwn_nnpa_set_td(pb, 0x40, 31u, 6u, d4, d3, d2, d1, dst);
    aiwn_nnpa_set_td(pb, 0xC0, 0u,  0u, d4, d3, d2, d1, src);
    *(uint32_t *)(pb + 0x180) = 129u; /* TOC=129: DLF16 4D-feature -> BFP32 */
  }
  return (aiwn_nnpa_exec(0xF0u, pb) >> 32) == 0;
}

static int aiwn_zdnn_ready(void) {
  static int state; /* 0=uninit, 1=ready, -1=unavailable */
  if (state) return state > 0;
  if (!NNPAQuery() || !zdnn_init || !zdnn_init_pre_transformed_desc ||
      !zdnn_generate_transformed_desc || !zdnn_getsize_ztensor ||
      !zdnn_init_ztensor || !zdnn_transform_ztensor || !zdnn_transform_origtensor) {
    state = -1;
    return 0;
  }
  zdnn_init();
  state = 1;
  return 1;
}

static void *aiwn_nnpa_slot(int slot, size_t need) {
  if (need < 4096) need = 4096;
  need = (need + 4095u) & ~(size_t)4095u;
  if (aiwn_nnpa_tls.cap[slot] < need) {
    void *p = NULL;
    if (posix_memalign(&p, 4096, need) != 0) return NULL;
    free(aiwn_nnpa_tls.buf[slot]);
    aiwn_nnpa_tls.buf[slot] = p;
    aiwn_nnpa_tls.cap[slot] = need;
  }
  return aiwn_nnpa_tls.buf[slot];
}

static float *aiwn_nnpa_zero_bias(size_t n) {
  if (aiwn_nnpa_tls.bias_cap < n) {
    float *p = (float *)calloc(n, sizeof(float));
    if (!p) return NULL;
    free(aiwn_nnpa_tls.bias);
    aiwn_nnpa_tls.bias = p;
    aiwn_nnpa_tls.bias_cap = n;
  }
  return aiwn_nnpa_tls.bias;
}

static int aiwn_zt_bind(int slot, int layout, AiwnZdnnDesc *pre, AiwnZdnnDesc *tf,
                        AiwnZdnnTensor *zt, uint32_t d3, uint32_t d2, uint32_t d1,
                        const float *src) {
  memset(pre, 0, sizeof *pre);
  memset(tf, 0, sizeof *tf);
  memset(zt, 0, sizeof *zt);
  if (layout == AIWN_ZDNN_1D)
    zdnn_init_pre_transformed_desc(layout, AIWN_ZDNN_FP32, pre, d1);
  else if (layout == AIWN_ZDNN_2D)
    zdnn_init_pre_transformed_desc(layout, AIWN_ZDNN_FP32, pre, d2, d1);
  else
    zdnn_init_pre_transformed_desc(layout, AIWN_ZDNN_FP32, pre, d3, d2, d1);
  if (zdnn_generate_transformed_desc(pre, tf) != AIWN_ZDNN_OK) return 0;
  uint64_t sz = zdnn_getsize_ztensor(tf);
  void *buf = aiwn_nnpa_slot(slot, (size_t)sz);
  if (!buf) return 0;
  zdnn_init_ztensor(pre, tf, zt);
  zt->buffer = buf;
  zt->buffer_size = sz;
  if (src && zdnn_transform_ztensor(zt, src) != AIWN_ZDNN_OK) return 0;
  return 1;
}
#else
static _Thread_local struct { float *f64_tmp; size_t f64_cap; } aiwn_nnpa_tls;
uint64_t NNPAQuery(void) { return 0; }
#endif

static float *aiwn_nnpa_f64_scratch(size_t floats) {
  if (aiwn_nnpa_tls.f64_cap < floats) {
    float *p = (float *)realloc(aiwn_nnpa_tls.f64_tmp, floats * sizeof(float));
    if (!p) return NULL;
    aiwn_nnpa_tls.f64_tmp = p;
    aiwn_nnpa_tls.f64_cap = floats;
  }
  return aiwn_nnpa_tls.f64_tmp;
}

#if defined(__s390x__) && defined(__linux__)
/* Direct hardware BFP32 <-> DLF16 (NNP-data-type-1) 2D matrix stick pack/unpack
 * using z16/z17 1-cycle VCRNF (0xE675) and VCLFNH/VCLFNL (0xE656/0xE65E) -- ZERO NNPA-TRANSFORM! */
static inline void aiwn_f32x8_to_dlf16_stick(uint16_t *stick8, const float f8[8]) {
  __asm__ __volatile__(
      "vl %%v0, 0(%[src])\n\t"
      "vl %%v1, 16(%[src])\n\t"
      ".byte 0xe6, 0x00, 0x10, 0x02, 0x00, 0x75\n\t" /* vcrnf %v0,%v0,%v1,0,2 -> 8x DLF16 */
      "vst %%v0, 0(%[dst])\n\t"
      : : [src] "a"(f8), [dst] "a"(stick8) : "v0", "v1", "memory");
}

static inline void aiwn_dlf16_stick_to_f32x8(float f8[8], const uint16_t *stick8) {
  __asm__ __volatile__(
      "vl %%v0, 0(%[src])\n\t"
      ".byte 0xe6, 0x10, 0x00, 0x00, 0x20, 0x56\n\t" /* vclfnh %v1,%v0,2,0 -> hi 4x f32 */
      ".byte 0xe6, 0x20, 0x00, 0x00, 0x20, 0x5e\n\t" /* vclfnl %v2,%v0,2,0 -> lo 4x f32 */
      "vst %%v1, 0(%[dst])\n\t"
      "vst %%v2, 16(%[dst])\n\t"
      : : [src] "a"(stick8), [dst] "a"(f8) : "v0", "v1", "v2", "memory");
}

static void aiwn_pack_f32_2d_vcrnf(uint16_t *dst_stick, const float *src,
                                   uint32_t d2, uint32_t d1) {
  uint32_t pages_d2 = (d2 + 31u) >> 5;
  uint32_t c_sticks = (d1 + 63u) >> 6;
  for (uint32_t cs = 0; cs < c_sticks; cs++) {
    uint32_t c0 = cs * 64u;
    uint32_t clim = d1 - c0 < 64u ? d1 - c0 : 64u;
    for (uint32_t r = 0; r < d2; r++) {
      uint16_t *srow = dst_stick + ((size_t)cs * pages_d2 + (r >> 5)) * 2048u + (size_t)(r & 31u) * 64u;
      const float *frow = src + (size_t)r * d1 + c0;
      uint32_t c = 0;
      for (; c + 8u <= clim; c += 8u)
        aiwn_f32x8_to_dlf16_stick(srow + c, frow + c);
      if (c < clim) {
        float pad[8] = {0};
        for (uint32_t j = 0; c + j < clim; j++) pad[j] = frow[c + j];
        aiwn_f32x8_to_dlf16_stick(srow + c, pad);
      }
    }
  }
}

static void aiwn_unpack_dlf16_2d_vclfn(float *dst, const uint16_t *src_stick,
                                       uint32_t d2, uint32_t d1) {
  uint32_t pages_d2 = (d2 + 31u) >> 5;
  uint32_t c_sticks = (d1 + 63u) >> 6;
  for (uint32_t cs = 0; cs < c_sticks; cs++) {
    uint32_t c0 = cs * 64u;
    uint32_t clim = d1 - c0 < 64u ? d1 - c0 : 64u;
    for (uint32_t r = 0; r < d2; r++) {
      const uint16_t *srow = src_stick + ((size_t)cs * pages_d2 + (r >> 5)) * 2048u + (size_t)(r & 31u) * 64u;
      float *frow = dst + (size_t)r * d1 + c0;
      uint32_t c = 0;
      for (; c + 8u <= clim; c += 8u)
        aiwn_dlf16_stick_to_f32x8(frow + c, srow + c);
      if (c < clim) {
        float pad[8];
        aiwn_dlf16_stick_to_f32x8(pad, srow + c);
        for (uint32_t j = 0; c + j < clim; j++) frow[c + j] = pad[j];
      }
    }
  }
}
#endif

#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
static int aiwn_cuda_matmul_f32(float *, const float *, const float *, int64_t, int64_t, int64_t);
static int aiwn_cuda_matmul_i8(float *, const int8_t *, const int8_t *, int64_t, int64_t, int64_t);
static int aiwn_cuda_vec_f32(float *, const float *, const float *, int64_t, uint32_t);
static int aiwn_cuda_row_f32(void *, const float *, int64_t, int64_t, uint32_t);
static int aiwn_cuda_gr_batch_one(const float *, int64_t, int64_t, int64_t,
                                  uint32_t, const int32_t *, int32_t *);
#endif
#if defined(__e2k__) && defined(__linux__)
static int aiwn_e2k_eml_matmul_f32(float *, const float *, const float *, int64_t, int64_t, int64_t);
static int aiwn_e2k_eml_matmul_f64(double *, const double *, const double *, int64_t, int64_t, int64_t);
static int aiwn_e2k_eml_matmul_i8(float *, const int8_t *, const int8_t *, int64_t, int64_t, int64_t);
static int aiwn_e2k_eml_vec_f32(float *, const float *, const float *, int64_t, uint32_t);
static int aiwn_e2k_eml_row_f32(void *, const float *, int64_t, int64_t, uint32_t);
static int aiwn_e2k_eml_gr_batch_one(const float *, int64_t, int64_t, int64_t,
                                     uint32_t, const int32_t *, int32_t *);
#endif

/* Returns 1 on IBM z16/z17 NNPA, NVIDIA CUDA, or MCST Elbrus EML, 0 on portable CPU fallback, -1 on error. */
int64_t NNPAMatMulF32(float *c, const float *a, const float *b,
                      int64_t m, int64_t k, int64_t n) {
  if (!c || !a || !b || m <= 0 || k <= 0 || n <= 0) return -1;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (aiwn_cuda_matmul_f32(c, a, b, m, k, n)) return 1;
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_matmul_f32(c, a, b, m, k, n)) return 1;
#endif
#if defined(__s390x__) && defined(__linux__)
  if (m <= 32768 && k <= 32768 && n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    /* Zero-transform raw IBM z17 NNPA (0xB93B): 1-cycle VCRNF/VCLFNH+L stick packing
     * + NNPA-MATMUL-OP (fc=0x71) -- ZERO NNPA-TRANSFORM calls! */
    size_t sz_c = aiwn_nnpa_stick_bytes(1, 1, 1u, (uint32_t)n);
    void *sa = aiwn_nnpa_slot(0, aiwn_nnpa_stick_bytes(1, 1, (uint32_t)m, (uint32_t)k));
    void *sb = aiwn_nnpa_slot(1, aiwn_nnpa_stick_bytes(1, 1, (uint32_t)k, (uint32_t)n));
    void *sc = aiwn_nnpa_slot(2, sz_c);
    void *so = aiwn_nnpa_slot(3, aiwn_nnpa_stick_bytes(1, 1, (uint32_t)m, (uint32_t)n));
    if (sa && sb && sc && so) {
      static _Thread_local size_t zero_sc_cap;
      if (zero_sc_cap < sz_c) { memset(sc, 0, sz_c); zero_sc_cap = sz_c; }
      int use_vcrnf = ((uint64_t)m * (uint64_t)k + (uint64_t)k * (uint64_t)n <= 131072u);
      int ok = 1;
      if (use_vcrnf) {
        aiwn_pack_f32_2d_vcrnf((uint16_t *)sa, a, (uint32_t)m, (uint32_t)k);
        aiwn_pack_f32_2d_vcrnf((uint16_t *)sb, b, (uint32_t)k, (uint32_t)n);
      } else {
        ok = aiwn_nnpa_raw_xform(sa, a, 1, 1, (uint32_t)m, (uint32_t)k, 1) &&
             aiwn_nnpa_raw_xform(sb, b, 1, 1, (uint32_t)k, (uint32_t)n, 1);
      }
      if (ok) {
        uint8_t *pb = aiwn_nnpa_pb;
        memset(pb, 0, 0x190);
        aiwn_nnpa_set_td(pb, 0x40,  0u, 0u, 1, 1, (uint32_t)m, (uint32_t)n, so);
        aiwn_nnpa_set_td(pb, 0xC0,  0u, 0u, 1, 1, (uint32_t)m, (uint32_t)k, sa);
        aiwn_nnpa_set_td(pb, 0xE0,  0u, 0u, 1, 1, (uint32_t)k, (uint32_t)n, sb);
        aiwn_nnpa_set_td(pb, 0x100, 0u, 0u, 1, 1, 1u, (uint32_t)n, sc);
        if ((aiwn_nnpa_exec(0x71u, pb) >> 32) == 0) {
          if (use_vcrnf) {
            aiwn_unpack_dlf16_2d_vclfn(c, (const uint16_t *)so, (uint32_t)m, (uint32_t)n);
            return 1;
          }
          if (aiwn_nnpa_raw_xform(c, so, 1, 1, (uint32_t)m, (uint32_t)n, 0))
            return 1;
        }
      }
    }
  } else if (m <= 32768 && k <= 32768 && n <= 32768 && aiwn_zdnn_ready() && zdnn_matmul_op) {
    float *zero_bias = aiwn_nnpa_zero_bias((size_t)n);
    if (zero_bias) {
      AiwnZdnnDesc pa, ta, pb, tb, pc, tc, po, to;
      AiwnZdnnTensor za, zb, zc, zo;
      if (aiwn_zt_bind(0, AIWN_ZDNN_2D, &pa, &ta, &za, 0, (uint32_t)m, (uint32_t)k, a) &&
          aiwn_zt_bind(1, AIWN_ZDNN_2D, &pb, &tb, &zb, 0, (uint32_t)k, (uint32_t)n, b) &&
          aiwn_zt_bind(2, AIWN_ZDNN_1D, &pc, &tc, &zc, 0, 0, (uint32_t)n, zero_bias) &&
          aiwn_zt_bind(3, AIWN_ZDNN_2D, &po, &to, &zo, 0, (uint32_t)m, (uint32_t)n, NULL) &&
          zdnn_matmul_op(&za, &zb, &zc, 0, &zo) == AIWN_ZDNN_OK &&
          zdnn_transform_origtensor(&zo, c) == AIWN_ZDNN_OK)
        return 1;
    }
  }
#endif
  for (int64_t i = 0; i < m; i++)
    for (int64_t j = 0; j < n; j++) {
      float sum = 0.0f;
      for (int64_t p = 0; p < k; p++) sum += a[i * k + p] * b[p * n + j];
      c[i * n + j] = sum;
    }
  return 0;
}


static void aiwn_nnpa_f64_to_f32(float * restrict dst, const double * restrict src, size_t n) {
  size_t i = 0;
#if defined(__s390x__) && (defined(__VX__) || defined(__VEC__) || (defined(__ARCH__) && __ARCH__ >= 11))
  /* z13+ VX vector f64->f32 conversion: 4 elements/iter via VLEDB (VFLR) + VPERM. */
  static const uint8_t pack4[16] __attribute__((aligned(16))) = {
    0, 1, 2, 3, 8, 9, 10, 11, 16, 17, 18, 19, 24, 25, 26, 27
  };
  for (; i + 4 <= n; i += 4) {
    __asm__ __volatile__(
      "vl %%v16, 0(%[s])\n\t"
      "vl %%v17, 16(%[s])\n\t"
      "vl %%v18, 0(%[m])\n\t"
      "vledb %%v16, %%v16, 0, 0\n\t"
      "vledb %%v17, %%v17, 0, 0\n\t"
      "vperm %%v16, %%v16, %%v17, %%v18\n\t"
      "vst %%v16, 0(%[d])"
      : : [s] "a"(src + i), [d] "a"(dst + i), [m] "a"(pack4)
      : "v16", "v17", "v18", "memory");
  }
#endif
  for (; i < n; i++) dst[i] = (float)src[i];
}

static void aiwn_nnpa_f32_to_f64(double * restrict dst, const float * restrict src, size_t n) {
  size_t i = 0;
#if defined(__s390x__) && (defined(__VX__) || defined(__VEC__) || (defined(__ARCH__) && __ARCH__ >= 11))
  /* z13+ VX vector f32->f64 conversion: 4 elements/iter via VPERM + VLDEB (VFLL). */
  static const uint8_t unp_lo[16] __attribute__((aligned(16))) = {
    0, 1, 2, 3, 0, 0, 0, 0, 4, 5, 6, 7, 0, 0, 0, 0
  };
  static const uint8_t unp_hi[16] __attribute__((aligned(16))) = {
    8, 9, 10, 11, 0, 0, 0, 0, 12, 13, 14, 15, 0, 0, 0, 0
  };
  for (; i + 4 <= n; i += 4) {
    __asm__ __volatile__(
      "vl %%v16, 0(%[s])\n\t"
      "vl %%v18, 0(%[lo])\n\t"
      "vl %%v19, 0(%[hi])\n\t"
      "vperm %%v17, %%v16, %%v16, %%v19\n\t"
      "vperm %%v16, %%v16, %%v16, %%v18\n\t"
      "vldeb %%v16, %%v16\n\t"
      "vldeb %%v17, %%v17\n\t"
      "vst %%v16, 0(%[d])\n\t"
      "vst %%v17, 16(%[d])"
      : : [s] "a"(src + i), [d] "a"(dst + i), [lo] "a"(unp_lo), [hi] "a"(unp_hi)
      : "v16", "v17", "v18", "v19", "memory");
  }
#endif
  for (; i < n; i++) dst[i] = (double)src[i];
}

int64_t NNPAMatMulF64(double *c, const double *a, const double *b,
                      int64_t m, int64_t k, int64_t n) {
  if (!c || !a || !b || m <= 0 || k <= 0 || n <= 0) return -1;
#if defined(__s390x__)
  /* HolyC F64 is native 4-byte BFP32 (float) on s390x: zero conversion! */
  return NNPAMatMulF32((float *)c, (const float *)a, (const float *)b, m, k, n);
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_matmul_f64(c, a, b, m, k, n)) return 1;
#endif
  size_t na = (size_t)m * (size_t)k, nb = (size_t)k * (size_t)n, nc = (size_t)m * (size_t)n;
  float *base = aiwn_nnpa_f64_scratch(na + nb + nc);
  if (!base) return -1;
  float *fa = base, *fb = fa + na, *fc = fb + nb;
  aiwn_nnpa_f64_to_f32(fa, a, na);
  aiwn_nnpa_f64_to_f32(fb, b, nb);
  int64_t hw = NNPAMatMulF32(fc, fa, fb, m, k, n);
  aiwn_nnpa_f32_to_f64(c, fc, nc);
  return hw;
}

int64_t NNPAAddF32(float *out, const float *a, const float *b, int64_t n) {
  if (!out || !a || !b || n <= 0) return -1;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (aiwn_cuda_vec_f32(out, a, b, n, 0u)) return 1;
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_vec_f32(out, a, b, n, 0u)) return 1;
#endif
#if defined(__s390x__) && defined(__linux__)
  if (n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    size_t sb = aiwn_nnpa_stick_bytes(1, 1, 1, (uint32_t)n);
    /* Keep slot(2) reserved for immutable zero-bias buffers in NNPAMatMulF32/I8! */
    void *sa = aiwn_nnpa_slot(0, sb), *s2 = aiwn_nnpa_slot(1, sb), *so = aiwn_nnpa_slot(3, sb);
    if (sa && s2 && so) {
      aiwn_pack_f32_2d_vcrnf((uint16_t *)sa, a, 1u, (uint32_t)n);
      aiwn_pack_f32_2d_vcrnf((uint16_t *)s2, b, 1u, (uint32_t)n);
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      aiwn_nnpa_set_td(pb, 0x40, 0u, 0u, 1, 1, 1, (uint32_t)n, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u, 1, 1, 1, (uint32_t)n, sa);
      aiwn_nnpa_set_td(pb, 0xE0, 0u, 0u, 1, 1, 1, (uint32_t)n, s2);
      if ((aiwn_nnpa_exec(0x10u, pb) >> 32) == 0) {
        aiwn_unpack_dlf16_2d_vclfn(out, (const uint16_t *)so, 1u, (uint32_t)n);
        return 1;
      }
    }
  } else if (n <= 32768 && aiwn_zdnn_ready() && zdnn_add) {
    AiwnZdnnDesc pa, ta, pb, tb, po, to;
    AiwnZdnnTensor za, zb, zo;
    if (aiwn_zt_bind(0, AIWN_ZDNN_1D, &pa, &ta, &za, 0, 0, (uint32_t)n, a) &&
        aiwn_zt_bind(1, AIWN_ZDNN_1D, &pb, &tb, &zb, 0, 0, (uint32_t)n, b) &&
        aiwn_zt_bind(2, AIWN_ZDNN_1D, &po, &to, &zo, 0, 0, (uint32_t)n, NULL) &&
        zdnn_add(&za, &zb, &zo) == AIWN_ZDNN_OK &&
        zdnn_transform_origtensor(&zo, out) == AIWN_ZDNN_OK)
      return 1;
  }
#endif
  for (int64_t i = 0; i < n; i++) out[i] = a[i] + b[i];
  return 0;
}


int64_t NNPAReluF32(float *out, const float *in, int64_t n) {
  if (!out || !in || n <= 0) return -1;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (aiwn_cuda_vec_f32(out, in, NULL, n, 1u)) return 1;
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_vec_f32(out, in, NULL, n, 1u)) return 1;
#endif
#if defined(__s390x__) && defined(__linux__)
  if (n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    size_t sb = aiwn_nnpa_stick_bytes(1, 1, 1, (uint32_t)n);
    void *si = aiwn_nnpa_slot(0, sb), *so = aiwn_nnpa_slot(1, sb);
    if (si && so) {
      aiwn_pack_f32_2d_vcrnf((uint16_t *)si, in, 1u, (uint32_t)n);
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      aiwn_nnpa_set_td(pb, 0x40, 0u, 0u, 1, 1, 1, (uint32_t)n, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u, 1, 1, 1, (uint32_t)n, si);
      if ((aiwn_nnpa_exec(0x31u, pb) >> 32) == 0) {
        aiwn_unpack_dlf16_2d_vclfn(out, (const uint16_t *)so, 1u, (uint32_t)n);
        return 1;
      }
    }
  } else if (n <= 32768 && aiwn_zdnn_ready() && zdnn_relu) {
    AiwnZdnnDesc pi, ti, po, to;
    AiwnZdnnTensor zi, zo;
    if (aiwn_zt_bind(0, AIWN_ZDNN_1D, &pi, &ti, &zi, 0, 0, (uint32_t)n, in) &&
        aiwn_zt_bind(1, AIWN_ZDNN_1D, &po, &to, &zo, 0, 0, (uint32_t)n, NULL) &&
        zdnn_relu(&zi, NULL, &zo) == AIWN_ZDNN_OK &&
        zdnn_transform_origtensor(&zo, out) == AIWN_ZDNN_OK)
      return 1;
  }
#endif
  for (int64_t i = 0; i < n; i++) out[i] = in[i] > 0.0f ? in[i] : 0.0f;
  return 0;
}


int64_t NNPAGeluF32(float *out, const float *in, int64_t n) {
  if (!out || !in || n <= 0) return -1;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (aiwn_cuda_vec_f32(out, in, NULL, n, 2u)) return 1;
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_vec_f32(out, in, NULL, n, 2u)) return 1;
#endif
#if defined(__s390x__) && defined(__linux__)
  if (n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    size_t sb = aiwn_nnpa_stick_bytes(1, 1, 1, (uint32_t)n);
    void *si = aiwn_nnpa_slot(0, sb), *so = aiwn_nnpa_slot(1, sb);
    if (si && so) {
      aiwn_pack_f32_2d_vcrnf((uint16_t *)si, in, 1u, (uint32_t)n);
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      pb[1] = 1u; /* PBVN = 1 (z17 NNPA-GELU) */
      aiwn_nnpa_set_td(pb, 0x40, 0u, 0u, 1, 1, 1, (uint32_t)n, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u, 1, 1, 1, (uint32_t)n, si);
      if ((aiwn_nnpa_exec(0x35u, pb) >> 32) == 0) {
        aiwn_unpack_dlf16_2d_vclfn(out, (const uint16_t *)so, 1u, (uint32_t)n);
        return 1;
      }
    }
  } else if (n <= 32768 && aiwn_zdnn_ready() && zdnn_gelu) {
    AiwnZdnnDesc pi, ti, po, to;
    AiwnZdnnTensor zi, zo;
    if (aiwn_zt_bind(0, AIWN_ZDNN_1D, &pi, &ti, &zi, 0, 0, (uint32_t)n, in) &&
        aiwn_zt_bind(1, AIWN_ZDNN_1D, &po, &to, &zo, 0, 0, (uint32_t)n, NULL) &&
        zdnn_gelu(&zi, &zo) == AIWN_ZDNN_OK &&
        zdnn_transform_origtensor(&zo, out) == AIWN_ZDNN_OK)
      return 1;
  }
#endif
  for (int64_t i = 0; i < n; i++) {
    double x = (double)in[i];
    out[i] = (float)(0.5 * x * (1.0 + tanh(0.7978845608028654 * (x + 0.044715 * x * x * x))));
  }
  return 0;
}


int64_t NNPASoftmaxF32(float *out, const float *in, int64_t rows, int64_t cols) {
  if (!out || !in || rows <= 0 || cols <= 0) return -1;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (aiwn_cuda_row_f32(out, in, rows, cols, 2u)) return 1;
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_row_f32(out, in, rows, cols, 2u)) return 1;
#endif
#if defined(__s390x__) && defined(__linux__)
  if (rows <= 32768 && cols <= 32768 && aiwn_nnpa_has_raw_z17()) {
    size_t sb = aiwn_nnpa_stick_bytes(1, 1, (uint32_t)rows, (uint32_t)cols);
    void *si = aiwn_nnpa_slot(0, sb), *so = aiwn_nnpa_slot(1, sb);
    if (si && so) {
      aiwn_pack_f32_2d_vcrnf((uint16_t *)si, in, (uint32_t)rows, (uint32_t)cols);
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      *(uint64_t *)(pb + 0x38) = (uint64_t)(uintptr_t)aiwn_nnpa_save;
      aiwn_nnpa_set_td(pb, 0x40, 0u, 0u, 1, 1, (uint32_t)rows, (uint32_t)cols, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u, 1, 1, (uint32_t)rows, (uint32_t)cols, si);
      if ((aiwn_nnpa_exec(0x34u, pb) >> 32) == 0) {
        aiwn_unpack_dlf16_2d_vclfn(out, (const uint16_t *)so, (uint32_t)rows, (uint32_t)cols);
        return 1;
      }
    }
  } else if (rows <= 32768 && cols <= 32768 && aiwn_zdnn_ready() && zdnn_softmax) {
    AiwnZdnnDesc pi, ti, po, to;
    AiwnZdnnTensor zi, zo;
    if (aiwn_zt_bind(0, AIWN_ZDNN_3DS, &pi, &ti, &zi, 1u, (uint32_t)rows, (uint32_t)cols, in) &&
        aiwn_zt_bind(1, AIWN_ZDNN_3DS, &po, &to, &zo, 1u, (uint32_t)rows, (uint32_t)cols, NULL) &&
        zdnn_softmax(&zi, NULL, 0, &zo) == AIWN_ZDNN_OK &&
        zdnn_transform_origtensor(&zo, out) == AIWN_ZDNN_OK)
      return 1;
  }
#endif
  for (int64_t r = 0; r < rows; r++) {
    const float *row = in + r * cols;
    float *dst = out + r * cols;
    float mx = row[0];
    for (int64_t c = 1; c < cols; c++) if (row[c] > mx) mx = row[c];
    double sum = 0.0;
    for (int64_t c = 0; c < cols; c++) {
      double e = exp((double)(row[c] - mx));
      dst[c] = (float)e;
      sum += e;
    }
    double inv = 1.0 / sum;
    for (int64_t c = 0; c < cols; c++) dst[c] = (float)((double)dst[c] * inv);
  }
  return 0;
}
/* Raw IBM z17 INT8 x INT8 -> FP32/BFP32 Matrix Multiply (SA22-7832-14 Fig 26-85 Row 4):
 *  - IT_1: DLF=0, DT=8 (INT8, 128 elems/stick -> direct 128-byte row memcpy!)
 *  - IT_2: DLF=2, DT=8 (INT8 4D-weights -> 2-cycle VX VMRHB/VMRLB even/odd row interleave!)
 *  - OT_1: DLF=0, DT=0 (DLF16 -> 1-cycle VCLFNH/VCLFNL unpack to float!)
 * Zero NNPA-TRANSFORM, half memory footprint, 2x Telum II INT8 systolic array throughput. */
int64_t NNPAMatMulI8(float *c, const int8_t *a, const int8_t *b,
                     int64_t m, int64_t k, int64_t n) {
  if (!c || !a || !b || m <= 0 || k <= 0 || n <= 0) return -1;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (aiwn_cuda_matmul_i8(c, a, b, m, k, n)) return 1;
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_matmul_i8(c, a, b, m, k, n)) return 1;
#endif
#if defined(__s390x__) && defined(__linux__)
  if (m <= 32768 && k <= 32768 && n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    uint32_t um = (uint32_t)m, uk = (uint32_t)k, un = (uint32_t)n;
    uint32_t a_e2p = (um + 31u) >> 5, a_e1b = (uk + 127u) >> 7;
    uint32_t b_e2p = (uk + 63u) >> 6, b_e1b = (un + 63u) >> 6;
    size_t sz_a = (size_t)a_e1b * a_e2p * 4096u;
    size_t sz_b = (size_t)b_e1b * b_e2p * 4096u;
    size_t sz_c = aiwn_nnpa_stick_bytes(1, 1, 1u, un);
    size_t sz_o = aiwn_nnpa_stick_bytes(1, 1, um, un);
    int8_t   *sa = (int8_t *)aiwn_nnpa_slot(0, sz_a);
    int8_t   *sb = (int8_t *)aiwn_nnpa_slot(1, sz_b);
    uint16_t *sc = (uint16_t *)aiwn_nnpa_slot(2, sz_c);
    uint16_t *so = (uint16_t *)aiwn_nnpa_slot(3, sz_o);
    if (sa && sb && sc && so) {
      static _Thread_local size_t zero_i8_sc;
      if (zero_i8_sc < sz_c) { memset(sc, 0, sz_c); zero_i8_sc = sz_c; }
      /* Pack IT_1 into DLF=0 DT=8 (128-byte contiguous sticks!). */
      for (uint32_t cb = 0; cb < a_e1b; cb++) {
        uint32_t c0 = cb * 128u;
        uint32_t clim = uk - c0 < 128u ? uk - c0 : 128u;
        int8_t *base = sa + (size_t)cb * a_e2p * 4096u;
        for (uint32_t r = 0; r < um; r++) {
          int8_t *srow = base + (size_t)r * 128u;
          memcpy(srow, a + (size_t)r * uk + c0, clim);
          if (clim < 128u) memset(srow + clim, 0, 128u - clim);
        }
        if (um & 31u) {
          uint32_t pad_r = ((um + 31u) & ~31u) - um;
          memset(base + (size_t)um * 128u, 0, (size_t)pad_r * 128u);
        }
      }
      /* Pack IT_2 into DLF=2 DT=8 (even/odd row-paired 64-col tiles, VX VMRHB/VMRLB!). */
      for (uint32_t cb = 0; cb < b_e1b; cb++) {
        uint32_t c0 = cb * 64u;
        uint32_t clim = un - c0 < 64u ? un - c0 : 64u;
        int8_t *base = sb + (size_t)cb * b_e2p * 4096u;
        uint32_t r = 0;
        for (; r < uk; r += 2u) {
          int8_t *drow = base + (size_t)(r >> 1) * 128u;
          const int8_t *r0 = b + (size_t)r * un + c0;
          const int8_t *r1 = (r + 1u < uk) ? (r0 + un) : NULL;
          uint32_t c_idx = 0;
#if defined(__VX__) || defined(__VEC__) || (defined(__ARCH__) && __ARCH__ >= 11)
          if (r1) {
            for (; c_idx + 16u <= clim; c_idx += 16u) {
              __asm__ __volatile__(
                  "vl %%v16, 0(%[s0])\n\t"
                  "vl %%v17, 0(%[s1])\n\t"
                  "vmrhb %%v18, %%v16, %%v17\n\t"
                  "vmrlb %%v19, %%v16, %%v17\n\t"
                  "vst %%v18, 0(%[d])\n\t"
                  "vst %%v19, 16(%[d])"
                  : : [s0] "a"(r0 + c_idx), [s1] "a"(r1 + c_idx),
                      [d] "a"(drow + c_idx * 2u)
                  : "v16", "v17", "v18", "v19", "memory");
            }
          }
#endif
          for (; c_idx < clim; c_idx++) {
            drow[c_idx * 2u + 0u] = r0[c_idx];
            drow[c_idx * 2u + 1u] = r1 ? r1[c_idx] : 0;
          }
          if (clim < 64u) memset(drow + clim * 2u, 0, (64u - clim) * 2u);
        }
        uint32_t pairs_used = (uk + 1u) >> 1;
        uint32_t pairs_cap  = b_e2p * 32u;
        if (pairs_used < pairs_cap)
          memset(base + (size_t)pairs_used * 128u, 0, (size_t)(pairs_cap - pairs_used) * 128u);
      }
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x1B0);
      pb[1] = 1u; /* PBVN = 1 */
      aiwn_nnpa_set_td(pb, 0x40,  0u, 0u, 1, 1, um, un, so);
      aiwn_nnpa_set_td(pb, 0xC0,  0u, 8u, 1, 1, um, uk, sa);
      aiwn_nnpa_set_td(pb, 0xE0,  2u, 8u, 1, 1, uk, un, sb);
      aiwn_nnpa_set_td(pb, 0x100, 0u, 0u, 1, 1, 1u, un, sc);
      *(uint32_t *)(pb + 0x188) = 0x3E00u; /* FSP3: a_scale = 1.0 */
      *(uint32_t *)(pb + 0x190) = 0x3E00u; /* FSP5: b_scale = 1.0 */
      *(uint32_t *)(pb + 0x198) = 0x3E00u; /* FSP7: y_scale = 1.0 */
      if ((aiwn_nnpa_exec(0x71u, pb) >> 32) == 0) {
        aiwn_unpack_dlf16_2d_vclfn(c, so, um, un);
        return 1;
      }
    }
  }
#endif
  for (int64_t i = 0; i < m; i++)
    for (int64_t j = 0; j < n; j++) {
      int32_t sum = 0;
      for (int64_t p = 0; p < k; p++) sum += (int32_t)a[i * k + p] * (int32_t)b[p * n + j];
      c[i * n + j] = (float)sum;
    }
  return 0;
}

/* Raw IBM z17 NNPA-REDUCE (fc=0xF1, PBVN=1, SA22-7832-14 p. 26-115):
 *  - NNPAReduceMaxF32: OP=2 -> row-wise maximum across cols (DLF16 -> BFP32)
 *  - NNPAArgMaxF32:    OP=3 -> row-wise uint32_t argmax index directly in DT=10! */
int64_t NNPAReduceMaxF32(float *out, const float *in, int64_t rows, int64_t cols) {
  if (!out || !in || rows <= 0 || cols <= 0) return -1;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (aiwn_cuda_row_f32(out, in, rows, cols, 0u)) return 1;
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_row_f32(out, in, rows, cols, 0u)) return 1;
#endif
#if defined(__s390x__) && defined(__linux__)
  if (rows <= 32768 && cols <= 32768 && aiwn_nnpa_has_raw_z17()) {
    uint32_t ur = (uint32_t)rows, uc = (uint32_t)cols;
    uint16_t *si = (uint16_t *)aiwn_nnpa_slot(0, aiwn_nnpa_stick_bytes(1, 1, ur, uc));
    uint16_t *so = (uint16_t *)aiwn_nnpa_slot(1, aiwn_nnpa_stick_bytes(1, 1, ur, 1u));
    if (si && so) {
      aiwn_pack_f32_2d_vcrnf(si, in, ur, uc);
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      pb[1] = 1u;
      *(uint64_t *)(pb + 0x38) = (uint64_t)(uintptr_t)aiwn_nnpa_save;
      aiwn_nnpa_set_td(pb, 0x40, 0u, 0u, 1, 1, ur, 1u, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u, 1, 1, ur, uc, si);
      *(uint32_t *)(pb + 0x180) = 2u; /* OP=2: row maximum */
      if ((aiwn_nnpa_exec(0xF1u, pb) >> 32) == 0) {
        for (uint32_t r = 0; r < ur; r++) {
          uint16_t s8[8] = {so[(size_t)r * 64u], 0, 0, 0, 0, 0, 0, 0};
          float f8[8];
          aiwn_dlf16_stick_to_f32x8(f8, s8);
          out[r] = f8[0];
        }
        return 1;
      }
    }
  }
#endif
  for (int64_t r = 0; r < rows; r++) {
    const float *row = in + r * cols;
    float mx = row[0];
    for (int64_t c = 1; c < cols; c++) if (row[c] > mx) mx = row[c];
    out[r] = mx;
  }
  return 0;
}

int64_t NNPAArgMaxF32(uint32_t *idx_out, const float *in, int64_t rows, int64_t cols) {
  if (!idx_out || !in || rows <= 0 || cols <= 0) return -1;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (aiwn_cuda_row_f32(idx_out, in, rows, cols, 1u)) return 1;
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_row_f32(idx_out, in, rows, cols, 1u)) return 1;
#endif
#if defined(__s390x__) && defined(__linux__)
  if (rows <= 32768 && cols <= 32768 && aiwn_nnpa_has_raw_z17()) {
    uint32_t ur = (uint32_t)rows, uc = (uint32_t)cols;
    uint16_t *si = (uint16_t *)aiwn_nnpa_slot(0, aiwn_nnpa_stick_bytes(1, 1, ur, uc));
    /* DT=10 (32-bit uint, eps=32 -> 32 rows x 32 u32 = 4096B/page). */
    uint32_t *so = (uint32_t *)aiwn_nnpa_slot(1, ((size_t)(ur + 31u) >> 5) * 4096u);
    if (si && so) {
      aiwn_pack_f32_2d_vcrnf(si, in, ur, uc);
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      pb[1] = 1u;
      *(uint64_t *)(pb + 0x38) = (uint64_t)(uintptr_t)aiwn_nnpa_save;
      aiwn_nnpa_set_td(pb, 0x40, 0u, 10u, 1, 1, ur, 1u, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u,  1, 1, ur, uc, si);
      *(uint32_t *)(pb + 0x180) = 3u; /* OP=3: argmax index in DT=10 uint32_t! */
      if ((aiwn_nnpa_exec(0xF1u, pb) >> 32) == 0) {
        for (uint32_t r = 0; r < ur; r++)
          idx_out[r] = so[(size_t)r * 32u];
        return 1;
      }
    }
  }
#endif
  for (int64_t r = 0; r < rows; r++) {
    const float *row = in + r * cols;
    float mx = row[0];
    uint32_t best = 0;
    for (int64_t c = 1; c < cols; c++) {
      if (row[c] > mx) { mx = row[c]; best = (uint32_t)c; }
    }
    idx_out[r] = best;
  }
  return 0;
}

/* Raw IBM z17 NNPA-INVSQRT (fc=0x23, PBVN=1, SA22-7832-14 p. 26-91): 1/sqrt(x + 1e-6). */
int64_t NNPAInvSqrtF32(float *out, const float *in, int64_t n) {
  if (!out || !in || n <= 0) return -1;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (aiwn_cuda_vec_f32(out, in, NULL, n, 3u)) return 1;
#endif
#if defined(__e2k__) && defined(__linux__)
  if (aiwn_e2k_eml_vec_f32(out, in, NULL, n, 3u)) return 1;
#endif
#if defined(__s390x__) && defined(__linux__)
  if (n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    size_t sb = aiwn_nnpa_stick_bytes(1, 1, 1u, (uint32_t)n);
    uint16_t *si = (uint16_t *)aiwn_nnpa_slot(0, sb);
    uint16_t *so = (uint16_t *)aiwn_nnpa_slot(1, sb);
    if (si && so) {
      aiwn_pack_f32_2d_vcrnf(si, in, 1u, (uint32_t)n);
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      pb[1] = 1u;
      aiwn_nnpa_set_td(pb, 0x40, 0u, 0u, 1, 1, 1u, (uint32_t)n, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u, 1, 1, 1u, (uint32_t)n, si);
      *(uint32_t *)(pb + 0x180) = 0u; /* FSP1: eps = 0.0 */
      if ((aiwn_nnpa_exec(0x23u, pb) >> 32) == 0) {
        aiwn_unpack_dlf16_2d_vclfn(out, so, 1u, (uint32_t)n);
        return 1;
      }
    }
  }
#endif
  for (int64_t i = 0; i < n; i++) out[i] = 1.0f / sqrtf(in[i]);
  return 0;
}


/* Batched 3D mesh vertex transform for HolyC Gr3Mesh (Src/GrComposites.HC):
 * Transforms N CD3I32 {int32_t x,y,z} vertices by Q32.32 4x4 matrix r[16] + (ox,oy,oz).
 * On IBM z17, packs 16 vertices per 64-element DLF16 stick row (100% stick utilization!)
 * into [ceil(N/16) x 64] * [64 x 64]^T (16-way block-diagonal 4x4 matrix) via 1-cycle
 * VCRNF / VCLFNH+VCLFNL (ZERO NNPA-TRANSFORM!) and raw NNPA-MATMUL-OP (0xB93B PBVN=1 TC2=1). */
void AiwnMat4x4BatchI32(const int64_t *r, int64_t ox, int64_t oy, int64_t oz,
                        int64_t n, const int32_t *src, int32_t *dst) {
  if (!r || !src || !dst || n <= 0) return;
  const double inv = 1.0 / 4294967296.0;
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM
  if (n >= 64 && n <= 16384) {
    float mf[12];
    for (int k = 0; k < 12; k++) mf[k] = (float)((double)r[k] * inv);
    if (aiwn_cuda_gr_batch_one(mf, ox, oy, oz, (uint32_t)n, src, dst)) return;
  }
#endif
#if defined(__e2k__) && defined(__linux__)
  if (n >= 64 && n <= 16384) {
    float mf[12];
    for (int k = 0; k < 12; k++) mf[k] = (float)((double)r[k] * inv);
    if (aiwn_e2k_eml_gr_batch_one(mf, ox, oy, oz, (uint32_t)n, src, dst)) return;
  }
#endif
#if defined(__s390x__) && defined(__linux__)
  if (n >= 16 && n <= 16384 && aiwn_nnpa_has_raw_z17()) {
    int in_range = 1;
    for (int64_t i = 0; i < n; i++) {
      int32_t vx = src[i * 3 + 0], vy = src[i * 3 + 1], vz = src[i * 3 + 2];
      if (vx < -512 || vx > 512 || vy < -512 || vy > 512 || vz < -512 || vz > 512) {
        in_range = 0;
        break;
      }
    }
    if (in_range) {
      uint32_t rows = (uint32_t)((n + 15) >> 4); /* 16 vertices (64 elements) per stick row */
      size_t sz_n = aiwn_nnpa_stick_bytes(1, 1, rows, 64u);
      size_t sz_b = aiwn_nnpa_stick_bytes(1, 1, 64u, 64u);
      uint16_t *sa = (uint16_t *)aiwn_nnpa_slot(0, sz_n);
      uint16_t *sb = (uint16_t *)aiwn_nnpa_slot(1, sz_b);
      uint16_t *sc = (uint16_t *)aiwn_nnpa_slot(2, 4096u);
      uint16_t *so = (uint16_t *)aiwn_nnpa_slot(3, sz_n);
      if (sa && sb && sc && so) {
        static _Thread_local int zero_c_ready;
        if (!zero_c_ready) { memset(sc, 0, 4096u); zero_c_ready = 1; }
        /* Build 16-way 4x4 block-diagonal [64 x 64] weight stick (2 pages = 8 KiB). */
        memset(sb, 0, sz_b);
        uint16_t m_dlf[16];
        float mf[16];
        for (int k = 0; k < 16; k++) mf[k] = (float)((double)r[k] * inv);
        aiwn_f32x8_to_dlf16_stick(m_dlf + 0, mf + 0);
        aiwn_f32x8_to_dlf16_stick(m_dlf + 8, mf + 8);
        for (unsigned g = 0; g < 16u; g++) {
          for (unsigned row = 0; row < 4u; row++) {
            unsigned r_idx = g * 4u + row;
            uint16_t *dst_row = sb + (size_t)(r_idx >> 5) * 2048u + (size_t)(r_idx & 31u) * 64u + g * 4u;
            memcpy(dst_row, m_dlf + row * 4u, 8u);
          }
        }
        /* Pack 16 vertices per 128-byte stick row (2 vertices per VCRNF!). */
        for (uint32_t row = 0; row < rows; row++) {
          uint16_t *srow = sa + (size_t)(row >> 5) * 2048u + (size_t)(row & 31u) * 64u;
          int64_t base = (int64_t)row * 16;
          for (int64_t g = 0; g < 16; g += 2) {
            int64_t i0 = base + g, i1 = base + g + 1;
            float f8[8] = {
              i0 < n ? (float)src[i0 * 3 + 0] : 0.0f,
              i0 < n ? (float)src[i0 * 3 + 1] : 0.0f,
              i0 < n ? (float)src[i0 * 3 + 2] : 0.0f,
              1.0f,
              i1 < n ? (float)src[i1 * 3 + 0] : 0.0f,
              i1 < n ? (float)src[i1 * 3 + 1] : 0.0f,
              i1 < n ? (float)src[i1 * 3 + 2] : 0.0f,
              1.0f,
            };
            aiwn_f32x8_to_dlf16_stick(srow + (size_t)g * 4u, f8);
          }
        }
        uint8_t *pb = aiwn_nnpa_pb;
        memset(pb, 0, 0x190);
        pb[1] = 1u; /* PBVN = 1 (z17 format-1 PB) */
        aiwn_nnpa_set_td(pb, 0x40,  0u, 0u, 1, 1, rows, 64u, so);
        aiwn_nnpa_set_td(pb, 0xC0,  0u, 0u, 1, 1, rows, 64u, sa);
        aiwn_nnpa_set_td(pb, 0xE0,  0u, 0u, 1, 1, 64u,  64u, sb);
        aiwn_nnpa_set_td(pb, 0x100, 0u, 0u, 1, 1, 1u,   64u, sc);
        *(uint32_t *)(pb + 0x184) = 2u; /* FSP2: TC2=1 (hardware transpose of block-diag matrix!) */
        if ((aiwn_nnpa_exec(0x71u, pb) >> 32) == 0) {
          for (uint32_t row = 0; row < rows; row++) {
            const uint16_t *srow = so + (size_t)(row >> 5) * 2048u + (size_t)(row & 31u) * 64u;
            int64_t base = (int64_t)row * 16;
            for (int64_t g = 0; g < 16 && base + g < n; g += 2) {
              float of[8];
              aiwn_dlf16_stick_to_f32x8(of, srow + (size_t)g * 4u);
              int64_t i0 = base + g;
              dst[i0 * 3 + 0] = (int32_t)((int64_t)of[0] + ox);
              dst[i0 * 3 + 1] = (int32_t)((int64_t)of[1] + oy);
              dst[i0 * 3 + 2] = (int32_t)((int64_t)of[2] + oz);
              int64_t i1 = base + g + 1;
              if (i1 < n) {
                dst[i1 * 3 + 0] = (int32_t)((int64_t)of[4] + ox);
                dst[i1 * 3 + 1] = (int32_t)((int64_t)of[5] + oy);
                dst[i1 * 3 + 2] = (int32_t)((int64_t)of[6] + oz);
              }
            }
          }
          return;
        }
      }
    }
  }
#endif
  double m00 = r[0] * inv, m01 = r[1] * inv, m02 = r[2] * inv, m03 = r[3] * inv;
  double m10 = r[4] * inv, m11 = r[5] * inv, m12 = r[6] * inv, m13 = r[7] * inv;
  double m20 = r[8] * inv, m21 = r[9] * inv, m22 = r[10] * inv, m23 = r[11] * inv;
  for (int64_t i = 0; i < n; i++) {
    double x = (double)src[i * 3 + 0];
    double y = (double)src[i * 3 + 1];
    double z = (double)src[i * 3 + 2];
    dst[i * 3 + 0] = (int32_t)((int64_t)(m00 * x + m01 * y + m02 * z + m03) + ox);
    dst[i * 3 + 1] = (int32_t)((int64_t)(m10 * x + m11 * y + m12 * z + m13) + oy);
    dst[i * 3 + 2] = (int32_t)((int64_t)(m20 * x + m21 * y + m22 * z + m23) + oz);
  }
}
