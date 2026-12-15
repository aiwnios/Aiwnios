#include <assert.h>
#include <errno.h>
#include <fenv.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void c2air_f80_strtold(void *, const char *, char **);
extern void c2air_f80_ldexpl(void *, const void *, uint64_t);
extern void c2air_f80_bin(void *, uint64_t, const void *, const void *);
extern void c2air_f80_muladd(void *, const void *, const void *, const void *);
extern uint64_t c2air_f80_cmp(uint64_t, const void *, const void *);
extern uint64_t c2air_f80_to_f32(const void *);
extern uint64_t c2air_f80_to_f64(const void *);
extern uint64_t c2air_f80_to_u64(const void *);
extern uint64_t c2air_f80_to_s64(const void *);
extern void c2air_f80_from_f32(void *, uint64_t);
extern void c2air_f80_from_f64(void *, uint64_t);
extern void c2air_f80_from_u64(void *, uint64_t);
extern void c2air_f80_from_s64(void *, uint64_t);
extern uint64_t c2air_fprintf_iiudud(FILE *, const char *, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);

static unsigned checks;
static uint64_t rng = 43;
static uint64_t digest = UINT64_C(0xcbf29ce484222325);
static uint64_t random_word(void)
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return rng * UINT64_C(2685821657736338717);
}

static uint64_t double_bits(double x)
{
    uint64_t bits;
    memcpy(&bits, &x, 8);
    return bits;
}

static uint32_t float_bits(float x)
{
    uint32_t bits;
    memcpy(&bits, &x, 4);
    return bits;
}

static void check80(const unsigned char *got, long double expected)
{
    long double x = 0;
    memcpy(&x, got, 10);
    if (isnan(expected))
        assert(isnan(x));
    else {
        unsigned char want[16];
        memcpy(want, &expected, 16);
        assert(!memcmp(got, want, 10));
        for (int i = 0; i < 10; ++i) {
            digest ^= got[i];
            digest *= UINT64_C(1099511628211);
        }
    }
    for (int i = 10; i < 16; ++i)
        assert(got[i] == 0xa5);
    ++checks;
}

static void compare_all(long double a, long double b)
{
    int u = isnan(a) || isnan(b), le = !u && a <= b, lt = !u && a < b;
    int ge = !u && a >= b, gt = !u && a > b, eq = !u && a == b;
    int expected[] = {0, eq, gt, ge, lt, le, !u && !eq, !u,
                      u, u || eq, u || gt, u || ge, u || lt, u || le, !eq, 1};
    for (uint64_t p = 0; p < 16; ++p) {
        assert((int)c2air_f80_cmp(p, &a, &b) == expected[p]);
        ++checks;
    }
}

int main(void)
{
    static const char *numbers[] = {
        "0x1.0000000000000002p+0tail", "0x1.0000000000000001p+0tail",
        "0x1p-16445tail", "0x1p-16446tail", "0x1p-16382tail",
        "0x1.fffffffffffffffep+16383tail", "0x1p+16384tail",
        "18446744073709551615tail", "-0tail", "nan(234)tail", "-infinitytail",
        "1.401298464324817e-45tail", "2.2250738585072014e-308tail",
        "0x1.0000000000001p-1022tail"
    };
    static const int modes[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
    unsigned char out[16];
    memset(out, 0xa5, sizeof(out));
    for (unsigned mode = 0; mode < sizeof(modes)/sizeof(modes[0]); ++mode) {
        assert(fesetround(modes[mode]) == 0);
        for (unsigned i = 0; i < sizeof(numbers)/sizeof(numbers[0]); ++i) {
            char *e1, *e2;
            errno = 0;
            long double ref = strtold(numbers[i], &e1);
            const int err = errno;
            errno = 0;
            c2air_f80_strtold(out, numbers[i], &e2);
            assert(e1 == e2 && errno == err);
            check80(out, ref);
            c2air_f80_ldexpl(out, &ref, (uint64_t)(int64_t)-8);
            check80(out, ldexpl(ref, -8));
            if (!isnan(ref)) {
                assert(c2air_f80_to_f32(&ref) == float_bits((float)ref));
                assert(c2air_f80_to_f64(&ref) == double_bits((double)ref));
                checks += 2;
            }
        }
        for (unsigned i = 0; i < 1024; ++i) {
            const uint64_t u = random_word();
            volatile long double x = ldexpl((long double)u, -(int)(i % 80));
            volatile long double y = ldexpl((long double)(random_word() | 1), -(int)(i % 71));
            if (i & 1)
                x = -x;
            c2air_f80_bin(out, 0, (const void *)&x, (const void *)&y);
            check80(out, x + y);
            c2air_f80_bin(out, 1, (const void *)&x, (const void *)&y);
            check80(out, x - y);
            c2air_f80_bin(out, 2, (const void *)&x, (const void *)&y);
            check80(out, x * y);
            c2air_f80_bin(out, 3, (const void *)&x, (const void *)&y);
            check80(out, x / y);
            volatile long double p = x * y;
            c2air_f80_muladd(out, (const void *)&x, (const void *)&y, (const void *)&x);
            check80(out, p + x);
            c2air_f80_from_u64(out, u);
            check80(out, (long double)u);
            c2air_f80_from_s64(out, u);
            check80(out, (long double)(int64_t)u);
            long double pu = (long double)u, ps = (long double)(int64_t)u;
            assert(c2air_f80_to_u64(&pu) == u && c2air_f80_to_s64(&ps) == u);
            checks += 2;
            float f = (float)x;
            double d = (double)x;
            c2air_f80_from_f32(out, float_bits(f));
            check80(out, f);
            c2air_f80_from_f64(out, double_bits(d));
            check80(out, d);
            assert(c2air_f80_to_f32((const void *)&x) == float_bits(f));
            assert(c2air_f80_to_f64((const void *)&x) == double_bits(d));
            checks += 2;
            compare_all(x, y);
        }
        compare_all(NAN, 1);
        compare_all(-0.0L, +0.0L);
        compare_all(-INFINITY, INFINITY);
    }
    assert(fesetround(FE_TONEAREST) == 0);
    uint64_t len;
    char line[128];
    FILE *f = tmpfile();
    assert(f != NULL);
    len = c2air_fprintf_iiudud(f, "%d %d %u %.2f %u %.2f", 1, 2, UINT32_MAX, double_bits(4.5),
                              UINT32_MAX, double_bits(7.25));
    rewind(f);
    assert(fgets(line, sizeof(line), f) == line);
    assert(len == strlen(line) && !strcmp(line, "1 2 4294967295 4.50 4294967295 7.25"));
    assert(fclose(f) == 0);
    ++checks;
    printf("%u checks, digest %016" PRIx64 "\n", checks, digest);
}
