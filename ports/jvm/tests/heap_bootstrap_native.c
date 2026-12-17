#include "aiwn_mem.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

_Thread_local CTask *Fs;

/* Normalize pointers, not the layout, so C and Java can use different
 * memory and still compare every initialized byte. */
static void field(size_t offset, size_t width, char kind, uint64_t value) {
  printf("%zu %zu %c %" PRIu64 "\n", offset, width, kind, value);
}

static void ptr(CHeapCtrl *h, CTask *owner, void *nil, size_t offset,
                const void *value) {
  if (value == NULL)
    field(offset, sizeof(void *), 'L', 0);
  else if (value == owner)
    field(offset, sizeof(void *), 'T', 0);
  else if (value == nil)
    field(offset, sizeof(void *), 'N', 0);
  else if ((uintptr_t)value - (uintptr_t)h < sizeof(*h))
    field(offset, sizeof(void *), 'H', (uintptr_t)value - (uintptr_t)h);
  else
    abort();
}

static void dump(CHeapCtrl *h, CTask *task, void *nil) {
  printf("heap %d %zu %zu\n", h->is_code_heap, sizeof(*h), sizeof(*task));
#define NUMBER(f) field(offsetof(CHeapCtrl, f), sizeof(h->f), 'L', h->f)
#define POINTER(f) ptr(h, task, nil, offsetof(CHeapCtrl, f), h->f)
  POINTER(pad);
  NUMBER(hc_signature);
  NUMBER(is_code_heap);
  NUMBER(locked_flags);
  NUMBER(alloced_u8s);
  NUMBER(used_u8s);
  POINTER(mem_task);
  NUMBER(arena_lock);
  for (size_t i = 0; i < sizeof(h->arenas) / sizeof(*h->arenas); ++i) {
    size_t arena = offsetof(CHeapCtrl, arenas) + i * sizeof(*h->arenas);
    CHeapCtrlArena *a = &h->arenas[i];
    for (size_t j = 0; j < sizeof(a->heap_hash) / sizeof(*a->heap_hash); ++j)
      ptr(h, task, nil, arena + offsetof(CHeapCtrlArena, heap_hash) +
          j * sizeof(*a->heap_hash), a->heap_hash[j]);
    ptr(h, task, nil, arena + offsetof(CHeapCtrlArena, used_next), a->used_next);
    ptr(h, task, nil, arena + offsetof(CHeapCtrlArena, used_last), a->used_last);
    ptr(h, task, nil, arena + offsetof(CHeapCtrlArena, malloc_free_lst), a->malloc_free_lst);
  }
  POINTER(mem_blks.next);
  POINTER(mem_blks.last);
#undef POINTER
#undef NUMBER
}

int main(void) {
  CTask task = {0};
  CHeapCtrl *data = HeapCtrlInit(NULL, &task, 0);
  CHeapCtrl *code = HeapCtrlInit(NULL, &task, 1);
  if (!data || !code || data == code) return 1;
  void *nil = data->arenas[0].heap_hash[0];
  if (!nil || *(void **)nil != nil || code->arenas[0].heap_hash[0] != nil)
    return 2;
  dump(data, &task, nil);
  dump(code, &task, nil);
  free(code);
  free(data);
}
