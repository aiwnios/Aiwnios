#pragma once
/* Clean, readable Whitney-inspired C11 / GNU-C helpers for Aiwnios.
 * Keeps control flow, bounds guards, and loops compact without obfuscation
 * or deleting comments. Compatible with GCC, Clang, and MCST LCC (E2K). */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ---- Loop combinators ---------------------------------------------------- */
#define DO(n, body)                                                            \
  do {                                                                         \
    for (int64_t _i = 0, _n = (int64_t)(n); _i < _n; _i++) {                   \
      body;                                                                    \
    }                                                                          \
  } while (0)

#define DOi(idx, n, body)                                                      \
  do {                                                                         \
    for (int64_t idx = 0, _n_##idx = (int64_t)(n); idx < _n_##idx; idx++) {    \
      body;                                                                    \
    }                                                                          \
  } while (0)

#define DOr(idx, lo, hi, body)                                                 \
  do {                                                                         \
    for (int64_t idx = (int64_t)(lo), _hi_##idx = (int64_t)(hi);               \
         idx < _hi_##idx; idx++) {                                             \
      body;                                                                    \
    }                                                                          \
  } while (0)

#define FOREACH_QUE(T, var, head, body)                                        \
  do {                                                                         \
    CQue *_qh = (head);                                                        \
    for (T *var = (T *)_qh->next; (CQue *)var != _qh;                          \
         var = (T *)((CQue *)var)->next) {                                     \
      body;                                                                    \
    }                                                                          \
  } while (0)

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

/* Membership test: AIWN_IN(op, IC_ADD, IC_SUB, IC_MUL) */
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

/* ---- Dynamic buffer growth (libc realloc; NOT for __AIWNIOS_MAlloc) ------- */
#define AIWN_VEC_GROW(arr, cap, need, fail_stmt)                               \
  do {                                                                         \
    if ((need) > (cap)) {                                                      \
      int _nc = (cap) ? (cap) * 2 : 16;                                        \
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

/* ---- Branch hints & value helpers --------------------------------------- */
#define LIKELY(x)       __builtin_expect(!!(x), 1)
#define UNLIKELY(x)     __builtin_expect(!!(x), 0)
#define ARRAY_LEN(a)    (sizeof(a) / sizeof((a)[0]))
#define ZERO_OBJ(x)     memset(&(x), 0, sizeof(x))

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

#define AIWN_SWAP(a, b)                                                        \
  do {                                                                         \
    __typeof__(a) _tmp = (a);                                                  \
    (a) = (b);                                                                 \
    (b) = _tmp;                                                                \
  } while (0)

/* ---- Safe unaligned scalar read/write ----------------------------------- */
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
