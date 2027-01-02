#ifndef AIWN_E2K_CONFIG_H
#define AIWN_E2K_CONFIG_H

/* Product policy, not architecture facts. Keep experimental selectors and
 * the canonical jump/guest register ABI separate. Explicit environment
 * values, including "0"/"off", override a configured value. */
#define AIWN_E2K_CFG_STOCK 0
#define AIWN_E2K_CFG_ALIGNED_AOT_TRIAL 1

#ifndef AIWN_E2K_CONFIG_PROFILE
#define AIWN_E2K_CONFIG_PROFILE AIWN_E2K_CFG_STOCK
#endif
#if AIWN_E2K_CONFIG_PROFILE != AIWN_E2K_CFG_STOCK && \
    AIWN_E2K_CONFIG_PROFILE != AIWN_E2K_CFG_ALIGNED_AOT_TRIAL
#error "invalid E2K default profile"
#endif

/* Physical E8C2 calibration prefers independent hard32/four banks for
 * long, aligned and proved private spans. Matching short/max cases and
 * whole-app timing do not justify promoting this profile to stock. The
 * proof and scalar fallback are mandatory in both profiles. */
#ifndef AIWN_E2K_DEFAULT_PACKED
#if AIWN_E2K_CONFIG_PROFILE == AIWN_E2K_CFG_ALIGNED_AOT_TRIAL || (defined(__iset__) && __iset__ >= 5)
#define AIWN_E2K_DEFAULT_PACKED 32
#else
#define AIWN_E2K_DEFAULT_PACKED 0
#endif
#endif
#ifndef AIWN_E2K_DEFAULT_PACKED_BANKS
#if AIWN_E2K_CONFIG_PROFILE == AIWN_E2K_CFG_ALIGNED_AOT_TRIAL || (defined(__iset__) && __iset__ >= 5)
#define AIWN_E2K_DEFAULT_PACKED_BANKS 4
#else
#define AIWN_E2K_DEFAULT_PACKED_BANKS 0
#endif
#endif

/* Numeric codes for ordinary AOT unroll: 1/3 exact2/exact4, 2/4 original
 * dynamic group, or 128 OR a requested hard factor where built. */
#ifndef AIWN_E2K_DEFAULT_AOT_UNROLL
#define AIWN_E2K_DEFAULT_AOT_UNROLL 4
#endif
#ifndef AIWN_E2K_DEFAULT_JIT_UNROLL
#define AIWN_E2K_DEFAULT_JIT_UNROLL 1
#endif
#ifndef AIWN_E2K_DEFAULT_AOT_SSA
#define AIWN_E2K_DEFAULT_AOT_SSA 1
#endif
#ifndef AIWN_E2K_DEFAULT_NUMA
#define AIWN_E2K_DEFAULT_NUMA 0 /* off=0, compact=1, spread=2 */
#endif
#ifndef AIWN_E2K_DEFAULT_NUMA_MEM
#define AIWN_E2K_DEFAULT_NUMA_MEM 1 /* MPOL_PREFERRED local-node binding when NUMA pinned */
#endif
#ifndef AIWN_E2K_DEFAULT_TRACE
#define AIWN_E2K_DEFAULT_TRACE 0
#endif
#ifndef AIWN_E2K_DEFAULT_NUMA_TRACE
#define AIWN_E2K_DEFAULT_NUMA_TRACE 0
#endif

/* E2K VLIW pipeline & ABI optimization switches. Enabled by default once
 * native E8C2 parity and performance gates pass; retained gated here and
 * overridable at runtime via AIWN_E2K_* environment variables ("0"/"off"). */
#ifndef AIWN_E2K_DEFAULT_ALLOC_RR
#define AIWN_E2K_DEFAULT_ALLOC_RR 1
#endif
#ifndef AIWN_E2K_DEFAULT_GREG_SPILL
#define AIWN_E2K_DEFAULT_GREG_SPILL 1
#endif
#ifndef AIWN_E2K_DEFAULT_V5_PIPES
#if defined(__iset__) && __iset__ >= 5
#define AIWN_E2K_DEFAULT_V5_PIPES 1
#else
#define AIWN_E2K_DEFAULT_V5_PIPES 0
#endif
#endif
#ifndef AIWN_E2K_DEFAULT_SCHED_LEVEL
#define AIWN_E2K_DEFAULT_SCHED_LEVEL 2 /* 0=legacy, 1=resource-aware, 2=multi-pass */
#endif
#ifndef AIWN_E2K_DEFAULT_IFCONV
#define AIWN_E2K_DEFAULT_IFCONV 1
#endif
#ifndef AIWN_E2K_DEFAULT_IPD_POLICY
#define AIWN_E2K_DEFAULT_IPD_POLICY 1
#endif
#ifndef AIWN_E2K_DEFAULT_ADDR_FOLD
#define AIWN_E2K_DEFAULT_ADDR_FOLD 1
#endif
#ifndef AIWN_E2K_DEFAULT_FP_OPT
#define AIWN_E2K_DEFAULT_FP_OPT 1
#endif
#ifndef AIWN_E2K_DEFAULT_TYPED_LOCALS
#define AIWN_E2K_DEFAULT_TYPED_LOCALS 1
#endif
#ifndef AIWN_E2K_DEFAULT_VALUE_ARGS
#define AIWN_E2K_DEFAULT_VALUE_ARGS 1
#endif
#ifndef AIWN_E2K_DEFAULT_CALLEE_SAVED
#define AIWN_E2K_DEFAULT_CALLEE_SAVED 1
#endif
#ifndef AIWN_E2K_DEFAULT_TCO
#define AIWN_E2K_DEFAULT_TCO 1
#endif
#ifndef AIWN_E2K_DEFAULT_PLS_PRED
#define AIWN_E2K_DEFAULT_PLS_PRED 1
#endif
#ifndef AIWN_E2K_DEFAULT_HW_LOOP
#if defined(__iset__) && __iset__ >= 5
#define AIWN_E2K_DEFAULT_HW_LOOP 1
#else
#define AIWN_E2K_DEFAULT_HW_LOOP 0
#endif
#endif
#ifndef AIWN_E2K_DEFAULT_DAM
#if defined(__iset__) && __iset__ >= 5
#define AIWN_E2K_DEFAULT_DAM 1
#else
#define AIWN_E2K_DEFAULT_DAM 0
#endif
#endif
#ifndef AIWN_E2K_DEFAULT_AAU
#if defined(__iset__) && __iset__ >= 5
#define AIWN_E2K_DEFAULT_AAU 1
#else
#define AIWN_E2K_DEFAULT_AAU 0
#endif
#endif
#ifndef AIWN_E2K_DEFAULT_T9_BRANCH
#if defined(__iset__) && __iset__ >= 5
#define AIWN_E2K_DEFAULT_T9_BRANCH 1
#else
#define AIWN_E2K_DEFAULT_T9_BRANCH 0
#endif
#endif
#ifndef AIWN_E2K_DEFAULT_AOT_INLINE
#define AIWN_E2K_DEFAULT_AOT_INLINE 2 /* 0=off, 1=single-site, 2=multi-site */
#endif
#ifndef AIWN_E2K_DEFAULT_JIT_INLINE
#define AIWN_E2K_DEFAULT_JIT_INLINE 1
#endif

#if AIWN_E2K_DEFAULT_PACKED != 0 && AIWN_E2K_DEFAULT_PACKED != 1 && \
    AIWN_E2K_DEFAULT_PACKED != 2 && AIWN_E2K_DEFAULT_PACKED != 4 && \
    AIWN_E2K_DEFAULT_PACKED != 8 && AIWN_E2K_DEFAULT_PACKED != 16 && \
    AIWN_E2K_DEFAULT_PACKED != 32
#error "packed group must be 0, 1, 2, 4, 8, 16 or 32"
#endif
#if AIWN_E2K_DEFAULT_PACKED_BANKS != 0 && AIWN_E2K_DEFAULT_PACKED_BANKS != 1 && \
    AIWN_E2K_DEFAULT_PACKED_BANKS != 2 && AIWN_E2K_DEFAULT_PACKED_BANKS != 4
#error "packed bank count must be 0, 1, 2 or 4"
#endif
#if AIWN_E2K_DEFAULT_AOT_UNROLL != 0 && AIWN_E2K_DEFAULT_AOT_UNROLL != 1 && \
    AIWN_E2K_DEFAULT_AOT_UNROLL != 2 && AIWN_E2K_DEFAULT_AOT_UNROLL != 3 && \
    AIWN_E2K_DEFAULT_AOT_UNROLL != 4 && AIWN_E2K_DEFAULT_AOT_UNROLL != 130 && \
    AIWN_E2K_DEFAULT_AOT_UNROLL != 132 && AIWN_E2K_DEFAULT_AOT_UNROLL != 136 && \
    AIWN_E2K_DEFAULT_AOT_UNROLL != 144 && AIWN_E2K_DEFAULT_AOT_UNROLL != 160
#error "invalid AOT unroll default code"
#endif
#if AIWN_E2K_DEFAULT_NUMA < 0 || AIWN_E2K_DEFAULT_NUMA > 2
#error "invalid E2K NUMA default"
#endif
#if AIWN_E2K_DEFAULT_NUMA_MEM != 0 && AIWN_E2K_DEFAULT_NUMA_MEM != 1
#error "AIWN_E2K_DEFAULT_NUMA_MEM must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_ALLOC_RR != 0 && AIWN_E2K_DEFAULT_ALLOC_RR != 1
#error "AIWN_E2K_DEFAULT_ALLOC_RR must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_GREG_SPILL != 0 && AIWN_E2K_DEFAULT_GREG_SPILL != 1
#error "AIWN_E2K_DEFAULT_GREG_SPILL must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_V5_PIPES != 0 && AIWN_E2K_DEFAULT_V5_PIPES != 1
#error "AIWN_E2K_DEFAULT_V5_PIPES must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_SCHED_LEVEL < 0 || AIWN_E2K_DEFAULT_SCHED_LEVEL > 2
#error "AIWN_E2K_DEFAULT_SCHED_LEVEL must be 0, 1 or 2"
#endif
#if AIWN_E2K_DEFAULT_IFCONV != 0 && AIWN_E2K_DEFAULT_IFCONV != 1
#error "AIWN_E2K_DEFAULT_IFCONV must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_IPD_POLICY != 0 && AIWN_E2K_DEFAULT_IPD_POLICY != 1
#error "AIWN_E2K_DEFAULT_IPD_POLICY must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_ADDR_FOLD != 0 && AIWN_E2K_DEFAULT_ADDR_FOLD != 1
#error "AIWN_E2K_DEFAULT_ADDR_FOLD must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_FP_OPT != 0 && AIWN_E2K_DEFAULT_FP_OPT != 1
#error "AIWN_E2K_DEFAULT_FP_OPT must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_TYPED_LOCALS != 0 && AIWN_E2K_DEFAULT_TYPED_LOCALS != 1
#error "AIWN_E2K_DEFAULT_TYPED_LOCALS must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_VALUE_ARGS != 0 && AIWN_E2K_DEFAULT_VALUE_ARGS != 1
#error "AIWN_E2K_DEFAULT_VALUE_ARGS must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_CALLEE_SAVED != 0 && AIWN_E2K_DEFAULT_CALLEE_SAVED != 1
#error "AIWN_E2K_DEFAULT_CALLEE_SAVED must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_TCO != 0 && AIWN_E2K_DEFAULT_TCO != 1
#error "AIWN_E2K_DEFAULT_TCO must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_DAM != 0 && AIWN_E2K_DEFAULT_DAM != 1
#error "AIWN_E2K_DEFAULT_DAM must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_AAU != 0 && AIWN_E2K_DEFAULT_AAU != 1
#error "AIWN_E2K_DEFAULT_AAU must be 0 or 1"
#endif
#if AIWN_E2K_DEFAULT_AOT_INLINE < 0 || AIWN_E2K_DEFAULT_AOT_INLINE > 2
#error "AIWN_E2K_DEFAULT_AOT_INLINE must be 0, 1 or 2"
#endif
#if AIWN_E2K_DEFAULT_JIT_INLINE != 0 && AIWN_E2K_DEFAULT_JIT_INLINE != 1
#error "AIWN_E2K_DEFAULT_JIT_INLINE must be 0 or 1"
#endif

#endif
