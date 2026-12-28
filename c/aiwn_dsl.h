#pragma once
/* Clean, readable Whitney-inspired C11 / GNU-C DSL for Aiwnios.
 *
 * Modeled after vendor/air/apl/apl_dsl.h and air_dsl.h: lifts repeated
 * loops, early-exit guards, membership checks, unaligned scalar loads/stores,
 * and dynamic buffer growth into concise, zero-overhead primitives without
 * obfuscation, minifying, or deleting comments.
 * Compatible with GCC, Clang, and MCST LCC (E2K). */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---- Early-exit guards (Whitney P(cond, val)) ---------------------------- */
#define P(cond, ret)                                                           \
  do {                                                                         \
    if (cond)                                                                  \
      return (ret);                                                            \
  } while (0)

#define PV(cond)                                                               \
  do {                                                                         \
    if (cond)                                                                  \
      return;                                                                  \
  } while (0)

#define PG(cond, lbl)                                                          \
  do {                                                                         \
    if (cond)                                                                  \
      goto lbl;                                                                \
  } while (0)

/* ---- Counted & intrusive-queue loops (variadic bodies preserve commas) --- */
#define DO(n, ...)                                                             \
  do {                                                                         \
    for (int64_t i = 0, _do_n = (int64_t)(n); i < _do_n; i++) {                \
      __VA_ARGS__;                                                             \
    }                                                                          \
  } while (0)

#define DOi(idx, n, ...)                                                       \
  do {                                                                         \
    for (int64_t idx = 0, _do_n_##idx = (int64_t)(n); idx < _do_n_##idx;       \
         idx++) {                                                              \
      __VA_ARGS__;                                                             \
    }                                                                          \
  } while (0)

#define DOr(idx, lo, hi, ...)                                                  \
  do {                                                                         \
    for (int64_t idx = (int64_t)(lo), _dr_hi_##idx = (int64_t)(hi);            \
         idx < _dr_hi_##idx; idx++) {                                          \
      __VA_ARGS__;                                                             \
    }                                                                          \
  } while (0)

#define DO_REV(n, ...)                                                         \
  do {                                                                         \
    for (int64_t i = (int64_t)(n); i-- > 0;) {                                 \
      __VA_ARGS__;                                                             \
    }                                                                          \
  } while (0)

#define FOREACH_QUE(T, var, head, ...)                                         \
  do {                                                                         \
    CQue *_qh = (head);                                                        \
    for (T *var = (T *)_qh->next; (CQue *)var != _qh;                          \
         var = (T *)((CQue *)var)->next) {                                     \
      __VA_ARGS__;                                                             \
    }                                                                          \
  } while (0)

#define LIST_WALK(T, var, head, ...)                                           \
  do {                                                                         \
    for (T *var = (head); var; var = var->next) {                              \
      __VA_ARGS__;                                                             \
    }                                                                          \
  } while (0)

#define LIST_WALK_BY(T, var, head, fld, ...)                                   \
  do {                                                                         \
    for (T *var = (head); var; var = var->fld) {                               \
      __VA_ARGS__;                                                             \
    }                                                                          \
  } while (0)

/* ---- Readable switch helpers (matching apl_dsl.h) ------------------------ */
#define SW(x) switch (x)
#define CS(n, ...)                                                             \
  case n: {                                                                    \
    __VA_ARGS__;                                                               \
  } break
#define CD default:

/* ---- Branch hints, bounds & membership ---------------------------------- */
#ifndef LIKELY
#  define LIKELY(x)    __builtin_expect(!!(x), 1)
#endif
#define RARE(x)      __builtin_expect(!!(x), 0)
#ifndef UNLIKELY
#  define UNLIKELY(x)  RARE(x)
#endif
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define ZERO_OBJ(x)  memset(&(x), 0, sizeof(x))
#define ZERO_N(p, n) memset((p), 0, (size_t)(n) * sizeof(*(p)))

#define AIWN_MIN(a, b)                                                         \
  ({                                                                           \
    __typeof__(a) _a = (a);                                                    \
    __typeof__(b) _b = (b);                                                    \
    _a < _b ? _a : _b;                                                         \
  })

#define AIWN_MAX(a, b)                                                         \
  ({                                                                           \
    __typeof__(a) _a = (a);                                                    \
    __typeof__(b) _b = (b);                                                    \
    _a > _b ? _a : _b;                                                         \
  })

#define AIWN_CLAMP(x, lo, hi)                                                  \
  ({                                                                           \
    __typeof__(x) _x = (x);                                                    \
    __typeof__(lo) _lo = (lo);                                                 \
    __typeof__(hi) _hi = (hi);                                                 \
    _x < _lo ? _lo : (_x > _hi ? _hi : _x);                                    \
  })

#define AIWN_BETWEEN(x, lo, hi)                                                \
  ({                                                                           \
    __typeof__(x) _bv = (x);                                                   \
    _bv >= (lo) && _bv <= (hi);                                                \
  })

#define AIWN_IN(x, ...)                                                        \
  ({                                                                           \
    __typeof__(x) _iv = (x);                                                   \
    const __typeof__(x) _set[] = {__VA_ARGS__};                                \
    int _hit = 0;                                                              \
    for (size_t _k = 0; _k < sizeof(_set) / sizeof(_set[0]); _k++)             \
      if (_iv == _set[_k]) {                                                   \
        _hit = 1;                                                              \
        break;                                                                 \
      }                                                                        \
    _hit;                                                                      \
  })

#define AIWN_SWAP(a, b)                                                        \
  do {                                                                         \
    __typeof__(a) _tmp = (a);                                                  \
    (a) = (b);                                                                 \
    (b) = _tmp;                                                                \
  } while (0)

/* ---- Strict-aliasing-safe unaligned scalar access ------------------------ */
#define AIWN_LOAD_AS(T, ptr)                                                   \
  ({                                                                           \
    T _v;                                                                      \
    memcpy(&_v, (ptr), sizeof(T));                                             \
    _v;                                                                        \
  })

#define AIWN_STORE_AS(T, ptr, val)                                             \
  do {                                                                         \
    T _v = (val);                                                              \
    memcpy((ptr), &_v, sizeof(T));                                             \
  } while (0)

/* ---- Dynamic buffer growth (libc realloc; NOT for __AIWNIOS_MAlloc) ------ */
#define AIWN_VEC_GROW(arr, cap, need, fail_stmt)                               \
  do {                                                                         \
    if ((need) > (cap)) {                                                      \
      __typeof__(cap) _nc = (cap) ? (cap) * 2 : 16;                            \
      while (_nc < (need))                                                     \
        _nc *= 2;                                                              \
      void *_np = realloc((arr), (size_t)_nc * sizeof(*(arr)));                \
      if (!_np) {                                                              \
        fail_stmt;                                                             \
      }                                                                        \
      (arr) = _np;                                                             \
      (cap) = _nc;                                                             \
    }                                                                          \
  } while (0)

#define AIWN_VEC_GROW_MIN(arr, cap, need, init_cap, fail_stmt)                 \
  do {                                                                         \
    if ((need) > (cap)) {                                                      \
      __typeof__(cap) _nc = (cap) ? (cap) * 2 : (init_cap);                    \
      while (_nc < (need))                                                     \
        _nc *= 2;                                                              \
      void *_np = realloc((arr), (size_t)_nc * sizeof(*(arr)));                \
      if (!_np) {                                                              \
        fail_stmt;                                                             \
      }                                                                        \
      (arr) = _np;                                                             \
      (cap) = _nc;                                                             \
    }                                                                          \
  } while (0)

/* ---- GCC/Clang RAII cleanup helper (libc free only, not __AIWNIOS_Free) -- */
#if defined(__GNUC__) || defined(__clang__)
static inline void aiwn_free_ptr(void *pp) {
  free(*(void **)pp);
}
#  define AIWN_AUTO_FREE __attribute__((cleanup(aiwn_free_ptr)))
#else
#  define AIWN_AUTO_FREE
#endif

/* ---- Stack-or-heap scratch buffer (pairs cleanly with auto-free) --------- */
static inline void aiwn_free_if_heap(void *p, const void *stk) {
  if (p && p != stk)
    free(p);
}
