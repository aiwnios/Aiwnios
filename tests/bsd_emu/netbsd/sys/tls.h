#pragma once
/* AIWN: minimal NetBSD struct tls_tcb for compile-emulation only. */
struct tls_tcb {
  void *tcb_self;
  unsigned char pad[256];
};
