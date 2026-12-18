.intel_syntax noprefix
.global Misc_Caller
.global Misc_ForceYield
.global Misc_BP
.extern ForceYield0
Misc_Caller:
  push rbp
  mov rbp,rsp
  test rcx,rcx
  js .L_fail
  mov rax,rbp
.L_loop:
  test rcx,rcx
  jz .L_fin
  test rax,rax 
  jz .L_fail
  mov rax,qword ptr [rax]
  dec rcx
  jmp .L_loop
.L_fin:
  test rax,rax
  jz .L_fail
  mov rax,qword ptr[rax+8]
  leave
  ret
.L_fail:
  mov rax,0
  leave
  ret
# Entered asynchronously via SetThreadContext: preserve RFLAGS, all GPRs,
# Win64 volatile XMM0..XMM5, 16-byte align RSP, and reserve the mandatory
# 32-byte Win64 shadow space before calling ForceYield0.
Misc_ForceYield:
  PUSHFQ
  PUSH RAX
  PUSH RBX
  PUSH RCX
  PUSH RDX
  PUSH RBP
  PUSH RSI
  PUSH RDI
  PUSH R8
  PUSH R9
  PUSH R10
  PUSH R11
  PUSH R12
  PUSH R13
  PUSH R14
  PUSH R15
  MOV RBP,RSP
  AND RSP,-16
  SUB RSP,0x50
  MOVSD QWORD PTR [RSP+0x48],XMM5
  MOVSD QWORD PTR [RSP+0x40],XMM4
  MOVSD QWORD PTR [RSP+0x38],XMM3
  MOVSD QWORD PTR [RSP+0x30],XMM2
  MOVSD QWORD PTR [RSP+0x28],XMM1
  MOVSD QWORD PTR [RSP+0x20],XMM0
  CALL ForceYield0
  MOVSD XMM5,QWORD PTR [RSP+0x48]
  MOVSD XMM4,QWORD PTR [RSP+0x40]
  MOVSD XMM3,QWORD PTR [RSP+0x38]
  MOVSD XMM2,QWORD PTR [RSP+0x30]
  MOVSD XMM1,QWORD PTR [RSP+0x28]
  MOVSD XMM0,QWORD PTR [RSP+0x20]
  MOV RSP,RBP
  POP R15
  POP R14
  POP R13
  POP R12
  POP R11
  POP R10
  POP R9
  POP R8
  POP RDI
  POP RSI
  POP RBP
  POP RDX
  POP RCX
  POP RBX
  POP RAX
  POPFQ
  ret
Misc_BP:
  mov rax,rbp
  ret
