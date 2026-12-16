// Real gateway, guest stack, thunk allocator and Linux core lifecycle.
// The fixture supplies only the surrounding filesystem and symbol services.
#include "c/aiwn_arch.h"
#include "c/aiwn_asm.h"
#include "c/aiwn_hash.h"
#include "c/aiwn_mem.h"
#include "c/aiwn_multic.h"
#include "c/aiwn_lexparser.h"
#include "vendor/air/src/e2k_bridge.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern CHashTable *glbl_table;
_Thread_local CTask *Fs;
static CHashExport interrupt;
static int table, boot_count, started, interrupt_count, profile_count;
static void *profile_pc;
static _Thread_local int worker_id;
static _Thread_local int initialized;

void VFsThrdInit(void) { initialized = 1; }
void TaskInit(CTask *t, void *pc, int64_t size) {
  assert(t == Fs && !pc && !size);
  t->hash_table = (void *)&table;
}
void HashTableChain(CHashTable *t, CHashTable *parent) {
  assert(t == glbl_table && parent == t);
}
CHash *HashFind(char *name, CHashTable *t, int64_t mask, int64_t index) {
  assert(t == glbl_table && mask == HTT_EXPORT_SYS_SYM && index == 1);
  assert(!strcmp(name, "InteruptRt"));
  return &interrupt.base;
}
char *WhichFun(char *ptr) { (void)ptr; return "test_threads"; }
void AIWNIOS_throw(uint64_t code) {
  fprintf(stderr, "unexpected host failure %llx\n", (unsigned long long)code);
  abort();
}

static int64_t on_interrupt(int64_t pc, int64_t fp) {
  AirE2kThread *t = air_e2k_thread();
  assert(t->polling && t->active->parent);
  assert(pc == t->active->parent->pc && fp == t->active->parent->fp);
  __atomic_add_fetch(&interrupt_count, 1, __ATOMIC_RELEASE);
  return 0;
}
static int64_t on_profile(int64_t pc) {
  AirE2kThread *t = air_e2k_thread();
  assert(t->polling && t->active->parent && pc == t->active->parent->pc);
  __atomic_add_fetch(&profile_count, 1, __ATOMIC_RELEASE);
  return 0;
}

static int64_t worker(void) {
  AirE2kThread *t = air_e2k_thread();
  assert(initialized && t->active && t->poll && !t->stop);
  assert(Fs->hash_table == glbl_table);
  worker_id = (intptr_t)GetHolyGs();
  assert(worker_id == 1 || worker_id == 2);
  if (worker_id == 1) {
    MPSetProfilerInt(profile_pc, worker_id, 2000);
    while (!(__atomic_load_n(&t->events, __ATOMIC_ACQUIRE) & AIR_E2K_EVENT_PROFILE))
      usleep(1000);
  }
  __atomic_add_fetch(&started, 1, __ATOMIC_RELEASE);
  MPSleepHP(4000000);
  // A signal-driven pthread_exit would skip this assertion and prevent
  // the actual native-return safepoint from seeing the event.
  assert(__atomic_load_n(&t->events, __ATOMIC_ACQUIRE) &
         (worker_id == 1 ? AIR_E2K_EVENT_INTERRUPT : AIR_E2K_EVENT_STOP));
  return 41;
}

static void boot(int64_t *unused) {
  assert(!unused && initialized && !air_e2k_thread()->active);
  assert(air_e2k_thread()->poll);
  __atomic_add_fetch(&boot_count, 1, __ATOMIC_RELEASE);
}

static void wait_for(int *counter, int n) {
  for (int i = 0; i < 2500; ++i) {
    if (__atomic_load_n(counter, __ATOMIC_ACQUIRE) == n)
      return;
    usleep(1000);
  }
  fprintf(stderr, "timeout: wanted %d, saw %d\n", n,
          __atomic_load_n(counter, __ATOMIC_ACQUIRE));
  abort();
}

int main(void) {
  CTask task = {0};
  Fs = &task;
  task.hash_table = glbl_table = (void *)&table;
  task.code_heap = HeapCtrlInit(NULL, &task, 1);
  assert(task.code_heap);
  interrupt.val = GenFFIBindingNaked(NULL, on_interrupt, 2);
  profile_pc = GenFFIBindingNaked(NULL, on_profile, 1);
  void *pc = GenFFIBindingNaked(NULL, worker, 0);
  AiwnE2kBoot(boot, 0);
  assert(!air_e2k_thread()->poll);
  AiwnE2kBoot(boot, 1);
  wait_for(&boot_count, 2);
  __ShutdownCore(0);
  // An interrupt on a retired slot must not leave the next owner's
  // sleep pre-woken before that owner receives its own interrupt.
  InteruptCore(1);
  SpawnCore(pc, (void *)1, 1);
  wait_for(&started, 1);
  InteruptCore(1);
  wait_for(&interrupt_count, 1);
  wait_for(&profile_count, 1);
  __ShutdownCore(1);

  // Recycle a core slot and exercise publication before/after a peer STOP.
  SpawnCore(pc, (void *)2, 2);
  __ShutdownCore(2);
  wait_for(&started, 2);
  SpawnCore(pc, (void *)2, 2);
  wait_for(&started, 3);
  __ShutdownCore(2);
  assert(interrupt_count == 1 && profile_count == 1);
  puts("PASS: native Boot, cooperative profile, interrupt, stop and core reuse");
}
