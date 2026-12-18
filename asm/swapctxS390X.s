/* Linux-on-Z (s390x, 64-bit big-endian ELF ABI) context switch, frame helpers,
 * and C->HolyC call trampolines.
 *
 * s390x ELF ABI summary:
 *   - r2..r6: integer args 0..4 (note r6 is ALSO callee-saved)
 *   - r2: integer return value; f0: FP return value
 *   - r11: frame pointer (points to bottom of frame; [r11+0] = caller backchain)
 *   - r14: link/return address (saved at 112(caller_sp) by stmg r6,r15,48(sp))
 *   - r15: stack pointer with mandatory 160-byte outgoing register save area
 *   - r6..r13, f8..f15: callee-saved across function calls
 */

.text
.global AIWNIOS_getcontext
.global AIWNIOS_setcontext
.global AIWNIOS_makecontext
.global FFI_CALL_TOS_0
.global FFI_CALL_TOS_1
.global FFI_CALL_TOS_2
.global FFI_CALL_TOS_3
.global FFI_CALL_TOS_4
.global FFI_CALL_TOS_CUSTOM_BP
.global Misc_BP
.global Misc_Caller
.global TempleOS_Call
.global TempleOS_CallN
.global TempleOS_CallVaArgs

/* int64_t AIWNIOS_getcontext(void *ctx)
 * Context layout mirrors x86_64/riscv64 so [0]=pc, [1]=sp, [2]=fp:
 *   0: r14 (pc), 8: r15 (sp), 16: r11 (fp), 24..56: r6..r10,
 *   64..72: r12..r13, 80..136: f8..f15
 */
AIWNIOS_getcontext:
  stg   %r14, 0(%r2)
  stg   %r15, 8(%r2)
  stg   %r11, 16(%r2)
  stmg  %r6, %r10, 24(%r2)
  stmg  %r12, %r13, 64(%r2)
  std   %f8, 80(%r2)
  std   %f9, 88(%r2)
  std   %f10, 96(%r2)
  std   %f11, 104(%r2)
  std   %f12, 112(%r2)
  std   %f13, 120(%r2)
  std   %f14, 128(%r2)
  std   %f15, 136(%r2)
  lghi  %r2, 0
  br    %r14

/* void AIWNIOS_setcontext(void *ctx) */
AIWNIOS_setcontext:
  lg    %r14, 0(%r2)
  lg    %r15, 8(%r2)
  lg    %r11, 16(%r2)
  lmg   %r6, %r10, 24(%r2)
  lmg   %r12, %r13, 64(%r2)
  ld    %f8, 80(%r2)
  ld    %f9, 88(%r2)
  ld    %f10, 96(%r2)
  ld    %f11, 104(%r2)
  ld    %f12, 112(%r2)
  ld    %f13, 120(%r2)
  ld    %f14, 128(%r2)
  ld    %f15, 136(%r2)
  lghi  %r2, 1
  br    %r14

/* int64_t AIWNIOS_makecontext(void *ctx, void *fn, void *stack_top)
 * Reserve the mandatory 160-byte s390x outgoing register save area below
 * stack_top so the entry prologue can store r6..r15 at 48(%r15) safely.
 */
AIWNIOS_makecontext:
  stg   %r3, 0(%r2)
  aghi  %r4, -160
  nill  %r4, 0xfff0
  stg   %r4, 8(%r2)
  lghi  %r1, 0
  stg   %r1, 16(%r2)
  lghi  %r2, 0
  br    %r14

FFI_CALL_TOS_0:
  lgr   %r1, %r2
  lghi  %r2, 0
  br    %r1

FFI_CALL_TOS_1:
  lgr   %r1, %r2
  lgr   %r2, %r3
  br    %r1

FFI_CALL_TOS_2:
  lgr   %r1, %r2
  lgr   %r2, %r3
  lgr   %r3, %r4
  br    %r1

FFI_CALL_TOS_3:
  lgr   %r1, %r2
  lgr   %r2, %r3
  lgr   %r3, %r4
  lgr   %r4, %r5
  br    %r1

FFI_CALL_TOS_4:
  lgr   %r1, %r2
  lgr   %r2, %r3
  lgr   %r3, %r4
  lgr   %r4, %r5
  lgr   %r5, %r6
  br    %r1

/* int64_t FFI_CALL_TOS_CUSTOM_BP(uint64_t bp, void *fp, uint64_t ip) */
FFI_CALL_TOS_CUSTOM_BP:
  stmg  %r6, %r15, 48(%r15)
  lgr   %r0, %r15
  aghi  %r15, -160
  stg   %r0, 0(%r15)
  lgr   %r11, %r2
  lgr   %r1, %r3
  lgr   %r2, %r4
  basr  %r14, %r1
  lmg   %r6, %r15, 208(%r15)
  br    %r14

/* void *Misc_BP(void) */
Misc_BP:
  lgr   %r2, %r11
  br    %r14

/* void *Misc_Caller(int64_t depth)
 * Walk s390x ELF stack backchains: [sp+0] = caller_sp, [caller_sp+112] = saved r14.
 */
Misc_Caller:
  ltgr  %r1, %r2
  jl    .Lcaller_fail
  lgr   %r2, %r14
  lgr   %r3, %r15
.Lcaller_loop:
  ltgr  %r1, %r1
  jz    .Lcaller_done
  ltgr  %r3, %r3
  jz    .Lcaller_fail
  lg    %r4, 0(%r3)
  clgr  %r4, %r3
  jnh   .Lcaller_fail
  lg    %r2, 112(%r4)
  lgr   %r3, %r4
  aghi  %r1, -1
  j     .Lcaller_loop
.Lcaller_fail:
  lghi  %r2, 0
.Lcaller_done:
  br    %r14

TempleOS_Call:
  ltgr  %r1, %r2
  jz    .Lcall_null
  br    %r1
.Lcall_null:
  lghi  %r2, 0
  br    %r14

TempleOS_CallVaArgs:
  ltgr  %r1, %r2
  jz    .Lcall_null
  lgr   %r2, %r3
  lgr   %r3, %r4
  br    %r1

/* int64_t TempleOS_CallN(void (*fptr)(), int64_t argc, int64_t *argv) */
TempleOS_CallN:
  ltgr  %r1, %r2
  jz    .Lcall_null
  stmg  %r6, %r15, 48(%r15)
  lgr   %r0, %r15
  lgr   %r7, %r2
  lgr   %r8, %r3
  lgr   %r9, %r4
  lghi  %r1, 0
  cghi  %r8, 5
  jle   .Lcalln_alloc
  lgr   %r1, %r8
  aghi  %r1, -5
  sllg  %r1, %r1, 3
  aghi  %r1, 15
  nill  %r1, 0xfff0
.Lcalln_alloc:
  aghi  %r1, 160
  sgr   %r15, %r1
  stg   %r0, 0(%r15)
  lgr   %r11, %r15
  /* Copy stack arguments argv[5..argc-1] into 160(%r15)... */
  cghi  %r8, 5
  jle   .Lcalln_regs
  lghi  %r2, 5
.Lcalln_stk_loop:
  cgr   %r2, %r8
  jge   .Lcalln_regs
  lgr   %r3, %r2
  sllg  %r3, %r3, 3
  lg    %r4, 0(%r3,%r9)
  lgr   %r3, %r2
  aghi  %r3, -5
  sllg  %r3, %r3, 3
  stg   %r4, 160(%r3,%r15)
  aghi  %r2, 1
  j     .Lcalln_stk_loop
.Lcalln_regs:
  cghi  %r8, 1
  jl    .Lcalln_go
  lg    %r2, 0(%r9)
  cghi  %r8, 2
  jl    .Lcalln_go
  lg    %r3, 8(%r9)
  cghi  %r8, 3
  jl    .Lcalln_go
  lg    %r4, 16(%r9)
  cghi  %r8, 4
  jl    .Lcalln_go
  lg    %r5, 24(%r9)
  cghi  %r8, 5
  jl    .Lcalln_go
  lg    %r6, 32(%r9)
.Lcalln_go:
  basr  %r14, %r7
  lg    %r1, 0(%r11)
  lmg   %r6, %r15, 48(%r1)
  br    %r14
