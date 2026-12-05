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
// This doesn't 1:1 mirror TempleOS,when things get bootstaped , things may get
// a bit
// more likley
//
// Dec 4,2022. My phone ran out of minutes so I can't get tea
//
struct CHeapCtrl;
struct CHashTable;
_Thread_local struct CTask *Fs;

void TaskExit() {
  // TODO implement me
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
      (void *)(-0x10 & (int64_t)(task->stack + MSize(task->stack))));
#endif
  QueIns(except, task->except);
  task->hash_table = HashTableNew();
  if (Fs && Fs != task)
    HashTableChain(task->hash_table, Fs->hash_table);
}
