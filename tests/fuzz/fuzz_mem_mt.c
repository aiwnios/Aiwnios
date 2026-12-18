#include "c/aiwn_mem.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define NTHREADS    4
#define LOCAL_SLOTS 16
#define XFER_SLOTS  16

typedef struct Pool {
  int inited;
  pthread_barrier_t start_bar;
  pthread_barrier_t end_bar;
  pthread_t th[NTHREADS];
  const uint8_t *data;
  size_t size;
  CHeapCtrl *shared_data;
  CHeapCtrl *shared_code;
  _Atomic(void *) xfer[XFER_SLOTS];
} Pool;

static Pool g_pool;
static CTask g_main_task;

static void *worker_main(void *vp) {
  int tid = (int)(intptr_t)vp;
  CTask local_task;
  Fs = &local_task;
  TaskInit(Fs, NULL, 0);

  void *ptrs[LOCAL_SLOTS];
  size_t lens[LOCAL_SLOTS];

  for (;;) {
    pthread_barrier_wait(&g_pool.start_bar);

    const uint8_t *all = g_pool.data;
    size_t total = g_pool.size;
    size_t chunk = total / NTHREADS;
    const uint8_t *data = all + (size_t)tid * chunk;
    size_t size = (tid == NTHREADS - 1) ? (total - (size_t)tid * chunk) : chunk;

    memset(ptrs, 0, sizeof(ptrs));
    memset(lens, 0, sizeof(lens));

    size_t pos = 0;
    while (pos + 3 <= size) {
      uint8_t op = data[pos++];
      uint8_t slot = data[pos++] % LOCAL_SLOTS;
      uint8_t sz_b = data[pos++];
      size_t req = (op & 0x40) ? ((size_t)(sz_b + 1) * 128) : ((size_t)sz_b * 2 + 1);
      CHeapCtrl *hc;
      switch ((op >> 4) & 3) {
      case 0: hc = g_pool.shared_data; break;
      case 1: hc = g_pool.shared_code; break;
      case 2: hc = Fs->heap; break;
      default: hc = Fs->code_heap; break;
      }

      switch (op & 0x07) {
      case 0:
      case 1:
        if (ptrs[slot]) {
          __AIWNIOS_Free(ptrs[slot]);
          ptrs[slot] = NULL;
        }
        ptrs[slot] = (op & 1) ? __AIWNIOS_CAlloc(req, hc) : __AIWNIOS_MAlloc(req, hc);
        if (ptrs[slot]) {
          lens[slot] = req;
          memset(ptrs[slot], (int)(tid ^ slot), req);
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
      case 4: {
        void *p = __AIWNIOS_MAlloc(req, g_pool.shared_data);
        if (p) {
          memset(p, 0xA5, req);
          void *prev = atomic_exchange(&g_pool.xfer[slot % XFER_SLOTS], p);
          if (prev)
            __AIWNIOS_Free(prev);
        }
        break;
      }
      case 5: {
        void *prev = atomic_exchange(&g_pool.xfer[slot % XFER_SLOTS], NULL);
        if (prev) {
          (void)MSize(prev);
          __AIWNIOS_Free(prev);
        }
        break;
      }
      default:
        break;
      }
    }

    for (int i = 0; i < LOCAL_SLOTS; i++) {
      if (ptrs[i])
        __AIWNIOS_Free(ptrs[i]);
    }

    pthread_barrier_wait(&g_pool.end_bar);
  }
  return NULL;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size < 12 || size > 4096)
    return 0;
  if (!g_pool.inited) {
    Fs = &g_main_task;
    TaskInit(Fs, NULL, 0);
    g_pool.shared_data = Fs->heap;
    g_pool.shared_code = Fs->code_heap;
    for (int i = 0; i < XFER_SLOTS; i++)
      atomic_init(&g_pool.xfer[i], NULL);
    pthread_barrier_init(&g_pool.start_bar, NULL, NTHREADS + 1);
    pthread_barrier_init(&g_pool.end_bar, NULL, NTHREADS + 1);
    AiwnMemEnableMultithreaded();
    for (int i = 0; i < NTHREADS; i++)
      pthread_create(&g_pool.th[i], NULL, worker_main, (void *)(intptr_t)i);
    g_pool.inited = 1;
  }

  g_pool.data = data;
  g_pool.size = size;
  pthread_barrier_wait(&g_pool.start_bar);
  pthread_barrier_wait(&g_pool.end_bar);

  for (int i = 0; i < XFER_SLOTS; i++) {
    void *p = atomic_exchange(&g_pool.xfer[i], NULL);
    if (p)
      __AIWNIOS_Free(p);
  }
  return 0;
}
