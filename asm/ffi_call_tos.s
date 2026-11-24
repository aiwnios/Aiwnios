.intel_syntax noprefix

# C -> HolyC call helpers for the register (SysV) ABI.
# FFI_CALL_TOS_N(void *fptr, a0, a1, ...) tail-calls fptr with the arguments
# placed in the standard integer argument registers.  All HolyC values are i64.

.global FFI_CALL_TOS_0
.global FFI_CALL_TOS_1
.global FFI_CALL_TOS_2
.global FFI_CALL_TOS_3
.global FFI_CALL_TOS_4
.global FFI_CALL_TOS_CUSTOM_BP

FFI_CALL_TOS_0:
  mov r11, rdi
  xor edi, edi
  jmp r11

FFI_CALL_TOS_1:
  mov r11, rdi
  mov rdi, rsi
  jmp r11

FFI_CALL_TOS_2:
  mov r11, rdi
  mov rdi, rsi
  mov rsi, rdx
  jmp r11

FFI_CALL_TOS_3:
  mov r11, rdi
  mov rdi, rsi
  mov rsi, rdx
  mov rdx, rcx
  jmp r11

FFI_CALL_TOS_4:
  mov r11, rdi
  mov rdi, rsi
  mov rsi, rdx
  mov rdx, rcx
  mov rcx, r8
  jmp r11

# Used by the profiler to run a callback with a fabricated RBP for unwinding.
# C signature: (uint64_t bp, void *fp, uint64_t ip) -- rdi, rsi, rdx.
# The old x86 backend gave HolyC functions a stack argument (callback read it
# at [rbp+0x10] and returned with `ret $8`); Cranelift uses the SysV register
# ABI instead.  Bridge the two: install the fabricated bp for Caller()'s
# unwinder, pass ip in rdi as the callback's first argument, and keep three
# pushes so the stack stays 16-byte aligned at the call.  The matching pops
# make the plain `ret` from Cranelift-compiled code return to our caller.
FFI_CALL_TOS_CUSTOM_BP:
	push	rbp
	push	rbx
	push	rdx
	mov	r11,rsi
	mov	rbp,rdi
	mov	rdi,rdx
	call	r11
	pop	rdx
	pop	rbx
	pop	rbp
	ret
