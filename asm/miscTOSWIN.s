 .intel_syntax noprefix

# Win64 (Microsoft x64) versions of the naked HolyC builtins Call/CallArgs.
#
# These are registered with PrsAddSymbolNaked in c/main.c, so Cranelift calls
# them with the native Win64 integer-argument convention:
#   TempleOS_Call  (fptr)              -> RCX=fptr
#   TempleOS_CallN (fptr, argc, argv)  -> RCX=fptr, RDX=argc, R8=argv
#
# The function pointer they invoke is itself Cranelift-compiled HolyC code,
# which also expects the native Win64 ABI: first four i64 args in RCX/RDX/R8/R9,
# remaining args on the stack after a 32-byte shadow area, RSP 16-byte aligned
# at the call, and the result in RAX.  Only volatile GPRs (RAX, RCX, RDX, R8,
# R9, R10, R11) are used; RBX, RSI, RDI, R12-R15 and XMM6-XMM15 are untouched,
# and RBP is saved/restored around each frame.

 .global TempleOS_Call
 .global TempleOS_CallN

# I64 Call(fptr)
#
# fptr arrives in RCX.  Call it with a proper Win64 frame (shadow space) and
# return its RAX untouched.  A null pointer returns 0, matching the old code.
TempleOS_Call:
  push rbp
  mov rbp, rsp
  sub rsp, 0x20            # 32-byte shadow space, keeps RSP 16-byte aligned
  xor eax, eax
  test rcx, rcx
  jz 1f
  call rcx                 # fptr expects its args in the current registers
1:
  leave
  ret

# I64 CallArgs(fptr, argc, argv)
#
# RCX=fptr, RDX=argc, R8=argv.  Dispatch argv[0 .. argc-1] to fptr using the
# Win64 ABI: argv[0..3] go in RCX/RDX/R8/R9, argv[4..] go on the stack in order
# (argv[4] at the lowest stack slot, i.e. [rsp+0x20] relative to the call),
# after a 32-byte shadow area.  R10 holds fptr and R11 holds argc; RAX is the
# argv base.  The stack is released with `leave`.
TempleOS_CallN:
  push rbp
  mov rbp, rsp
  xor eax, eax
  test rcx, rcx
  jz 1b
  mov r10, rcx             # r10 = fptr (RCX is reused for argv[0])
  mov r11, rdx             # r11 = argc
  mov rax, r8              # rax = argv
  # Allocate 32 bytes of shadow space plus room for argv[4..argc-1], rounded
  # up so RSP stays 16-byte aligned at the call.  R9 is scratch here.
  mov r9d, 32
  cmp r11, 4
  jbe 2f
  lea r9d, [r11d-4]        # number of stack-passed args
  add r9d, 1
  and r9d, -2              # round up to an even count (8-byte slots -> 16)
  shl r9d, 3               # * 8 bytes
  add r9d, 32              # + shadow space
2:
  sub rsp, r9              # r9 is a multiple of 16, so alignment is preserved
  # Copy argv[4..argc-1] to the stack: argv[i] at [rsp + i*8], so argv[4]
  # lands in the first stack-argument slot at [rsp+0x20].  R9 is the index.
  cmp r11, 4
  jbe 3f
  mov r9d, 4
4:
  cmp r11, r9
  jbe 3f
  mov rcx, [rax+r9*8]      # scratch copy of argv[i]
  mov [rsp+r9*8], rcx
  inc r9
  jmp 4b
  # Load the first four args into the integer argument registers, guarding
  # against reading past argv when argc < 4.
3:
  cmp r11, 1
  jb 5f
  mov rcx, [rax+0]         # argv[0] -> arg0
  cmp r11, 2
  jb 5f
  mov rdx, [rax+8]         # argv[1] -> arg1
  cmp r11, 3
  jb 5f
  mov r8, [rax+16]         # argv[2] -> arg2
  cmp r11, 4
  jb 5f
  mov r9, [rax+24]         # argv[3] -> arg3
5:
  call r10                 # fptr; result returned in RAX
  leave                    # drop shadow space + stack args, restore RBP
  ret
