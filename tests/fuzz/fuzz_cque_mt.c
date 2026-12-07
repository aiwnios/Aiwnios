#include "c/aiwn_asm.h"
#include "c/aiwn_mem.h"
#include "c/aiwn_que.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define NTHREADS         4
#define NODES_PER_THREAD 16

typedef struct SharedState {
  int64_t lock;
  CQue head;
  uint64_t bitset[8];
} SharedState;

typedef struct Pool {
  int inited;
  pthread_barrier_t start_bar;
  pthread_barrier_t end_bar;
  pthread_t th[NTHREADS];
  const uint8_t *data;
  size_t size;
  SharedState shared;
} Pool;

static Pool g_pool;

static void *worker_main(void *vp) {
  int tid = (int)(intptr_t)vp;
  CQue nodes[NODES_PER_THREAD];
  int in_que[NODES_PER_THREAD];

  for (;;) {
    pthread_barrier_wait(&g_pool.start_bar);

    const uint8_t *all = g_pool.data;
    size_t total = g_pool.size;
    size_t chunk = total / NTHREADS;
    const uint8_t *data = all + (size_t)tid * chunk;
    size_t size = (tid == NTHREADS - 1) ? (total - (size_t)tid * chunk) : chunk;

    memset(nodes, 0, sizeof(nodes));
    memset(in_que, 0, sizeof(in_que));

    size_t pos = 0;
    while (pos + 2 <= size) {
      uint8_t op = data[pos++];
      uint8_t arg = data[pos++];
      uint8_t idx = arg % NODES_PER_THREAD;
      int64_t bit = arg % (8 * 64);

      switch (op & 0x07) {
      case 0:
        while (LBts(&g_pool.shared.lock, 0))
          PAUSE;
        if (!in_que[idx]) {
          QueIns(&nodes[idx], g_pool.shared.head.last);
          in_que[idx] = 1;
        }
        LBtr(&g_pool.shared.lock, 0);
        break;
      case 1:
        while (LBts(&g_pool.shared.lock, 0))
          PAUSE;
        if (in_que[idx]) {
          QueRem(&nodes[idx]);
          in_que[idx] = 0;
        }
        LBtr(&g_pool.shared.lock, 0);
        break;
      case 2:
        while (LBts(&g_pool.shared.lock, 0))
          PAUSE;
        (void)QueCnt(&g_pool.shared.head);
        LBtr(&g_pool.shared.lock, 0);
        break;
      case 3:
        (void)LBts(g_pool.shared.bitset, bit);
        break;
      case 4:
        (void)LBtr(g_pool.shared.bitset, bit);
        break;
      case 5:
        (void)LBtc(g_pool.shared.bitset, bit);
        break;
      default:
        break;
      }
    }

    while (LBts(&g_pool.shared.lock, 0))
      PAUSE;
    for (int i = 0; i < NODES_PER_THREAD; i++) {
      if (in_que[i])
        QueRem(&nodes[i]);
    }
    LBtr(&g_pool.shared.lock, 0);

    pthread_barrier_wait(&g_pool.end_bar);
  }
  return NULL;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size < 8 || size > 4096)
    return 0;
  if (!g_pool.inited) {
    memset(&g_pool.shared, 0, sizeof(g_pool.shared));
    QueInit(&g_pool.shared.head);
    pthread_barrier_init(&g_pool.start_bar, NULL, NTHREADS + 1);
    pthread_barrier_init(&g_pool.end_bar, NULL, NTHREADS + 1);
    for (int i = 0; i < NTHREADS; i++)
      pthread_create(&g_pool.th[i], NULL, worker_main, (void *)(intptr_t)i);
    g_pool.inited = 1;
  }

  g_pool.data = data;
  g_pool.size = size;
  pthread_barrier_wait(&g_pool.start_bar);
  pthread_barrier_wait(&g_pool.end_bar);
  return 0;
}
