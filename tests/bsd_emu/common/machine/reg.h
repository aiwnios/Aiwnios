#pragma once
/* AIWN: minimal amd64 struct reg/fpreg for BSD compile-emulation only. */
struct reg {
  unsigned long r_rip, r_rsp, r_rbp, r_rax, r_rbx, r_rcx, r_rdx;
  unsigned long r_rsi, r_rdi, r_r8, r_r9, r_r10, r_r11, r_r12, r_r13;
  unsigned long r_r14, r_r15, r_flags, r_cs, r_fs, r_gs;
};
struct fpreg {
  unsigned char pad[512];
};
