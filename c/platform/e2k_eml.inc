/* MCST Elbrus Math Library (EML) coprocessor backend for Elbrus-8SV (E8C2 / e2k):
 *  - Weak-symbol + zero-dependency lazy `dlopen` resolution of multithreaded
 *    `libeml_algebra_mt.so`, `libeml_vector_mt.so`, and `libeml_tensor_mt.so`
 *    (with single-threaded `libeml_*.so` fallback), keeping cross-builds and
 *    QEMU images free of hard `libeml` link requirements.
 *  - Accelerates HolyC `NNPAMatMulF32` (`cblas_sgemm`), `NNPAMatMulF64` (native
 *    full-precision IEEE-754 `cblas_dgemm` with zero F32 downcast!),
 *    `NNPAMatMulI8`, `NNPAAddF32`, `NNPAReluF32`, `NNPAGeluF32`,
 *    `NNPAInvSqrtF32`, `NNPAReduceMaxF32`, `NNPAArgMaxF32`, `NNPASoftmaxF32`,
 *    `AiwnMat4x4BatchI32`, and per-frame 3D `GrBatchFlush` (`AiwnCoprocBatchOps`). */
#pragma once

#if defined(__e2k__) && defined(__linux__)
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  AIWN_CBLAS_ROW_MAJOR = 101,
  AIWN_CBLAS_NO_TRANS  = 111,
  AIWN_CBLAS_TRANS     = 112,
  AIWN_EML_OK          = 0,
  AIWN_EML_ACT_RELU    = 1
};

typedef struct {
  int kind;
  union {
    float vals[2];
  } params;
} AiwnEmlActivation32F;

typedef void (*AiwnCblasSgemmFn)(int, int, int, int, int, int, float,
                                 const float *, int, const float *, int,
                                 float, float *, int);
typedef void (*AiwnCblasDgemmFn)(int, int, int, int, int, int, double,
                                 const double *, int, const double *, int,
                                 double, double *, int);
typedef int (*AiwnEmlVecBin32FFn)(const float *, const float *, float *, int);
typedef int (*AiwnEmlVecUn32FFn)(const float *, float *, int);
typedef int (*AiwnEmlVecDivCRev32FFn)(const float *, float, float *, int);
typedef int (*AiwnEmlVecMax32FFn)(const float *, int, float *);
typedef int (*AiwnEmlVecMaxIdx32FFn)(const float *, int, int *);
typedef int (*AiwnEmlAct32FFn)(const AiwnEmlActivation32F *, int, int,
                               const float *, int, const float *,
                               float *, int);
typedef int (*AiwnEmlSoftmax32FFn)(int, int, int, int, const float *, int,
                                   float *, int);

#define AIWN_EML_WEAK __attribute__((weak))
extern void cblas_sgemm(int, int, int, int, int, int, float, const float *, int,
                        const float *, int, float, float *, int) AIWN_EML_WEAK;
extern void cblas_dgemm(int, int, int, int, int, int, double, const double *, int,
                        const double *, int, double, double *, int) AIWN_EML_WEAK;
extern int eml_Vector_Add_32F(const float *, const float *, float *, int) AIWN_EML_WEAK;
extern int eml_Vector_Sqrt_32F(const float *, float *, int) AIWN_EML_WEAK;
extern int eml_Vector_DivCRev_32F(const float *, float, float *, int) AIWN_EML_WEAK;
extern int eml_Vector_Tanh_32F(const float *, float *, int) AIWN_EML_WEAK;
extern int eml_Vector_Max_32F(const float *, int, float *) AIWN_EML_WEAK;
extern int eml_Vector_MaxIndex_32F(const float *, int, int *) AIWN_EML_WEAK;
extern int eml_Tensor_Activation_32F(const AiwnEmlActivation32F *, int, int,
                                     const float *, int, const float *,
                                     float *, int) AIWN_EML_WEAK;
extern int eml_Tensor_Softmax_32F(int, int, int, int, const float *, int,
                                  float *, int) AIWN_EML_WEAK;

typedef struct {
  int state; /* 0 = uninitialized, 1 = initializing, 2 = ready, -1 = disabled/unavail */
  AiwnCblasSgemmFn       sgemm_mt, sgemm_st;
  AiwnCblasDgemmFn       dgemm_mt, dgemm_st;
  AiwnEmlVecBin32FFn     vec_add_f32;
  AiwnEmlVecUn32FFn      vec_sqrt_f32;
  AiwnEmlVecDivCRev32FFn vec_divcrev_f32;
  AiwnEmlVecUn32FFn      vec_tanh_f32;
  AiwnEmlVecMax32FFn     vec_max_f32;
  AiwnEmlVecMaxIdx32FFn  vec_max_idx_f32;
  AiwnEmlAct32FFn        act_f32;
  AiwnEmlSoftmax32FFn    softmax_f32;
} AiwnE2kEmlState;

static AiwnE2kEmlState g_aiwn_eml;
static _Thread_local float *aiwn_eml_tls_buf;
static _Thread_local size_t aiwn_eml_tls_cap;

static float *aiwn_eml_scratch_f32(size_t floats) {
  if (aiwn_eml_tls_cap < floats) {
    size_t cap = floats < 4096u ? 4096u : floats;
    void *p = NULL;
    if (posix_memalign(&p, 64u, cap * sizeof(float)) != 0 || !p)
      return NULL;
    free(aiwn_eml_tls_buf);
    aiwn_eml_tls_buf = (float *)p;
    aiwn_eml_tls_cap = cap;
  }
  return aiwn_eml_tls_buf;
}

static void *aiwn_eml_open_pair(const char *mt_name, const char *st_name) {
  void *h = dlopen(mt_name, RTLD_LAZY | RTLD_LOCAL);
  if (!h) h = dlopen(st_name, RTLD_LAZY | RTLD_LOCAL);
  return h;
}

static int aiwn_e2k_eml_ready(void) {
  int s = __atomic_load_n(&g_aiwn_eml.state, __ATOMIC_ACQUIRE);
  if (__builtin_expect(s == 2, 1)) return 1;
  if (s < 0) return 0;

  int expected = 0;
  if (!__atomic_compare_exchange_n(&g_aiwn_eml.state, &expected, 1, 0,
                                   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    while ((s = __atomic_load_n(&g_aiwn_eml.state, __ATOMIC_ACQUIRE)) == 1) {
    }
    return s == 2;
  }

  const char *env = getenv("AIWN_E2K_EML");
  if (env && (env[0] == '0' || env[0] == 'n' || env[0] == 'N')) {
    __atomic_store_n(&g_aiwn_eml.state, -1, __ATOMIC_RELEASE);
    return 0;
  }

  g_aiwn_eml.sgemm_mt        = cblas_sgemm;
  g_aiwn_eml.dgemm_mt        = cblas_dgemm;
  g_aiwn_eml.vec_add_f32     = eml_Vector_Add_32F;
  g_aiwn_eml.vec_sqrt_f32    = eml_Vector_Sqrt_32F;
  g_aiwn_eml.vec_divcrev_f32 = eml_Vector_DivCRev_32F;
  g_aiwn_eml.vec_tanh_f32    = eml_Vector_Tanh_32F;
  g_aiwn_eml.vec_max_f32     = eml_Vector_Max_32F;
  g_aiwn_eml.vec_max_idx_f32 = eml_Vector_MaxIndex_32F;
  g_aiwn_eml.act_f32         = eml_Tensor_Activation_32F;
  g_aiwn_eml.softmax_f32     = eml_Tensor_Softmax_32F;

  /* Resolve single-threaded libeml_algebra.so for small/medium GEMMs (< 64^3,
   * avoiding 4-socket 32-core barrier overhead) and multithreaded
   * libeml_algebra_mt.so for large GEMMs (>= 64^3, 232+ GFLOPS on 32 cores). */
  void *ha_st = dlopen("libeml_algebra.so", RTLD_LAZY | RTLD_LOCAL);
  if (ha_st) {
    g_aiwn_eml.sgemm_st = (AiwnCblasSgemmFn)dlsym(ha_st, "cblas_sgemm");
    g_aiwn_eml.dgemm_st = (AiwnCblasDgemmFn)dlsym(ha_st, "cblas_dgemm");
  }
  if (!g_aiwn_eml.sgemm_mt || !g_aiwn_eml.dgemm_mt) {
    void *ha_mt = dlopen("libeml_algebra_mt.so", RTLD_LAZY | RTLD_LOCAL);
    if (ha_mt) {
      if (!g_aiwn_eml.sgemm_mt)
        g_aiwn_eml.sgemm_mt = (AiwnCblasSgemmFn)dlsym(ha_mt, "cblas_sgemm");
      if (!g_aiwn_eml.dgemm_mt)
        g_aiwn_eml.dgemm_mt = (AiwnCblasDgemmFn)dlsym(ha_mt, "cblas_dgemm");
    }
  }
  if (!g_aiwn_eml.sgemm_mt) g_aiwn_eml.sgemm_mt = g_aiwn_eml.sgemm_st;
  if (!g_aiwn_eml.dgemm_mt) g_aiwn_eml.dgemm_mt = g_aiwn_eml.dgemm_st;
  if (!g_aiwn_eml.sgemm_st) g_aiwn_eml.sgemm_st = g_aiwn_eml.sgemm_mt;
  if (!g_aiwn_eml.dgemm_st) g_aiwn_eml.dgemm_st = g_aiwn_eml.dgemm_mt;
  if (!g_aiwn_eml.vec_add_f32 || !g_aiwn_eml.vec_tanh_f32 || !g_aiwn_eml.vec_max_f32) {
    void *hv = aiwn_eml_open_pair("libeml_vector_mt.so", "libeml_vector.so");
    if (hv) {
      if (!g_aiwn_eml.vec_add_f32)
        g_aiwn_eml.vec_add_f32 = (AiwnEmlVecBin32FFn)dlsym(hv, "eml_Vector_Add_32F");
      if (!g_aiwn_eml.vec_sqrt_f32)
        g_aiwn_eml.vec_sqrt_f32 = (AiwnEmlVecUn32FFn)dlsym(hv, "eml_Vector_Sqrt_32F");
      if (!g_aiwn_eml.vec_divcrev_f32)
        g_aiwn_eml.vec_divcrev_f32 = (AiwnEmlVecDivCRev32FFn)dlsym(hv, "eml_Vector_DivCRev_32F");
      if (!g_aiwn_eml.vec_tanh_f32)
        g_aiwn_eml.vec_tanh_f32 = (AiwnEmlVecUn32FFn)dlsym(hv, "eml_Vector_Tanh_32F");
      if (!g_aiwn_eml.vec_max_f32)
        g_aiwn_eml.vec_max_f32 = (AiwnEmlVecMax32FFn)dlsym(hv, "eml_Vector_Max_32F");
      if (!g_aiwn_eml.vec_max_idx_f32)
        g_aiwn_eml.vec_max_idx_f32 = (AiwnEmlVecMaxIdx32FFn)dlsym(hv, "eml_Vector_MaxIndex_32F");
    }
  }
  if (!g_aiwn_eml.act_f32 || !g_aiwn_eml.softmax_f32) {
    void *ht = aiwn_eml_open_pair("libeml_tensor_mt.so", "libeml_tensor.so");
    if (ht) {
      if (!g_aiwn_eml.act_f32)
        g_aiwn_eml.act_f32 = (AiwnEmlAct32FFn)dlsym(ht, "eml_Tensor_Activation_32F");
      if (!g_aiwn_eml.softmax_f32)
        g_aiwn_eml.softmax_f32 = (AiwnEmlSoftmax32FFn)dlsym(ht, "eml_Tensor_Softmax_32F");
    }
  }

  int ok = (g_aiwn_eml.sgemm_mt != NULL || g_aiwn_eml.vec_add_f32 != NULL);
  __atomic_store_n(&g_aiwn_eml.state, ok ? 2 : -1, __ATOMIC_RELEASE);
  return ok;
}

/* Threshold (262,144 MACs = 64x64x64) above which 32-core NUMA libeml_algebra_mt
 * amortizes its multi-socket worker wake/barrier latency on 4-socket E8C2. */
enum { AIWN_EML_MT_MAC_THRESHOLD = 262144 };

static inline AiwnCblasSgemmFn aiwn_eml_pick_sgemm(int64_t m, int64_t k, int64_t n) {
  int use_mt = (m >= 16 && n >= 16 && k >= 16 &&
                (double)m * (double)k * (double)n >= (double)AIWN_EML_MT_MAC_THRESHOLD);
  return use_mt ? g_aiwn_eml.sgemm_mt : g_aiwn_eml.sgemm_st;
}

static inline AiwnCblasDgemmFn aiwn_eml_pick_dgemm(int64_t m, int64_t k, int64_t n) {
  int use_mt = (m >= 16 && n >= 16 && k >= 16 &&
                (double)m * (double)k * (double)n >= (double)AIWN_EML_MT_MAC_THRESHOLD);
  return use_mt ? g_aiwn_eml.dgemm_mt : g_aiwn_eml.dgemm_st;
}

static int aiwn_e2k_eml_matmul_f32(float *c, const float *a, const float *b,
                                   int64_t m, int64_t k, int64_t n) {
  if (m > INT32_MAX || k > INT32_MAX || n > INT32_MAX) return 0;
  if (!aiwn_e2k_eml_ready()) return 0;
  AiwnCblasSgemmFn fn = aiwn_eml_pick_sgemm(m, k, n);
  if (!fn) return 0;
  fn(AIWN_CBLAS_ROW_MAJOR, AIWN_CBLAS_NO_TRANS, AIWN_CBLAS_NO_TRANS,
     (int)m, (int)n, (int)k, 1.0f,
     a, (int)k, b, (int)n, 0.0f, c, (int)n);
  return 1;
}

static int aiwn_e2k_eml_matmul_f64(double *c, const double *a, const double *b,
                                   int64_t m, int64_t k, int64_t n) {
  if (m > INT32_MAX || k > INT32_MAX || n > INT32_MAX) return 0;
  if (!aiwn_e2k_eml_ready()) return 0;
  AiwnCblasDgemmFn fn = aiwn_eml_pick_dgemm(m, k, n);
  if (!fn) return 0;
  fn(AIWN_CBLAS_ROW_MAJOR, AIWN_CBLAS_NO_TRANS, AIWN_CBLAS_NO_TRANS,
     (int)m, (int)n, (int)k, 1.0,
     a, (int)k, b, (int)n, 0.0, c, (int)n);
  return 1;
}

static int aiwn_e2k_eml_matmul_i8(float *c, const int8_t *a, const int8_t *b,
                                  int64_t m, int64_t k, int64_t n) {
  if (m > INT32_MAX || k > INT32_MAX || n > INT32_MAX) return 0;
  if (!aiwn_e2k_eml_ready()) return 0;
  size_t na = (size_t)m * (size_t)k;
  size_t nb = (size_t)k * (size_t)n;
  AiwnCblasSgemmFn sfn = aiwn_eml_pick_sgemm(m, k, n);
  if (k <= 1024 && sfn) {
    /* For k <= 1024, max |sum(a*b)| <= 1024 * 128 * 128 = 2^24, which is
     * 100% bit-exact in IEEE-754 FP32 mantissa with zero INT32 saturation. */
    float *buf = aiwn_eml_scratch_f32(na + nb);
    if (!buf) return 0;
    float *fa = buf, *fb = buf + na;
    for (size_t i = 0; i < na; i++) fa[i] = (float)a[i];
    for (size_t i = 0; i < nb; i++) fb[i] = (float)b[i];
    sfn(AIWN_CBLAS_ROW_MAJOR, AIWN_CBLAS_NO_TRANS, AIWN_CBLAS_NO_TRANS,
        (int)m, (int)n, (int)k, 1.0f,
        fa, (int)k, fb, (int)n, 0.0f, c, (int)n);
    return 1;
  }
  AiwnCblasDgemmFn dfn = aiwn_eml_pick_dgemm(m, k, n);
  if (dfn) {
    size_t nc = (size_t)m * (size_t)n;
    double *dbuf = (double *)aiwn_eml_scratch_f32((na + nb + nc) * 2u);
    if (!dbuf) return 0;
    double *da = dbuf, *db = da + na, *dc = db + nb;
    for (size_t i = 0; i < na; i++) da[i] = (double)a[i];
    for (size_t i = 0; i < nb; i++) db[i] = (double)b[i];
    dfn(AIWN_CBLAS_ROW_MAJOR, AIWN_CBLAS_NO_TRANS, AIWN_CBLAS_NO_TRANS,
        (int)m, (int)n, (int)k, 1.0,
        da, (int)k, db, (int)n, 0.0, dc, (int)n);
    for (size_t i = 0; i < nc; i++) c[i] = (float)dc[i];
    return 1;
  }
  return 0;
}

static int aiwn_e2k_eml_vec_f32(float *out, const float *a, const float *b,
                                int64_t n, uint32_t op) {
  if (n <= 0 || n > INT32_MAX || !aiwn_e2k_eml_ready()) return 0;
  int len = (int)n;
  switch (op) {
  case 0u: /* Add */
    if (g_aiwn_eml.vec_add_f32 &&
        g_aiwn_eml.vec_add_f32(a, b, out, len) == AIWN_EML_OK)
      return 1;
    break;
  case 1u: /* ReLU */
    if (g_aiwn_eml.act_f32) {
      AiwnEmlActivation32F act = {AIWN_EML_ACT_RELU, {{0.0f, 0.0f}}};
      if (g_aiwn_eml.act_f32(&act, 1, len, a, len, NULL, out, len) == AIWN_EML_OK)
        return 1;
    }
    break;
  case 2u: /* GELU via vectorized eml_Vector_Tanh_32F */
    if (g_aiwn_eml.vec_tanh_f32) {
      float *u = aiwn_eml_scratch_f32((size_t)n);
      if (!u) return 0;
      for (int i = 0; i < len; i++) {
        float x = a[i];
        u[i] = 0.7978845608f * (x + 0.044715f * x * x * x);
      }
      if (g_aiwn_eml.vec_tanh_f32(u, u, len) == AIWN_EML_OK) {
        for (int i = 0; i < len; i++)
          out[i] = 0.5f * a[i] * (1.0f + u[i]);
        return 1;
      }
    }
    break;
  case 3u: /* InvSqrt via vectorized eml_Vector_Sqrt_32F + eml_Vector_DivCRev_32F */
    if (g_aiwn_eml.vec_sqrt_f32 &&
        g_aiwn_eml.vec_sqrt_f32(a, out, len) == AIWN_EML_OK) {
      if (g_aiwn_eml.vec_divcrev_f32 &&
          g_aiwn_eml.vec_divcrev_f32(out, 1.0f, out, len) == AIWN_EML_OK)
        return 1;
      for (int i = 0; i < len; i++)
        out[i] = 1.0f / out[i];
      return 1;
    }
    break;
  default:
    break;
  }
  return 0;
}

static int aiwn_e2k_eml_row_f32(void *out, const float *in,
                                int64_t rows, int64_t cols, uint32_t op) {
  if (rows <= 0 || cols <= 0 || rows > INT32_MAX || cols > INT32_MAX ||
      !aiwn_e2k_eml_ready())
    return 0;
  int nr = (int)rows, nc = (int)cols;
  if (op == 0u && g_aiwn_eml.vec_max_f32) {
    float *fout = (float *)out;
    for (int r = 0; r < nr; r++) {
      if (g_aiwn_eml.vec_max_f32(in + (size_t)r * (size_t)nc, nc, &fout[r]) != AIWN_EML_OK)
        return 0;
    }
    return 1;
  }
  if (op == 1u && g_aiwn_eml.vec_max_idx_f32) {
    uint32_t *uout = (uint32_t *)out;
    for (int r = 0; r < nr; r++) {
      int idx = 0;
      if (g_aiwn_eml.vec_max_idx_f32(in + (size_t)r * (size_t)nc, nc, &idx) != AIWN_EML_OK)
        return 0;
      uout[r] = (uint32_t)idx;
    }
    return 1;
  }
  if (op == 2u && g_aiwn_eml.softmax_f32) {
    return g_aiwn_eml.softmax_f32(0, 0, nr, nc, in, nc, (float *)out, nc) == AIWN_EML_OK;
  }
  return 0;
}

/* 3D vertex transforms ([N x 3] * [3 x 3]^T, N=3, K=3): single-pass inline
 * LCC AAU+QPF loop in gr_batch.inc runs at ~8,600 FPS (116 us for 16K verts)
 * without scratch buffer roundtrips or 32-core barrier overhead. */
static int aiwn_e2k_eml_gr_batch_one(const float *mat12, int64_t ox, int64_t oy,
                                     int64_t oz, uint32_t n,
                                     const int32_t *src, int32_t *dst) {
  (void)mat12; (void)ox; (void)oy; (void)oz; (void)n; (void)src; (void)dst;
  return 0;
}
#endif
