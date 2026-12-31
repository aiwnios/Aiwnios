/* Zero-copy NVIDIA CUDA Driver-API + inline PTX coprocessor backend for:
 *  1) 1-launch-per-frame 3D graphics (`GrBatchFlush` via `AiwnCoprocBatchOps`),
 *     pinning `verts_out` ONCE via `cuMemHostRegister(DEVICEMAP)` so the GPU
 *     writes transformed 3D vertices directly into host memory with ZERO output copy!
 *  2) HolyC `NNPAMatMulF32` / `NNPAMatMulF64` / `NNPAMatMulI8` / `NNPAReduceMaxF32` /
 *     `NNPAArgMaxF32` tensor acceleration on x86-64 / AArch64 NVIDIA GPUs (e.g. RTX 3070).
 *
 * Dynamically loads `libcuda.so.1` (or WSL2 `/usr/lib/wsl/lib/libcuda.so.1`) at
 * runtime with zero build-time `-lcuda` or `nvcc` dependencies. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM

typedef int AiwnCUresult;
typedef int AiwnCUdevice;
typedef void *AiwnCUcontext, *AiwnCUmodule, *AiwnCUfunction;
typedef uint64_t AiwnCUdeviceptr;

#define AIWN_CUDA_WEAK __attribute__((weak))
extern AiwnCUresult cuInit(unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuDeviceGet(AiwnCUdevice *, int) AIWN_CUDA_WEAK;
extern AiwnCUresult cuDevicePrimaryCtxRetain(AiwnCUcontext *, AiwnCUdevice) AIWN_CUDA_WEAK;
extern AiwnCUresult cuDevicePrimaryCtxSetFlags_v2(AiwnCUdevice, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuCtxSetCurrent(AiwnCUcontext) AIWN_CUDA_WEAK;
extern AiwnCUresult cuModuleLoadData(AiwnCUmodule *, const void *) AIWN_CUDA_WEAK;
extern AiwnCUresult cuModuleGetFunction(AiwnCUfunction *, AiwnCUmodule, const char *) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemHostAlloc(void **, size_t, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemFreeHost(void *) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemAlloc_v2(AiwnCUdeviceptr *, size_t) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemFree_v2(AiwnCUdeviceptr) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemcpyHtoD_v2(AiwnCUdeviceptr, const void *, size_t) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemcpyDtoH_v2(void *, AiwnCUdeviceptr, size_t) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemHostRegister_v2(void *, size_t, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemHostGetDevicePointer_v2(AiwnCUdeviceptr *, void *, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuLaunchKernel(AiwnCUfunction, unsigned, unsigned, unsigned,
                                   unsigned, unsigned, unsigned, unsigned,
                                   void *, void **, void **) AIWN_CUDA_WEAK;
extern AiwnCUresult cuCtxSynchronize(void) AIWN_CUDA_WEAK;

typedef struct {
  float m[12];      /* row0[0..3], row1[4..7], row2[8..11] */
  int32_t ox, oy, oz;
  uint32_t v_end;   /* exclusive cumulative vertex index */
} AiwnCudaMeshParam; /* 64 bytes/mesh */

typedef struct {
  int ready;
  AiwnCUdevice dev;
  AiwnCUcontext ctx;
  AiwnCUmodule mod;
  AiwnCUfunction fn_gr_xform;
  AiwnCUfunction fn_gemm_f32;
  AiwnCUfunction fn_gemm_i8;
} AiwnCudaRuntime;

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wc23-extensions"
#endif
static const unsigned char AIWN_CUDA_RUNTIME_PTX[] = {
#if defined(__has_embed) && !defined(__APPLE__)
#  embed "cuda_runtime.ptx"
  ,
#endif
  0
};
#if defined(__clang__)
#  pragma clang diagnostic pop
#endif

/* Hoisted once-per-process AIWN_CUDA mode: 0=off, 1=default(on), 2=force low threshold. */
static inline int aiwn_cuda_mode(void) {
  static int mode = -1;
  int m = __atomic_load_n(&mode, __ATOMIC_ACQUIRE);
  if (__builtin_expect(m >= 0, 1)) return m;
  const char *e = getenv("AIWN_CUDA");
  if (e && e[0] == '0') m = 0;
  else if (e && (e[0] == '2' || e[0] == 'f' || e[0] == 'F')) m = 2;
  else m = 1;
  __atomic_store_n(&mode, m, __ATOMIC_RELEASE);
  return m;
}

static AiwnCudaRuntime *aiwn_cuda_rt(void) {
  static AiwnCudaRuntime rt;
  if (rt.ready != 0) return rt.ready > 0 ? &rt : NULL;
  if (!AIWN_CUDA_RUNTIME_PTX[0] || aiwn_cuda_mode() == 0 || !cuInit || !cuDeviceGet ||
      !cuDevicePrimaryCtxRetain || !cuCtxSetCurrent || !cuModuleLoadData ||
      !cuModuleGetFunction || !cuMemHostAlloc || !cuMemHostGetDevicePointer_v2 ||
      !cuLaunchKernel || !cuCtxSynchronize) {
    rt.ready = -1;
    return NULL;
  }
  if (cuInit(0) != 0 || cuDeviceGet(&rt.dev, 0) != 0) { rt.ready = -1; return NULL; }
  if (cuDevicePrimaryCtxSetFlags_v2) (void)cuDevicePrimaryCtxSetFlags_v2(rt.dev, 0x08u);
  if (cuDevicePrimaryCtxRetain(&rt.ctx, rt.dev) != 0 ||
      cuCtxSetCurrent(rt.ctx) != 0 ||
      cuModuleLoadData(&rt.mod, AIWN_CUDA_RUNTIME_PTX) != 0 ||
      cuModuleGetFunction(&rt.fn_gr_xform, rt.mod, "aiwn_ptx_gr_xform") != 0 ||
      cuModuleGetFunction(&rt.fn_gemm_f32, rt.mod, "aiwn_ptx_gemm_f32") != 0 ||
      cuModuleGetFunction(&rt.fn_gemm_i8,  rt.mod, "aiwn_ptx_gemm_i8") != 0) {
    rt.ready = -1;
    return NULL;
  }
  rt.ready = 1;
  return &rt;
}

typedef struct {
  void *h_ptr;
  AiwnCUdeviceptr d_ptr;
  size_t cap;
} AiwnCudaSlot;

static int aiwn_cuda_slot_ensure(AiwnCudaSlot *sl, size_t need) {
  if (sl->cap >= need) return 1;
  size_t sz = (need + 65535u) & ~(size_t)65535u;
  void *hp = NULL;
  AiwnCUdeviceptr dp = 0;
  if (cuMemHostAlloc(&hp, sz, 1u | 2u) != 0 ||
      cuMemHostGetDevicePointer_v2(&dp, hp, 0) != 0) {
    if (hp && cuMemFreeHost) cuMemFreeHost(hp);
    return 0;
  }
  if (sl->h_ptr && cuMemFreeHost) cuMemFreeHost(sl->h_ptr);
  sl->h_ptr = hp;
  sl->d_ptr = dp;
  sl->cap = sz;
  return 1;
}

/* Zero-copy 1-CUDA-launch-per-frame GrBatch transform callback! */
static int aiwn_cuda_gr_batch_transform(const AiwnGrBatchMesh *meshes, int nmeshes,
                                        int32_t *verts_out) {
  if (nmeshes <= 0) return 0;
  uint32_t total_v = 0;
  for (int m = 0; m < nmeshes; m++) total_v += meshes[m].v_cnt;
  int cmode = aiwn_cuda_mode();
  if (!cmode) return 0;
  uint32_t min_v = (cmode == 2) ? 16u : 256u;
  if (total_v < min_v || total_v > AIWN_GR_BATCH_MAX_VERTS) return 0;

  AiwnCudaRuntime *rt = aiwn_cuda_rt();
  if (!rt || cuCtxSetCurrent(rt->ctx) != 0) return 0;

  static _Thread_local AiwnCudaSlot gr_sl;
  static _Thread_local int32_t *pinned_vout;
  static _Thread_local AiwnCUdeviceptr d_vout;

  /* Pin verts_out ONCE per thread via cuMemHostRegister_v2(DEVICEMAP) so the GPU
   * writes transformed vertices DIRECTLY into verts_out with ZERO output copy! */
  if (pinned_vout != verts_out) {
    d_vout = 0;
    if (cuMemHostRegister_v2 &&
        cuMemHostRegister_v2(verts_out, sizeof(int32_t) * 3u * AIWN_GR_BATCH_MAX_VERTS, 1u | 2u) == 0 &&
        cuMemHostGetDevicePointer_v2(&d_vout, verts_out, 0) == 0) {
      pinned_vout = verts_out;
    }
  }

  size_t sz_mp  = (size_t)nmeshes * sizeof(AiwnCudaMeshParam);
  size_t sz_vin = (size_t)total_v * 3u * sizeof(int32_t);
  size_t sz_mid = ((size_t)total_v * sizeof(uint16_t) + 15u) & ~(size_t)15u;
  size_t sz_vo  = (pinned_vout == verts_out) ? 0u : sz_vin;
  if (!aiwn_cuda_slot_ensure(&gr_sl, sz_mp + sz_vin + sz_mid + sz_vo)) return 0;

  uint8_t *hb = (uint8_t *)gr_sl.h_ptr;
  AiwnCudaMeshParam *h_mp = (AiwnCudaMeshParam *)hb;
  int32_t  *h_vin = (int32_t *)(hb + sz_mp);
  uint16_t *h_mid = (uint16_t *)(hb + sz_mp + sz_vin);
  for (int m = 0; m < nmeshes; m++) {
    memcpy(h_mp[m].m, meshes[m].mat, 12u * sizeof(float));
    h_mp[m].ox = (int32_t)meshes[m].ox;
    h_mp[m].oy = (int32_t)meshes[m].oy;
    h_mp[m].oz = (int32_t)meshes[m].oz;
    h_mp[m].v_end = meshes[m].v_base + meshes[m].v_cnt;
    memcpy(h_vin + (size_t)meshes[m].v_base * 3u, meshes[m].verts_in,
           (size_t)meshes[m].v_cnt * 3u * sizeof(int32_t));
    uint16_t *mp = h_mid + meshes[m].v_base;
    for (uint32_t vi = 0; vi < meshes[m].v_cnt; vi++) mp[vi] = (uint16_t)m;
  }

  AiwnCUdeviceptr d_mp  = gr_sl.d_ptr;
  AiwnCUdeviceptr d_vin = gr_sl.d_ptr + sz_mp;
  AiwnCUdeviceptr d_mid = d_vin + sz_vin;
  AiwnCUdeviceptr d_out = (pinned_vout == verts_out) ? d_vout : (d_mid + sz_mid);
  uint32_t nv = total_v;
  void *args[] = {&d_out, &d_vin, &d_mp, &d_mid, &nv};
  unsigned blocks = (total_v + 1023u) >> 10;
  if (cuLaunchKernel(rt->fn_gr_xform, blocks, 1u, 1u, 1024u, 1u, 1u, 0u,
                     NULL, args, NULL) != 0 ||
      cuCtxSynchronize() != 0)
    return 0;
  if (pinned_vout != verts_out)
    memcpy(verts_out, hb + sz_mp + sz_vin + sz_mid, sz_vin);
  return 1;
}

static const AiwnCoprocBatchOps aiwn_cuda_gr_ops = {
  "nvidia-cuda-ptx-grbatch",
  aiwn_cuda_gr_batch_transform
};

__attribute__((constructor)) static void aiwn_cuda_auto_register(void) {
  if (aiwn_cuda_rt() != NULL)
    AiwnRegisterCoprocBatchOps(&aiwn_cuda_gr_ops);
}

static int aiwn_cuda_vram_ensure(AiwnCUdeviceptr *dptr, size_t *dcap, size_t need) {
  if (!cuMemAlloc_v2 || !cuMemcpyHtoD_v2 || !cuMemcpyDtoH_v2) return 0;
  if (*dcap >= need) return 1;
  size_t sz = (need + 65535u) & ~(size_t)65535u;
  AiwnCUdeviceptr np = 0;
  if (cuMemAlloc_v2(&np, sz) != 0) return 0;
  if (*dptr && cuMemFree_v2) cuMemFree_v2(*dptr);
  *dptr = np;
  *dcap = sz;
  return 1;
}

static int aiwn_cuda_matmul_f32(float *c, const float *a, const float *b,
                                int64_t m, int64_t k, int64_t n) {
  if (m * k * n < 4096) return 0;
  AiwnCudaRuntime *rt = aiwn_cuda_rt();
  if (!rt || cuCtxSetCurrent(rt->ctx) != 0) return 0;
  size_t sa = (size_t)m * (size_t)k * sizeof(float);
  size_t sb = (size_t)k * (size_t)n * sizeof(float);
  size_t sc = (size_t)m * (size_t)n * sizeof(float);
  /* Use 448 GB/s GDDR6 VRAM for multi-tile GEMM reuse when >= 64KB; zero-copy UVA for small! */
  static _Thread_local AiwnCUdeviceptr vram_p;
  static _Thread_local size_t vram_c;
  if (sa + sb + sc >= 65536u && aiwn_cuda_vram_ensure(&vram_p, &vram_c, sa + sb + sc)) {
    AiwnCUdeviceptr da = vram_p, db = da + sa, dc = db + sb;
    if (cuMemcpyHtoD_v2(da, a, sa) == 0 && cuMemcpyHtoD_v2(db, b, sb) == 0) {
      uint32_t um = (uint32_t)m, uk = (uint32_t)k, un = (uint32_t)n;
      void *args[] = {&dc, &da, &db, &um, &uk, &un};
      unsigned gx = (un + 63u) >> 6, gy = (um + 63u) >> 6;
      if (cuLaunchKernel(rt->fn_gemm_f32, gx, gy, 1u, 16u, 16u, 1u, 0u,
                         NULL, args, NULL) == 0 &&
          cuMemcpyDtoH_v2(c, dc, sc) == 0)
        return 1;
    }
  }
  static _Thread_local AiwnCudaSlot gemm_sl;
  if (!aiwn_cuda_slot_ensure(&gemm_sl, sa + sb + sc)) return 0;
  uint8_t *hb = (uint8_t *)gemm_sl.h_ptr;
  memcpy(hb, a, sa);
  memcpy(hb + sa, b, sb);
  AiwnCUdeviceptr da = gemm_sl.d_ptr, db = da + sa, dc = db + sb;
  uint32_t um = (uint32_t)m, uk = (uint32_t)k, un = (uint32_t)n;
  void *args[] = {&dc, &da, &db, &um, &uk, &un};
  unsigned gx = (un + 63u) >> 6, gy = (um + 63u) >> 6;
  if (cuLaunchKernel(rt->fn_gemm_f32, gx, gy, 1u, 16u, 16u, 1u, 0u,
                     NULL, args, NULL) != 0 ||
      cuCtxSynchronize() != 0)
    return 0;
  memcpy(c, hb + sa + sb, sc);
  return 1;
}

static int aiwn_cuda_matmul_i8(float *c, const int8_t *a, const int8_t *b,
                               int64_t m, int64_t k, int64_t n) {
  if (m * k * n < 4096) return 0;
  AiwnCudaRuntime *rt = aiwn_cuda_rt();
  if (!rt || cuCtxSetCurrent(rt->ctx) != 0) return 0;
  size_t sa = ((size_t)m * (size_t)k + 15u) & ~(size_t)15u;
  size_t sb = ((size_t)k * (size_t)n + 15u) & ~(size_t)15u;
  size_t sc = (size_t)m * (size_t)n * sizeof(float);
  static _Thread_local AiwnCUdeviceptr vram_i8;
  static _Thread_local size_t vram_i8_c;
  if (sa + sb + sc >= 32768u && aiwn_cuda_vram_ensure(&vram_i8, &vram_i8_c, sa + sb + sc)) {
    AiwnCUdeviceptr da = vram_i8, db = da + sa, dc = db + sb;
    if (cuMemcpyHtoD_v2(da, a, (size_t)m * (size_t)k) == 0 &&
        cuMemcpyHtoD_v2(db, b, (size_t)k * (size_t)n) == 0) {
      uint32_t um = (uint32_t)m, uk = (uint32_t)k, un = (uint32_t)n;
      void *args[] = {&dc, &da, &db, &um, &uk, &un};
      unsigned gx = (un + 63u) >> 6, gy = (um + 63u) >> 6;
      if (cuLaunchKernel(rt->fn_gemm_i8, gx, gy, 1u, 16u, 16u, 1u, 0u,
                         NULL, args, NULL) == 0 &&
          cuMemcpyDtoH_v2(c, dc, sc) == 0)
        return 1;
    }
  }
  static _Thread_local AiwnCudaSlot i8_sl;
  if (!aiwn_cuda_slot_ensure(&i8_sl, sa + sb + sc)) return 0;
  uint8_t *hb = (uint8_t *)i8_sl.h_ptr;
  memcpy(hb, a, (size_t)m * (size_t)k);
  memcpy(hb + sa, b, (size_t)k * (size_t)n);
  AiwnCUdeviceptr da = i8_sl.d_ptr, db = da + sa, dc = db + sb;
  uint32_t um = (uint32_t)m, uk = (uint32_t)k, un = (uint32_t)n;
  void *args[] = {&dc, &da, &db, &um, &uk, &un};
  unsigned gx = (un + 63u) >> 6, gy = (um + 63u) >> 6;
  if (cuLaunchKernel(rt->fn_gemm_i8, gx, gy, 1u, 16u, 16u, 1u, 0u,
                     NULL, args, NULL) != 0 ||
      cuCtxSynchronize() != 0)
    return 0;
  memcpy(c, hb + sa + sb, sc);
  return 1;
}
#endif
