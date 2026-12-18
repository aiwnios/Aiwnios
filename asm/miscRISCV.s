.text
.global TempleOS_CallN
.global TempleOS_Call
.global Btc
.global LBtc
.global Misc_Caller
.global Bt
.global Bts
.global Btr
.global LBtr
.global LBts
.global Misc_BP
.global TempleOS_CallVaArgs
# I dont know the psudeo ops,sorry profressionals
Btc:
  srli t0,a1,3 # divide by 8 bits
  add t0,t0,a0
  andi t1,a1,0x7
  li t2,1
  sll t1,t2,t1
  lb t2,(t0)
  and a0,t2,t1
  xor t2,t2,t1
  sb t2,(t0)
  snez a0,a0
  jalr zero,ra

LBtc:
#move the pointer down to align to 4 bytes,or else BUS ERROR
  andi t0,a0,3 #off=%4
  andi a0,a0,~3 #align a0 to 4
  slli t0,t0,3 #off=off*8
  add a1,t0,a1 #bit+=off

  srli t0,a1,5 # divide by 32 bits
  slli t0,t0,2 #*4(bytes)
  
  add t0,t0,a0
  andi t1,a1,0x1f
  addi t2,zero,1
  sll t1,t2,t1
  amoxor.w t2,t1,(t0)
  and a0,t2,t1
  snez a0,a0
  jalr zero,ra

Misc_Caller:
  # frames are laid out as [fp] = previous fp, [fp+8] = return address.
  addi sp,sp,-16
  sd fp,(sp)
  sd ra,8(sp)
  mv fp,sp
  blt a0,zero,.L_fail
  mv t1,a0
  li a0,0
  mv t2,fp
.L_loop:
  beq t2,zero,.L_fail
  ld a0,8(t2)
  beq zero,t1,.L_fin2
.L_fin:
  addi t1,t1,-1
  ld t3,(t2)
  # Frames grow downwards: stop with 0 if next_fp <= cur_fp (unsigned).
  bgeu t2,t3,.L_fail
  mv t2,t3
  j .L_loop
.L_fin2:
  ld fp,(sp)
  addi sp,sp,16
  jalr zero,ra
.L_fail:
  li a0,0
  j .L_fin2


Bt:
  # Read-only bit test: use plain lbu instead of unpaired lr.w reservation.
  srli t0,a1,3 # divide by 8 bits
  add t0,t0,a0
  andi t1,a1,0x7
  li t2,1
  sll t1,t2,t1
  lbu t2,(t0)
  and a0,t2,t1
  snez a0,a0
  jalr zero,ra

Bts:
  srli t0,a1,3 # divide by 8 bits
  add t0,t0,a0
  andi t1,a1,0x7
  li t2,1
  sll t1,t2,t1
  lb t2,(t0)
  and a0,t2,t1
  or t2,t2,t1
  sb t2,(t0)
  snez a0,a0
  jalr zero,ra

LBts:
#move the pointer down to align to 4 bytes,or else BUS ERROR
  andi t0,a0,3 #off=%4
  andi a0,a0,~3 #align a0 to 4
  slli t0,t0,3 #off=off*8
  add a1,t0,a1 #bit+=off

  srli t0,a1,5 # divide by 32 bits
  slli t0,t0,2 #*4(bytes)
  
  add t0,t0,a0
  andi t1,a1,0x1f
  li t2,1
  sll t1,t2,t1
  amoor.w t2,t1,(t0)
  and a0,t2,t1
  snez a0,a0
  jalr zero,ra

Btr:
  srli t0,a1,3 # divide by 8 bits
  add t0,t0,a0
  andi t1,a1,0x7
  li t2,1
  sll t1,t2,t1
  lb t2,(t0)
  and a0,t2,t1
  not t4,t1
  and t2,t2,t4
  sb t2,(t0)
  snez a0,a0
  jalr zero,ra

LBtr:
#move the pointer down to align to 4 bytes,or else BUS ERROR
  andi t0,a0,3 #off=%4
  andi a0,a0,~3 #align a0 to 4
  slli t0,t0,3 #off=off*8
  add a1,t0,a1 #bit+=off

  srli t0,a1,5 # divide by 32 bits
  slli t0,t0,2 #*4(bytes)
  
  add t0,t0,a0
  andi t1,a1,0x1f
  li t2,1
  sll t1,t2,t1
  not t4,t1
  amoand.w t2,t4,(t0)
  and a0,t2,t1
  snez a0,a0
  jalr zero,ra

TempleOS_Call:
  beq a0,zero,.Lcall_null
  mv t0,a0
  li a0,0
  jr t0
.Lcall_null:
  li a0,0
  ret

# I64 CallArgs(fptr, argc, argv) -> a0=fptr, a1=argc, a2=argv
# LP64D ABI: a0..a7 carry argv[0..7], argv[8..] live on a 16B-aligned stack.
# Strictly bounds loads by argc and restores ra/fp before releasing sp.
TempleOS_CallN:
  addi sp,sp,-16
  sd fp,(sp)
  sd ra,8(sp)
  mv fp,sp
  beq a0,zero,.Lcalln_null
  mv t0,a0              # t0 = fptr
  mv t1,a1              # t1 = argc
  mv t2,a2              # t2 = argv
  li t3,8
  ble t1,t3,.Lcalln_regs
  # Copy argv[8..argc-1] to [sp + (i-8)*8], keeping sp 16-byte aligned.
  addi t3,t1,-8         # t3 = nstack (> 0)
  addi t4,t3,1
  andi t4,t4,-2         # round up to even slot count (16B alignment)
  slli t4,t4,3
  sub sp,sp,t4
  addi t4,t2,64         # t4 = &argv[8]
  li t5,0               # t5 = idx
.Lcalln_stk_loop:
  slli t6,t5,3
  add a3,t4,t6
  ld a4,(a3)
  add a3,sp,t6
  sd a4,(a3)
  addi t5,t5,1
  blt t5,t3,.Lcalln_stk_loop
.Lcalln_regs:
  # Load register arguments strictly bounded by argc.
  li a0,0
  li t3,1
  blt t1,t3,.Lcalln_go
  ld a0,0*8(t2)
  li t3,2
  blt t1,t3,.Lcalln_go
  ld a1,1*8(t2)
  li t3,3
  blt t1,t3,.Lcalln_go
  ld a2,2*8(t2)
  li t3,4
  blt t1,t3,.Lcalln_go
  ld a3,3*8(t2)
  li t3,5
  blt t1,t3,.Lcalln_go
  ld a4,4*8(t2)
  li t3,6
  blt t1,t3,.Lcalln_go
  ld a5,5*8(t2)
  li t3,7
  blt t1,t3,.Lcalln_go
  ld a6,6*8(t2)
  li t3,8
  blt t1,t3,.Lcalln_go
  ld a7,7*8(t2)
.Lcalln_go:
  jalr ra,t0
  mv sp,fp
  ld ra,8(sp)
  ld fp,(sp)
  addi sp,sp,16
  ret
.Lcalln_null:
  li a0,0
  mv sp,fp
  ld ra,8(sp)
  ld fp,(sp)
  addi sp,sp,16
  ret

# I64 CallVaArgs(fptr, argc1, argv1, argc, argv)
# Propagates (argv[0..argc-1], argc1, argv1) via TempleOS_CallN.
TempleOS_CallVaArgs:
  addi sp,sp,-16
  sd fp,(sp)
  sd ra,8(sp)
  mv fp,sp
  beq a0,zero,.Lva_null
  bge a3,zero,.Lva_nonneg
  li a3,0
.Lva_nonneg:
  addi t0,a3,2          # total = argc + 2
  addi t1,t0,1
  andi t1,t1,-2         # 16B alignment
  slli t1,t1,3
  sub sp,sp,t1
  li t2,0
.Lva_copy:
  bge t2,a3,.Lva_tail
  slli t3,t2,3
  add t4,a4,t3
  ld t5,(t4)
  add t4,sp,t3
  sd t5,(t4)
  addi t2,t2,1
  j .Lva_copy
.Lva_tail:
  slli t3,a3,3
  add t4,sp,t3
  sd a1,0(t4)           # argc1
  sd a2,8(t4)           # argv1
  mv a1,t0              # total_argc
  mv a2,sp              # total_argv
  call TempleOS_CallN
  mv sp,fp
  ld ra,8(sp)
  ld fp,(sp)
  addi sp,sp,16
  ret
.Lva_null:
  li a0,0
  mv sp,fp
  ld ra,8(sp)
  ld fp,(sp)
  addi sp,sp,16
  ret
Misc_BP:
  mv a0,s0
  ret
