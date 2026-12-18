#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_backend.h"
#include <string.h>
#if AIWN_ARCH_E2K
#include "aiwn_asm.h"
#include "aiwn_hash.h"
#include "e2k_runtime.h"
#include "vendor/air/src/e2k_bridge.h"

void *AiwnE2kBindImport(CHeapCtrl *heap, void *fptr, int64_t arity,
                        int naked, uint32_t *text_bytes) {
  if (text_bytes)
    *text_bytes = 0;
  if (!naked) {
    void *exec = AiwnE2kMakeThunk(heap, fptr, arity, 0, text_bytes);
    CL_RegisterFFIThunk(exec);
    return exec;
  }
  /* These functions manipulate the caller's guest frame. Inserting a
   * native call or another gateway here would save the wrong continuation. */
  if (fptr == (void *)AiwnE2kTaskSave)
    return (void *)air_e2k_guest_task_save;
  if (fptr == (void *)AIWNIOS_getcontext)
    return (void *)air_e2k_guest_setjmp;
  if (fptr == (void *)AIWNIOS_setcontext)
    return (void *)air_e2k_guest_longjmp;
  if (fptr == (void *)TempleOS_Call)
    return (void *)air_e2k_guest_call;
  if (fptr == (void *)TempleOS_CallN)
    return (void *)air_e2k_guest_call_args;
  if (fptr == (void *)Misc_BP)
    return (void *)air_e2k_guest_bp;
  return AiwnE2kMakeThunk(heap, fptr, arity, 1, text_bytes);
}

void *GenFFIBinding(CHeapCtrl *heap, void *fptr, int64_t arity) {
  return AiwnE2kBindImport(heap, fptr, arity, 0, NULL);
}

void *GenFFIBindingNaked(CHeapCtrl *heap, void *fptr, int64_t arity) {
  return AiwnE2kBindImport(heap, fptr, arity, 1, NULL);
}

typedef struct {
  const void *address;
  const char *name;
  uint32_t bytes;
  unsigned rank;
} E2kNativeSymbol;

static void e2k_native_symbol(CHash *h, void *user) {
  E2kNativeSymbol *s = user;
  const void *entry, *host;
  uint32_t bytes;
  if (!h->str || !*h->str)
    return;
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *e = (CHashExport *)h;
    if (!e->oval) // An AOT guest export is not a native import.
      return;
    entry = e->val;
    host = e->oval;
    bytes = e->ffi_text_bytes;
  } else if (h->type & HTT_FUN) {
    CHashFun *f = (CHashFun *)h;
    if (!(f->base.flags & CLSF_CIMPORT))
      return;
    entry = f->fun_ptr;
    host = f->orig_fun_ptr;
    bytes = f->ffi_text_bytes;
  } else {
    return;
  }
  unsigned rank = s->address == entry ? 2 : s->address == host;
  /* Prefer the actual guest thunk entry over a raw host alias. Break
   * same-table alias ties independently of Abseil's iteration order. */
  if (rank && (rank > s->rank || (rank == s->rank && strcmp(h->str, s->name) < 0))) {
    s->rank = rank;
    s->name = h->str;
    s->bytes = rank == 2 ? bytes : 0;
  }
}

int64_t STK_AiwnE2kNativeName(int64_t *words) {
  E2kNativeSymbol best = {.address = (const void *)(uintptr_t)words[0]};
  int64_t *text_bytes = (void *)(uintptr_t)words[1];
  if (best.address) {
    for (CHashTable *t = Fs ? Fs->hash_table : NULL; t; t = HashTableParent(t)) {
      E2kNativeSymbol scope = {.address = best.address};
      HashTableForEach(t, e2k_native_symbol, &scope);
      if (scope.rank > best.rank)
        best = scope;
      if (best.rank == 2)
        break;
    }
    if (!best.name) {
      /* Hand-written entries can share a tail, so a nearest-address
       * search cannot supply a valid symbol or a bounded extent. */
      static const struct { const void *address; const char *name; } entries[] = {
#define E2K_ENTRY(f) {(const void *)(f), #f}
        E2K_ENTRY(air_e2k_gateway), E2K_ENTRY(air_e2k_native_thunk),
        E2K_ENTRY(air_e2k_guest_leave), E2K_ENTRY(air_e2k_guest_task_save),
        E2K_ENTRY(air_e2k_guest_setjmp), E2K_ENTRY(air_e2k_guest_longjmp),
        E2K_ENTRY(air_e2k_guest_call), E2K_ENTRY(air_e2k_guest_call_args),
        E2K_ENTRY(air_e2k_guest_bp), E2K_ENTRY(air_e2k_guest_zero),
#undef E2K_ENTRY
      };
      for (size_t i = 0; i < sizeof(entries) / sizeof(*entries); ++i)
        if (entries[i].address == best.address) {
          best.name = entries[i].name;
          break;
        }
    }
  }
  if (text_bytes)
    *text_bytes = best.bytes;
  return (intptr_t)best.name;
}
#elif defined(__EMSCRIPTEN__)
/* AIWN WASM: a C function pointer is already a wasm table index.  Wrapping it
   in the native FFI thunk would emit x86 machine code into linear memory and
   publish an address that is not a table index, so symbol values (exe_addr,
   fun_ptr, reloc slots) would be unusable as FFI callees.  The aux modules
   call C imports through the Suspending __aiwn_ffi import, which converts
   arguments from the host signature map; the callee must be the real C
   function, i.e. `fptr` itself. */
void *GenFFIBinding(CHeapCtrl *heap, void *fptr, int64_t arity) {
  (void)heap;
  (void)arity;
  return fptr;
}
void *GenFFIBindingNaked(CHeapCtrl *heap, void *fptr, int64_t arity) {
  (void)heap;
  (void)arity;
  return fptr;
}
#else
// The Cranelift backend uses the platform register ABI for all values, so the
// STK_* C-import wrappers are entered through a Cranelift-generated thunk that
// materializes an int64_t[] and tail-calls the wrapper.  A "naked" binding is
// the raw C function itself (no argument array).
void *GenFFIBinding(CHeapCtrl *heap, void *fptr, int64_t arity) {
  return CL_MakeFFIThunk(heap, fptr, arity);
}
void *GenFFIBindingNaked(CHeapCtrl *heap, void *fptr, int64_t arity) {
  (void)heap;
  (void)arity;
  return fptr;
}
#endif
