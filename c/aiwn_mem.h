#pragma once
#include "aiwn_arch.h"
#include "aiwn_multic.h"
#include "aiwn_que.h"
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
typedef struct CTask {
  void *pad;
  int64_t task_signature;
  struct CQue *except; // CExcept
  int64_t except_ch;
  int64_t catch_except;
  struct CHashTable *hash_table;
  void *stack;
  char ctx[2048];
  jmp_buf throw_pad;
  struct CHeapCtrl *heap, *code_heap;
} CTask;

struct CHashTable;
struct CMemUnused;
#if AIWN_CAP_SLAB
typedef struct CSlab CSlab;
#endif
#define HClF_LOCKED        1
#define MEM_HEAP_HASH_SIZE 1024
#define MEM_PAG_BITS       (12)
#define MEM_PAG_SIZE       (1 << MEM_PAG_BITS)
typedef struct CHeapCtrlArena {
  struct CMemUnused *heap_hash[5];
  struct CMemUnused *used_next, *used_last;
  struct CMemUnused *malloc_free_lst;
} CHeapCtrlArena;
typedef struct CBuddyPair {
  int64_t offset_l, offset_r;
  struct CBuddyPair *left, *right;
  char occupied, partial;
} CBuddyPair;
typedef struct CHeapCtrl {
  void *pad; // Needed
  int32_t hc_signature;
  int32_t is_code_heap;
  int64_t locked_flags, alloced_u8s, used_u8s;
  struct CTask *mem_task;
  int64_t arena_lock;
  CHeapCtrlArena arenas[16];
  CQue mem_blks;
#if AIWN_OS_OPENBSD
  int code_shm_fd;
  CBuddyPair *buddies;
#endif
} CHeapCtrl;
typedef struct CMemBlk {
  CQue base;
  CQue base2;
  int64_t pags;
#if AIWN_CAP_DUAL_CODE_MAP
  void *rx;
  void *rw;
  int64_t shm_pag;
#endif
#if AIWN_CAP_SLAB
  void *slab;    // Backing CSlab (NULL means legacy mmap/VirtualAlloc/area block)
  int64_t order; // Buddy order; free chunks store pags = -(order+1)
#endif
#if AIWN_CAP_DUAL_CODE_MAP
  // Keep sizeof(CMemBlk) + sizeof(CMemUnused) a multiple of 16 so every
  // allocation (in particular a JIT code blob) is 16-byte aligned and
  // CL_Compile can return the allocation base to A_FREE.
  int64_t _align_pad;
#endif
} CMemBlk;
typedef struct __attribute__((packed)) CMemUnused {
  // MUST BE FIRST MEMBER
  struct CMemUnused *next;
  struct CMemUnused *last; // Used for used memory only
  CHeapCtrl *hc;
  int64_t caller1, caller2; // Used for used memory only
  int64_t which_bucket;
  int64_t sz; // MUST BE LAST MEMBER FOR MAllocAligned
} CMemUnused;

#define A_FREE              __AIWNIOS_Free
#define A_MALLOC(sz, task)  __AIWNIOS_MAlloc(sz, task)
#define A_CALLOC(sz, task)  __AIWNIOS_CAlloc(sz, task)
#define A_STRDUP(str, task) __AIWNIOS_StrDup(str, task)
void *__AIWNIOS_CAlloc(int64_t cnt, void *t);
void *__AIWNIOS_MAlloc(int64_t cnt, void *t);
void __AIWNIOS_Free(void *ptr);
char *__AIWNIOS_StrDup(const char *str, void *t);

void HeapCtrlDel(CHeapCtrl *ct);
extern void (*aiwn_tier_release_heap_hook)(CHeapCtrl *ct);
CHeapCtrl *HeapCtrlInit(CHeapCtrl *ct, CTask *task, int64_t code_heap);
int64_t MSize(void *ptr);
void AiwnMemEnableMultithreaded(void);
int AiwnMemIsMultithreaded(void);

int SetWriteNP(int);
#if AIWN_OS_HAIKU
// Whether live code at rx can be patched without toggling execute permission
// off for concurrently running code (false for the single-WX fallback).
int AiwnCodePatchSafeInPlace(const void *rx);
#else
static inline int AiwnCodePatchSafeInPlace(const void *rx) {
  (void)rx;
  return 1;
}
#endif
// Returns good region if good,else NULL and after is set how many bytes OOB
// Returns INVALID_PTR on error
extern void *BoundsCheck(void *ptr, int64_t *after);
int64_t IsValidPtr(char *chk);
void InitBoundsChecker(void);
// Native relocatable shadow-memory bounds checker (0 when disabled / WASM).
// Shadow byte per 8-byte arena granule:
//   0      = unallocated / redzone (heap-buffer-overflow)
//   1..7   = first k bytes valid
//   8      = all 8 bytes valid
//   0xFD   = freed (heap-use-after-free, -3 as int8_t)
extern uintptr_t aiwn_bc_base;
extern uintptr_t aiwn_bc_span;
extern uint8_t *aiwn_bc_shadow;
extern void AiwnBoundsFail(void *ptr, int64_t width);
extern int64_t WriteProtectMemCpy(char *dst, char *src, int64_t len);
void *MemGetWritePtr(void *ptr);
void *MemGetExecPtr(void *ptr);
#if AIWN_OS_BSD_WX
// W^X-safe mapping for code that is not allocated from an Aiwnios code
// heap (e.g. FFI thunks/wrappers).  Returns the exec alias; *rw receives the
// writable alias.  AiwnUnmapCodePair() takes the exec alias.
void *AiwnMapCodePair(size_t len, void **rw);
void AiwnUnmapCodePair(void *exec, size_t len);
#endif
#if !AIWN_CAP_DUAL_CODE_MAP
/* With no dual mapping (Linux/Win64/macOS/aarch64), the write and exec aliases
 * are identical; these helpers collapse to identity. */
#  define MemGetWritePtr(x) (x)
#  define MemGetExecPtr(x)  (x)
#endif

/* Convert an internal code pointer into the address safe to publish to
 * generated code, hash entries, import slots, and AOT records. */
static inline void *aiwn_publish_code_ptr(void *ptr) {
#if AIWN_CAP_DUAL_CODE_MAP
  return MemGetExecPtr(ptr);
#else
  return ptr;
#endif
}

