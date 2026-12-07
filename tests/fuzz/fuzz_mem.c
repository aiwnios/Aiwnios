#include "c/aiwn_mem.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PTRS 64

static CTask g_task;
static int g_inited = 0;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (!g_inited) {
    Fs = &g_task;
    TaskInit(Fs, NULL, 0);
    g_inited = 1;
  }

  void *ptrs[MAX_PTRS];
  size_t lens[MAX_PTRS];
  memset(ptrs, 0, sizeof(ptrs));
  memset(lens, 0, sizeof(lens));

  size_t pos = 0;
  while (pos + 3 <= size) {
    uint8_t op = data[pos++];
    uint8_t slot = data[pos++] % MAX_PTRS;
    uint8_t sz_b = data[pos++];
    /* Mix small slab sizes (1..512) and medium/page sizes (512..65536). */
    size_t req = (op & 0x40) ? ((size_t)(sz_b + 1) * 256) : ((size_t)sz_b * 2 + 1);
    CHeapCtrl *hc = (op & 0x80) ? Fs->code_heap : Fs->heap;

    switch (op & 0x03) {
    case 0:
      if (ptrs[slot]) {
        __AIWNIOS_Free(ptrs[slot]);
        ptrs[slot] = NULL;
      }
      ptrs[slot] = __AIWNIOS_MAlloc(req, hc);
      if (ptrs[slot]) {
        lens[slot] = req;
        memset(ptrs[slot], (int)(slot ^ 0x5A), req);
      }
      break;
    case 1:
      if (ptrs[slot]) {
        __AIWNIOS_Free(ptrs[slot]);
        ptrs[slot] = NULL;
      }
      ptrs[slot] = __AIWNIOS_CAlloc(req, hc);
      if (ptrs[slot]) {
        lens[slot] = req;
      }
      break;
    case 2:
      if (ptrs[slot]) {
        int64_t msz = MSize(ptrs[slot]);
        if (msz < (int64_t)lens[slot])
          abort();
      }
      break;
    case 3:
      if (ptrs[slot]) {
        __AIWNIOS_Free(ptrs[slot]);
        ptrs[slot] = NULL;
        lens[slot] = 0;
      }
      break;
    }
  }
  for (int i = 0; i < MAX_PTRS; i++) {
    if (ptrs[i])
      __AIWNIOS_Free(ptrs[i]);
  }
  return 0;
}
