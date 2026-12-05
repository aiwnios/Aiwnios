#ifndef AIWN_WASM_PALETTE_H
#define AIWN_WASM_PALETTE_H

#include <stdint.h>
#include <stddef.h>
#include <wasm_simd128.h>

/* TempleOS normally repeats the low-nibble palette through all 256 entries.
 * Use that property only after checking it: some SDL palettes do not repeat.
 * Return 0 without touching the output when the scalar lookup is needed. */
static inline int aiwn_wasm_expand_palette(const uint8_t *src, int src_pitch,
                                         void *pixels, int dst_pitch, int width,
                                         int height, const uint32_t packed[256]) {
  for (int c = 16; c < 256; c++)
    if (packed[c] != packed[c & 15])
      return 0;

  uint8_t lut[4][16];
  for (int c = 0; c < 16; c++)
    for (int b = 0; b < 4; b++)
      lut[b][c] = (uint8_t)(packed[c] >> (8 * b));
  v128_t lr = wasm_v128_load(lut[0]), lg = wasm_v128_load(lut[1]);
  v128_t lb = wasm_v128_load(lut[2]), la = wasm_v128_load(lut[3]);
  v128_t mask = wasm_i8x16_splat(15);
  for (int y = 0; y < height; y++) {
    uint8_t *dst = (uint8_t *)pixels + (size_t)y * dst_pitch;
    int x = 0;
    for (; x <= width - 16; x += 16) {
      v128_t i = wasm_v128_and(wasm_v128_load(src + x), mask);
      /* All indices are in [0,15], so relaxed swizzle has the same exact
       * semantics as swizzle without the out-of-range fixup. */
      v128_t r = wasm_i8x16_relaxed_swizzle(lr, i);
      v128_t g = wasm_i8x16_relaxed_swizzle(lg, i);
      v128_t b = wasm_i8x16_relaxed_swizzle(lb, i);
      v128_t a = wasm_i8x16_relaxed_swizzle(la, i);
      v128_t rg0 = wasm_i8x16_shuffle(r, g, 0,16,1,17,2,18,3,19,4,20,5,21,6,22,7,23);
      v128_t rg1 = wasm_i8x16_shuffle(r, g, 8,24,9,25,10,26,11,27,12,28,13,29,14,30,15,31);
      v128_t ba0 = wasm_i8x16_shuffle(b, a, 0,16,1,17,2,18,3,19,4,20,5,21,6,22,7,23);
      v128_t ba1 = wasm_i8x16_shuffle(b, a, 8,24,9,25,10,26,11,27,12,28,13,29,14,30,15,31);
      uint8_t *out = dst + (size_t)x * 4;
      wasm_v128_store(out,      wasm_i16x8_shuffle(rg0, ba0, 0,8,1,9,2,10,3,11));
      wasm_v128_store(out + 16, wasm_i16x8_shuffle(rg0, ba0, 4,12,5,13,6,14,7,15));
      wasm_v128_store(out + 32, wasm_i16x8_shuffle(rg1, ba1, 0,8,1,9,2,10,3,11));
      wasm_v128_store(out + 48, wasm_i16x8_shuffle(rg1, ba1, 4,12,5,13,6,14,7,15));
    }
    for (; x < width; x++) {
      uint32_t rgba = packed[src[x]];
      __builtin_memcpy(dst + (size_t)x * 4, &rgba, sizeof rgba);
    }
    src += src_pitch;
  }
  return 1;
}

#endif
