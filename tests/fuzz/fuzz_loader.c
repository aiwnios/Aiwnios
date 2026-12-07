#include "c/aiwn_except.h"
#include "c/aiwn_lexparser.h"
#include "c/aiwn_mem.h"

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static CTask g_task;
static int g_inited = 0;
static jmp_buf g_fuzz_jmp;
static CHashExport g_throw_sym;

static void fuzz_throw_handler(uint64_t code) {
  (void)code;
  longjmp(g_fuzz_jmp, 1);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size < 4 || size > 65536)
    return 0;
  if (!g_inited) {
    Fs = &g_task;
    TaskInit(Fs, NULL, 0);
    g_throw_sym.base.str = "throw";
    g_throw_sym.base.type = HTT_EXPORT_SYS_SYM;
    g_throw_sym.val = (char *)(void *)fuzz_throw_handler;
    HashAdd((CHash *)&g_throw_sym, Fs->hash_table);
    g_inited = 1;
  }

  char *buf = (char *)malloc(size);
  if (!buf)
    return 0;
  memcpy(buf, data, size);

  if (!setjmp(g_fuzz_jmp)) {
    char *loaded = Load(buf, (int64_t)size);
    if (loaded)
      A_FREE(loaded);
  }
  free(buf);
  return 0;
}
