#include "c/aiwn_except.h"
#include "c/aiwn_hash.h"
#include "c/aiwn_lexparser.h"
#include "c/aiwn_mem.h"

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static CTask g_task;
static int g_inited = 0;
static jmp_buf g_fuzz_jmp;
static CHashExport g_throw_sym;

static void fuzz_throw_handler(uint64_t code) {
  (void)code;
  longjmp(g_fuzz_jmp, 1);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size < 2 || size > 4096)
    return 0;
  if (!g_inited) {
    Fs = &g_task;
    TaskInit(Fs, NULL, 0);
    g_throw_sym.base.str = "throw";
    g_throw_sym.base.type = HTT_EXPORT_SYS_SYM;
    g_throw_sym.val = (char *)(void *)fuzz_throw_handler;
    HashAdd((CHash *)&g_throw_sym, Fs->hash_table);
    g_inited = 1;
  }

  /* Byte 0 selects mode: 0 = lexer-only, 1 = full parser (CmpCtrlNew + PrsStmt). */
  int mode = data[0] & 1;
  size_t slen = size - 1;
  char *src = (char *)malloc(slen + 1);
  if (!src)
    return 0;
  memcpy(src, data + 1, slen);
  src[slen] = '\0';

  CLexer *lex = LexerNew("fuzz.HC", src);
  if (lex) {
    if (mode == 0) {
      if (!setjmp(g_fuzz_jmp)) {
        int steps = 0;
        while (steps++ < 256) {
          int64_t tk = Lex(lex);
          if (tk == 0 || tk == TK_ERR)
            break;
        }
      }
      LexerDel(lex);
    } else {
      CCmpCtrl *ccmp = CmpCtrlNew(lex);
      if (ccmp) {
        __HC_CodeCtrlPush(ccmp);
        if (!setjmp(g_fuzz_jmp)) {
          Lex(lex);
          int stmts = 0;
          while (stmts++ < 32 && lex->cur_tok != 0 && lex->cur_tok != TK_ERR) {
            if (!PrsStmt(ccmp))
              break;
          }
        }
        CmpCtrlDel(ccmp);
      } else {
        LexerDel(lex);
      }
    }
  }
  free(src);
  return 0;
}
