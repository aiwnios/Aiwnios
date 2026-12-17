#include "aiwn_asm.h"
#include "aiwn_except.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_que.h"
#include <setjmp.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
/* Minimal C-side task bootstrap used before the HolyC kernel takes over. */
struct CHeapCtrl;
struct CHashTable;
_Thread_local struct CTask *Fs;

void TaskExit(void) {
  exit(0);
}

void TaskInit(CTask *task, void *addr, int64_t stk_sz) {
  if (!stk_sz)
    stk_sz = 512 * (1 << 9);
  CExcept *except;
  memset(task, 0, sizeof(CTask));
  task->heap = HeapCtrlInit(NULL, task, 0);
  task->code_heap = HeapCtrlInit(NULL, task, 1);
#if defined(__EMSCRIPTEN__)
  /* AIWN WASM: HolyC code reads CTask through its own class layout
     (Src/KernelA.HH): code_heap at 32 and data_heap at 40.  The C mirror in
     c/aiwn_mem.h has a different layout (and no data_heap), so publish the
     two heaps at the class offsets as well.  Everything the image allocates
     through HolyC MAlloc() uses data_heap. */
  *(CHeapCtrl **)((char *)task + 32) = task->code_heap;
  *(CHeapCtrl **)((char *)task + 40) = task->heap;
#endif
  task->except = A_MALLOC(sizeof(CQue), task);
  task->stack = A_MALLOC(stk_sz, task);
  QueInit(task->except);
  except = A_MALLOC(sizeof(CExcept), task);
#if !defined(__EMSCRIPTEN__)
  AIWNIOS_makecontext(
      &task->ctx, addr,
      (void *)(~(uintptr_t)0xf &
               ((uintptr_t)task->stack + (uintptr_t)MSize(task->stack))));
#endif
  QueIns(&except->base, task->except);
  task->hash_table = HashTableNew();
  if (Fs && Fs != task)
    HashTableChain(task->hash_table, Fs->hash_table);
}
