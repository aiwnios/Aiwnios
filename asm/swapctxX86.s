.intel_syntax noprefix
.global AIWNIOS_getcontext
.global AIWNIOS_setcontext
.global AIWNIOS_makecontext

# Context layout (kept compatible with the old stack-ABI version so Src's
# CExcept storage still works):
#   0 rip, 1 rsp, 2 rbp, 3 r11, 4 r12, 5 r13, 6 r14, 7 r15,
#   8 rbx, 9..17 xmm6..xmm14, 19 xmm15, 20 r10, 21 rdi, 22 rsi
# Callee-saved RBX must be saved in slot 8: Cranelift keeps live values in RBX
# across AIWNIOS_SetJmp, so omitting it clobbers resumed frames after throw.
# The argument is now passed in RDI (SysV) instead of on the stack.

AIWNIOS_getcontext:
  mov rax,rdi
  mov rdx,qword ptr [rsp]
  mov qword ptr [rax+0*8],rdx
  lea rdx,[rsp+8]
  mov qword ptr [rax+1*8],rdx
  mov qword ptr [rax+2*8],rbp
  mov qword ptr [rax+3*8],r11
  mov qword ptr [rax+4*8],r12
  mov qword ptr [rax+5*8],r13
  mov qword ptr [rax+6*8],r14
  mov qword ptr [rax+7*8],r15
  mov qword ptr [rax+8*8],rbx
  movsd qword ptr [rax+9*8],xmm6
  movsd qword ptr [rax+10*8],xmm7
  movsd qword ptr [rax+11*8],xmm8
  movsd qword ptr [rax+12*8],xmm9
  movsd qword ptr [rax+13*8],xmm10
  movsd qword ptr [rax+14*8],xmm11
  movsd qword ptr [rax+15*8],xmm12
  movsd qword ptr [rax+16*8],xmm13
  movsd qword ptr [rax+17*8],xmm14
  movsd qword ptr [rax+19*8],xmm15
  mov qword ptr [rax+20*8],r10
  mov qword ptr [rax+21*8],rdi
  mov qword ptr [rax+22*8],rsi
  xor eax,eax
  ret

AIWNIOS_setcontext:
  mov rax,rdi
  mov rcx,qword ptr [rax+0*8]
  mov rsp,qword ptr [rax+1*8]
  mov rbp,qword ptr [rax+2*8]
  mov r11,qword ptr [rax+3*8]
  mov r12,qword ptr [rax+4*8]
  mov r13,qword ptr [rax+5*8]
  mov r14,qword ptr [rax+6*8]
  mov r15,qword ptr [rax+7*8]
  mov rbx,qword ptr [rax+8*8]
  movsd xmm6,qword ptr [rax+9*8]
  movsd xmm7,qword ptr [rax+10*8]
  movsd xmm8,qword ptr [rax+11*8]
  movsd xmm9,qword ptr [rax+12*8]
  movsd xmm10,qword ptr [rax+13*8]
  movsd xmm11,qword ptr [rax+14*8]
  movsd xmm12,qword ptr [rax+15*8]
  movsd xmm13,qword ptr [rax+16*8]
  movsd xmm14,qword ptr [rax+17*8]
  movsd xmm15,qword ptr [rax+19*8]
  mov r10,qword ptr [rax+20*8]
  mov rdi,qword ptr [rax+21*8]
  mov rsi,qword ptr [rax+22*8]
  mov rax,1
  jmp rcx

# Seed a fresh context as if its entry point had been reached by `call`:
# setcontext enters via `jmp` (no pushed return address), so leave 8 bytes for
# the return address and make the entry rsp 8 mod 16 like a normal callee.
# Generated frames are 0 mod 16 in the body, which is only correct at call
# sites when the entry parity matches a real call.  The caller passes the
# 16-aligned stack top; do NOT also adjust it at the call sites.
AIWNIOS_makecontext:
  mov qword ptr [rdi+0*8],rsi
  lea rdx,[rdx-8]
  mov qword ptr [rdi+1*8],rdx
  ret
