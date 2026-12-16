#include "aiwn_arch.h"
#include "aiwn_hash.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int64_t IsConst(CIRNode *rpn) {
  switch (rpn->op) {
  case IC_CHR:
  case IC_F64:
  case IC_I64:
    return 1;
  }
  return 0;
}

// cvttsd2si truncates & out of range/NaNs will output INT64_MIN
// instead of trapping. a bare cast would ub on such inputs in the compiler
static int64_t F642I64(double d) {
  int64_t ret;
#ifdef __x86_64__
  // magic number is 0x43e0000000000000
  if (!(d > -9.223372036854776e18) || !(d < 9.223372036854776e18))
    ret = (int64_t)(1ull << 63);
  else
#endif
    __builtin_memcpy(&ret, &d, sizeof d);
  return ret;
}

static int64_t PtrWidthOfRPN(CCodeCtrl *cc, CIRNode *rpn) {
  int64_t r = 1;
  CHashClass *cls = CIR_Class(rpn);
  if (!cls)
    return 1;
  if (HcClassIsHoly(cc, cls)) {
    // HolyC allocates the pointer-star variants contiguously with its own
    // packed CHashClass stride, not the C struct's stride.
    HcCHashClass *hc = (HcCHashClass *)cls;
    if (CIR_Dim(rpn)) {
      if (CIR_Dim(rpn)->next)
        r *= CIR_Dim(rpn)->next->total_cnt;
      r *= hc->size;
    } else
      r *= HcClassBase(hc)->size;
    return r;
  }
  if (CIR_Dim(rpn)) {
    if (CIR_Dim(rpn)->next)
      r *= CIR_Dim(rpn)->next->total_cnt;
    r *= cls->sz;
  } else
    r *= cls[-1].sz;

  return r;
}

static void FixFunArgs(CCmpCtrl *cctrl, CIRNode *rpn) {
  int64_t cnt, cnt2, vargc;
  CIRNode *rpn2 =
              CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next),
          *ic, *last;
  CHashFun *ic_fun;
  CMemberLst *arg;
  for (cnt = 0; cnt != rpn->length; cnt++)
    rpn2 = ICFwd(cctrl->code_ctrl, rpn2);
  AssignRawTypeToNode(cctrl, rpn2);
  ic_fun = CIR_Fun(rpn2);
  rpn2 = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
  arg = ic_fun->base.members_lst;
  cnt2 = ic_fun->argc;
  if (ic_fun->base.flags & CLSF_VARGS)
    cnt2 -= 2;
  for (cnt = 0; cnt != rpn->length; cnt++) {
    if (cnt >= cnt2)
      break;
    rpn2 = ICArgN(cctrl->code_ctrl, rpn, rpn->length - cnt - 1); // REVERSE polish notation
    if (rpn2->op == IC_NOP) {
      if (arg->member_class->raw_type == RT_F64) {
        rpn2->op = IC_F64;
        rpn2->flt = ((double *)&arg->dft_val)[0];
        AssignRawTypeToNode(cctrl, rpn2);
      } else {
        rpn2->op = IC_I64;
        rpn2->integer = arg->dft_val;
        AssignRawTypeToNode(cctrl, rpn2);
      }
    } else {
      // If we are passing an F64 to an I64 argument,be sure to convert the F64
      // to a I64
      if ((arg->member_class->raw_type == RT_F64) ^ // Check for difference
          (AssignRawTypeToNode(cctrl, rpn2) == RT_F64)) {
        if (arg->member_class->raw_type == RT_F64) {
          ic = CirNew(cctrl->code_ctrl);
          ic->op = IC_TO_F64;
          CirInsBefore(cctrl->code_ctrl, ic, rpn2);
          AssignRawTypeToNode(cctrl, ic);
        } else {
          ic = CirNew(cctrl->code_ctrl);
          ic->op = IC_TO_I64;
          AssignRawTypeToNode(cctrl, ic);
          CirInsBefore(cctrl->code_ctrl, ic, rpn2);
        }
      }
    }
    arg = arg->next;
  }
  for (; cnt < cnt2; cnt++) {
    ic = CirNew(cctrl->code_ctrl);
    rpn->length++;
    if (arg->member_class->raw_type == RT_F64) {
      ic->op = IC_F64;
      ic->flt = ((double *)&arg->dft_val)[0];
      AssignRawTypeToNode(cctrl, ic);
    } else {
      ic->op = IC_I64;
      ic->integer = arg->dft_val;
      AssignRawTypeToNode(cctrl, ic);
    }
    CirInsAfter(cctrl->code_ctrl, ic, rpn);
    arg = arg->next;
  }
  if (ic_fun->base.flags & CLSF_VARGS) {
    rpn2 = ICArgN(cctrl->code_ctrl, rpn, rpn->length - cnt2 - 1 + 1);
    last = rpn;
    vargc = rpn->length - cnt2;
    // Pass argv
    ic = CirNew(cctrl->code_ctrl);
    ic->op = __IC_VARGS;
    ic->length = vargc;
    ic->raw = RT_I64i;
    CirInsAfter(cctrl->code_ctrl, ic, last);
    // Pass argc
    ic = CirNew(cctrl->code_ctrl);
    ic->op = IC_I64;
    ic->integer = vargc;
    AssignRawTypeToNode(cctrl, ic);
    CirInsAfter(cctrl->code_ctrl, 
        ic,
        CIR_AT(cctrl->code_ctrl->ir,
               CIR_AT(cctrl->code_ctrl->ir,
                      (ICFwd(cctrl->code_ctrl, CIR_AT(cctrl->code_ctrl->ir,
                                    CIR_AT(cctrl->code_ctrl->ir, (last)->idx)->next)))
                          ->idx)
                   ->prev));
    rpn->length = cnt2 + 2;
  }
}

// This one takes into acount the default arguments of function calls(either)
// ommited or put with IC_NOP
//
// Lone function's without arguments will be turned into calls
//
void OptPassFixFunArgs(CCmpCtrl *cctrl) {
  CIRNode *rpn;
  for (rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       rpn != CIR_HEAD_NODE(cctrl->code_ctrl);
       rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next)) {
    switch (rpn->op) {
      break;
    case IC_CALL:
      FixFunArgs(cctrl, rpn);
    }
  }
}

// Opcodes whose pointer arithmetic NormalizePointerOperations rewrites. Shared by the
// counting and collecting walks so the two cannot drift apart.
static inline int IsPtrExpandOp(int64_t op) {
  switch (op) {
  case IC_SUB:
  case IC_ADD:
  case IC_ARRAY_ACC:
  case IC_ARROW:
  case IC_DOT:
  case IC_STATIC:
  case IC_LOCAL:
  case IC_GLOBAL:
  case IC_SUB_EQ:
  case IC_ADD_EQ:
  case IC_DEREF:
    return 1;
  }
  return 0;
}

// This one makes takes into account the array dimensions of accessed arrays
// and will multiply them by the array dim
//
// THIS WILL ALSO REMOVE "derefencing function pointers"
//
static void NormalizePointerOperations(CCmpCtrl *cctrl, int legacy_opt) {
  CIRNode *rpn, *new, *lit, *new2, *new3, *a, *b, **list;
  CArrayDim *dim;
  int64_t cnt = 0, cnt2, total_off, raw_type;
  for (rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       rpn != CIR_HEAD_NODE(cctrl->code_ctrl);
       rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next)) {
    if (IsPtrExpandOp(rpn->op))
      cnt++;
  }
  list = A_CALLOC(sizeof(CIRNode *) * cnt, cctrl->hc);
  cnt = 0;
  for (rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       rpn != CIR_HEAD_NODE(cctrl->code_ctrl);
       rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next)) {
    if (IsPtrExpandOp(rpn->op))
      list[cnt++] = rpn;
  }
  for (cnt2 = 0; cnt2 != cnt; cnt2++) {
    rpn = list[cnt2];
    switch (rpn->op) {
      break;
    case IC_DEREF:
      b = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      if (b->raw == RT_FUNC)
        ICFree(cctrl->code_ctrl, rpn);
      break;
    case IC_SUB_EQ:
    case IC_SUB:
      // The HolyC front end already materializes pointer/array scaling in
      // Src/AIWNIOS_PrsExp.HC (RPNPtrWidth / IC_MUL insertion).  Adding C's
      // scaling on top of adopted HolyC IR double-scales it.
      if (CIR_IsBorrowed(cctrl->code_ctrl->ir))
        break;
      b = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      a = ICFwd(cctrl->code_ctrl, b);
      if (CIR_ClassStars(cctrl->code_ctrl, a) || CIR_Dim(a)) {
        if (CIR_ClassStars(cctrl->code_ctrl, b) || CIR_Dim(b)) {
          new = CirNew(cctrl->code_ctrl);
          new->op = IC_DIV;
          CirInsBefore(cctrl->code_ctrl, new, rpn);
          lit = CirNew(cctrl->code_ctrl);
          lit->op = IC_I64;
          lit->integer = PtrWidthOfRPN(cctrl->code_ctrl, a);
          CirInsAfter(cctrl->code_ctrl, lit, new);
          AssignRawTypeToNode(cctrl, new);
        } else {
          new = CirNew(cctrl->code_ctrl);
          new->op = IC_MUL;
          new->length = CIR_ADDR_SCALE;
          CirInsBefore(cctrl->code_ctrl, new, b);
          lit = CirNew(cctrl->code_ctrl);
          lit->op = IC_I64;
          lit->integer = PtrWidthOfRPN(cctrl->code_ctrl, a);
          CirInsAfter(cctrl->code_ctrl, lit, new);
          AssignRawTypeToNode(cctrl, new);
        }
      }
      break;
    case IC_ADD_EQ:
    case IC_ADD:
      if (CIR_IsBorrowed(cctrl->code_ctrl->ir))
        break;
      b = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      a = ICFwd(cctrl->code_ctrl, b);
      if (CIR_ClassStars(cctrl->code_ctrl, a) || CIR_Dim(a)) {
        new = CirNew(cctrl->code_ctrl);
        new->op = IC_MUL;
        new->length = CIR_ADDR_SCALE;
        CirInsBefore(cctrl->code_ctrl, new, b);
        lit = CirNew(cctrl->code_ctrl);
        lit->op = IC_I64;
        lit->integer = PtrWidthOfRPN(cctrl->code_ctrl, a);
        CirInsAfter(cctrl->code_ctrl, lit, new);
        AssignRawTypeToNode(cctrl, new);
      } else if ((CIR_ClassStars(cctrl->code_ctrl, b) || CIR_Dim(b)) &&
                 rpn->op != IC_ADD_EQ) {
        new = CirNew(cctrl->code_ctrl);
        new->op = IC_MUL;
        new->length = CIR_ADDR_SCALE;
        CirInsBefore(cctrl->code_ctrl, new, a);
        lit = CirNew(cctrl->code_ctrl);
        lit->op = IC_I64;
        lit->integer = PtrWidthOfRPN(cctrl->code_ctrl, b);
        CirInsAfter(cctrl->code_ctrl, lit, new);
        AssignRawTypeToNode(cctrl, new);
      }
      break;
    case IC_ARRAY_ACC:
      if (CIR_IsBorrowed(cctrl->code_ctrl->ir))
        break;
      b = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      a = ICFwd(cctrl->code_ctrl, b);
      dim = CIR_Dim(rpn);
      if (!dim)
        goto aderef;
      if (dim->next) {
        new = CirNew(cctrl->code_ctrl);
        new->op = IC_MUL;
        new->length = CIR_ADDR_SCALE;
        new->raw = RT_I64i;
        CIR_SetClass(new, HashFind("I64i", Fs->hash_table, HTT_CLASS, 1));
        CirInsAfter(cctrl->code_ctrl, new, rpn);
        lit = CirNew(cctrl->code_ctrl);
        lit->op = IC_I64;
        lit->raw = new->raw;
        CIR_SetClass(lit, CIR_Class(new));
        lit->integer = PtrWidthOfRPN(cctrl->code_ctrl, a);
        CirInsAfter(cctrl->code_ctrl, lit, new);
        AssignRawTypeToNode(cctrl, new);
        dim = dim->next;
        rpn->op = IC_ADD;
      } else {
      aderef:
        new2 = CirNew(cctrl->code_ctrl);
        new2->op = IC_ADD;
        CirInsAfter(cctrl->code_ctrl, new2, rpn);
        new = CirNew(cctrl->code_ctrl);
        new->op = IC_MUL;
        new->length = CIR_ADDR_SCALE;
        CirInsAfter(cctrl->code_ctrl, new, new2);
        lit = CirNew(cctrl->code_ctrl);
        lit->op = IC_I64;
        lit->integer = PtrWidthOfRPN(cctrl->code_ctrl, a);
        CirInsAfter(cctrl->code_ctrl, lit, new);
        rpn->op = IC_DEREF;
        AssignRawTypeToNode(cctrl, new2);
      }
      break;
    case IC_ARROW:
    addrof_arr:
      // If we already have a addrof,no need to do it twice
      if (CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->prev) !=
          CIR_HEAD_NODE(cctrl->code_ctrl)) {
        b = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->prev);
        if (b->op == IC_ADDR_OF) {
          break;
        }
      }
      if (rpn->local_mem->dim.next) {
        new = CirNew(cctrl->code_ctrl);
        new->op = IC_ADDR_OF;
        CirInsBefore(cctrl->code_ctrl, new, rpn);
        AssignRawTypeToNode(cctrl, new);
      }
      break;
    case IC_DOT:
      goto addrof_arr;
      break;
    case IC_STATIC:
      goto addrof_arr;
    case IC_LOCAL:
      goto addrof_arr;
      break;
    case IC_GLOBAL:
      if (rpn->global->base.type & HTT_GLBL_VAR)
        if (rpn->global->dim.next) {
          //
          // Do not get address of thing if we are already getting the address
          // of it
          //
          b = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->prev);
          if (b->op != IC_ADDR_OF) {
            new = CirNew(cctrl->code_ctrl);
            new->op = IC_ADDR_OF;
            CirInsBefore(cctrl->code_ctrl, new, rpn);
            AssignRawTypeToNode(cctrl, new);
          }
        }
      break;
    default:
      dim = NULL;
    }
  }
  for (rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       rpn != CIR_HEAD_NODE(cctrl->code_ctrl);
       rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next)) {
    switch (rpn->op) {
      break;
    case IC_DOT:
      raw_type = rpn->raw;
      a = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      total_off = rpn->local_mem->off;
      for (; legacy_opt && a->op == IC_DOT; a = b) {
        b = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (a)->idx)->next);
        raw_type = a->raw;
        total_off += a->local_mem->off;
        ICFree(cctrl->code_ctrl, a);
      }
      new = CirNew(cctrl->code_ctrl);
      new->op = IC_ADDR_OF;
      new->raw = RT_PTR;
      CirInsBefore(cctrl->code_ctrl, new, a);
      new2 = CirNew(cctrl->code_ctrl);
      new2->op = IC_ADD;
      new2->length = CIR_ADDR_FIELD;
      new2->raw = RT_PTR;
      CirInsAfter(cctrl->code_ctrl, new2, rpn);
      new3 = CirNew(cctrl->code_ctrl);
      new3->op = IC_I64;
      new3->integer = total_off;
      new3->raw = RT_I64i;
      CirInsAfter(cctrl->code_ctrl, new3, new2);
      rpn->op = IC_DEREF;
      rpn->raw = raw_type;
      break;
    case IC_ARROW:
      new = CirNew(cctrl->code_ctrl);
      new->op = IC_DEREF;
      new->raw = rpn->raw;
      CIR_SetFun(new, CIR_Fun(rpn));
      CIR_SetDim(new, CIR_Dim(rpn));
      new2 = CirNew(cctrl->code_ctrl);
      new2->op = IC_I64;
      new2->integer = rpn->local_mem->off;
      new2->raw = RT_I64i;
      CirInsAfter(cctrl->code_ctrl, new2, rpn);
      CirInsBefore(cctrl->code_ctrl, new, rpn);
      rpn->op = IC_ADD;
      rpn->length = CIR_ADDR_FIELD;
      rpn->raw = RT_PTR;
    }
  }
  // Only a legacy canonicalization: AIR already represents lvalues as addresses.
  if (legacy_opt) for (rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       rpn != CIR_HEAD_NODE(cctrl->code_ctrl);) {
    a = rpn;
    b = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
    if (a->op == IC_ADDR_OF) {
      if (b->op == IC_DEREF) {
        rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (b)->idx)->next);
        ICFree(cctrl->code_ctrl, a);
        ICFree(cctrl->code_ctrl, b);
        continue;
      }
    }
    rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (a)->idx)->next);
  }
  A_FREE(list);
}

#define COMM_ACCUMULATE_FUN(name, __type, oper, is_i64, only_rightside)        \
  static __type name(CCmpCtrl *cctrl, CIRNode *rpn, int64_t operator,          \
                     __type cur, int64_t first) {                              \
    if (rpn->op != operator)                                                   \
      return cur;                                                              \
    CIRNode *b = CIR_AT(cctrl->code_ctrl->ir,                                         \
                        CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next),              \
            *a;                                                                \
    a = ICFwd(cctrl->code_ctrl, b);                                                              \
    if (IsConst(a) && !first && !only_rightside) {                             \
      if (a->op != IC_F64)                                                     \
        cur oper a->integer;                                                   \
      else                                                                     \
        cur oper a->flt;                                                       \
      ICFree(cctrl->code_ctrl, rpn);                                                             \
      ICFree(cctrl->code_ctrl, a);                                                               \
      return name(cctrl, b, operator, cur, 0);                                 \
    }                                                                          \
    if (IsConst(b) && !first) {                                                \
      if (b->op != IC_F64)                                                     \
        cur oper b->integer;                                                   \
      else                                                                     \
        cur oper b->flt;                                                       \
      ICFree(cctrl->code_ctrl, rpn);                                                             \
      ICFree(cctrl->code_ctrl, b);                                                               \
      return name(cctrl, a, operator, cur, 0);                                 \
    }                                                                          \
    if (first) {                                                               \
      if (IsConst(a) && !only_rightside) {                                     \
        if (a->op != IC_F64)                                                   \
          cur oper a->integer;                                                 \
        else                                                                   \
          cur oper a->flt;                                                     \
        cur = name(cctrl, b, operator, cur, 0);                                \
        if (!is_i64) {                                                         \
          a->op = IC_F64;                                                      \
          a->flt = cur;                                                        \
        } else {                                                               \
          a->op = IC_I64;                                                      \
          a->integer = cur;                                                    \
        }                                                                      \
      } else if (IsConst(b)) {                                                 \
        if (b->op != IC_F64)                                                   \
          cur oper b->integer;                                                 \
        else                                                                   \
          cur oper b->flt;                                                     \
        cur = name(cctrl, a, operator, cur, 0);                                \
        if (!is_i64) {                                                         \
          b->op = IC_F64;                                                      \
          b->flt = cur;                                                        \
        } else {                                                               \
          b->op = IC_I64;                                                      \
          b->integer = cur;                                                    \
        }                                                                      \
      }                                                                        \
      return 0;                                                                \
    }                                                                          \
    return cur;                                                                \
  }

COMM_ACCUMULATE_FUN(SumComConstsF64, double, +=, 0, 0);
COMM_ACCUMULATE_FUN(SumComConstsI64, int64_t, +=, 1, 0);
COMM_ACCUMULATE_FUN(MulComConstsF64, double, *=, 0, 0);
COMM_ACCUMULATE_FUN(MulComConstsI64, int64_t, *=, 1, 0);
COMM_ACCUMULATE_FUN(SumComConstsF642, double, +=, 0, 1);
COMM_ACCUMULATE_FUN(SumComConstsI642, int64_t, +=, 1, 1);
COMM_ACCUMULATE_FUN(MulComConstsF642, double, *=, 0, 1);
COMM_ACCUMULATE_FUN(MulComConstsI642, int64_t, *=, 1, 1);

void OptPassMergeCommunitives(CCmpCtrl *cctrl) {
  CIRNode *rpn;
  for (rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       rpn != CIR_HEAD_NODE(cctrl->code_ctrl);
       rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next)) {
    switch (rpn->op) {
      break;
    case IC_SUB:
      if (rpn->raw == RT_F64)
        SumComConstsF642(cctrl, rpn, rpn->op, 0, 1);
      else
        SumComConstsI642(cctrl, rpn, rpn->op, 0, 1);
      break;
    case IC_ADD:
      if (rpn->raw == RT_F64)
        SumComConstsF64(cctrl, rpn, rpn->op, 0, 1);
      else
        SumComConstsI64(cctrl, rpn, rpn->op, 0, 1);
      break;
    case IC_MUL:
      if (rpn->raw == RT_F64)
        MulComConstsF64(cctrl, rpn, rpn->op, 1, 1);
      else
        MulComConstsI64(cctrl, rpn, rpn->op, 1, 1);
      break;
    case IC_DIV:
      if (rpn->raw == RT_F64)
        MulComConstsF642(cctrl, rpn, rpn->op, 1, 1);
      else
        MulComConstsI642(cctrl, rpn, rpn->op, 1, 1);
    }
  }
}

void OptPassConstFold(CCmpCtrl *cctrl) {
#define SET_AB                                                                 \
  if (next->op == IC_F64)                                                      \
    b = next->flt;                                                             \
  else                                                                         \
    b = next->integer;                                                         \
  next = ICFwd(cctrl->code_ctrl, next);                                                          \
  if (next->op == IC_F64)                                                      \
    a = next->flt;                                                             \
  else                                                                         \
    a = next->integer;
#define SET_A2B2                                                               \
  if (next->op == IC_F64)                                                      \
    b2 = next->flt;                                                            \
  else                                                                         \
    b2 = next->integer;                                                        \
  next = ICFwd(cctrl->code_ctrl, next);                                                          \
  if (next->op == IC_F64)                                                      \
    a2 = next->flt;                                                            \
  else                                                                         \
    a2 = next->integer;
// Both operands of a binary RPN node are compile-time constants.  Sets `next`
// to the first operand for the SET_AB/SET_A2B2 macros that follow.
#define BOTH_CONST                                                             \
  (IsConst(next = CIR_AT(cctrl->code_ctrl->ir,                                        \
                         CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next)) &&          \
   IsConst(                                                                    \
       ICFwd(cctrl->code_ctrl, CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next))))
  CIRNode *rpn, *next;
  double a, b;
  int64_t a2, b2, changed;
loop:
  changed = 0;
  for (rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       CIR_HEAD_NODE(cctrl->code_ctrl) != rpn;) {
    switch (rpn->op) {
      break;
    case IC_TO_BOOL:
      next = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      if (IsConst(next)) {
        if (next->op == IC_F64)
          rpn->integer = next->flt != 0.0;
        else
          rpn->integer = !!next->integer;
        rpn->raw = RT_I64i;
        rpn->op = IC_I64;
        ICFree(cctrl->code_ctrl, next);
        changed = 1;
      } else
        goto next1;
      break;
    case IC_GOTO:
    skip:
      rpn = ICFwd(cctrl->code_ctrl, rpn);
      break;
    case IC_LABEL:
      goto next1;
      break;
    next1:
      rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      break;
    case IC_STATIC:
    case IC_LOCAL:
    case IC_GLOBAL:
    case IC_NOP:
      goto next1;
      break;
    case IC_PAREN:
      abort();
      break;
    case IC_TYPECAST:
      if (IsConst(next = CIR_AT(cctrl->code_ctrl->ir,
                                CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next))) {
        if (rpn->raw == RT_F64) {
          switch (rpn->op) {
          default:
            __builtin_memcpy(&rpn->flt, &next->integer, sizeof(double));
            break;
          case IC_F64:
            rpn->flt = next->flt;
          }
          rpn->op = IC_F64;
        } else {
          switch (rpn->op) {
          case IC_F64:
            __builtin_memcpy(&rpn->integer, &next->flt, sizeof(double));
            break;
          default:
            rpn->integer = next->integer;
          }
          rpn->op = IC_I64;
        }
        changed = 1;
        ICFree(cctrl->code_ctrl, next);
        break;
      } else
        goto next1;
    case IC_NEG:
      if (IsConst(next = CIR_AT(cctrl->code_ctrl->ir,
                                CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next))) {
        rpn->raw = next->raw;
        CIR_SetClass(rpn, CIR_Class(next));
        if (next->op == IC_F64) {
          rpn->op = IC_F64;
          rpn->flt = -next->flt;
          ICFree(cctrl->code_ctrl, next);
          changed = 1;
        } else {
          rpn->op = next->op;
          rpn->integer = -next->integer;
          ICFree(cctrl->code_ctrl, next);
          changed = 1;
        }
      }
      rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      break;
    case IC_POS:
      if (IsConst(next = CIR_AT(cctrl->code_ctrl->ir,
                                CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next))) {
        rpn->raw = next->raw;
        CIR_SetClass(rpn, CIR_Class(next));
        if (next->op == IC_F64) {
          rpn->op = IC_F64;
          rpn->flt = +next->flt;
          ICFree(cctrl->code_ctrl, next);
          changed = 1;
        } else {
          rpn->op = next->op;
          rpn->integer = +next->integer;
          ICFree(cctrl->code_ctrl, next);
          changed = 1;
        }
        rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      } else
        goto next1;
      break;
    case IC_NAME:
    case IC_STR:
    case IC_CHR:
      goto next1;
      break;
    case IC_POW:
      if (BOTH_CONST) {
        SET_AB;
        rpn->op = IC_F64;
        rpn->flt = pow(a, b);
      } else
        goto next1;
    binop_next:
      ICFree(cctrl->code_ctrl, ICFwd(cctrl->code_ctrl, 
          CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next)));
      ICFree(cctrl->code_ctrl, CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next));
      changed = 1;
      rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
      break;
    case IC_ADD:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->flt = a + b;
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 + b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_EQ:
      goto next1;
      break;
    case IC_SUB:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->flt = a - b;
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 - b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_DIV:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          // Stock folds 1.0/0.0 silently to inf (no trap), so plain IEEE
          // divide.
          rpn->flt = a / b;
        } else {
          SET_A2B2;
#ifdef __x86_64__
          // DivZero is runtime, bubble it up
          // also avoids host UB for INT64_MIN/-1 which faults at runtime too
          // just uglier
          if (!b2 || (a2 == (int64_t)(1ull << 63) && b2 == -1))
            goto next1;
#endif
          rpn->op = IC_I64;
          rpn->integer = a2 / b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_MUL:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->flt = a * b;
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 * b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_DEREF:
      goto next1;
      break;
    case IC_AND:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          // type punned
          rpn->integer = F642I64(a) & F642I64(b);
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 & b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_ADDR_OF:
      goto next1;
      break;
    case IC_XOR:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->integer = F642I64(a) ^ F642I64(b);
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 ^ b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_MOD:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          if (!b)
            goto next1;
          rpn->op = IC_F64;
          rpn->flt = fmod(a, b);
        } else {
          SET_A2B2;
#ifdef __x86_64__
          // same as IC_DIV
          if (!b2 || (a2 == (int64_t)(1ull << 63) && b2 == -1))
            goto next1;
#endif
          rpn->op = IC_I64;
          rpn->integer = a2 % b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_OR:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          // same as IC_AND
          rpn->integer = F642I64(a) | F642I64(b);
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 | b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_LT:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->flt = a < b;
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 < b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_GT:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->flt = a > b;
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 > b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_LNOT:
      if (IsConst(next = CIR_AT(cctrl->code_ctrl->ir,
                                CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next))) {
        rpn->op = IC_I64;
        if (next->op == IC_F64)
          rpn->integer = !next->flt;
        else
          rpn->integer = !next->integer;
        ICFree(cctrl->code_ctrl, next);
        changed = 1;
      }
      goto next1;
      break;
    case IC_BNOT:
      if (IsConst(next = CIR_AT(cctrl->code_ctrl->ir,
                                CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next))) {
        rpn->op = IC_I64;
        if (next->op == IC_F64)
          rpn->integer = ~next->integer; // Type punning
        else
          rpn->integer = ~next->integer;
        ICFree(cctrl->code_ctrl, next);
        changed = 1;
      }
      goto next1;
      break;
    case IC_POST_INC:
    case IC_POST_DEC:
    case IC_PRE_INC:
    case IC_PRE_DEC:
      goto next1;
      break;
    case IC_AND_AND:
      if (BOTH_CONST) {
        if (next->op == IC_F64)
          b2 = !!next->flt;
        else
          b2 = next->integer;
        next = ICFwd(cctrl->code_ctrl, next);
        if (next->op == IC_F64)
          a2 = !!next->flt;
        else
          a2 = next->integer;
        rpn->op = IC_I64;
        rpn->integer = a2 && b2;
        goto binop_next;
      } else
        goto next1;
      break;
    case IC_OR_OR:
      if (BOTH_CONST) {
        if (next->op == IC_F64)
          b2 = !!next->flt;
        else
          b2 = next->integer;
        next = ICFwd(cctrl->code_ctrl, next);
        if (next->op == IC_F64)
          a2 = !!next->flt;
        else
          a2 = next->integer;
        rpn->op = IC_I64;
        rpn->integer = a2 || b2;
        goto binop_next;
      } else
        goto next1;
      break;
    case IC_XOR_XOR:
      if (BOTH_CONST) {
        if (next->op == IC_F64)
          b2 = !!next->flt;
        else
          b2 = next->integer;
        next = ICFwd(cctrl->code_ctrl, next);
        if (next->op == IC_F64)
          a2 = !!next->flt;
        else
          a2 = next->integer;
        rpn->op = IC_I64;
        rpn->integer = !!a2 ^ !!b2;
        goto binop_next;
      } else
        goto next1;
      break;
    case IC_EQ_EQ:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->flt = a == b;
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 == b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_NE:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->flt = a != b;
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 != b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_LE:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->flt = a <= b;
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 <= b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_GE:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->flt = a >= b;
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 >= b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_LSH:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->integer = ((int64_t *)&a)[0]
                         << ((int64_t *)&b)[0]; // Type punning
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 << b2;
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_RSH:
      if (BOTH_CONST) {
        if (rpn->raw == RT_F64) {
          SET_AB;
          rpn->op = IC_F64;
          rpn->integer =
              ((int64_t *)&a)[0] >> ((int64_t *)&b)[0]; // Type punning
        } else {
          SET_A2B2;
          rpn->op = IC_I64;
          rpn->integer = a2 >> b2; // TODO arithmetic or logical
        }
      } else
        goto next1;
      goto binop_next;
      break;
    case IC_ADD_EQ:
      goto next1;
      break;
    case IC_SUB_EQ:
      goto next1;
      break;
    case IC_MUL_EQ:
      goto next1;
      break;
    case IC_DIV_EQ:
      goto next1;
      break;
    case IC_LSH_EQ:
      goto next1;
      break;
    case IC_RSH_EQ:
      goto next1;
      break;
    case IC_AND_EQ:
      goto next1;
      break;
    case IC_OR_EQ:
      goto next1;
      break;
    case IC_XOR_EQ:
      goto next1;
      break;
    case IC_ARROW:
      goto next1;
      break;
    case IC_MOD_EQ:
      goto next1;
      break;
    case IC_I64:
      goto next1;
      break;
    case IC_F64:
      goto next1;
      break;
    case IC_ARRAY_ACC:
      goto next1;
      break;
    default:
      goto next1;
    }
  }
  if (changed)
    goto loop;
}

typedef struct {
  int64_t score;
  CMemberLst *m;
} COptMemberVar;
static int OptMemberVarSort(const COptMemberVar *a, const COptMemberVar *b) {
  /* qsort's callback returns int.  Besides avoiding overflow, the exact type
     matters for WASM's checked call_indirect signatures. */
  return (a->score > b->score) - (a->score < b->score);
}

static int OptMemberVarSortSz(const COptMemberVar *a, const COptMemberVar *b) {
  int64_t asz = a->m->member_class->sz * a->m->dim.total_cnt;
  int64_t bsz = b->m->member_class->sz * b->m->dim.total_cnt;
  return (asz > bsz) - (asz < bsz);
}

static int64_t place_frame_slot(CMemberLst *m, int64_t off) {
  if (m->reg != REG_NONE || (m->flags & MLF_STATIC))
    return off;
  int64_t align;
  switch (m->member_class->raw_type) {
  case RT_U0: case RT_U8i: case RT_I8i: align = 1; break;
  case RT_I16i: case RT_U16i: align = 2; break;
  case RT_I32i: case RT_U32i: align = 4; break;
  default: align = 8; break;
  }
  off += (align - off % align) % align;
  int64_t sz = m->member_class->sz * m->dim.total_cnt;
  m->off = off;
#if defined(__x86_64__) || defined(__aarch64__) || defined(__riscv) || \
    defined(__riscv__) || defined(__wasm__) || defined(__EMSCRIPTEN__) || AIWN_ARCH_E2K
  // The MIR backend's frame model is the same on every target:
  // `frame_base = frame_alloc + frame_size` and FRAME(off) resolves to
  // `frame_base - off`.  Offsets therefore have to name the *end* of
  // each slot (off += slot size), or the first local lands one past the
  // frame and consecutive slots overlap: on aarch64 the unshifted
  // offsets 0/8/16 made a 12-byte MemSet at FRAME(16) overwrite the
  // pointer at FRAME(8), which is why Str2Date passed a truncated
  // address to StrNCmp.  This used to be guarded as x86/RISC-V only;
  // that was an x86 frame-layout assumption, not an ABI difference.
  m->off += sz;
#endif
  off += sz;
  return off;
}

static void PlaceLocals(CCmpCtrl *cctrl, int legacy_opt) {
  /*
   * Heres the deal. AIWNIOS will not do fancy register allocation
   * shenanigins. We will get a score for REG_MAYBE|REG_ALLOC(bigger
   * score means more chance of getting put in a register).
   * If we dereference a variable with IC_ADDR,it will be turned into
   * REG_NONE(can't get pointer of register)
   */
  COptMemberVar *mv = NULL;
  CIRNode *rpn, *next;
  int64_t i, cnt, ireg, freg, off;
  if (!cctrl->cur_fun)
    return;
  cnt = cctrl->cur_fun->base.member_cnt;
  if (!legacy_opt) {
    // Ordinary locals get declaration-order slots. Explicit bindings alone
    // keep a register id, subject to the existing addressability rule.
    int has_explicit_register = 0;
    int ordinal = 0;
    for (CMemberLst *m = cctrl->cur_fun->base.members_lst; m; m = m->next) {
      ++ordinal;
      int raw = m->member_class->ptr_star_cnt ? RT_PTR : m->member_class->raw_type;
      int id = ordinal > cctrl->cur_fun->argc && ordinal <= 127 ? ordinal : 0;
      if (ordinal <= cctrl->cur_fun->argc && ordinal <= CIR_VALUE_ARG_LIMIT &&
          !(m->flags & MLF_DFT_AVAILABLE))
        id = CIR_VALUE_ARG_BIAS + ordinal - 1;
      m->opt_idx = id && (m->reg == REG_MAYBE || m->reg == REG_ALLOC) &&
          !m->dim.next && !m->fun_ptr && !(m->flags & MLF_STATIC) &&
          raw >= RT_I64i && raw <= RT_PTR &&
          (raw == RT_PTR || (!m->member_class->members_lst && m->member_class->sz == 8)) ?
          -((id << 4) | raw) : 0;
      if (m->reg == REG_MAYBE || m->reg == REG_ALLOC || (m->flags & MLF_STATIC))
        m->reg = REG_NONE;
      has_explicit_register |= m->reg != REG_NONE;
    }
    if (has_explicit_register) {
      for (rpn = CIR_First(cctrl->code_ctrl); rpn != CIR_HEAD_NODE(cctrl->code_ctrl);
           rpn = CIR_AT(cctrl->code_ctrl->ir, rpn->next)) {
        if (rpn->op != IC_ADDR_OF)
          continue;
        next = CIR_AT(cctrl->code_ctrl->ir, rpn->next);
        if (next->op == IC_LOCAL && next->local_mem)
          next->local_mem->reg = REG_NONE;
      }
    }
  } else {
    mv = A_CALLOC(sizeof(COptMemberVar) * cnt, NULL);
    i = 0;
    for (CMemberLst *m = cctrl->cur_fun->base.members_lst; m; m = m->next) {
      m->opt_idx = i;
      if (m->flags & MLF_STATIC) m->reg = REG_NONE;
      mv[i++] = (COptMemberVar){.score = 1, .m = m};
    }
    for (rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
         rpn != CIR_HEAD_NODE(cctrl->code_ctrl);
         rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next)) {
      // Only IC_LOCAL (use count) and IC_ADDR_OF (address-taken => no register)
      // affect allocation.  Every other opcode was a no-op `continue` in the
      // old 60-case switch; two comparisons replace the jump table.
      if (rpn->op == IC_PAREN || rpn->op == IC_NAME)
        abort();
      if (rpn->op == IC_LOCAL) {
        i = rpn->local_mem ? rpn->local_mem->opt_idx : -1;
        if (i >= 0 && i < cnt && mv[i].m == rpn->local_mem)
          mv[i].score++;
      } else if (rpn->op == IC_ADDR_OF) {
        next = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next);
        if (next->op == IC_LOCAL) {
          i = next->local_mem ? next->local_mem->opt_idx : -1;
          if (i >= 0 && i < cnt && mv[i].m == next->local_mem) {
            mv[i].score = 0;
            mv[i].m->reg = REG_NONE;
          }
        }
      }
    }
    qsort(mv, cnt = cctrl->cur_fun->base.member_cnt, sizeof(COptMemberVar),
          OptMemberVarSort);
    // Virtual register ids are abstract names only: Cranelift's SSA allocator
    // decides where each value lives (register or stack spill).  The old code
    // assigned hardware register numbers and then immediately forced REG_NONE,
    // so no IREG/FREG node ever reached the backend.  Keep the frontend's job
    // to naming variables; leave all allocation to Cranelift.
    ireg = 0;
    freg = 0;
    for (i = cnt - 1; i >= 0; i--) {
      if (mv[i].m->reg == REG_MAYBE || mv[i].m->reg == REG_ALLOC) {
        if (mv[i].m->member_class->raw_type == RT_F64) {
          mv[i].m->reg = (int8_t)freg++;
        } else if (RT_I8i <= mv[i].m->member_class->raw_type &&
                   mv[i].m->member_class->raw_type <= RT_PTR &&
                   !mv[i].m->dim.next) {
          mv[i].m->reg = (int8_t)ireg++;
        } else {
          mv[i].m->reg = REG_NONE;
        }
      }
    }
    // Time to assign the rest of the function members to the base pointer
    qsort(mv, cnt, sizeof(COptMemberVar), OptMemberVarSortSz);
  }
#if defined(__riscv__) || defined(__riscv)
  // In RiscV
  //  s0    -> TOP
  //  s0-8  -> return_address
  //  s0-16 -> old s0
  off = 16;
#else
  off = 0;
#endif
  if (legacy_opt) {
    for (i = 0; i != cnt; ++i)
      off = place_frame_slot(mv[i].m, off);
  } else {
    for (CMemberLst *m = cctrl->cur_fun->base.members_lst; m; m = m->next)
      off = place_frame_slot(m, off);
  }
  if (cctrl->cur_fun)
    cctrl->cur_fun->base.sz = off; // Stack size
  // Replace references of function members to IC_LOCAL/IREG/FREG
  for (rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       rpn != CIR_HEAD_NODE(cctrl->code_ctrl);
       rpn = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (rpn)->idx)->next)) {
    if (rpn->op == IC_LOCAL) {
      if (rpn->local_mem->flags & MLF_STATIC) {
        rpn->op = IC_STATIC;
        rpn->integer = rpn->local_mem->static_bytes;
      } else if (rpn->local_mem->reg != REG_NONE) {
        i = rpn->local_mem->reg;
        if (rpn->local_mem->member_class->raw_type == RT_F64) {
          rpn->op = IC_FREG;
        } else
          rpn->op = IC_IREG;
        rpn->integer = i;
      } else {
        if (!legacy_opt) rpn->local_id = rpn->local_mem->opt_idx;
        i = rpn->local_mem->off;
        rpn->op = IC_BASE_PTR;
        rpn->integer = i;
      }
    }
  }
  A_FREE(mv);
}
void OptPassRemoveUselessArith(CCmpCtrl *cctrl) {
  CIRNode *r, *next, *next2;
  int64_t is_value;
#define RPN_IS_VALUE(RPN, v)                                                   \
  is_value = 0;                                                                \
  switch (RPN->op) {                                                           \
    break;                                                                     \
  case IC_I64:                                                                 \
    is_value = RPN->integer == v;                                              \
    break;                                                                     \
  case IC_F64:                                                                 \
    is_value = RPN->flt == v;                                                  \
  }
  for (r = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       r != CIR_HEAD_NODE(cctrl->code_ctrl); r = next2) {
    next2 = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (r)->idx)->next);
    switch (r->op) {
      break;
    case IC_ADD:
      next = ICArgN(cctrl->code_ctrl, r, 0);
      RPN_IS_VALUE(next, 0);
      if (is_value) {
        next2 = ICArgN(cctrl->code_ctrl, r, 1);
        ICFree(cctrl->code_ctrl, next);
        ICFree(cctrl->code_ctrl, r);
        continue;
      }
      next = ICArgN(cctrl->code_ctrl, r, 1);
      RPN_IS_VALUE(next, 0);
      if (is_value) {
        next2 = ICArgN(cctrl->code_ctrl, r, 0);
        ICFree(cctrl->code_ctrl, next);
        ICFree(cctrl->code_ctrl, r);
        continue;
      }
      break;
    case IC_SUB:
      next = ICArgN(cctrl->code_ctrl, r, 0);
      RPN_IS_VALUE(next, 0);
      if (is_value) {
        next2 = ICArgN(cctrl->code_ctrl, r, 1);
        ICFree(cctrl->code_ctrl, next);
        ICFree(cctrl->code_ctrl, r);
        continue;
      }
      break;
    case IC_MUL:
      next = ICArgN(cctrl->code_ctrl, r, 0);
      RPN_IS_VALUE(next, 1);
      if (is_value) {
        next2 = ICArgN(cctrl->code_ctrl, r, 1);
        ICFree(cctrl->code_ctrl, next);
        ICFree(cctrl->code_ctrl, r);
        continue;
      }
      next = ICArgN(cctrl->code_ctrl, r, 1);
      RPN_IS_VALUE(next, 1);
      if (is_value) {
        next2 = ICArgN(cctrl->code_ctrl, r, 0);
        ICFree(cctrl->code_ctrl, next);
        ICFree(cctrl->code_ctrl, r);
        continue;
      }
      break;
    case IC_DIV:
      next = ICArgN(cctrl->code_ctrl, r, 0);
      RPN_IS_VALUE(next, 1);
      if (is_value) {
        next2 = ICArgN(cctrl->code_ctrl, r, 1);
        ICFree(cctrl->code_ctrl, next);
        ICFree(cctrl->code_ctrl, r);
        continue;
      }
    }
  }
}
static void OptPassRemoveUselessTypecasts(CCmpCtrl *cctrl) {
  CIRNode *r, *next;
  for (r = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       r != CIR_HEAD_NODE(cctrl->code_ctrl); r = next) {
    next = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (r)->idx)->next);
    if (r->op == IC_TYPECAST) {
      if ((r->raw == RT_F64) == (next->raw == RT_F64)) {
        next->raw = r->raw;
        CIR_SetClass(next, CIR_Class(r));
        ICFree(cctrl->code_ctrl, r);
      }
    }
  }
}
static void OptPassMergeAddressOffsets(CCmpCtrl *cctrl) {
  CIRNode *r, *arg, *next, *base, *off;
  int64_t run;
  for (r = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       r != CIR_HEAD_NODE(cctrl->code_ctrl); r = next) {
    next = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (r)->idx)->next);
    if (r->op == IC_ADD) {
      for (run = 0; run != 2; run++) {
        arg = ICArgN(cctrl->code_ctrl, r, run);
        off = ICArgN(cctrl->code_ctrl, r, 1 - run);
        if (arg->op != IC_ADDR_OF)
          continue;
        if (off->op != IC_I64)
          continue;
        base = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (arg)->idx)->next);
        switch (base->op) {
        case IC_SHORT_ADDR:
        case __IC_STATIC_REF:
          base->integer += off->integer;
          goto fin;
          break;
        case IC_BASE_PTR:
// MIR's frame model is target-independent: frame_base = frame_alloc +
// frame_size and FRAME(off) resolves to frame_base - off.  An array element
// at index i therefore lives at FRAME(base - i*size), not FRAME(base + ...).
// The aarch64 port used += here (copied from the "stack grows up" fallback)
// while the frame-offset shift in PlaceLocals already treats aarch64 like
// x86/RISC-V; the two halves have to agree or local arrays are reversed:
// `U8 drv[3]; drv[0]='T'; drv[1]=':'; drv[2]=0;` produced "T\xea/" instead of
// "T:/" in DirNameAbs, which in turn broke Cd("T:/Src") in the bootstrap.
#if defined(__x86_64__) || defined(__aarch64__) || defined(__riscv) ||         \
    defined(__riscv__) || defined(__wasm__) || defined(__EMSCRIPTEN__) || AIWN_ARCH_E2K
          base->integer -= off->integer;
#else
          base->integer += off->integer;
#endif
        fin:
          arg->raw = r->raw;
          ICFree(cctrl->code_ctrl, r);
          ICFree(cctrl->code_ctrl, off);
          next = base;
          goto nxt;
        }
      }
    }
  nxt:;
  }
  // When we do "cd3.z" we have *(base_ptr+16). Turn *(base+16) into a frame ptr
  for (r = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       r != CIR_HEAD_NODE(cctrl->code_ctrl); r = next) {
    next = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (r)->idx)->next);
    if (r->op == IC_DEREF && next->op == IC_ADDR_OF) {
      base = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (next)->idx)->next);
      if (base->op == IC_BASE_PTR) {
        // Set the raw type of the IC_DEREF to the base_ptr
        base->raw = r->raw;
        ICFree(cctrl->code_ctrl, r);
        ICFree(cctrl->code_ctrl, next);
        next = base;
      }
    }
  }
}

// Required legalization only: type resolution, argument ABI expansion,
// pointer/array/member address arithmetic, and local storage placement.
// PrsTryConstEval remains separate: the language needs compile-time values
// for array sizes, static initializers, defaults, and similar constructs.
static void PrepareCIR(CCmpCtrl *cctrl, int backend_owns_optimization) {
  for (CIRNode *r = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       r != CIR_HEAD_NODE(cctrl->code_ctrl);
       r = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (r)->idx)->next))
    AssignRawTypeToNode(cctrl, r);
  OptPassFixFunArgs(cctrl);
  NormalizePointerOperations(cctrl, !backend_owns_optimization);
  if (!backend_owns_optimization) {
    OptPassConstFold(cctrl);
    OptPassMergeCommunitives(cctrl);
  }
  PlaceLocals(cctrl, !backend_owns_optimization);
  if (!backend_owns_optimization) {
    OptPassRemoveUselessArith(cctrl);
    OptPassRemoveUselessTypecasts(cctrl);
    OptPassMergeAddressOffsets(cctrl);
  }
}

char *Compile(CCmpCtrl *cctrl, int64_t *res_sz, char **dbg_info,
              CHeapCtrl *heap) {
  CIRNode *r;
#if defined(__riscv)
  // nested asm parsing can pop the current CCodeCtrl without leaving a
  // valid thread-local cctrl->code_ctrl.  The compile has its own context, so use it
  // when the TLS pointer is stale/NULL instead of dereferencing NULL below.
  if (!cctrl->code_ctrl && cctrl->code_ctrl)
    cctrl->code_ctrl = cctrl->code_ctrl;
#endif
  int64_t old_flags = cctrl->flags;
  PrepareCIR(cctrl, CL_BackendOwnsOptimizations(!!(cctrl->flags & CCF_AOT_COMPILE)));
  // Populate only the index links the Rust backend actually reads:
  //  - `callee` for CALL nodes (function name/arity lookup);
  //  - `arg1` of a relational operator and `fwd` of its physical successor,
  //    used together to detect C-style chained comparisons.
  // Computing every link for every node cost ~20% of bootstrap time.
  for (r = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
       r != CIR_HEAD_NODE(cctrl->code_ctrl);
       r = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (r)->idx)->next)) {
    if ((r->op == IC_CALL || r->op == __IC_CALL) && !r->callee)
      r->callee = (ICArgN(cctrl->code_ctrl, r, r->length))->idx;
    if (r->op == IC_LT || r->op == IC_GT || r->op == IC_LE || r->op == IC_GE) {
      CIRNode *q = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (r)->idx)->next);
      r->arg1 = (ICArgN(cctrl->code_ctrl, r, 1))->idx;
      if (q && q != CIR_HEAD_NODE(cctrl->code_ctrl))
        q->fwd = (ICFwd(cctrl->code_ctrl, q))->idx;
    }
  }
  cctrl->flags = old_flags;
  if (AiwnDumpIRCached()) {
    const char *dump_fn = AiwnDumpIRFnCached();
    if (dump_fn) {
      const char *cur_fn = cctrl->cur_fun && cctrl->cur_fun->base.base.str
                               ? cctrl->cur_fun->base.base.str
                               : "";
      if (strcmp(dump_fn, "*") && strcmp(dump_fn, cur_fn))
        goto skip_dump_ir;
      if (!strcmp(dump_fn, "anon") && cur_fn[0])
        goto skip_dump_ir;
    }
    int64_t cnt = 0, cnt2 = 0, i;
    CIRNode *q;
    for (q = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
         q != CIR_HEAD_NODE(cctrl->code_ctrl); q = ICFwd(cctrl->code_ctrl, q))
      cnt++;
    CIRNode **fwd = A_CALLOC(sizeof(CIRNode *) * (cnt + 1), NULL);
    for (q = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
         q != CIR_HEAD_NODE(cctrl->code_ctrl); q = ICFwd(cctrl->code_ctrl, q))
      fwd[cnt - 1 - cnt2++] = q;
    fprintf(stdout, "FN[%s]:",
            cctrl->cur_fun && cctrl->cur_fun->base.base.str
                ? cctrl->cur_fun->base.base.str
                : "");
    fprintf(stdout, "SEQ:");
    for (q = CIR_AT(cctrl->code_ctrl->ir, CIR_HEAD_NODE(cctrl->code_ctrl)->next);
         q != CIR_HEAD_NODE(cctrl->code_ctrl);
         q = CIR_AT(cctrl->code_ctrl->ir, CIR_AT(cctrl->code_ctrl->ir, (q)->idx)->next)) {
      fprintf(stderr, " %d", q->op);
      if (q->op == IC_BASE_PTR || q->op == IC_I64 || q->op == IC_IREG)
        fprintf(stderr, "(%lld)", (long long)q->integer);
      if (q->op == IC_LABEL)
        fprintf(stderr, "[L%p]", (void *)q->misc);
    }
    fprintf(stderr, "\n");
    for (i = 0; i < cnt; i++)
      ParserDumpIR(cctrl->code_ctrl, fwd[i], 0);
    A_FREE(fwd);
  }
skip_dump_ir:;
  return OptPassFinal(cctrl, res_sz, dbg_info, heap);
}
