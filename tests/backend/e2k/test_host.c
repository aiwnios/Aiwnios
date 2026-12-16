// lcc -std=gnu11 -O2 -pthread -I<build>/c -Ic tests/backend/e2k/test_host.c -o test_host
#include "aiwn_arch.h"
#include "aiwn_asm.h"
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

#if !AIWN_ARCH_E2K || AIWN_CAP_PHYSICAL_REG_VARS || AIWN_OS_HAS_PORT_IO
#  error "This fixture requires the e2k host capabilities from generated.h"
#endif

static uint8_t shared;
enum { THREADS = 4, TOGGLES = 1501 };
static unsigned old_set[THREADS];

static void *flip(void *id) {
  unsigned n = (uintptr_t)id, hits = 0;
  for (int i = 0; i < TOGGLES; ++i) {
    hits += LBtc(&shared, 7);
    LBtc(&shared, n);
    PAUSE;
  }
  old_set[n] = hits;
  return NULL;
}

int main(void) {
  for (int r = -1; r <= 128; ++r)
    assert(!aiwn_regvar_valid(r));
  const size_t page = sysconf(_SC_PAGESIZE);
  uint8_t *m = mmap(NULL, 3 * page, PROT_NONE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  assert(m != MAP_FAILED);
  assert(!mprotect(m + page, page, PROT_READ | PROT_WRITE));
  // Deliberately unaligned base, negative indices and both page edges.
  uint8_t *base = m + page + 17;
  for (int64_t j = 0; j < (int64_t)page * 8; ++j) {
    int64_t i = j - 17 * 8;
    uint8_t *cell = m + page + j / 8;
    const unsigned mask = 1u << (j & 7);
    assert(!Bt(base, i) && !Bts(base, i) && *cell == mask);
    assert(LBt(base, i) && Bts(base, i) && Btc(base, i));
    assert(!Btc(base, i) && Btr(base, i) && !Btr(base, i));
    assert(!LBts(base, i) && LBts(base, i) && *cell == mask);
    assert(LBtc(base, i) && !LBtc(base, i));
    assert(LBtr(base, i) && !LBtr(base, i) && !*cell);
  }
  assert(!munmap(m, 3 * page));

  pthread_t t[THREADS];
  for (uintptr_t j = 0; j < THREADS; ++j)
    assert(!pthread_create(t + j, NULL, flip, (void *)j));
  unsigned total = 0;
  for (int j = 0; j < THREADS; ++j) {
    assert(!pthread_join(t[j], NULL));
    total += old_set[j];
  }
  assert(total == THREADS * TOGGLES / 2);
  assert(shared == (1u << THREADS) - 1);
  puts("PASS: e2k capability restrictions, byte bit strings and concurrent toggles");
}
