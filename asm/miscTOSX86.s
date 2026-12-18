# -*- mode:intel-assembly; indent-tabs-mode:t; tab-width:8; coding:utf-8 -*-
# vi: set noet ft=asm ts=8 sw=8 fenc=utf-8 :vi
.intel_syntax noprefix

# SysV x86_64 register-ABI implementations of naked HolyC builtins:
#   TempleOS_Call       (fptr)                        -> rdi
#   TempleOS_CallN      (fptr, argc, argv)            -> rdi, rsi, rdx
#   TempleOS_CallVaArgs (fptr, argc1, argv1, argc, argv) -> rdi, rsi, rdx, rcx, r8
#
# All callees use the SysV x86_64 integer ABI (rdi, rsi, rdx, rcx, r8, r9, then
# 16-byte-aligned stack slots).  Only caller-saved registers are clobbered;
# callee-saved rbx and r12-r15 are preserved untouched, and all argv loads are
# strictly bounded by argc.

.global TempleOS_CallN
.global TempleOS_Call
.global TempleOS_CallVaArgs

# I64 Call(fptr)
TempleOS_Call:
	push	rbp
	mov	rbp, rsp
	xor	eax, eax
	test	rdi, rdi
	jz	.Lcall_done
	mov	r10, rdi
	xor	edi, edi
	call	r10
.Lcall_done:
	leave
	ret

# I64 CallArgs(fptr, argc, argv)
TempleOS_CallN:
	push	rbp
	mov	rbp, rsp
	test	rdi, rdi
	jz	.Lcalln_null
	mov	r10, rdi		# r10 = fptr
	mov	r11, rsi		# r11 = argc
	mov	rax, rdx		# rax = argv
	cmp	r11, 6
	jle	.Lcalln_regs
	# Stack args argv[6..argc-1] at [rsp + (i-6)*8], rounded to 16B alignment.
	mov	rcx, r11
	sub	rcx, 6			# rcx = nstack (> 0)
	mov	r8, rcx
	add	r8, 1
	and	r8, -2
	shl	r8, 3
	sub	rsp, r8
	xor	r8d, r8d
.Lcalln_stk_loop:
	mov	r9, [rax + r8*8 + 48]
	mov	[rsp + r8*8], r9
	inc	r8
	cmp	r8, rcx
	jl	.Lcalln_stk_loop
.Lcalln_regs:
	# Load up to 6 register arguments strictly bounded by argc.
	xor	edi, edi
	cmp	r11, 1
	jl	.Lcalln_go
	mov	rdi, [rax + 0]
	cmp	r11, 2
	jl	.Lcalln_go
	mov	rsi, [rax + 8]
	cmp	r11, 3
	jl	.Lcalln_go
	mov	rdx, [rax + 16]
	cmp	r11, 4
	jl	.Lcalln_go
	mov	rcx, [rax + 24]
	cmp	r11, 5
	jl	.Lcalln_go
	mov	r8, [rax + 32]
	cmp	r11, 6
	jl	.Lcalln_go
	mov	r9, [rax + 40]
.Lcalln_go:
	xor	eax, eax
	call	r10
	leave
	ret
.Lcalln_null:
	xor	eax, eax
	leave
	ret

# I64 CallVaArgs(fptr, argc1, argv1, argc, argv)
# Propagates (argv[0..argc-1], argc1, argv1) to variadic HolyC target fptr.
TempleOS_CallVaArgs:
	push	rbp
	mov	rbp, rsp
	test	rdi, rdi
	jz	.Lva_null
	test	rcx, rcx
	jns	.Lva_nonneg
	xor	ecx, ecx
.Lva_nonneg:
	# Allocate 16B-aligned temporary arg vector of length (argc + 2).
	lea	r10, [rcx + 2]		# total = argc + 2
	lea	r11, [r10 + 1]
	and	r11, -2
	shl	r11, 3
	sub	rsp, r11
	xor	r9d, r9d
.Lva_copy:
	cmp	r9, rcx
	jge	.Lva_tail
	mov	rax, [r8 + r9*8]
	mov	[rsp + r9*8], rax
	inc	r9
	jmp	.Lva_copy
.Lva_tail:
	mov	[rsp + rcx*8], rsi	# argc1
	mov	[rsp + rcx*8 + 8], rdx	# argv1
	mov	rsi, r10		# total_argc
	mov	rdx, rsp		# total_argv
	call	TempleOS_CallN
	leave
	ret
.Lva_null:
	xor	eax, eax
	leave
	ret
