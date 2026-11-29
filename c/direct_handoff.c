// AIWN: Stage 3 direct IR handoff.  No conversion, no builder calls: HolyC's
// CIRArray and CCodeMisc graph already use the C contract (Stage 1+2+3).
#include "hc_ir_mirror.h"
#include "cir.h"
#include "aiwn_lexparser.h"

extern __thread CCodeCtrl *CIR_CurCC;
// Defined in parser.c; takes the relocation array registered by the HolyC
// assembler for a blob's byte buffer.
CAsmRelocArray *asm_reloc_take(char *bytes);

// One crossing: adopt the HolyC array as the C code context's IR and leave
// CIR_CurCC pointing at that context for the following __HC_Compile().
// The array is registered as borrowed: CIR_Del() skips it and HolyC's
// CirFreeAll() remains the single owner, so cc->ir stays valid after Compile().
int64_t __HC_DirectHandoff(HcHandoffMeta *m) {
  CCodeCtrl *cc2 = m->cc2;
  CIR_Del(cc2); // discard the empty C IR CodeCtrlPush made
  cc2->ir = (CIRArray *)m->arr;
  CIR_BorrowAdd(cc2->ir);
  CIR_CurCC = cc2;
  cc2->ir_head_idx = m->head ? ((CIRNode *)m->head)->idx : CIR_HEAD;
  CIR_AT(cc2->ir, CIR_HEAD)->op = IC_NOP;
  // The old __HC_ICAdd_RawBytesEx consumed the assembler's relocation array
  // when it built the IC_RAW_BYTES node.  Do the same here, still inside the
  // single handoff crossing, so the backend sees misc4 exactly as before.
  for (int32_t e = 1; e < cc2->ir->n_order; e++) {
    CIRNode *nd = CIR_AT(cc2->ir, cc2->ir->order[e]);
    if (nd->op == IC_RAW_BYTES && nd->integer)
      nd->misc4 = asm_reloc_take((char *)(uintptr_t)nd->integer);
  }
  return 0;
}
