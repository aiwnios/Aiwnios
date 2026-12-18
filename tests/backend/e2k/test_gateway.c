// End-to-end ABI probe: real Aiwnios code heap, import generation and
// native launch wrappers. Only the unrelated error/reporting hooks below
// stand in for the rest of the application.
#include "c/aiwn_asm.h"
#include "c/aiwn_lexparser.h"
#include "c/aiwn_mem.h"
#include "c/aiwn_backend.h"
#include "c/e2k_runtime.h"
#include "vendor/air/src/e2k_bridge.h"
#include "vendor/air/src/e2k_encode.h"

#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Thread_local CTask *Fs;
char *WhichFun(char *ptr) {
  (void)ptr;
  return "unknown";
}
void AIWNIOS_throw(uint64_t code) {
  fprintf(stderr, "e2k gateway test: allocator throw 0x%llx\n",
          (unsigned long long)code);
  abort();
}

static int64_t add(int64_t *a) {
  return a[0] + a[1];
}
static int64_t combine(int64_t a, int64_t b, int64_t c, int64_t d) {
  return a + 2*b + 3*c + 4*d;
}
static _Thread_local int64_t sum;
static void capture(int64_t *a) {
  sum = a[0] + a[1] + a[2];
}
static void *add_pc;
static int64_t nested(int64_t a) {
  AirE2kThread *t = air_e2k_thread();
  AirE2kEntry *outer = t->active;
  int64_t result = FFI_CALL_TOS_2(add_pc, a, 17);
  assert(t->active == outer);
  return result + 1;
}
static void *other_thread(void *pc) {
  for (int i = 0; i < 10; ++i)
    assert(FFI_CALL_TOS_1(pc, i) == i + 18);
  return NULL;
}
static int64_t jump_from_c(void) {
  AirE2kContext saved;
  assert(!AIWNIOS_getcontext(&saved));
  AIWNIOS_setcontext(&saved);
  memset(&saved, 0, sizeof(saved));
  return -1;
}

int main(void) {
  CTask task = {0};
  Fs = &task;
  task.code_heap = HeapCtrlInit(NULL, &task, 1);
  assert(task.code_heap);
  int64_t before = task.code_heap->used_u8s;
  AiwnE2kRegisterCImport(add, 0);
  add_pc = GenFFIBinding(NULL, add, 2);
  assert(FFI_CALL_TOS_2(add_pc, -4, 17) == 13);
  AiwnE2kRegisterCImport(capture, 1);
  void *drop = GenFFIBinding(NULL, capture, 3);
  assert(!FFI_CALL_TOS_3(drop, 3, 5, 7) && sum == 15);
  void *mix = GenFFIBindingNaked(NULL, combine, 4);
  assert(FFI_CALL_TOS_4(mix, 9, -5, 6, 9) == 53);
  void *cb = GenFFIBindingNaked(NULL, nested, 1);
  assert(FFI_CALL_TOS_1(cb, 24) == 42);
  pthread_t thread;
  assert(!pthread_create(&thread, NULL, other_thread, cb));
  other_thread(cb);
  assert(!pthread_join(thread, NULL));
  void *jmp = GenFFIBindingNaked(NULL, jump_from_c, 0);
  assert(FFI_CALL_TOS_0(jmp) == 1);
  assert(GenFFIBindingNaked(NULL, AiwnE2kTaskSave, 1) == air_e2k_guest_task_save);
  assert(GenFFIBindingNaked(NULL, AIWNIOS_getcontext, 1) == air_e2k_guest_setjmp);
  assert(GenFFIBindingNaked(NULL, AIWNIOS_setcontext, 1) == air_e2k_guest_longjmp);
  assert(!FFI_CALL_TOS_0(CL_DoNothingAddr()));
  void *call = GenFFIBindingNaked(NULL, TempleOS_Call, 1);
  void *call_args = GenFFIBindingNaked(NULL, TempleOS_CallN, 3);
  assert(!FFI_CALL_TOS_1(call, (intptr_t)CL_DoNothingAddr()));
  int64_t args[] = {7, 8};
  assert(FFI_CALL_TOS_3(call_args, (intptr_t)add_pc, 2, (intptr_t)args) == 15);
  void *imports[768];
  for (unsigned i = 0; i < 768; ++i) {
    imports[i] = GenFFIBinding(task.code_heap, add, 2);
    assert(imports[i] && !air_e2k_target_padding((uintptr_t)imports[i]));
    assert(MSize(imports[i]) >= 8);
    assert(FFI_CALL_TOS_2(imports[i], i, 6) == i + 6);
  }
  for (unsigned i = 0; i < 768; ++i)
    A_FREE(imports[i]);
  A_FREE(jmp);
  A_FREE(cb);
  A_FREE(mix);
  A_FREE(drop);
  A_FREE(add_pc);
  assert(task.code_heap->used_u8s == before);
  HeapCtrlDel(task.code_heap);
  puts("Aiwnios e2k: entry 0..4, callback threads, native restore, 768 imports + free passed");
  return 0;
}
