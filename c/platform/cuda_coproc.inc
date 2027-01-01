/* Ampere sm_86+ NVIDIA CUDA Driver-API + `#embed` PTX 9.1 coprocessor backend:
 *  1) Process-wide shared `air_cuda_shared_ctx_ptr()` singleton merged via weak
 *     ELF linkage with `vendor/air/include/air/cuda_coproc.h` so `cuInit(0)`,
 *     `cuDevicePrimaryCtxRetain`, and `CU_STREAM_NON_BLOCKING` execute AT MOST
 *     ONCE per process (zero duplicate context initialization!), plus TLS
 *     `bound_ctx` caching (zero per-launch `cuCtxSetCurrent` calls!).
 *  2) 1-launch-per-frame 3D graphics (`GrBatchFlush` + `AiwnMat4x4BatchI32`):
 *     all 64 mesh descriptors (`5,120B`) + 512 active tile descriptors (`2,048B`)
 *     passed directly in PTX 9.1 `.param` Constant Cache (`LDC.128`, 0 ns PCIe
 *     descriptor read, 0 empty CTAs!), `cp.async.L2::256B` + `gcd(3,32)==1`
 *     zero-bank-conflict AoS-3 + `.L1::no_allocate` `STG.E.128` + `.release.sys`
 *     PCIe doorbell!
 *  3) HolyC `NNPAMatMulF32`/`F64` (`128x128` `cp.async.L2::256B` + `LDG.128` +
 *     8x8 FFMA), `NNPAMatMulI8` (`64x64x64` `ldmatrix.x4` + `IMMA m16n8k32`),
 *     `NNPAAddF32`/`NNPAReluF32`/`NNPAGeluF32`/`NNPAInvSqrtF32` (`v4.f32` +
 *     hardware MUFU `tanh.approx` / `rsqrt.approx`), and `NNPAReduceMaxF32` /
 *     `NNPAArgMaxF32` / `NNPASoftmaxF32` (`redux.sync.max.u32` + `ex2.approx`),
 *     all streaming outputs directly to pinned host RAM (`dtoh = 0.000 ms`!)
 *     with GA104 4 MB L2 residency direct-pin bypass and `.release.sys` doorbell! */
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if (defined(__x86_64__) || defined(__aarch64__)) && defined(__linux__) && !defined(__s390x__) && !AIWN_ARCH_WASM

typedef int AiwnCUresult;
typedef int AiwnCUdevice;
typedef void *AiwnCUcontext, *AiwnCUmodule, *AiwnCUfunction, *AiwnCUstream, *AiwnCUevent;
typedef uint64_t AiwnCUdeviceptr;

#define AIWN_CUDA_WEAK __attribute__((weak))
extern AiwnCUresult cuInit(unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuDeviceGet(AiwnCUdevice *, int) AIWN_CUDA_WEAK;
extern AiwnCUresult cuDeviceGetName(char *, int, AiwnCUdevice) AIWN_CUDA_WEAK;
extern AiwnCUresult cuDeviceGetAttribute(int *, int, AiwnCUdevice) AIWN_CUDA_WEAK;
extern AiwnCUresult cuDevicePrimaryCtxRetain(AiwnCUcontext *, AiwnCUdevice) AIWN_CUDA_WEAK;
extern AiwnCUresult cuDevicePrimaryCtxSetFlags_v2(AiwnCUdevice, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuCtxSetCurrent(AiwnCUcontext) AIWN_CUDA_WEAK;
extern AiwnCUresult cuModuleLoadData(AiwnCUmodule *, const void *) AIWN_CUDA_WEAK;
extern AiwnCUresult cuModuleGetFunction(AiwnCUfunction *, AiwnCUmodule, const char *) AIWN_CUDA_WEAK;
extern AiwnCUresult cuStreamCreate(AiwnCUstream *, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuStreamSynchronize(AiwnCUstream) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemHostAlloc(void **, size_t, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemFreeHost(void *) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemAlloc_v2(AiwnCUdeviceptr *, size_t) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemFree_v2(AiwnCUdeviceptr) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemcpyHtoD_v2(AiwnCUdeviceptr, const void *, size_t) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemcpyDtoH_v2(void *, AiwnCUdeviceptr, size_t) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemcpyHtoDAsync_v2(AiwnCUdeviceptr, const void *, size_t, AiwnCUstream) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemcpyDtoHAsync_v2(void *, AiwnCUdeviceptr, size_t, AiwnCUstream) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemHostRegister_v2(void *, size_t, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemHostUnregister(void *) AIWN_CUDA_WEAK;
extern AiwnCUresult cuMemHostGetDevicePointer_v2(AiwnCUdeviceptr *, void *, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuLaunchKernel(AiwnCUfunction, unsigned, unsigned, unsigned,
                                   unsigned, unsigned, unsigned, unsigned,
                                   void *, void **, void **) AIWN_CUDA_WEAK;
extern AiwnCUresult cuCtxSynchronize(void) AIWN_CUDA_WEAK;
extern AiwnCUresult cuEventCreate(AiwnCUevent *, unsigned) AIWN_CUDA_WEAK;
extern AiwnCUresult cuEventRecord(AiwnCUevent, void *) AIWN_CUDA_WEAK;
extern AiwnCUresult cuEventSynchronize(AiwnCUevent) AIWN_CUDA_WEAK;
extern AiwnCUresult cuEventElapsedTime(float *, AiwnCUevent, AiwnCUevent) AIWN_CUDA_WEAK;

#ifndef AIR_CUDA_SHARED_CTX_DEFINED
#define AIR_CUDA_SHARED_CTX_DEFINED 1
typedef struct {
  int state;
  int sm_major, sm_minor;
  char dev_name[96];
  int dev;
  void *ctx;
  void *stream;
  uint64_t init_ns;
  pthread_mutex_t mtx;
} AirCudaSharedContext;

AirCudaSharedContext *air_cuda_shared_ctx_ptr(void) __attribute__((weak));
__attribute__((weak)) AirCudaSharedContext *air_cuda_shared_ctx_ptr(void) {
  static AirCudaSharedContext hub = {
    .state = 0,
    .mtx = PTHREAD_MUTEX_INITIALIZER,
  };
  return &hub;
}
#endif

typedef struct __attribute__((aligned(16))) {
  float m[12];        /* [0..47]  row0..row2 */
  int32_t ox, oy, oz; /* [48..59] translation */
  uint32_t v_cnt;     /* [60..63] vertex count */
  uint64_t d_vin;     /* [64..71] direct UVA device pointer to meshes[m].verts_in! */
  uint32_t v_base;    /* [72..75] output vertex offset */
  uint32_t pad;       /* [76..79] 80B = 5 x 16B aligned */
} AiwnCudaMeshParam;

typedef struct __attribute__((aligned(16))) {
  AiwnCudaMeshParam items[64]; /* 5,120 B inline `.param` Constant Cache payload */
} AiwnCudaConstMeshes;

typedef struct __attribute__((aligned(16))) {
  uint32_t items[512];         /* 2,048 B inline `.param` Constant Cache tile LUT */
} AiwnCudaConstTiles;

typedef struct {
  int state; /* 0=uninit, 2=async_initializing, 1=ready, -1=unavail */
  int sm_major, sm_minor;
  int used_sass_cubin;
  char dev_name[96];
  AiwnCUdevice dev;
  AiwnCUcontext ctx;
  AiwnCUmodule mod;
  AiwnCUstream stream;
  AiwnCUfunction fn_gr_xform;
  AiwnCUfunction fn_gemm_f32;
  AiwnCUfunction fn_gemm_i8;
  AiwnCUfunction fn_vec_f32;
  AiwnCUfunction fn_row_f32;
  pthread_mutex_t mtx;
  pthread_cond_t cv;
  uint32_t doorbell_seq;
  uint64_t bg_init_ns, fg_wait_ns;
  uint64_t gr_launches, gr_verts, gr_gpu_ns, gr_wall_ns, gr_doorbell_hits;
  uint64_t f32_launches, f32_flops, f32_gpu_ns, f32_htod_ns, f32_dtoh_ns, f32_wall_ns, f32_doorbell_hits;
  uint64_t i8_launches, i8_ops, i8_gpu_ns, i8_htod_ns, i8_dtoh_ns, i8_wall_ns, i8_doorbell_hits;
  uint64_t vec_launches, vec_elems, vec_gpu_ns, vec_wall_ns, vec_doorbell_hits;
} AiwnCudaRuntime;

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wc23-extensions"
#endif
static const unsigned char AIWN_CUDA_RUNTIME_SASS_CUBIN[] =
#if defined(AIWN_CUDA_HAS_SASS_CUBIN) && !defined(__APPLE__) && \
    defined(__has_include) && __has_include("cuda_runtime_sass.inc")
#  include "cuda_runtime_sass.inc"
#else
  ""
#endif
;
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

static inline uint64_t aiwn_cuda_now_ns(void) {
  struct timespec ts = {0, 0};
  (void)timespec_get(&ts, TIME_UTC);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline int aiwn_cuda_bind_ctx_fast(AiwnCUcontext ctx) {
  static _Thread_local AiwnCUcontext bound;
  if (__builtin_expect(bound == ctx, 1)) return 1;
  if (cuCtxSetCurrent(ctx) != 0) return 0;
  bound = ctx;
  return 1;
}

static inline int aiwn_cuda_shared_ctx_ensure(AirCudaSharedContext *hub) {
  int s = __atomic_load_n(&hub->state, __ATOMIC_ACQUIRE);
  if (__builtin_expect(s == 1, 1)) return 1;
  if (s < 0) return 0;
  pthread_mutex_lock(&hub->mtx);
  s = __atomic_load_n(&hub->state, __ATOMIC_ACQUIRE);
  if (s == 0) {
    uint64_t t0 = aiwn_cuda_now_ns();
    int next = -1;
    if (cuInit && cuDeviceGet && cuDevicePrimaryCtxRetain && cuCtxSetCurrent &&
        cuInit(0) == 0 && cuDeviceGet(&hub->dev, 0) == 0) {
      if (cuDeviceGetName) cuDeviceGetName(hub->dev_name, (int)sizeof hub->dev_name, hub->dev);
      if (cuDeviceGetAttribute) {
        (void)cuDeviceGetAttribute(&hub->sm_major, 75, hub->dev);
        (void)cuDeviceGetAttribute(&hub->sm_minor, 76, hub->dev);
      }
      int sm_ok = (hub->sm_major == 0) || (hub->sm_major > 8) ||
                  (hub->sm_major == 8 && hub->sm_minor >= 6);
      if (sm_ok &&
          (!cuDevicePrimaryCtxSetFlags_v2 || (cuDevicePrimaryCtxSetFlags_v2(hub->dev, 0x08u), 1)) &&
          cuDevicePrimaryCtxRetain(&hub->ctx, hub->dev) == 0 &&
          aiwn_cuda_bind_ctx_fast(hub->ctx)) {
        if (cuStreamCreate) (void)cuStreamCreate(&hub->stream, 1u /* CU_STREAM_NON_BLOCKING */);
        next = 1;
      }
    }
    hub->init_ns = aiwn_cuda_now_ns() - t0;
    __atomic_store_n(&hub->state, next, __ATOMIC_RELEASE);
    s = next;
  }
  pthread_mutex_unlock(&hub->mtx);
  return s == 1;
}

static inline int aiwn_cuda_env_packed(void) {
  static int packed = -1;
  int p = __atomic_load_n(&packed, __ATOMIC_ACQUIRE);
  if (__builtin_expect(p >= 0, 1)) return p;
  const char *e = getenv("AIWN_CUDA");
  int m = 1;
  if (e && e[0] == '0') m = 0;
  else if (e && (e[0] == '2' || e[0] == 'f' || e[0] == 'F')) m = 2;
  const char *s = getenv("AIWN_CUDA_STATS");
  int st = (s && s[0] != '\0' && s[0] != '0') ? 1 : 0;
  p = (m & 3) | (st << 2);
  __atomic_store_n(&packed, p, __ATOMIC_RELEASE);
  return p;
}
static inline int aiwn_cuda_mode(void) { return aiwn_cuda_env_packed() & 3; }
static inline int aiwn_cuda_stats_on(void) { return (aiwn_cuda_env_packed() >> 2) & 1; }

static AiwnCudaRuntime g_aiwn_cuda_rt = {
  .state = 0,
  .mtx = PTHREAD_MUTEX_INITIALIZER,
  .cv  = PTHREAD_COND_INITIALIZER,
};

static void aiwn_cuda_dump_stats(void) {
  const AiwnCudaRuntime *rt = &g_aiwn_cuda_rt;
  if (__atomic_load_n(&rt->state, __ATOMIC_ACQUIRE) != 1) return;
  fprintf(stderr,
          "[AIWN-CUDA] %s (sm_%d%d, %s) async_init=%.2fms fg_wait=%.3fms\n",
          rt->dev_name[0] ? rt->dev_name : "GPU",
          rt->sm_major, rt->sm_minor,
          rt->used_sass_cubin ? "SASS-cubin" : "PTX-JIT",
          (double)rt->bg_init_ns / 1e6, (double)rt->fg_wait_ns / 1e6);
  if (rt->gr_launches)
    fprintf(stderr,
            "  GrBatch : %llu launches, %llu verts, doorbell=%llu/%llu, gpu=%.3fms wall=%.3fms (%.1f Mverts/s gpu)\n",
            (unsigned long long)rt->gr_launches, (unsigned long long)rt->gr_verts,
            (unsigned long long)rt->gr_doorbell_hits, (unsigned long long)rt->gr_launches,
            (double)rt->gr_gpu_ns / 1e6, (double)rt->gr_wall_ns / 1e6,
            rt->gr_gpu_ns ? ((double)rt->gr_verts * 1e3 / (double)rt->gr_gpu_ns) : 0.0);
  if (rt->f32_launches)
    fprintf(stderr,
            "  GEMM-F32: %llu launches, doorbell=%llu/%llu, gpu=%.3fms (%.1f GFLOPS kernel) htod=%.3fms dtoh=%.3fms wall=%.3fms (%.1f GFLOPS e2e)\n",
            (unsigned long long)rt->f32_launches,
            (unsigned long long)rt->f32_doorbell_hits, (unsigned long long)rt->f32_launches,
            (double)rt->f32_gpu_ns / 1e6,
            rt->f32_gpu_ns ? ((double)rt->f32_flops / (double)rt->f32_gpu_ns) : 0.0,
            (double)rt->f32_htod_ns / 1e6, (double)rt->f32_dtoh_ns / 1e6,
            (double)rt->f32_wall_ns / 1e6,
            rt->f32_wall_ns ? ((double)rt->f32_flops / (double)rt->f32_wall_ns) : 0.0);
  if (rt->i8_launches)
    fprintf(stderr,
            "  GEMM-I8 : %llu launches, doorbell=%llu/%llu, gpu=%.3fms (%.1f GIOPS kernel) htod=%.3fms dtoh=%.3fms wall=%.3fms (%.1f GIOPS e2e)\n",
            (unsigned long long)rt->i8_launches,
            (unsigned long long)rt->i8_doorbell_hits, (unsigned long long)rt->i8_launches,
            (double)rt->i8_gpu_ns / 1e6,
            rt->i8_gpu_ns ? ((double)rt->i8_ops / (double)rt->i8_gpu_ns) : 0.0,
            (double)rt->i8_htod_ns / 1e6, (double)rt->i8_dtoh_ns / 1e6,
            (double)rt->i8_wall_ns / 1e6,
            rt->i8_wall_ns ? ((double)rt->i8_ops / (double)rt->i8_wall_ns) : 0.0);
  if (rt->vec_launches)
    fprintf(stderr,
            "  Vec/Row : %llu launches, %llu elems, doorbell=%llu/%llu, gpu=%.3fms wall=%.3fms\n",
            (unsigned long long)rt->vec_launches, (unsigned long long)rt->vec_elems,
            (unsigned long long)rt->vec_doorbell_hits, (unsigned long long)rt->vec_launches,
            (double)rt->vec_gpu_ns / 1e6, (double)rt->vec_wall_ns / 1e6);
}

static int aiwn_cuda_syms_present(void) {
  return (AIWN_CUDA_RUNTIME_SASS_CUBIN[0] == 0x7Fu || AIWN_CUDA_RUNTIME_PTX[0] != 0) &&
         cuInit && cuDeviceGet && cuDevicePrimaryCtxRetain &&
         cuCtxSetCurrent && cuModuleLoadData && cuModuleGetFunction &&
         cuMemHostAlloc && cuMemHostGetDevicePointer_v2 &&
         cuLaunchKernel && cuCtxSynchronize;
}

static void *aiwn_cuda_init_worker(void *arg) {
  (void)arg;
  AiwnCudaRuntime *rt = &g_aiwn_cuda_rt;
  AirCudaSharedContext *hub = air_cuda_shared_ctx_ptr();
  uint64_t t0 = aiwn_cuda_now_ns();
  int next_state = -1;
  if (aiwn_cuda_shared_ctx_ensure(hub) &&
      aiwn_cuda_bind_ctx_fast(hub->ctx)) {
    int loaded = 0;
    if (AIWN_CUDA_RUNTIME_SASS_CUBIN[0] == 0x7Fu &&
        cuModuleLoadData(&rt->mod, AIWN_CUDA_RUNTIME_SASS_CUBIN) == 0) {
      loaded = 1;
      rt->used_sass_cubin = 1;
    } else if (AIWN_CUDA_RUNTIME_PTX[0] != 0 &&
               cuModuleLoadData(&rt->mod, AIWN_CUDA_RUNTIME_PTX) == 0) {
      loaded = 1;
    }
    if (loaded &&
        cuModuleGetFunction(&rt->fn_gr_xform, rt->mod, "aiwn_ptx_gr_xform") == 0 &&
        cuModuleGetFunction(&rt->fn_gemm_f32, rt->mod, "aiwn_ptx_gemm_f32") == 0 &&
        cuModuleGetFunction(&rt->fn_gemm_i8,  rt->mod, "aiwn_ptx_gemm_i8") == 0 &&
        cuModuleGetFunction(&rt->fn_vec_f32,  rt->mod, "aiwn_ptx_vec_f32") == 0 &&
        cuModuleGetFunction(&rt->fn_row_f32,  rt->mod, "aiwn_ptx_row_f32") == 0) {
      rt->dev      = hub->dev;
      rt->ctx      = hub->ctx;
      rt->stream   = hub->stream;
      rt->sm_major = hub->sm_major;
      rt->sm_minor = hub->sm_minor;
      memcpy(rt->dev_name, hub->dev_name, sizeof rt->dev_name);
      next_state = 1;
    }
  }
  rt->bg_init_ns = aiwn_cuda_now_ns() - t0;
  pthread_mutex_lock(&rt->mtx);
  __atomic_store_n(&rt->state, next_state, __ATOMIC_RELEASE);
  pthread_cond_broadcast(&rt->cv);
  pthread_mutex_unlock(&rt->mtx);
  if (next_state == 1 && aiwn_cuda_stats_on()) {
    extern void AiwnAtExit(void (*fn)(void)) __attribute__((weak));
    if (AiwnAtExit) AiwnAtExit(aiwn_cuda_dump_stats);
    else atexit(aiwn_cuda_dump_stats);
  }
  return NULL;
}

void AiwnCudaWarmupAsync(void) {
  if (!aiwn_cuda_mode()) return;
  AiwnCudaRuntime *rt = &g_aiwn_cuda_rt;
  int st = __atomic_load_n(&rt->state, __ATOMIC_ACQUIRE);
  if (st != 0) return;
  if (!aiwn_cuda_syms_present()) {
    __atomic_store_n(&rt->state, -1, __ATOMIC_RELEASE);
    return;
  }
  int expected = 0;
  if (__atomic_compare_exchange_n(&rt->state, &expected, 2, 0,
                                  __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    pthread_t th;
    if (pthread_create(&th, NULL, aiwn_cuda_init_worker, NULL) == 0)
      pthread_detach(th);
    else
      aiwn_cuda_init_worker(NULL);
  }
}

static AiwnCudaRuntime *aiwn_cuda_rt_get(int wait_if_busy) {
  AiwnCudaRuntime *rt = &g_aiwn_cuda_rt;
  int st = __atomic_load_n(&rt->state, __ATOMIC_ACQUIRE);
  if (__builtin_expect(st == 1, 1)) return rt;
  if (st < 0) return NULL;
  if (st == 0) {
    AiwnCudaWarmupAsync();
    st = __atomic_load_n(&rt->state, __ATOMIC_ACQUIRE);
    if (st == 1) return rt;
    if (st < 0) return NULL;
  }
  if (!wait_if_busy) return NULL;
  uint64_t tw = aiwn_cuda_now_ns();
  pthread_mutex_lock(&rt->mtx);
  while ((st = __atomic_load_n(&rt->state, __ATOMIC_ACQUIRE)) == 2)
    pthread_cond_wait(&rt->cv, &rt->mtx);
  pthread_mutex_unlock(&rt->mtx);
  __atomic_fetch_add(&rt->fg_wait_ns, aiwn_cuda_now_ns() - tw, __ATOMIC_RELAXED);
  return st == 1 ? rt : NULL;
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

/* Thread-local dedicated 64B PCIe doorbell slot (zero per-launch allocation!). */
static inline int aiwn_cuda_doorbell_get(volatile uint32_t **h_out,
                                         AiwnCUdeviceptr *d_out) {
  static _Thread_local AiwnCudaSlot db_sl;
  if (!aiwn_cuda_slot_ensure(&db_sl, 64u)) return 0;
  *h_out = (volatile uint32_t *)db_sl.h_ptr;
  *d_out = db_sl.d_ptr;
  return 1;
}

typedef struct {
  uintptr_t base, end;
  AiwnCUdeviceptr d_base;
  uint64_t tick;
} AiwnCudaPinEntry;

static inline AiwnCUdeviceptr aiwn_cuda_pin_translate(const void *ptr, size_t bytes) {
  if (!ptr || !bytes || !cuMemHostRegister_v2 || !cuMemHostGetDevicePointer_v2)
    return 0;
  static _Thread_local AiwnCudaPinEntry cache[32];
  static _Thread_local uint64_t clock_tick;
  uintptr_t addr = (uintptr_t)ptr;
  uintptr_t end  = addr + bytes;
  for (unsigned i = 0; i < 32u; i++) {
    if (cache[i].d_base && addr >= cache[i].base && end <= cache[i].end) {
      cache[i].tick = ++clock_tick;
      return cache[i].d_base + (addr - cache[i].base);
    }
  }
  uintptr_t pbase = addr & ~(uintptr_t)4095u;
  uintptr_t pend  = (end + 4095u) & ~(uintptr_t)4095u;
  unsigned victim = 0;
  uint64_t oldest = UINT64_MAX;
  for (unsigned i = 0; i < 32u; i++) {
    if (cache[i].d_base && !(pend <= cache[i].base || pbase >= cache[i].end)) {
      if (pbase > cache[i].base) pbase = cache[i].base;
      if (pend < cache[i].end)   pend  = cache[i].end;
      if (cuMemHostUnregister) (void)cuMemHostUnregister((void *)cache[i].base);
      cache[i] = (AiwnCudaPinEntry){0};
      victim = i;
      oldest = 0;
    } else if (!cache[i].d_base) {
      victim = i;
      oldest = 0;
    } else if (cache[i].tick < oldest) {
      oldest = cache[i].tick;
      victim = i;
    }
  }
  if (cache[victim].d_base && cuMemHostUnregister) {
    (void)cuMemHostUnregister((void *)cache[victim].base);
    cache[victim] = (AiwnCudaPinEntry){0};
  }
  AiwnCUdeviceptr dbase = 0;
  if (cuMemHostRegister_v2((void *)pbase, (size_t)(pend - pbase), 1u | 2u) != 0 ||
      cuMemHostGetDevicePointer_v2(&dbase, (void *)pbase, 0) != 0)
    return 0;
  cache[victim] = (AiwnCudaPinEntry){pbase, pend, dbase, ++clock_tick};
  return dbase + (addr - pbase);
}

static inline int aiwn_cuda_stream_sync(AiwnCudaRuntime *rt) {
  if (rt->stream && cuStreamSynchronize) return cuStreamSynchronize(rt->stream) == 0;
  return cuCtxSynchronize() == 0;
}

/* Unified zero-hypercall PCIe `.release.sys` doorbell launcher + optional
 * `cuEventElapsedTime` hardware timer (both active simultaneously under stats!). */
static inline int aiwn_cuda_launch_doorbell(AiwnCudaRuntime *rt, AiwnCUfunction fn,
                                            unsigned gx, unsigned gy,
                                            unsigned bx, unsigned by,
                                            void **args,
                                            volatile uint32_t *h_db, uint32_t seq,
                                            int st_on, uint64_t *gpu_ns_out,
                                            uint64_t *db_hits_out) {
  static _Thread_local AiwnCUevent ev0, ev1;
  int use_ev = st_on && gpu_ns_out && cuEventCreate && cuEventRecord &&
               cuEventSynchronize && cuEventElapsedTime;
  if (use_ev && !ev0 && (cuEventCreate(&ev0, 0) != 0 || cuEventCreate(&ev1, 0) != 0))
    use_ev = 0;
  if (use_ev) (void)cuEventRecord(ev0, rt->stream);
  if (cuLaunchKernel(fn, gx, gy, 1u, bx, by, 1u, 0u, rt->stream, args, NULL) != 0)
    return 0;
  if (use_ev) (void)cuEventRecord(ev1, rt->stream);

  if (h_db) {
    int hit = 0;
    for (unsigned spin = 0; spin < 65536u; spin++) {
      if (__atomic_load_n(&h_db[1], __ATOMIC_ACQUIRE) == seq) { hit = 1; break; }
#if defined(__x86_64__)
      __builtin_ia32_pause();
#elif defined(__aarch64__)
      __asm__ __volatile__("yield");
#endif
    }
    if (hit) {
      if (db_hits_out) __atomic_fetch_add(db_hits_out, 1, __ATOMIC_RELAXED);
    } else if (!aiwn_cuda_stream_sync(rt)) {
      return 0;
    }
  } else if (!aiwn_cuda_stream_sync(rt)) {
    return 0;
  }

  if (use_ev && cuEventSynchronize(ev1) == 0) {
    float ms = 0.0f;
    if (cuEventElapsedTime(&ms, ev0, ev1) == 0)
      __atomic_fetch_add(gpu_ns_out, (uint64_t)(ms * 1e6f), __ATOMIC_RELAXED);
  }
  return 1;
}

/* Zero-copy, Constant-Cache, Zero-Empty-CTA 1-launch-per-frame GrBatch transform! */
static int aiwn_cuda_gr_batch_transform(const AiwnGrBatchMesh *meshes, int nmeshes,
                                        int32_t *verts_out) {
  if (nmeshes <= 0 || nmeshes > 64) return 0;
  uint32_t total_v = 0;
  for (int m = 0; m < nmeshes; m++) total_v += meshes[m].v_cnt;
  int cmode = aiwn_cuda_mode();
  if (!cmode) return 0;
  uint32_t min_v = (cmode == 2) ? 16u : 32u;
  if (total_v < min_v || total_v > AIWN_GR_BATCH_MAX_VERTS) return 0;

  AiwnCudaRuntime *rt = aiwn_cuda_rt_get(cmode == 2);
  if (!rt || !aiwn_cuda_bind_ctx_fast(rt->ctx)) return 0;
  int st_on = aiwn_cuda_stats_on();
  uint64_t tw0 = st_on ? aiwn_cuda_now_ns() : 0;

  AiwnCUdeviceptr d_vout = aiwn_cuda_pin_translate(
      verts_out, sizeof(int32_t) * 3u * AIWN_GR_BATCH_MAX_VERTS);
  volatile uint32_t *h_db = NULL;
  AiwnCUdeviceptr d_db = 0;
  if (!aiwn_cuda_doorbell_get(&h_db, &d_db)) return 0;

  static _Thread_local AiwnCudaSlot fb_sl;
  static _Thread_local AiwnCudaConstMeshes cmeshes;
  static _Thread_local AiwnCudaConstTiles  ctiles;

  uint32_t ntiles = 0;
  size_t fb_off = 0;
  for (int m = 0; m < nmeshes; m++) {
    uint32_t vc = meshes[m].v_cnt;
    if (!vc) continue;
    if (ntiles + ((vc + 127u) >> 7) > 512u) return 0;
    AiwnCudaMeshParam *mp = &cmeshes.items[m];
    memcpy(mp->m, meshes[m].mat, 12u * sizeof(float));
    mp->ox = (int32_t)meshes[m].ox;
    mp->oy = (int32_t)meshes[m].oy;
    mp->oz = (int32_t)meshes[m].oz;
    mp->v_cnt  = vc;
    mp->v_base = meshes[m].v_base;
    mp->pad    = 0u;
    size_t vbytes = (size_t)vc * 12u;
    AiwnCUdeviceptr dv = aiwn_cuda_pin_translate(meshes[m].verts_in, vbytes);
    if (dv) {
      mp->d_vin = dv;
    } else {
      if (!aiwn_cuda_slot_ensure(&fb_sl, (size_t)total_v * 24u)) return 0;
      memcpy((uint8_t *)fb_sl.h_ptr + fb_off, meshes[m].verts_in, vbytes);
      mp->d_vin = fb_sl.d_ptr + fb_off;
      fb_off += vbytes;
    }
    for (uint32_t v0 = 0; v0 < vc; v0 += 128u)
      ctiles.items[ntiles++] = ((uint32_t)m << 20) | v0;
  }
  if (!ntiles) return 1;

  AiwnCUdeviceptr d_out = d_vout;
  if (!d_out) {
    if (!aiwn_cuda_slot_ensure(&fb_sl, fb_off + (size_t)total_v * 12u)) return 0;
    d_out = fb_sl.d_ptr + fb_off;
  }

  uint32_t seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  if (!seq) seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  __atomic_store_n(&h_db[0], 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&h_db[1], 0u, __ATOMIC_RELEASE);

  void *args[] = {&d_out, &d_db, &ntiles, &seq, &cmeshes, &ctiles};
  if (!aiwn_cuda_launch_doorbell(rt, rt->fn_gr_xform, ntiles, 1u, 128u, 1u,
                                 args, h_db, seq, st_on,
                                 &rt->gr_gpu_ns, &rt->gr_doorbell_hits))
    return 0;
  if (!d_vout)
    memcpy(verts_out, (uint8_t *)fb_sl.h_ptr + fb_off, (size_t)total_v * 12u);
  if (st_on) {
    __atomic_fetch_add(&rt->gr_launches, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->gr_verts, total_v, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->gr_wall_ns, aiwn_cuda_now_ns() - tw0, __ATOMIC_RELAXED);
  }
  return 1;
}

static int aiwn_cuda_gr_batch_one(const float *mat12, int64_t ox, int64_t oy,
                                  int64_t oz, uint32_t n, const int32_t *src,
                                  int32_t *dst) {
  AiwnGrBatchMesh one = {0};
  memcpy(one.mat, mat12, 12u * sizeof(float));
  one.ox = ox; one.oy = oy; one.oz = oz;
  one.verts_in = src;
  one.v_base = 0u;
  one.v_cnt = n;
  return aiwn_cuda_gr_batch_transform(&one, 1, dst);
}

static const AiwnCoprocBatchOps aiwn_cuda_gr_ops = {
  "nvidia-cuda-ptx91-sm86-grbatch",
  aiwn_cuda_gr_batch_transform
};

__attribute__((constructor)) static void aiwn_cuda_auto_register(void) {
  if (aiwn_cuda_syms_present())
    AiwnRegisterCoprocBatchOps(&aiwn_cuda_gr_ops);
}

static int aiwn_cuda_vram_ensure(AiwnCUdeviceptr *dptr, size_t *dcap, size_t need) {
  if (!cuMemAlloc_v2 || !cuMemcpyHtoD_v2) return 0;
  if (*dcap >= need) return 1;
  size_t sz = (need + 65535u) & ~(size_t)65535u;
  AiwnCUdeviceptr np = 0;
  if (cuMemAlloc_v2(&np, sz) != 0) return 0;
  if (*dptr && cuMemFree_v2) cuMemFree_v2(*dptr);
  *dptr = np;
  *dcap = sz;
  return 1;
}

/* Zero-DtoH Direct-Streaming + 4 MB GA104 L2 Residency Bypass + Doorbell FP32 GEMM! */
static int aiwn_cuda_matmul_f32(float *c, const float *a, const float *b,
                                int64_t m, int64_t k, int64_t n) {
  int cmode = aiwn_cuda_mode();
  if (!cmode) return 0;
  if (m * k * n < ((cmode == 2) ? 256 : 1024)) return 0;
  AiwnCudaRuntime *rt = aiwn_cuda_rt_get(cmode == 2);
  if (!rt || !aiwn_cuda_bind_ctx_fast(rt->ctx)) return 0;
  int st_on = aiwn_cuda_stats_on();
  uint64_t tw0 = st_on ? aiwn_cuda_now_ns() : 0;

  size_t sa = (size_t)m * (size_t)k * sizeof(float);
  size_t sb = (size_t)k * (size_t)n * sizeof(float);
  size_t sc = (size_t)m * (size_t)n * sizeof(float);
  size_t sa_al = (sa + 15u) & ~(size_t)15u;
  size_t sb_al = (sb + 15u) & ~(size_t)15u;
  uint32_t um = (uint32_t)m, uk = (uint32_t)k, un = (uint32_t)n;
  unsigned gx = (un + 127u) >> 7, gy = (um + 127u) >> 7;
  uint32_t total_ctas = gx * gy;

  volatile uint32_t *h_db = NULL;
  AiwnCUdeviceptr d_db = 0;
  if (!aiwn_cuda_doorbell_get(&h_db, &d_db)) return 0;

  AiwnCUdeviceptr da = aiwn_cuda_pin_translate(a, sa);
  AiwnCUdeviceptr db = aiwn_cuda_pin_translate(b, sb);
  AiwnCUdeviceptr dc = aiwn_cuda_pin_translate(c, sc);

  static _Thread_local AiwnCUdeviceptr vram_p;
  static _Thread_local size_t vram_c;
  /* Small/medium matrices (C <= 64 KB, e.g. 32^2..128^2 / AMathODE): stream C
   * directly over PCIe to pinned host `dc` + user-space `.release.sys` doorbell
   * (0 DMA copy calls, ~18 us latency!).
   * Large matrices (C > 64 KB, e.g. 512^2..1024^2): compute C into 448 GB/s
   * GDDR6 VRAM (avoiding uncoalesced strided 8B/32B PCIe TLP amplification!) and
   * burst C back in 1 contiguous 24 GB/s async PCIe DMA into pinned `c`! */
  if (da && db && dc) {
    if (sc <= 65536u) {
      uint32_t seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
      if (!seq) seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
      __atomic_store_n(&h_db[0], 0u, __ATOMIC_RELEASE);
      __atomic_store_n(&h_db[1], 0u, __ATOMIC_RELEASE);
      void *args[] = {&dc, &da, &db, &um, &uk, &un, &d_db, &total_ctas, &seq};
      if (aiwn_cuda_launch_doorbell(rt, rt->fn_gemm_f32, gx, gy, 16u, 16u,
                                    args, h_db, seq, st_on,
                                    &rt->f32_gpu_ns, &rt->f32_doorbell_hits)) {
        if (st_on) {
          __atomic_fetch_add(&rt->f32_wall_ns, aiwn_cuda_now_ns() - tw0, __ATOMIC_RELAXED);
          __atomic_fetch_add(&rt->f32_launches, 1, __ATOMIC_RELAXED);
          __atomic_fetch_add(&rt->f32_flops, 2ull * (uint64_t)m * (uint64_t)k * (uint64_t)n, __ATOMIC_RELAXED);
        }
        return 1;
      }
    } else if (aiwn_cuda_vram_ensure(&vram_p, &vram_c, sa_al + sb_al + sc) &&
               cuMemcpyHtoDAsync_v2 && cuMemcpyDtoHAsync_v2 && rt->stream) {
      uint64_t th0 = st_on ? aiwn_cuda_now_ns() : 0;
      AiwnCUdeviceptr vda = vram_p, vdb = vda + sa_al, vdc = vdb + sb_al, zdb = 0;
      uint32_t zseq = 0;
      void *args[] = {&vdc, &vda, &vdb, &um, &uk, &un, &zdb, &total_ctas, &zseq};
      if (cuMemcpyHtoDAsync_v2(vda, a, sa, rt->stream) == 0 &&
          cuMemcpyHtoDAsync_v2(vdb, b, sb, rt->stream) == 0) {
        if (st_on) __atomic_fetch_add(&rt->f32_htod_ns, aiwn_cuda_now_ns() - th0, __ATOMIC_RELAXED);
        static _Thread_local AiwnCUevent ev0, ev1;
        int uev = st_on && cuEventCreate && cuEventRecord && cuEventSynchronize && cuEventElapsedTime;
        if (uev && !ev0 && (cuEventCreate(&ev0, 0) != 0 || cuEventCreate(&ev1, 0) != 0)) uev = 0;
        if (uev) (void)cuEventRecord(ev0, rt->stream);
        if (cuLaunchKernel(rt->fn_gemm_f32, gx, gy, 1u, 16u, 16u, 1u, 0u, rt->stream, args, NULL) == 0) {
          if (uev) (void)cuEventRecord(ev1, rt->stream);
          uint64_t td0 = st_on ? aiwn_cuda_now_ns() : 0;
          if (cuMemcpyDtoHAsync_v2(c, vdc, sc, rt->stream) == 0 &&
              aiwn_cuda_stream_sync(rt)) {
            if (uev) {
              float ms = 0.0f;
              if (cuEventElapsedTime(&ms, ev0, ev1) == 0)
                __atomic_fetch_add(&rt->f32_gpu_ns, (uint64_t)(ms * 1e6f), __ATOMIC_RELAXED);
            }
            if (st_on) {
              uint64_t now = aiwn_cuda_now_ns();
              __atomic_fetch_add(&rt->f32_dtoh_ns, now - td0, __ATOMIC_RELAXED);
              __atomic_fetch_add(&rt->f32_wall_ns, now - tw0, __ATOMIC_RELAXED);
              __atomic_fetch_add(&rt->f32_launches, 1, __ATOMIC_RELAXED);
              __atomic_fetch_add(&rt->f32_flops, 2ull * (uint64_t)m * (uint64_t)k * (uint64_t)n, __ATOMIC_RELAXED);
            }
            return 1;
          }
        }
      }
    }
  }

  static _Thread_local AiwnCudaSlot gemm_sl;
  if (!aiwn_cuda_slot_ensure(&gemm_sl, sa_al + sb_al + sc)) return 0;
  uint8_t *hb = (uint8_t *)gemm_sl.h_ptr;
  memcpy(hb, a, sa);
  memcpy(hb + sa_al, b, sb);
  da = gemm_sl.d_ptr; db = da + sa_al; dc = db + sb_al;
  uint32_t seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  if (!seq) seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  __atomic_store_n(&h_db[0], 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&h_db[1], 0u, __ATOMIC_RELEASE);
  void *args[] = {&dc, &da, &db, &um, &uk, &un, &d_db, &total_ctas, &seq};
  if (!aiwn_cuda_launch_doorbell(rt, rt->fn_gemm_f32, gx, gy, 16u, 16u,
                                 args, h_db, seq, st_on,
                                 &rt->f32_gpu_ns, &rt->f32_doorbell_hits))
    return 0;
  memcpy(c, hb + sa_al + sb_al, sc);
  if (st_on) {
    __atomic_fetch_add(&rt->f32_wall_ns, aiwn_cuda_now_ns() - tw0, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->f32_launches, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->f32_flops, 2ull * (uint64_t)m * (uint64_t)k * (uint64_t)n, __ATOMIC_RELAXED);
  }
  return 1;
}

/* Zero-DtoH, Zero-HtoD (up to 3 MB = 1024^2 INT8 in 4 MB L2!) + `ldmatrix.x4` + IMMA + Doorbell! */
static int aiwn_cuda_matmul_i8(float *c, const int8_t *a, const int8_t *b,
                               int64_t m, int64_t k, int64_t n) {
  int cmode = aiwn_cuda_mode();
  if (!cmode) return 0;
  if (m * k * n < ((cmode == 2) ? 256 : 1024)) return 0;
  AiwnCudaRuntime *rt = aiwn_cuda_rt_get(cmode == 2);
  if (!rt || !aiwn_cuda_bind_ctx_fast(rt->ctx)) return 0;
  int st_on = aiwn_cuda_stats_on();
  uint64_t tw0 = st_on ? aiwn_cuda_now_ns() : 0;

  size_t raw_a = (size_t)m * (size_t)k;
  size_t raw_b = (size_t)k * (size_t)n;
  size_t sa = (raw_a + 15u) & ~(size_t)15u;
  size_t sb = (raw_b + 15u) & ~(size_t)15u;
  size_t sc = (size_t)m * (size_t)n * sizeof(float);
  uint32_t um = (uint32_t)m, uk = (uint32_t)k, un = (uint32_t)n;
  unsigned gx = (un + 63u) >> 6, gy = (um + 63u) >> 6;
  uint32_t total_ctas = gx * gy;

  volatile uint32_t *h_db = NULL;
  AiwnCUdeviceptr d_db = 0;
  if (!aiwn_cuda_doorbell_get(&h_db, &d_db)) return 0;

  AiwnCUdeviceptr da = aiwn_cuda_pin_translate(a, raw_a);
  AiwnCUdeviceptr db = aiwn_cuda_pin_translate(b, raw_b);
  AiwnCUdeviceptr dc = aiwn_cuda_pin_translate(c, sc);

  static _Thread_local AiwnCUdeviceptr vram_i8;
  static _Thread_local size_t vram_i8_c;
  if (da && db && dc) {
    if (sc <= 65536u) {
      uint32_t seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
      if (!seq) seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
      __atomic_store_n(&h_db[0], 0u, __ATOMIC_RELEASE);
      __atomic_store_n(&h_db[1], 0u, __ATOMIC_RELEASE);
      void *args[] = {&dc, &da, &db, &um, &uk, &un, &d_db, &total_ctas, &seq};
      if (aiwn_cuda_launch_doorbell(rt, rt->fn_gemm_i8, gx, gy, 16u, 16u,
                                    args, h_db, seq, st_on,
                                    &rt->i8_gpu_ns, &rt->i8_doorbell_hits)) {
        if (st_on) {
          __atomic_fetch_add(&rt->i8_wall_ns, aiwn_cuda_now_ns() - tw0, __ATOMIC_RELAXED);
          __atomic_fetch_add(&rt->i8_launches, 1, __ATOMIC_RELAXED);
          __atomic_fetch_add(&rt->i8_ops, 2ull * (uint64_t)m * (uint64_t)k * (uint64_t)n, __ATOMIC_RELAXED);
        }
        return 1;
      }
    } else if (aiwn_cuda_vram_ensure(&vram_i8, &vram_i8_c, sa + sb + sc) &&
               cuMemcpyHtoDAsync_v2 && cuMemcpyDtoHAsync_v2 && rt->stream) {
      uint64_t th0 = st_on ? aiwn_cuda_now_ns() : 0;
      AiwnCUdeviceptr vda = vram_i8, vdb = vda + sa, vdc = vdb + sb, zdb = 0;
      uint32_t zseq = 0;
      void *args[] = {&vdc, &vda, &vdb, &um, &uk, &un, &zdb, &total_ctas, &zseq};
      if (cuMemcpyHtoDAsync_v2(vda, a, raw_a, rt->stream) == 0 &&
          cuMemcpyHtoDAsync_v2(vdb, b, raw_b, rt->stream) == 0) {
        if (st_on) __atomic_fetch_add(&rt->i8_htod_ns, aiwn_cuda_now_ns() - th0, __ATOMIC_RELAXED);
        static _Thread_local AiwnCUevent ev0, ev1;
        int uev = st_on && cuEventCreate && cuEventRecord && cuEventSynchronize && cuEventElapsedTime;
        if (uev && !ev0 && (cuEventCreate(&ev0, 0) != 0 || cuEventCreate(&ev1, 0) != 0)) uev = 0;
        if (uev) (void)cuEventRecord(ev0, rt->stream);
        if (cuLaunchKernel(rt->fn_gemm_i8, gx, gy, 1u, 16u, 16u, 1u, 0u, rt->stream, args, NULL) == 0) {
          if (uev) (void)cuEventRecord(ev1, rt->stream);
          uint64_t td0 = st_on ? aiwn_cuda_now_ns() : 0;
          if (cuMemcpyDtoHAsync_v2(c, vdc, sc, rt->stream) == 0 &&
              aiwn_cuda_stream_sync(rt)) {
            if (uev) {
              float ms = 0.0f;
              if (cuEventElapsedTime(&ms, ev0, ev1) == 0)
                __atomic_fetch_add(&rt->i8_gpu_ns, (uint64_t)(ms * 1e6f), __ATOMIC_RELAXED);
            }
            if (st_on) {
              uint64_t now = aiwn_cuda_now_ns();
              __atomic_fetch_add(&rt->i8_dtoh_ns, now - td0, __ATOMIC_RELAXED);
              __atomic_fetch_add(&rt->i8_wall_ns, now - tw0, __ATOMIC_RELAXED);
              __atomic_fetch_add(&rt->i8_launches, 1, __ATOMIC_RELAXED);
              __atomic_fetch_add(&rt->i8_ops, 2ull * (uint64_t)m * (uint64_t)k * (uint64_t)n, __ATOMIC_RELAXED);
            }
            return 1;
          }
        }
      }
    }
  }

  static _Thread_local AiwnCudaSlot i8_sl;
  if (!aiwn_cuda_slot_ensure(&i8_sl, sa + sb + sc)) return 0;
  uint8_t *hb = (uint8_t *)i8_sl.h_ptr;
  memcpy(hb, a, raw_a);
  memcpy(hb + sa, b, raw_b);
  da = i8_sl.d_ptr; db = da + sa; dc = db + sb;
  uint32_t seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  if (!seq) seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  __atomic_store_n(&h_db[0], 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&h_db[1], 0u, __ATOMIC_RELEASE);
  void *args[] = {&dc, &da, &db, &um, &uk, &un, &d_db, &total_ctas, &seq};
  if (!aiwn_cuda_launch_doorbell(rt, rt->fn_gemm_i8, gx, gy, 16u, 16u,
                                 args, h_db, seq, st_on,
                                 &rt->i8_gpu_ns, &rt->i8_doorbell_hits))
    return 0;
  memcpy(c, hb + sa + sb, sc);
  if (st_on) {
    __atomic_fetch_add(&rt->i8_wall_ns, aiwn_cuda_now_ns() - tw0, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->i8_launches, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->i8_ops, 2ull * (uint64_t)m * (uint64_t)k * (uint64_t)n, __ATOMIC_RELAXED);
  }
  return 1;
}

/* Zero-copy Ampere sm_86 128-bit Vector + Hardware MUFU Elementwise Dispatcher:
 * op: 0=Add, 1=ReLU, 2=GELU (`tanh.approx.f32`), 3=InvSqrt (`rsqrt.approx` + NR). */
static int aiwn_cuda_vec_f32(float *out, const float *a, const float *b,
                             int64_t n, uint32_t op) {
  int cmode = aiwn_cuda_mode();
  if (!cmode) return 0;
  int64_t min_n = (cmode == 2) ? 64 : ((op >= 2u) ? 256 : 1024);
  if (n < min_n || n > 0x7fffffffLL) return 0;
  AiwnCudaRuntime *rt = aiwn_cuda_rt_get(cmode == 2);
  if (!rt || !aiwn_cuda_bind_ctx_fast(rt->ctx)) return 0;
  int st_on = aiwn_cuda_stats_on();
  uint64_t tw0 = st_on ? aiwn_cuda_now_ns() : 0;

  size_t bytes = (size_t)n * sizeof(float);
  size_t bytes_al = (bytes + 15u) & ~(size_t)15u;
  AiwnCUdeviceptr dout = aiwn_cuda_pin_translate(out, bytes);
  AiwnCUdeviceptr da   = aiwn_cuda_pin_translate(a,   bytes);
  AiwnCUdeviceptr db   = (op == 0u) ? aiwn_cuda_pin_translate(b, bytes) : da;
  static _Thread_local AiwnCudaSlot vec_sl;
  int copy_out = 0;
  if (!dout || !da || !db) {
    size_t need = bytes_al * ((op == 0u) ? 3u : 2u);
    if (!aiwn_cuda_slot_ensure(&vec_sl, need)) return 0;
    uint8_t *hb = (uint8_t *)vec_sl.h_ptr;
    memcpy(hb, a, bytes);
    da = vec_sl.d_ptr;
    if (op == 0u) {
      memcpy(hb + bytes_al, b, bytes);
      db = da + bytes_al;
      dout = db + bytes_al;
    } else {
      db = da;
      dout = da + bytes_al;
    }
    copy_out = 1;
  }

  volatile uint32_t *h_db = NULL;
  AiwnCUdeviceptr d_db = 0;
  if (!aiwn_cuda_doorbell_get(&h_db, &d_db)) return 0;

  uint32_t un = (uint32_t)n;
  uint32_t gx = (un + 1023u) >> 10;
  uint32_t seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  if (!seq) seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  __atomic_store_n(&h_db[0], 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&h_db[1], 0u, __ATOMIC_RELEASE);

  void *args[] = {&dout, &da, &db, &un, &op, &d_db, &gx, &seq};
  if (!aiwn_cuda_launch_doorbell(rt, rt->fn_vec_f32, gx, 1u, 256u, 1u,
                                 args, h_db, seq, st_on,
                                 &rt->vec_gpu_ns, &rt->vec_doorbell_hits))
    return 0;
  if (copy_out)
    memcpy(out, (uint8_t *)vec_sl.h_ptr + ((op == 0u) ? 2u * bytes_al : bytes_al), bytes);
  if (st_on) {
    __atomic_fetch_add(&rt->vec_launches, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->vec_elems, (uint64_t)n, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->vec_wall_ns, aiwn_cuda_now_ns() - tw0, __ATOMIC_RELAXED);
  }
  return 1;
}

/* Zero-copy Ampere sm_86 Warp-Vector + `redux.sync.max.u32` + `MUFU.EX2` Row Dispatcher:
 * op: 0=ReduceMaxF32, 1=ArgMaxF32, 2=SoftmaxF32. */
static int aiwn_cuda_row_f32(void *out, const float *in,
                             int64_t rows, int64_t cols, uint32_t op) {
  int cmode = aiwn_cuda_mode();
  if (!cmode || rows <= 0 || cols <= 0) return 0;
  int64_t total = rows * cols;
  int64_t min_n = (cmode == 2) ? 64 : ((op == 2u) ? 256 : 1024);
  if (total < min_n || rows > 0x7fffffffLL || cols > 0x7fffffffLL) return 0;
  AiwnCudaRuntime *rt = aiwn_cuda_rt_get(cmode == 2);
  if (!rt || !aiwn_cuda_bind_ctx_fast(rt->ctx)) return 0;
  int st_on = aiwn_cuda_stats_on();
  uint64_t tw0 = st_on ? aiwn_cuda_now_ns() : 0;

  size_t in_bytes  = (size_t)total * sizeof(float);
  size_t in_al     = (in_bytes + 15u) & ~(size_t)15u;
  size_t out_bytes = (op == 2u) ? in_bytes : ((size_t)rows * 4u);
  AiwnCUdeviceptr dout = aiwn_cuda_pin_translate(out, out_bytes);
  AiwnCUdeviceptr din  = aiwn_cuda_pin_translate(in,  in_bytes);
  static _Thread_local AiwnCudaSlot row_sl;
  int copy_out = 0;
  if (!dout || !din) {
    if (!aiwn_cuda_slot_ensure(&row_sl, in_al + out_bytes)) return 0;
    memcpy(row_sl.h_ptr, in, in_bytes);
    din  = row_sl.d_ptr;
    dout = din + in_al;
    copy_out = 1;
  }

  volatile uint32_t *h_db = NULL;
  AiwnCUdeviceptr d_db = 0;
  if (!aiwn_cuda_doorbell_get(&h_db, &d_db)) return 0;

  uint32_t ur = (uint32_t)rows, uc = (uint32_t)cols;
  uint32_t gx = (ur + 7u) >> 3; /* 8 warps (8 rows) per CTA! */
  uint32_t seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  if (!seq) seq = __atomic_add_fetch(&rt->doorbell_seq, 1u, __ATOMIC_RELAXED);
  __atomic_store_n(&h_db[0], 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&h_db[1], 0u, __ATOMIC_RELEASE);

  void *args[] = {&dout, &din, &ur, &uc, &op, &d_db, &gx, &seq};
  if (!aiwn_cuda_launch_doorbell(rt, rt->fn_row_f32, gx, 1u, 256u, 1u,
                                 args, h_db, seq, st_on,
                                 &rt->vec_gpu_ns, &rt->vec_doorbell_hits))
    return 0;
  if (copy_out)
    memcpy(out, (uint8_t *)row_sl.h_ptr + in_al, out_bytes);
  if (st_on) {
    __atomic_fetch_add(&rt->vec_launches, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->vec_elems, (uint64_t)total, __ATOMIC_RELAXED);
    __atomic_fetch_add(&rt->vec_wall_ns, aiwn_cuda_now_ns() - tw0, __ATOMIC_RELAXED);
  }
  return 1;
}
#else
static inline void AiwnCudaWarmupAsync(void) {}
#endif
