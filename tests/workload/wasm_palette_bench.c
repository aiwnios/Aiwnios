/* Standalone WASM harness: test the exact palette kernel used by SDL. */
#include "c/platform/wasm_palette.h"

static uint8_t input[660 * 480];
static uint8_t output[2608 * 480] __attribute__((aligned(16)));
static uint32_t palette[256];

__attribute__((export_name("input"))) uint8_t *get_input(void) { return input; }
__attribute__((export_name("output"))) uint8_t *get_output(void) { return output; }
__attribute__((export_name("palette"))) uint32_t *get_palette(void) { return palette; }

__attribute__((export_name("scalar"))) void scalar(int src_pitch, int dst_pitch,
                                                  int width, int height) {
  for (int y = 0; y < height; y++) {
    uint32_t *dst = (uint32_t *)(output + (size_t)y * dst_pitch);
    const uint8_t *src = input + (size_t)y * src_pitch;
    for (int x = 0; x < width; x++)
      dst[x] = palette[src[x]];
  }
}

__attribute__((export_name("simd"))) int simd(int src_pitch, int dst_pitch,
                                              int width, int height) {
  return aiwn_wasm_expand_palette(input, src_pitch, output, dst_pitch,
                                  width, height, palette);
}
