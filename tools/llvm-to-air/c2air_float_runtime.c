/*
 * x86-64 Linux SysV scalar floating-point bridge for LLVM -> AIR.
 * Exports only integer/pointer ABI functions; no TinyCC code lives here.
 * Build without fast-math, with FP contraction disabled. The f80 transport
 * is ten payload bytes, independent of the six ABI padding bytes.
 */
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__linux__) || !defined(__x86_64__) || defined(__ILP32__)
#error "The runtime currently targets x86-64 Linux SysV only"
#endif
_Static_assert(CHAR_BIT == 8 && sizeof(float) == 4 && sizeof(double) == 8 &&
               sizeof(long double) == 16 && LDBL_MANT_DIG == 64 &&
               LDBL_MAX_EXP == 16384, "expected IEEE binary32/64 and x87 extended");

static long double get80(const void *src)
{
    long double x = 0;
    memcpy(&x, src, 10);
    return x;
}

static void put80(void *dst, long double x)
{
    memcpy(dst, &x, 10);
}

static float get32(uint64_t bits)
{
    uint32_t u = (uint32_t)bits;
    float x;
    memcpy(&x, &u, 4);
    return x;
}

static uint64_t put32(float x)
{
    uint32_t u;
    memcpy(&u, &x, 4);
    return u;
}

static double get64(uint64_t bits)
{
    double x;
    memcpy(&x, &bits, 8);
    return x;
}

static uint64_t put64(double x)
{
    uint64_t u;
    memcpy(&u, &x, 8);
    return u;
}

#define BINOPS(T, OUT, A, B)                 \
    switch (op) {                           \
    case 0: OUT((T)((A) + (B))); break;      \
    case 1: OUT((T)((A) - (B))); break;      \
    case 2: OUT((T)((A) * (B))); break;      \
    case 3: OUT((T)((A) / (B))); break;      \
    default: abort();                       \
    }

#define OUT80(x) put80(dst, x)
#define RET32(x) return put32(x)
#define RET64(x) return put64(x)

void c2air_f80_bin(void *dst, uint64_t op, const void *a, const void *b)
{
    const long double x = get80(a), y = get80(b);
    BINOPS(long double, OUT80, x, y);
}

uint64_t c2air_f32_bin(uint64_t op, uint64_t a, uint64_t b)
{
    const float x = get32(a), y = get32(b);
    BINOPS(float, RET32, x, y);
}

uint64_t c2air_f64_bin(uint64_t op, uint64_t a, uint64_t b)
{
    const double x = get64(a), y = get64(b);
    BINOPS(double, RET64, x, y);
}

/* LLVM fmuladd permits fused or unfused evaluation, unlike llvm.fma. x87
 * has no FMA instruction; intentionally round the product in extended
 * precision before the addition. */
void c2air_f80_muladd(void *dst, const void *a, const void *b, const void *c)
{
    volatile long double p = get80(a) * get80(b);
    put80(dst, p + get80(c));
}

/* LLVM FCmpInst predicate numbers. */
#define FCMP(x, y)                                               \
    do {                                                         \
        int u = isnan(x) || isnan(y);                              \
        switch (pred) {                                          \
        case 0: return 0;                                        \
        case 1: return !u && (x) == (y);                         \
        case 2: return !u && (x) > (y);                          \
        case 3: return !u && (x) >= (y);                         \
        case 4: return !u && (x) < (y);                          \
        case 5: return !u && (x) <= (y);                         \
        case 6: return !u && (x) != (y);                         \
        case 7: return !u;                                       \
        case 8: return u;                                        \
        case 9: return u || (x) == (y);                          \
        case 10: return u || (x) > (y);                          \
        case 11: return u || (x) >= (y);                         \
        case 12: return u || (x) < (y);                          \
        case 13: return u || (x) <= (y);                         \
        case 14: return u || (x) != (y);                         \
        case 15: return 1;                                       \
        default: abort();                                       \
        }                                                        \
    } while (0)

uint64_t c2air_f80_cmp(uint64_t pred, const void *a, const void *b)
{
    const long double x = get80(a), y = get80(b);
    FCMP(x, y);
}

uint64_t c2air_f32_cmp(uint64_t pred, uint64_t a, uint64_t b)
{
    const float x = get32(a), y = get32(b);
    FCMP(x, y);
}

uint64_t c2air_f64_cmp(uint64_t pred, uint64_t a, uint64_t b)
{
    const double x = get64(a), y = get64(b);
    FCMP(x, y);
}

void c2air_f80_from_f32(void *d, uint64_t a) { put80(d, get32(a)); }
void c2air_f80_from_f64(void *d, uint64_t a) { put80(d, get64(a)); }
void c2air_f80_from_u64(void *d, uint64_t a) { put80(d, (long double)a); }
void c2air_f80_from_s64(void *d, uint64_t a) { put80(d, (long double)(int64_t)a); }
uint64_t c2air_f80_to_f32(const void *a) { return put32((float)get80(a)); }
uint64_t c2air_f80_to_f64(const void *a) { return put64((double)get80(a)); }
/* As for LLVM fptoui/fptosi, REQUIRES a representable truncated result. */
uint64_t c2air_f80_to_u64(const void *a) { return (uint64_t)get80(a); }
uint64_t c2air_f80_to_s64(const void *a) { return (uint64_t)(int64_t)get80(a); }
uint64_t c2air_f32_to_f64(uint64_t a) { return put64(get32(a)); }
uint64_t c2air_f64_to_f32(uint64_t a) { return put32((float)get64(a)); }
uint64_t c2air_f32_to_u64(uint64_t a) { return (uint64_t)get32(a); }
uint64_t c2air_f32_to_s64(uint64_t a) { return (uint64_t)(int64_t)get32(a); }
uint64_t c2air_f64_to_u64(uint64_t a) { return (uint64_t)get64(a); }
uint64_t c2air_f64_to_s64(uint64_t a) { return (uint64_t)(int64_t)get64(a); }
uint64_t c2air_f32_from_u64(uint64_t a) { return put32((float)a); }
uint64_t c2air_f32_from_s64(uint64_t a) { return put32((float)(int64_t)a); }
uint64_t c2air_f64_from_u64(uint64_t a) { return put64((double)a); }
uint64_t c2air_f64_from_s64(uint64_t a) { return put64((double)(int64_t)a); }

void c2air_f80_strtold(void *dst, const char *s, char **end)
{
    put80(dst, strtold(s, end));
}

void c2air_f80_ldexpl(void *dst, const void *a, uint64_t exp)
{
    put80(dst, ldexpl(get80(a), (int32_t)exp));
}

uint64_t c2air_f32_strtof(const char *s, char **end) { return put32(strtof(s, end)); }
uint64_t c2air_f64_strtod(const char *s, char **end) { return put64(strtod(s, end)); }

/* Exact fprintf signature observed in TinyCC's statistics path. */
uint64_t c2air_fprintf_iiudud(FILE *out, const char *format,
                            uint64_t a, uint64_t b, uint64_t c,
                            uint64_t d, uint64_t e, uint64_t f)
{
    return (uint32_t)fprintf(out, format, (int32_t)a, (int32_t)b, (uint32_t)c,
                             get64(d), (uint32_t)e, get64(f));
}
