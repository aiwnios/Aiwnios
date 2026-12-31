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

/* Returns 1 on IBM z16/z17 NNPA hardware, 0 on portable CPU fallback, -1 on error. */
int64_t NNPAMatMulF32(float *c, const float *a, const float *b,
                      int64_t m, int64_t k, int64_t n) {
  if (!c || !a || !b || m <= 0 || k <= 0 || n <= 0) return -1;
#if defined(__s390x__) && defined(__linux__)
  if (m <= 32768 && k <= 32768 && n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    /* Zero-branch raw IBM z17 NNPA (0xB93B): hardware NNPA-TRANSFORM + NNPA-MATMUL-OP (fc=0x71). */
    void *sa = aiwn_nnpa_slot(0, aiwn_nnpa_stick_bytes(1, 1, (uint32_t)m, (uint32_t)k));
    void *sb = aiwn_nnpa_slot(1, aiwn_nnpa_stick_bytes(1, 1, (uint32_t)k, (uint32_t)n));
    void *sc = aiwn_nnpa_slot(2, aiwn_nnpa_stick_bytes(1, 1, 1u, (uint32_t)n));
    void *so = aiwn_nnpa_slot(3, aiwn_nnpa_stick_bytes(1, 1, (uint32_t)m, (uint32_t)n));
    if (sa && sb && sc && so) {
      memset(sc, 0, aiwn_nnpa_stick_bytes(1, 1, 1u, (uint32_t)n));
      if (aiwn_nnpa_raw_xform(sa, a, 1, 1, (uint32_t)m, (uint32_t)k, 1) &&
          aiwn_nnpa_raw_xform(sb, b, 1, 1, (uint32_t)k, (uint32_t)n, 1)) {
        uint8_t *pb = aiwn_nnpa_pb;
        memset(pb, 0, 0x190);
        aiwn_nnpa_set_td(pb, 0x40,  0u, 0u, 1, 1, (uint32_t)m, (uint32_t)n, so);
        aiwn_nnpa_set_td(pb, 0xC0,  0u, 0u, 1, 1, (uint32_t)m, (uint32_t)k, sa);
        aiwn_nnpa_set_td(pb, 0xE0,  0u, 0u, 1, 1, (uint32_t)k, (uint32_t)n, sb);
        aiwn_nnpa_set_td(pb, 0x100, 0u, 0u, 1, 1, 1u, (uint32_t)n, sc);
        if ((aiwn_nnpa_exec(0x71u, pb) >> 32) == 0 &&
            aiwn_nnpa_raw_xform(c, so, 1, 1, (uint32_t)m, (uint32_t)n, 0))
          return 1;
      }
    }
  }
  if (m <= 32768 && k <= 32768 && n <= 32768 && aiwn_zdnn_ready() && zdnn_matmul_op) {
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
#if defined(__s390x__) && defined(__VEC__)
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
#if defined(__s390x__) && defined(__VEC__)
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
#if defined(__s390x__) && defined(__linux__)
  if (n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    size_t sb = aiwn_nnpa_stick_bytes(1, 1, 1, (uint32_t)n);
    void *sa = aiwn_nnpa_slot(0, sb), *s2 = aiwn_nnpa_slot(1, sb), *so = aiwn_nnpa_slot(2, sb);
    if (sa && s2 && so &&
        aiwn_nnpa_raw_xform(sa, a, 1, 1, 1, (uint32_t)n, 1) &&
        aiwn_nnpa_raw_xform(s2, b, 1, 1, 1, (uint32_t)n, 1)) {
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      aiwn_nnpa_set_td(pb, 0x40, 0u, 0u, 1, 1, 1, (uint32_t)n, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u, 1, 1, 1, (uint32_t)n, sa);
      aiwn_nnpa_set_td(pb, 0xE0, 0u, 0u, 1, 1, 1, (uint32_t)n, s2);
      if ((aiwn_nnpa_exec(0x10u, pb) >> 32) == 0 &&
          aiwn_nnpa_raw_xform(out, so, 1, 1, 1, (uint32_t)n, 0))
        return 1;
    }
  }
  if (n <= 32768 && aiwn_zdnn_ready() && zdnn_add) {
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
#if defined(__s390x__) && defined(__linux__)
  if (n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    size_t sb = aiwn_nnpa_stick_bytes(1, 1, 1, (uint32_t)n);
    void *si = aiwn_nnpa_slot(0, sb), *so = aiwn_nnpa_slot(1, sb);
    if (si && so && aiwn_nnpa_raw_xform(si, in, 1, 1, 1, (uint32_t)n, 1)) {
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      aiwn_nnpa_set_td(pb, 0x40, 0u, 0u, 1, 1, 1, (uint32_t)n, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u, 1, 1, 1, (uint32_t)n, si);
      if ((aiwn_nnpa_exec(0x31u, pb) >> 32) == 0 &&
          aiwn_nnpa_raw_xform(out, so, 1, 1, 1, (uint32_t)n, 0))
        return 1;
    }
  }
  if (n <= 32768 && aiwn_zdnn_ready() && zdnn_relu) {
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
#if defined(__s390x__) && defined(__linux__)
  if (n <= 32768 && aiwn_nnpa_has_raw_z17()) {
    size_t sb = aiwn_nnpa_stick_bytes(1, 1, 1, (uint32_t)n);
    void *si = aiwn_nnpa_slot(0, sb), *so = aiwn_nnpa_slot(1, sb);
    if (si && so && aiwn_nnpa_raw_xform(si, in, 1, 1, 1, (uint32_t)n, 1)) {
      uint8_t *pb = aiwn_nnpa_pb;
      memset(pb, 0, 0x190);
      pb[1] = 1u; /* PBVN = 1 (z17 NNPA-GELU) */
      aiwn_nnpa_set_td(pb, 0x40, 0u, 0u, 1, 1, 1, (uint32_t)n, so);
      aiwn_nnpa_set_td(pb, 0xC0, 0u, 0u, 1, 1, 1, (uint32_t)n, si);
      if ((aiwn_nnpa_exec(0x35u, pb) >> 32) == 0 &&
          aiwn_nnpa_raw_xform(out, so, 1, 1, 1, (uint32_t)n, 0))
        return 1;
    }
  }
  if (n <= 32768 && aiwn_zdnn_ready() && zdnn_gelu) {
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
#if defined(__s390x__) && defined(__linux__)
  if (rows <= 32768 && cols <= 32768 && aiwn_zdnn_ready() && zdnn_softmax) {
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

/* Batched 3D mesh vertex transform for HolyC Gr3Mesh (Src/GrComposites.HC):
 * Transforms N CD3I32 {int32_t x,y,z} vertices by Q32.32 4x4 matrix r[16] + (ox,oy,oz).
 * Fires raw IBM z17 NNPA 0xB93B (NNPA-MATMUL-OP [N x 4] * [4 x 4]) for batches
 * N >= 32 whose coords fit in DLF16 exact integer range [-512..512]; exact F64 FMA otherwise. */
void AiwnMat4x4BatchI32(const int64_t *r, int64_t ox, int64_t oy, int64_t oz,
                        int64_t n, const int32_t *src, int32_t *dst) {
  if (!r || !src || !dst || n <= 0) return;
  const double inv = 1.0 / 4294967296.0;
#if defined(__s390x__) && defined(__linux__)
  if (n >= 32 && n <= 8192 && aiwn_nnpa_has_raw_z17()) {
    int in_range = 1;
    for (int64_t i = 0; i < n; i++) {
      int32_t vx = src[i * 3 + 0], vy = src[i * 3 + 1], vz = src[i * 3 + 2];
      if (vx < -512 || vx > 512 || vy < -512 || vy > 512 || vz < -512 || vz > 512) {
        in_range = 0;
        break;
      }
    }
    if (in_range) {
      float *base = aiwn_nnpa_f64_scratch((size_t)n * 8u + 16u);
      if (base) {
        float *v_in = base;
        float *m4   = v_in + (size_t)n * 4u;
        float *v_out = m4 + 16u;
        /* Transpose row-major r[row*4+col] into column-major B[col*4+row] for V[N,4] * B[4,4]. */
        for (int row = 0; row < 4; row++)
          for (int col = 0; col < 4; col++)
            m4[col * 4 + row] = (float)((double)r[row * 4 + col] * inv);
        for (int64_t i = 0; i < n; i++) {
          v_in[i * 4 + 0] = (float)src[i * 3 + 0];
          v_in[i * 4 + 1] = (float)src[i * 3 + 1];
          v_in[i * 4 + 2] = (float)src[i * 3 + 2];
          v_in[i * 4 + 3] = 1.0f;
        }
        if (NNPAMatMulF32(v_out, v_in, m4, n, 4, 4) == 1) {
          for (int64_t i = 0; i < n; i++) {
            dst[i * 3 + 0] = (int32_t)((int64_t)v_out[i * 4 + 0] + ox);
            dst[i * 3 + 1] = (int32_t)((int64_t)v_out[i * 4 + 1] + oy);
            dst[i * 3 + 2] = (int32_t)((int64_t)v_out[i * 4 + 2] + oz);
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
