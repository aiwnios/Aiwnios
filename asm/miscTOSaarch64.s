.text
.global TempleOS_CallN
.global TempleOS_Call
.global TempleOS_CallVaArgs
.global _TempleOS_CallVaArgs
.global _TempleOS_Call
.global _TempleOS_CallN

# AAPCS64 naked HolyC builtins:
#   TempleOS_Call       (fptr)                             -> x0
#   TempleOS_CallN      (fptr, argc, argv)                 -> x0, x1, x2
#   TempleOS_CallVaArgs (fptr, argc1, argv1, argc, argv)   -> x0..x4
#
# All argv loads are strictly bounded by argc (zero OOB reads), sp stays
# 16-byte aligned at every call, and mov sp, x29 restores exact stack space
# regardless of argc.

_TempleOS_Call:
TempleOS_Call:
  stp x29, x30, [sp, -16]!
  mov x29, sp
  cbz x0, .Lcall_done
  mov x9, x0
  mov x0, 0
  blr x9
.Lcall_done:
  mov sp, x29
  ldp x29, x30, [sp], 16
  ret

_TempleOS_CallN:
TempleOS_CallN:
  stp x29, x30, [sp, -16]!
  mov x29, sp
  cbz x0, .Lcalln_null
  mov x9, x0            // x9 = fptr
  mov x10, x1           // x10 = argc
  mov x11, x2           // x11 = argv
  cmp x10, 8
  ble .Lcalln_regs
  // Copy stack arguments argv[8..argc-1] onto 16B-aligned [sp + (i-8)*8].
  sub x12, x10, 8       // x12 = nstack (> 0)
  add x13, x12, 1
  and x13, x13, #-2     // round up to even slot count for 16B alignment
  sub sp, sp, x13, lsl #3
  add x14, x11, #64     // &argv[8]
  mov x15, 0
.Lcalln_stk_loop:
  ldr x16, [x14, x15, lsl #3]
  str x16, [sp, x15, lsl #3]
  add x15, x15, 1
  cmp x15, x12
  blt .Lcalln_stk_loop
.Lcalln_regs:
  // Load up to 8 register args strictly bounded by argc.
  mov x0, 0
  cmp x10, 1
  blt .Lcalln_go
  ldr x0, [x11, 0*8]
  cmp x10, 2
  blt .Lcalln_go
  ldr x1, [x11, 1*8]
  cmp x10, 3
  blt .Lcalln_go
  ldr x2, [x11, 2*8]
  cmp x10, 4
  blt .Lcalln_go
  ldr x3, [x11, 3*8]
  cmp x10, 5
  blt .Lcalln_go
  ldr x4, [x11, 4*8]
  cmp x10, 6
  blt .Lcalln_go
  ldr x5, [x11, 5*8]
  cmp x10, 7
  blt .Lcalln_go
  ldr x6, [x11, 6*8]
  cmp x10, 8
  blt .Lcalln_go
  ldr x7, [x11, 7*8]
.Lcalln_go:
  blr x9
  mov sp, x29
  ldp x29, x30, [sp], 16
  ret
.Lcalln_null:
  mov x0, 0
  mov sp, x29
  ldp x29, x30, [sp], 16
  ret

TempleOS_CallVaArgs:
_TempleOS_CallVaArgs:
  stp x29, x30, [sp, -16]!
  mov x29, sp
  cbz x0, .Lva_null
  cmp x3, 0
  csel x3, xzr, x3, lt  // clamp negative argc to 0
  add x9, x3, 2         // total = argc + 2
  add x10, x9, 1
  and x10, x10, #-2     // 16B alignment
  sub sp, sp, x10, lsl #3
  mov x11, 0
.Lva_copy:
  cmp x11, x3
  bge .Lva_tail
  ldr x12, [x4, x11, lsl #3]
  str x12, [sp, x11, lsl #3]
  add x11, x11, 1
  b .Lva_copy
.Lva_tail:
  str x1, [sp, x3, lsl #3]
  add x12, x3, 1
  str x2, [sp, x12, lsl #3]
  mov x1, x9
  mov x2, sp
  bl TempleOS_CallN
  mov sp, x29
  ldp x29, x30, [sp], 16
  ret
.Lva_null:
  mov x0, 0
  mov sp, x29
  ldp x29, x30, [sp], 16
  ret
