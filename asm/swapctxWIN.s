.intel_syntax noprefix
.global AIWNIOS_getcontext
.global AIWNIOS_setcontext
.global AIWNIOS_makecontext

# Context layout (same as swapctxX86.s so Src's CExcept storage stays
# compatible):
#   0 rip, 1 rsp, 2 rbp, 3 r11, 4 r12, 5 r13, 6 r14, 7 r15,
#   8 rbx, 9..17 xmm6..xmm14, 19 xmm15, 20 r10, 21 rdi, 22 rsi
# Callee-saved RBX must be saved in slot 8: Cranelift keeps live values in RBX
# across AIWNIOS_SetJmp, so omitting it clobbers resumed frames after throw.
#
# Win64 passes the single context pointer in RCX (not on the stack as the old
# pre-Cranelift backend assumed).  The saved RIP is the return address and the
# saved RSP points just past it, so getcontext returns 0 normally and
# setcontext jumps to the saved RIP with result 1.

AIWNIOS_getcontext:
  mov rax,rcx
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
  mov rax,rcx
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

# void AIWNIOS_makecontext(void *ctx, void *rip, void *rsp)
# Win64 args: RCX=ctx, RDX=rip, R8=rsp (already correct in the old file).
# As on SysV: setcontext enters via `jmp`, so reserve the 8 bytes a real
# `call` would have pushed.  Generated frames are 0 mod 16 in the body and
# expect callee entry rsp 8 mod 16.  The caller passes the 16-aligned top.
AIWNIOS_makecontext:
  mov qword ptr [rcx+0*8],rdx
  lea r8,[r8-8]
  mov qword ptr [rcx+1*8],r8
  ret
