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

uint64_t NNPAQuery(void) {
  if (!(getauxval(AIWN_AT_HWCAP) & (1ul << 2))) return 0; /* STFLE required */
  uint64_t fac[4] = {0, 0, 0, 0};
  register uint64_t r0 __asm__("0") = 3;
  __asm__ __volatile__(".insn s,0xb2b00000,%0" : "=Q"(fac), "+d"(r0) : : "cc", "memory");
  if (!(fac[2] & (UINT64_C(1) << (63u - (165u - 128u))))) return 0; /* bit 165: NNPA */
  uint8_t pb[256] __attribute__((aligned(4096)));
  memset(pb, 0, sizeof pb);
  register uint64_t q0 __asm__("0") = 0; /* QAF */
  register uint64_t q1 __asm__("1") = (uint64_t)(uintptr_t)pb;
  __asm__ __volatile__("0: .insn rre,0xb93b0000,0,0\n\tbrc 1,0b"
                       : "+d"(q0) : "a"(q1) : "cc", "memory");
  uint64_t fns0 = 0;
  memcpy(&fns0, pb, sizeof fns0);
  return fns0;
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
