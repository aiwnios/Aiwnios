 .intel_syntax noprefix

# C -> HolyC call helpers for the native Win64 (Microsoft x64) ABI.
#
# All HolyC values are i64, so every argument uses the integer argument
# registers.  On Win64 the first four integer args live in RCX, RDX, R8, R9
# (fifth and later args on the stack), the return value comes back in RAX,
# and the caller must reserve 32 bytes of home/shadow space plus keep RSP
# 16-byte aligned at the call instruction.  RSI, RDI, RBX and R12-R15 (and
# XMM6-XMM15) are nonvolatile, so this code never touches them.
#
# C prototype: FFI_CALL_TOS_N(fptr, a0, a1, ...)
#   incoming:  RCX=fptr, RDX=a0, R8=a1, R9=a2, [rbp+0x30]=a3
#   target:    RCX=a0, RDX=a1, R8=a2, R9=a3
#
# A real `push rbp; mov rbp,rsp` frame is kept in every entry point so the
# Caller() unwinder can walk back through the shim, and R11 (volatile) is the
# only scratch register used for the function pointer.

 .global FFI_CALL_TOS_0
 .global FFI_CALL_TOS_1
 .global FFI_CALL_TOS_2
 .global FFI_CALL_TOS_3
 .global FFI_CALL_TOS_4
 .global FFI_CALL_TOS_CUSTOM_BP

# int64_t FFI_CALL_TOS_0(void *fptr) -- target takes no arguments.
FFI_CALL_TOS_0:
  push rbp
  mov rbp, rsp
  sub rsp, 0x20            # 32-byte shadow space, RSP stays 16-byte aligned
  call rcx                 # fptr is already the first integer arg register
  leave
  ret

# int64_t FFI_CALL_TOS_1(void *fptr, int64_t a0)
FFI_CALL_TOS_1:
  push rbp
  mov rbp, rsp
  sub rsp, 0x20
  mov r11, rcx             # save fptr (RCX is volatile)
  mov rcx, rdx             # a0 -> target arg0
  call r11
  leave
  ret

# int64_t FFI_CALL_TOS_2(void *fptr, int64_t a0, int64_t a1)
FFI_CALL_TOS_2:
  push rbp
  mov rbp, rsp
  sub rsp, 0x20
  mov r11, rcx
  mov rcx, rdx             # a0 -> target arg0
  mov rdx, r8              # a1 -> target arg1
  call r11
  leave
  ret

# int64_t FFI_CALL_TOS_3(void *fptr, int64_t a0, int64_t a1, int64_t a2)
FFI_CALL_TOS_3:
  push rbp
  mov rbp, rsp
  sub rsp, 0x20
  mov r11, rcx
  mov rcx, rdx             # a0 -> target arg0
  mov rdx, r8              # a1 -> target arg1
  mov r8, r9               # a2 -> target arg2
  call r11
  leave
  ret

# int64_t FFI_CALL_TOS_4(void *fptr, int64_t a0, int64_t a1,
#                        int64_t a2, int64_t a3)
#
# Win64 stack layout on entry (before our prologue):
#   [rsp]       return address
#   [rsp+0x08]  RCX home   [rsp+0x10]  RDX home
#   [rsp+0x18]  R8 home    [rsp+0x20]  R9 home
#   [rsp+0x28]  a3         <- fifth integer argument
# After `push rbp; mov rbp,rsp` that fifth arg is at [rbp+0x30].
FFI_CALL_TOS_4:
  push rbp
  mov rbp, rsp
  sub rsp, 0x20
  mov r11, rcx
  mov rcx, rdx             # a0 -> target arg0
  mov rdx, r8              # a1 -> target arg1
  mov r8, r9               # a2 -> target arg2
  mov r9, qword ptr [rbp+0x30] # a3 -> target arg3
  call r11
  leave
  ret

# Used by the profiler to run a callback with a fabricated RBP for unwinding.
# C signature: (uint64_t bp, void *fp, uint64_t ip) -- RCX, RDX, R8.
# Install the fabricated bp into RBP for Caller(), pass ip as the callback's
# first integer argument in RCX, reserve shadow space, and restore the real
# RBP on return.
FFI_CALL_TOS_CUSTOM_BP:
  push rbp                 # save caller's RBP (also aligns RSP to 16 bytes)
  mov r11, rdx             # r11 = fp (RDX is clobbered by the arg shift)
  mov rbp, rcx             # install fabricated bp for the unwinder
  mov rcx, r8              # ip -> target arg0
  sub rsp, 0x20            # 32-byte shadow space, RSP stays 16-byte aligned
  call r11
  add rsp, 0x20
  pop rbp                  # restore caller's RBP
  ret
