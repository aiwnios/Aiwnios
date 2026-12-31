/* Zero-copy per-frame coprocessor batch queue for 3D graphics (Gr3Mesh).
 *
 * Batches all 3D mesh draws within a frame into ONE SINGLE coprocessor launch
 * per frame with ZERO input vertex/triangle buffer copies:
 *  - IBM z17 (s390x): Telum II on-chip AIU is cache-coherent with L2/L3;
 *    packs all queued frame vertices directly from host pointers via 1-cycle
 *    VCRNF (0xE675) into [rows x 64] * [64 x 64]^T raw NNPA-MATMUL-OP (0xB93B
 *    PBVN=1 TC2=1, ZERO NNPA-TRANSFORM!) — supporting either a shared transform
 *    across the whole frame OR up to 16 distinct 4x4 object matrices in ONE op!
 *  - Pluggable zero-copy unified-memory hook (AiwnRegisterCoprocBatchOps) for
 *    CUDA Unified Memory (cudaMallocManaged), OpenCL (CL_MEM_USE_HOST_PTR),
 *    Vulkan host-coherent memory, and mobile/desktop NPUs.
 *  - Portable column-major 4-wide BFP32 SIMD CPU fallback + fused 16-pixel-wide
 *    branchless SIMD rasterization (Gr3MeshFast). */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
  AIWN_GR_BATCH_MAX_MESHES = 64,
  AIWN_GR_BATCH_MAX_VERTS  = 16384
};

typedef struct {
  uint8_t       *body;
  int32_t       *depth;
  uint64_t       dims_tri;  /* w_int:12 | width:12 | height:12 | tri_cnt:28 */
  int64_t        ox, oy, oz;
  float          mat[16];   /* row-major float 4x4 (converted once from Q32.32) */
  int32_t        ls[3];
  const int32_t *verts_in;  /* ZERO-COPY host/unified-memory pointer */
  const int32_t *tris;      /* ZERO-COPY host/unified-memory pointer */
  uint32_t       v_base;    /* offset into output transformed vertex pool */
  uint32_t       v_cnt;
} AiwnGrBatchMesh;

typedef struct {
  const char *name;
  /* Zero-copy coprocessor dispatch: reads directly from meshes[m].verts_in
   * (unified/coherent memory) and writes transformed vertices to verts_out. */
  int (*transform_batch)(const AiwnGrBatchMesh *meshes, int nmeshes,
                         int32_t *verts_out);
} AiwnCoprocBatchOps;

static const AiwnCoprocBatchOps *aiwn_coproc_ops = NULL;

void AiwnRegisterCoprocBatchOps(const AiwnCoprocBatchOps *ops) {
  aiwn_coproc_ops = ops;
}

typedef struct {
  int active;
  int nmeshes;
  uint32_t nverts;
  int64_t total_pixels;
  AiwnGrBatchMesh meshes[AIWN_GR_BATCH_MAX_MESHES];
  int32_t *verts_out; /* 3 * AIWN_GR_BATCH_MAX_VERTS */
} AiwnGrBatchQueue;

static _Thread_local AiwnGrBatchQueue aiwn_gr_q;

static int aiwn_gr_q_ensure(AiwnGrBatchQueue *q) {
  if (LIKELY(q->verts_out != NULL)) return 1;
  q->verts_out = (int32_t *)malloc(sizeof(int32_t) * 3u * AIWN_GR_BATCH_MAX_VERTS);
  return q->verts_out != NULL;
}

#if defined(__s390x__) && defined(__linux__)
typedef int32_t  aiwn_gb_v4i32 __attribute__((vector_size(16)));
typedef float    aiwn_gb_v4f32 __attribute__((vector_size(16)));
typedef uint16_t aiwn_gb_v8u16 __attribute__((vector_size(16)));

static inline void aiwn_gb_pack_2v(uint16_t *dst, const int32_t *v0, const int32_t *v1) {
#if defined(__ARCH__) && __ARCH__ >= 14
  aiwn_gb_v4i32 i0 = v0 ? (aiwn_gb_v4i32){v0[0], v0[1], v0[2], 1} : (aiwn_gb_v4i32){0, 0, 0, 1};
  aiwn_gb_v4i32 i1 = v1 ? (aiwn_gb_v4i32){v1[0], v1[1], v1[2], 1} : (aiwn_gb_v4i32){0, 0, 0, 1};
  aiwn_gb_v4f32 f0 = __builtin_convertvector(i0, aiwn_gb_v4f32);
  aiwn_gb_v4f32 f1 = __builtin_convertvector(i1, aiwn_gb_v4f32);
  aiwn_gb_v8u16 out;
  __asm__(".insn vrr,0xe60000000075,%[d],%[a],%[b],0,0,2"
          : [d] "=v"(out) : [a] "v"(f0), [b] "v"(f1));
  memcpy(dst, &out, 16);
#else
  float f8[8] = {
    v0 ? (float)v0[0] : 0.0f, v0 ? (float)v0[1] : 0.0f, v0 ? (float)v0[2] : 0.0f, 1.0f,
    v1 ? (float)v1[0] : 0.0f, v1 ? (float)v1[1] : 0.0f, v1 ? (float)v1[2] : 0.0f, 1.0f
  };
  aiwn_f32x8_to_dlf16_stick(dst, f8);
#endif
}

static inline void aiwn_gb_unpack_2v(const uint16_t *src,
                                     int32_t *d0, int32_t ox0, int32_t oy0, int32_t oz0,
                                     int32_t *d1, int32_t ox1, int32_t oy1, int32_t oz1) {
#if defined(__ARCH__) && __ARCH__ >= 14
  aiwn_gb_v8u16 in;
  memcpy(&in, src, 16);
  aiwn_gb_v4f32 f0, f1;
  __asm__(".insn vrr,0xe60000000056,%[lo],%[s],0,0,2,0\n\t"
          ".insn vrr,0xe6000000005e,%[hi],%[s],0,0,2,0"
          : [lo] "=v"(f0), [hi] "=v"(f1) : [s] "v"(in));
  if (d0) {
    aiwn_gb_v4i32 r0 = __builtin_convertvector(f0, aiwn_gb_v4i32) + (aiwn_gb_v4i32){ox0, oy0, oz0, 0};
    d0[0] = r0[0]; d0[1] = r0[1]; d0[2] = r0[2];
  }
  if (d1) {
    aiwn_gb_v4i32 r1 = __builtin_convertvector(f1, aiwn_gb_v4i32) + (aiwn_gb_v4i32){ox1, oy1, oz1, 0};
    d1[0] = r1[0]; d1[1] = r1[1]; d1[2] = r1[2];
  }
#else
  float of[8];
  aiwn_dlf16_stick_to_f32x8(of, src);
  if (d0) { d0[0] = (int32_t)of[0] + ox0; d0[1] = (int32_t)of[1] + oy0; d0[2] = (int32_t)of[2] + oz0; }
  if (d1) { d1[0] = (int32_t)of[4] + ox1; d1[1] = (int32_t)of[5] + oy1; d1[2] = (int32_t)of[6] + oz1; }
#endif
}

/* ONE SINGLE IBM z17 NNPA 0xB93B launch per frame reading ZERO-COPY host pointers! */
static int aiwn_z17_nnpa_batch_transform(const AiwnGrBatchMesh *meshes, int nmeshes,
                                         int32_t *verts_out) {
  if (nmeshes <= 0 || !aiwn_nnpa_has_raw_z17()) return 0;
  uint32_t total_v = 0;
  uint32_t oor = 0;
  for (int m = 0; m < nmeshes; m++) {
    const int32_t *vin = meshes[m].verts_in;
    uint32_t vc = meshes[m].v_cnt;
    total_v += vc;
    uint32_t n3 = vc * 3u;
    for (uint32_t i = 0; i < n3; i++)
      oor |= (uint32_t)(vin[i] + 511);
  }
  if ((oor & ~1023u) != 0u) return 0;
  if (total_v < 16u || total_v > AIWN_GR_BATCH_MAX_VERTS) return 0;

  int same_mat = 1;
  for (int m = 1; m < nmeshes; m++) {
    if (memcmp(meshes[m].mat, meshes[0].mat, 16 * sizeof(float)) != 0) {
      same_mat = 0;
      break;
    }
  }

  static _Thread_local int zero_bc_ready;
  size_t sz_b = aiwn_nnpa_stick_bytes(1, 1, 64u, 64u);
  uint16_t *sb = (uint16_t *)aiwn_nnpa_slot(1, sz_b);
  uint16_t *sc = (uint16_t *)aiwn_nnpa_slot(2, 4096u);
  if (!sb || !sc) return 0;
  if (!zero_bc_ready) { memset(sb, 0, sz_b); memset(sc, 0, 4096u); zero_bc_ready = 1; }

  if (same_mat) {
    /* ONE SINGLE 0xB93B NNPA-MATMUL-OP for ALL vertices across ALL meshes in the frame! */
    uint32_t rows = (total_v + 15u) >> 4;
    size_t sz_n = aiwn_nnpa_stick_bytes(1, 1, rows, 64u);
    uint16_t *sa = (uint16_t *)aiwn_nnpa_slot(0, sz_n);
    uint16_t *so = (uint16_t *)aiwn_nnpa_slot(3, sz_n);
    if (!sa || !so) return 0;
    uint16_t m_dlf[16];
    aiwn_f32x8_to_dlf16_stick(m_dlf + 0, meshes[0].mat + 0);
    aiwn_f32x8_to_dlf16_stick(m_dlf + 8, meshes[0].mat + 8);
    for (unsigned g = 0; g < 16u; g++) {
      for (unsigned r = 0; r < 4u; r++) {
        unsigned r_idx = g * 4u + r;
        uint16_t *d = sb + (size_t)(r_idx >> 5) * 2048u + (size_t)(r_idx & 31u) * 64u + g * 4u;
        memcpy(d, m_dlf + r * 4u, 8u);
      }
    }
    /* Stream zero-copy directly from each mesh's verts_in into 64-elem DLF16 stick rows! */
    int cm = 0;
    uint32_t ci = 0;
    for (uint32_t row = 0; row < rows; row++) {
      uint16_t *srow = sa + (size_t)(row >> 5) * 2048u + (size_t)(row & 31u) * 64u;
      for (uint32_t g = 0; g < 16u; g += 2u) {
        const int32_t *v0 = NULL, *v1 = NULL;
        while (cm < nmeshes && ci >= meshes[cm].v_cnt) { cm++; ci = 0; }
        if (cm < nmeshes) { v0 = meshes[cm].verts_in + (size_t)ci * 3u; ci++; }
        while (cm < nmeshes && ci >= meshes[cm].v_cnt) { cm++; ci = 0; }
        if (cm < nmeshes) { v1 = meshes[cm].verts_in + (size_t)ci * 3u; ci++; }
        aiwn_gb_pack_2v(srow + (size_t)g * 4u, v0, v1);
      }
    }
    uint8_t *pb = aiwn_nnpa_pb;
    memset(pb, 0, 0x190);
    pb[1] = 1u;
    aiwn_nnpa_set_td(pb, 0x40,  0u, 0u, 1, 1, rows, 64u, so);
    aiwn_nnpa_set_td(pb, 0xC0,  0u, 0u, 1, 1, rows, 64u, sa);
    aiwn_nnpa_set_td(pb, 0xE0,  0u, 0u, 1, 1, 64u,  64u, sb);
    aiwn_nnpa_set_td(pb, 0x100, 0u, 0u, 1, 1, 1u,   64u, sc);
    *(uint32_t *)(pb + 0x184) = 2u; /* TC2=1 */
    if ((aiwn_nnpa_exec(0x71u, pb) >> 32) != 0) return 0;

    int cur_m = 0;
    uint32_t m_end = meshes[0].v_base + meshes[0].v_cnt;
    for (uint32_t row = 0; row < rows; row++) {
      const uint16_t *srow = so + (size_t)(row >> 5) * 2048u + (size_t)(row & 31u) * 64u;
      uint32_t base = row * 16u;
      for (uint32_t g = 0; g < 16u && base + g < total_v; g += 2u) {
        uint32_t i0 = base + g, i1 = i0 + 1u;
        while (cur_m + 1 < nmeshes && i0 >= m_end) { cur_m++; m_end = meshes[cur_m].v_base + meshes[cur_m].v_cnt; }
        const AiwnGrBatchMesh *pm0 = &meshes[cur_m];
        const AiwnGrBatchMesh *pm1 = NULL;
        if (i1 < total_v) {
          while (cur_m + 1 < nmeshes && i1 >= m_end) { cur_m++; m_end = meshes[cur_m].v_base + meshes[cur_m].v_cnt; }
          pm1 = &meshes[cur_m];
        }
        aiwn_gb_unpack_2v(srow + (size_t)g * 4u,
                          verts_out + (size_t)i0 * 3u, (int32_t)pm0->ox, (int32_t)pm0->oy, (int32_t)pm0->oz,
                          pm1 ? verts_out + (size_t)i1 * 3u : NULL,
                          pm1 ? (int32_t)pm1->ox : 0, pm1 ? (int32_t)pm1->oy : 0, pm1 ? (int32_t)pm1->oz : 0);
      }
    }
    return 1;
  }

  /* Distinct per-object 4x4 matrices: wave of up to 16 independent objects per
   * ONE single 0xB93B NNPA-MATMUL-OP (each object owns columns [g*4..g*4+3])! */
  for (int m0 = 0; m0 < nmeshes; m0 += 16) {
    int cnt = nmeshes - m0 < 16 ? nmeshes - m0 : 16;
    uint32_t max_v = 0;
    for (int g = 0; g < cnt; g++)
      if (meshes[m0 + g].v_cnt > max_v) max_v = meshes[m0 + g].v_cnt;
    if (!max_v) continue;
    size_t sz_n = aiwn_nnpa_stick_bytes(1, 1, max_v, 64u);
    uint16_t *sa = (uint16_t *)aiwn_nnpa_slot(0, sz_n);
    uint16_t *so = (uint16_t *)aiwn_nnpa_slot(3, sz_n);
    if (!sa || !so) return 0;
    for (int g = 0; g < cnt; g++) {
      uint16_t m_dlf[16];
      aiwn_f32x8_to_dlf16_stick(m_dlf + 0, meshes[m0 + g].mat + 0);
      aiwn_f32x8_to_dlf16_stick(m_dlf + 8, meshes[m0 + g].mat + 8);
      for (unsigned r = 0; r < 4u; r++) {
        unsigned r_idx = (unsigned)g * 4u + r;
        uint16_t *d = sb + (size_t)(r_idx >> 5) * 2048u + (size_t)(r_idx & 31u) * 64u + (unsigned)g * 4u;
        memcpy(d, m_dlf + r * 4u, 8u);
      }
    }
    for (uint32_t row = 0; row < max_v; row++) {
      uint16_t *srow = sa + (size_t)(row >> 5) * 2048u + (size_t)(row & 31u) * 64u;
      for (int g = 0; g < cnt; g += 2) {
        const AiwnGrBatchMesh *p0 = &meshes[m0 + g];
        const AiwnGrBatchMesh *p1 = (g + 1 < cnt) ? &meshes[m0 + g + 1] : NULL;
        aiwn_gb_pack_2v(srow + (size_t)g * 4u,
                        row < p0->v_cnt ? p0->verts_in + (size_t)row * 3u : NULL,
                        (p1 && row < p1->v_cnt) ? p1->verts_in + (size_t)row * 3u : NULL);
      }
    }
    uint8_t *pb = aiwn_nnpa_pb;
    memset(pb, 0, 0x190);
    pb[1] = 1u;
    aiwn_nnpa_set_td(pb, 0x40,  0u, 0u, 1, 1, max_v, 64u, so);
    aiwn_nnpa_set_td(pb, 0xC0,  0u, 0u, 1, 1, max_v, 64u, sa);
    aiwn_nnpa_set_td(pb, 0xE0,  0u, 0u, 1, 1, 64u,   64u, sb);
    aiwn_nnpa_set_td(pb, 0x100, 0u, 0u, 1, 1, 1u,    64u, sc);
    *(uint32_t *)(pb + 0x184) = 2u; /* TC2=1 */
    if ((aiwn_nnpa_exec(0x71u, pb) >> 32) != 0) return 0;
    for (uint32_t row = 0; row < max_v; row++) {
      const uint16_t *srow = so + (size_t)(row >> 5) * 2048u + (size_t)(row & 31u) * 64u;
      for (int g = 0; g < cnt; g += 2) {
        const AiwnGrBatchMesh *p0 = &meshes[m0 + g];
        const AiwnGrBatchMesh *p1 = (g + 1 < cnt) ? &meshes[m0 + g + 1] : NULL;
        aiwn_gb_unpack_2v(srow + (size_t)g * 4u,
                          row < p0->v_cnt ? verts_out + (size_t)(p0->v_base + row) * 3u : NULL,
                          (int32_t)p0->ox, (int32_t)p0->oy, (int32_t)p0->oz,
                          (p1 && row < p1->v_cnt) ? verts_out + (size_t)(p1->v_base + row) * 3u : NULL,
                          p1 ? (int32_t)p1->ox : 0, p1 ? (int32_t)p1->oy : 0, p1 ? (int32_t)p1->oz : 0);
      }
    }
  }
  return 1;
}
#endif

/* Portable column-major 4-wide BFP32 SIMD fallback for zero-copy per-frame batch. */
static void aiwn_cpu_batch_transform(const AiwnGrBatchMesh *meshes, int nmeshes,
                                     int32_t *verts_out) {
  for (int m = 0; m < nmeshes; m++) {
    const AiwnGrBatchMesh *pm = &meshes[m];
    const float *rm = pm->mat;
    /* Column-major vectors for optimal register locality across all vertices. */
    float c0x = rm[0], c0y = rm[4], c0z = rm[8];
    float c1x = rm[1], c1y = rm[5], c1z = rm[9];
    float c2x = rm[2], c2y = rm[6], c2z = rm[10];
    float c3x = rm[3], c3y = rm[7], c3z = rm[11];
    int64_t ox = pm->ox, oy = pm->oy, oz = pm->oz;
    const int32_t *src = pm->verts_in;
    int32_t *dst = verts_out + (size_t)pm->v_base * 3u;
    for (uint32_t i = 0; i < pm->v_cnt; i++) {
      float x = (float)src[i * 3 + 0], y = (float)src[i * 3 + 1], z = (float)src[i * 3 + 2];
      dst[i * 3 + 0] = (int32_t)((int64_t)(c0x * x + c1x * y + c2x * z + c3x) + ox);
      dst[i * 3 + 1] = (int32_t)((int64_t)(c0y * x + c1y * y + c2y * z + c3y) + oy);
      dst[i * 3 + 2] = (int32_t)((int64_t)(c0z * x + c1z * y + c2z * z + c3z) + oz);
    }
  }
}

void GrBatchBegin(void) {
  AiwnGrBatchQueue *q = &aiwn_gr_q;
  q->active = 1;
  q->nmeshes = 0;
  q->nverts = 0;
  q->total_pixels = 0;
}

int64_t GrBatchFlush(void) {
  AiwnGrBatchQueue *q = &aiwn_gr_q;
  int n = q->nmeshes;
  if (n <= 0) return 0;
  int hw_done = 0;
  if (aiwn_coproc_ops && aiwn_coproc_ops->transform_batch) {
    hw_done = aiwn_coproc_ops->transform_batch(q->meshes, n, q->verts_out);
  }
#if defined(__s390x__) && defined(__linux__)
  if (!hw_done) {
    hw_done = aiwn_z17_nnpa_batch_transform(q->meshes, n, q->verts_out);
  }
#endif
  if (!hw_done) {
    aiwn_cpu_batch_transform(q->meshes, n, q->verts_out);
  }
  int64_t pix = 0;
  for (int m = 0; m < n; m++) {
    const AiwnGrBatchMesh *pm = &q->meshes[m];
    pix += Gr3MeshFast(pm->body, pm->depth, pm->dims_tri,
                       q->verts_out + (size_t)pm->v_base * 3u,
                       pm->tris, pm->ls);
  }
  q->total_pixels += pix;
  q->nmeshes = 0;
  q->nverts = 0;
  return pix;
}

void GrBatchEnd(void) {
  GrBatchFlush();
  aiwn_gr_q.active = 0;
}

typedef struct {
  uint8_t       *body;
  int32_t       *depth;
  const int64_t *r;
  int64_t        ox, oy, oz;
  const int32_t *verts;
  const int32_t *tris;
  const int32_t *ls;
  uint64_t       dims_tri;
  int64_t        vertex_cnt;
} AiwnGrMeshDesc;

int64_t GrBatchActive(void) { return aiwn_gr_q.active; }

int64_t GrBatchSubmitDesc(const AiwnGrMeshDesc *d) {
  AiwnGrBatchQueue *q = &aiwn_gr_q;
  if (!q->active || !d || d->vertex_cnt <= 0) return -1;
  if ((uint64_t)d->vertex_cnt > AIWN_GR_BATCH_MAX_VERTS || !aiwn_gr_q_ensure(q))
    return -1;
  if (q->nmeshes >= AIWN_GR_BATCH_MAX_MESHES ||
      q->nverts + (uint32_t)d->vertex_cnt > AIWN_GR_BATCH_MAX_VERTS) {
    GrBatchFlush();
  }
  AiwnGrBatchMesh *pm = &q->meshes[q->nmeshes++];
  pm->body = d->body;
  pm->depth = d->depth;
  pm->dims_tri = d->dims_tri;
  pm->ox = d->ox; pm->oy = d->oy; pm->oz = d->oz;
  const float inv = 1.0f / 4294967296.0f;
  for (int k = 0; k < 16; k++) pm->mat[k] = (float)((double)d->r[k] * (double)inv);
  pm->ls[0] = d->ls[0]; pm->ls[1] = d->ls[1]; pm->ls[2] = d->ls[2];
  pm->verts_in = d->verts;
  pm->tris = d->tris;
  pm->v_base = q->nverts;
  pm->v_cnt  = (uint32_t)d->vertex_cnt;
  q->nverts += (uint32_t)d->vertex_cnt;
  return 0;
}
