#include "aiwn_asm.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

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
int64_t AiwnDumpIRCached(void) {
  if (g_dump_ir < 0)
    g_dump_ir = !!getenv("AIWN_DUMP_IR");
  return g_dump_ir;
}

int64_t DoNothing() {
  return 0;
}
