/* This file is a part of MIR project.
   Copyright (C) 2018-2024 Vladimir Makarov <vmakarov.gcc@gmail.com>.
   A common include file for mir-x86_64.c and mir-gen-x86_64.c
*/

#include "mir.h"

#define HREG_EL(h) h##_HARD_REG
#define REP_SEP ,
enum {
  REP8 (HREG_EL, AX, CX, DX, BX, SP, BP, SI, DI),
  REP8 (HREG_EL, R8, R9, R10, R11, R12, R13, R14, R15),
  REP8 (HREG_EL, XMM0, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7),
  REP8 (HREG_EL, XMM8, XMM9, XMM10, XMM11, XMM12, XMM13, XMM14, XMM15),
  REP2 (HREG_EL, ST0, ST1),
};
#undef REP_SEP

static const char *const target_hard_reg_names[] = {
  "rax",   "rcx",   "rdx",   "rbx",   "rsp",   "rbp",  "rsi",  "rdi",  "r8",
  "r9",    "r10",   "r11",   "r12",   "r13",   "r14",  "r15",  "xmm0", "xmm1",
  "xmm2",  "xmm3",  "xmm4",  "xmm5",  "xmm6",  "xmm7", "xmm8", "xmm9", "xmm10",
  "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "st0",  "st1",
};

#define MAX_HARD_REG ST1_HARD_REG

/* Hard regs not used in machinized code, preferably call used ones. */
static const MIR_reg_t TEMP_INT_HARD_REG1 = R10_HARD_REG, TEMP_INT_HARD_REG2 = R11_HARD_REG;
#ifndef _WIN32
static const MIR_reg_t TEMP_FLOAT_HARD_REG1 = XMM8_HARD_REG, TEMP_FLOAT_HARD_REG2 = XMM9_HARD_REG;
static const MIR_reg_t TEMP_DOUBLE_HARD_REG1 = XMM8_HARD_REG, TEMP_DOUBLE_HARD_REG2 = XMM9_HARD_REG;
#else
static const MIR_reg_t TEMP_FLOAT_HARD_REG1 = XMM4_HARD_REG, TEMP_FLOAT_HARD_REG2 = XMM5_HARD_REG;
static const MIR_reg_t TEMP_DOUBLE_HARD_REG1 = XMM4_HARD_REG, TEMP_DOUBLE_HARD_REG2 = XMM5_HARD_REG;
#endif
static const MIR_reg_t TEMP_LDOUBLE_HARD_REG1 = MIR_NON_VAR;
static const MIR_reg_t TEMP_LDOUBLE_HARD_REG2 = MIR_NON_VAR;

/* AIWN: scratch regs reserved ONLY for functions containing an aiwn-mem*-small
   insn (see mir-gen.c).  They must differ from the reload/spill temps above:
   a spilled pointer operand is reloaded into R10/R11 right before the custom
   insn, so using those as the copy's data scratch would overwrite the pointer. */
static const MIR_reg_t AIWN_MEM_TMP_INT1 = R8_HARD_REG, AIWN_MEM_TMP_INT2 = R9_HARD_REG;
#ifndef _WIN32
static const MIR_reg_t AIWN_MEM_TMP_VEC = XMM10_HARD_REG; /* volatile on SysV */
#else
static const MIR_reg_t AIWN_MEM_TMP_VEC = XMM6_HARD_REG; /* callee-saved: prologue saves */
#endif
static inline int aiwn_mem_tmp_hard_reg_p (MIR_reg_t hard_reg) {
  return hard_reg == AIWN_MEM_TMP_INT1 || hard_reg == AIWN_MEM_TMP_INT2
         || hard_reg == AIWN_MEM_TMP_VEC;
}

/* AIWN: an explicit global func reg may take over one of the integer scratch
   regs; see mir-gen.c for the per-function selection. */
static inline int aiwn_tieable_temp_p (MIR_context_t ctx, MIR_reg_t hard_reg) {
  return hard_reg == _MIR_aiwn_temp_int_hard_reg (ctx, TRUE)
         || hard_reg == _MIR_aiwn_temp_int_hard_reg (ctx, FALSE);
}

/* AIWN: ordered replacement candidates for the two integer temps.  The first
   seven are call-used on both SysV and Win64, so the selected temps still need
   no prologue/epilogue save.  R12/R13 are the last-resort callee-saved pair
   (MIR saves them when used; see mir-gen.c).  Defaults stay first so a
   function without reg vars generates exactly the same code as before. */
static inline MIR_reg_t aiwn_temp_int_candidate (int n) {
  static const MIR_reg_t candidates[] = {
      TEMP_INT_HARD_REG1, TEMP_INT_HARD_REG2, R8_HARD_REG,  R9_HARD_REG,
      AX_HARD_REG,        CX_HARD_REG,        DX_HARD_REG,  R12_HARD_REG,
      R13_HARD_REG,
  };
  return (size_t) n < sizeof candidates / sizeof candidates[0] ? candidates[n] : MIR_NON_VAR;
}

static inline int target_hard_reg_type_ok_p (MIR_reg_t hard_reg, MIR_type_t type) {
  assert (hard_reg <= MAX_HARD_REG);
  /* For LD we need x87 stack regs and it is too complicated so no
     hard register allocation for LD: */
  if (type == MIR_T_LD) return FALSE;
  return MIR_int_type_p (type) ? hard_reg < XMM0_HARD_REG : hard_reg >= XMM0_HARD_REG;
}

/* AIWN: the two integer scratch regs are chosen per function (see
   _MIR_aiwn_setup_temp_int_hard_regs).  This predicate must therefore consult
   the context instead of hard-coding TEMP_INT_HARD_REG1/2, both so RA never
   allocates the selected temps and so an explicit `reg R10`/`reg R11` tie is
   possible when MIR has moved its temps elsewhere. */
static inline int target_fixed_hard_reg_p (MIR_context_t ctx, MIR_reg_t hard_reg) {
  assert (hard_reg <= MAX_HARD_REG);
  return (hard_reg == BP_HARD_REG || hard_reg == SP_HARD_REG
          || hard_reg == _MIR_aiwn_temp_int_hard_reg (ctx, TRUE)
          || hard_reg == _MIR_aiwn_temp_int_hard_reg (ctx, FALSE) || hard_reg == TEMP_FLOAT_HARD_REG1
          || hard_reg == TEMP_FLOAT_HARD_REG2 || hard_reg == TEMP_DOUBLE_HARD_REG1
          || hard_reg == TEMP_DOUBLE_HARD_REG2 || hard_reg == ST0_HARD_REG
          || hard_reg == ST1_HARD_REG
          || (_MIR_aiwn_mem_scratch_p (ctx) && aiwn_mem_tmp_hard_reg_p (hard_reg)));
}

static inline int target_locs_num (MIR_reg_t loc, MIR_type_t type) {
  return loc > MAX_HARD_REG && type == MIR_T_LD ? 2 : 1;
}
