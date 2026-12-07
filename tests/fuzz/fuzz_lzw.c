#include "c/lzw.h"

#include <stddef.h>
#include <stdint.h>

static uint8_t g_dest[65536];

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size < 2)
    return 0;
  size_t dlen = 1 + (((size_t)data[0] | ((size_t)data[1] << 8)) % sizeof(g_dest));
  (void)lzw_decompress(data + 2, size - 2, g_dest, dlen);
  return 0;
}
