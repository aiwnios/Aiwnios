#include "aiwn_arch.h"
#include "aiwn_asm.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct WhichFunState {
  char *fptr;
  int64_t best_dist;
  CHash *best;
} WhichFunState;

// One linear pass over the table's arena (in insertion order) replaces the old
// `for (i=0; i<=mask; i++)` bucket sweep.
static void which_fun_cb(CHash *h, void *ud) {
  WhichFunState *st = ud;
  int64_t dist;
  // Both checks run for every entry, exactly like the old inner loop body.
  if (h->type & HTT_FUN) {
    CHashFun *fun = (CHashFun *)h;
    if ((char *)fun->fun_ptr <= st->fptr) {
      dist = st->fptr - (char *)fun->fun_ptr;
      if (dist < st->best_dist) {
        st->best = h;
        st->best_dist = dist;
      }
    }
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *exp = (CHashExport *)h;
    if ((char *)exp->val <= st->fptr) {
      dist = st->fptr - (char *)exp->val;
      if (dist < st->best_dist) {
        st->best = h;
        st->best_dist = dist;
      }
    }
  }
}

__attribute__((visibility("default"), used)) char *WhichFun(char *fptr) {
  WhichFunState st = {fptr, 0x1000000, NULL};
  HashTableForEach(Fs->hash_table, which_fun_cb, &st);
  if (st.best)
    return st.best->str;
  return NULL;
}

// Cached env flags: these used to be checked with getenv() on every compile
// and every symbol resolution, which is thousands of calls per bootstrap.
static int64_t g_cl_debug = -1, g_dump_ir = -1;
int64_t AiwnClDebugCached(void) {
  if (g_cl_debug < 0)
    g_cl_debug = !!getenv("AIWN_CL_DEBUG");
  return g_cl_debug;
}
int64_t AiwnCirLegacyOpt(void) {
#if AIWN_ARCH_E2K
  // The legacy pass fabricates explicit register assignments. AIR alone
  // chooses guest registers on e2k, even under AIWN_CIR_LEGACY_OPT=1.
  return 0;
#else
  static _Thread_local int cached;
  if (!cached) {
    const char *v = getenv("AIWN_CIR_LEGACY_OPT");
    cached = v && *v && strcmp(v, "0") ? 1 : -1;
  }
  return cached > 0;
#endif
}

int64_t AiwnDumpIRCached(void) {
  if (g_dump_ir < 0)
    g_dump_ir = !!getenv("AIWN_DUMP_IR");
  return g_dump_ir;
}

// Remaining C-side env knobs are read on every compile / symbol resolve; keep
// them as one-shot cached loads too (no getenv on the hot path).
const char *AiwnDumpIRFnCached(void) {
  static const char *cached;
  static int inited;
  if (!inited) {
    cached = getenv("AIWN_DUMP_IR_FN");
    inited = 1;
  }
  return cached;
}

int64_t AiwnNoImportCached(void) {
  static int64_t cached = -1;
  if (cached < 0)
    cached = !!getenv("AIWN_NO_IMPORT");
  return cached;
}

int64_t DoNothing(void) {
  return 0;
}
