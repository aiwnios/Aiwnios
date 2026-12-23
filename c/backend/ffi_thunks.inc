// FFI dispatch and target-specific C-import call thunks.
#if AIWN_ARCH_E2K
#  include "e2k_runtime.h"
#  include "e2k_bridge.h"
#endif

/* Process-global O(1) registry of all non-naked FFI thunk addresses emitted by
 * CL_MakeFFIThunk() / AiwnE2kBindImport().  FFI thunks read ALL incoming
 * arguments from integer GPRs and pack them into int64_t args[] for STK_*
 * wrappers, whereas AIR passes F64 arguments to HolyC/naked functions in FPRs
 * (XMM/d/fa/f).  Tracking thunk addresses directly replaces any brittle
 * symbol-name allowlist across both JIT and AOT calls. */
typedef struct CLFfiThunkTable {
  struct CLFfiThunkTable *retired_next;
  size_t mask;
  uint64_t addrs[];
} CLFfiThunkTable;

static atomic_flag cl_ffi_thunk_lock = ATOMIC_FLAG_INIT;
static _Atomic(CLFfiThunkTable *) cl_ffi_thunk_table = NULL;
static CLFfiThunkTable *cl_ffi_thunk_retired = NULL;
static size_t cl_ffi_thunk_used = 0;

static inline size_t cl_ffi_thunk_hash(uint64_t addr) {
  addr ^= addr >> 33;
  addr *= 0xff51afd7ed558ccdULL;
  addr ^= addr >> 33;
  addr *= 0xc4ceb9fe1a85ec53ULL;
  return (size_t)(addr ^ (addr >> 33));
}

static CLFfiThunkTable *cl_ffi_thunk_alloc_table(size_t cap) {
  CLFfiThunkTable *t = (CLFfiThunkTable *)calloc(
      1, sizeof(CLFfiThunkTable) + cap * sizeof(uint64_t));
  if (t)
    t->mask = cap - 1;
  return t;
}

static void cl_ffi_thunk_grow_locked(CLFfiThunkTable *old, size_t new_cap) {
  CLFfiThunkTable *nt = cl_ffi_thunk_alloc_table(new_cap);
  if (!nt)
    return;
  size_t mask = nt->mask;
  if (old) {
    size_t old_cap = old->mask + 1;
    for (size_t i = 0; i < old_cap; i++) {
      uint64_t a = old->addrs[i];
      if (!a)
        continue;
      size_t idx = cl_ffi_thunk_hash(a) & mask;
      while (nt->addrs[idx])
        idx = (idx + 1) & mask;
      nt->addrs[idx] = a;
    }
    /* Keep retired snapshots reachable (no reader UAF, LSan-clean). */
    old->retired_next = cl_ffi_thunk_retired;
    cl_ffi_thunk_retired = old;
  }
  atomic_store_explicit(&cl_ffi_thunk_table, nt, memory_order_release);
}

void CL_RegisterFFIThunk(void *addr) {
  uint64_t a = (uint64_t)(uintptr_t)addr;
  if (!a)
    return;
  while (atomic_flag_test_and_set_explicit(&cl_ffi_thunk_lock,
                                           memory_order_acquire)) {
    PAUSE;
  }
  CLFfiThunkTable *tbl =
      atomic_load_explicit(&cl_ffi_thunk_table, memory_order_relaxed);
  if (!tbl) {
    cl_ffi_thunk_grow_locked(NULL, 512);
    tbl = atomic_load_explicit(&cl_ffi_thunk_table, memory_order_relaxed);
  } else if (cl_ffi_thunk_used * 2 >= tbl->mask + 1) {
    cl_ffi_thunk_grow_locked(tbl, (tbl->mask + 1) * 2);
    tbl = atomic_load_explicit(&cl_ffi_thunk_table, memory_order_relaxed);
  }
  if (tbl && cl_ffi_thunk_used + 1 < tbl->mask + 1) {
    size_t mask = tbl->mask;
    size_t idx = cl_ffi_thunk_hash(a) & mask;
    while (tbl->addrs[idx] && tbl->addrs[idx] != a)
      idx = (idx + 1) & mask;
    if (!tbl->addrs[idx]) {
      __atomic_store_n(&tbl->addrs[idx], a, __ATOMIC_RELEASE);
      cl_ffi_thunk_used++;
    }
  }
  atomic_flag_clear_explicit(&cl_ffi_thunk_lock, memory_order_release);
}

int64_t CL_IsFFIThunk(uint64_t addr) {
  if (!addr)
    return 0;
  const CLFfiThunkTable *tbl =
      atomic_load_explicit(&cl_ffi_thunk_table, memory_order_acquire);
  if (!tbl)
    return 0;
  size_t mask = tbl->mask;
  size_t idx = cl_ffi_thunk_hash(addr) & mask;
  for (;;) {
    uint64_t v = __atomic_load_n(&tbl->addrs[idx], __ATOMIC_ACQUIRE);
    if (v == addr)
      return 1;
    if (!v)
      return 0;
    idx = (idx + 1) & mask;
  }
}

int64_t CL_FFI_Dispatch(void *fptr, int64_t nargs, int64_t *args) {
  (void)nargs;
  if (!fptr)
    return 0;
  return ((int64_t (*)(int64_t *))fptr)(args);
}

void *CL_Addr_FFIDispatch(void) {
  return (void *)&CL_FFI_Dispatch;
}
void *CL_DoNothingAddr(void) {
#if AIWN_ARCH_E2K
  return (void *)air_e2k_guest_zero;
#else
  return (void *)&DoNothing;
#endif
}

// ---- C-import thunk: hand-emitted x86-64 stub -------------------------------
//
// PrsAddSymbol binds each C import to a callable address using the HolyC
// register ABI: up to six i64 args in rdi,rsi,rdx,rcx,r8,r9 and an i64 result
// in rax.  The stub stores those registers into an int64_t[] and calls
// CL_FFI_Dispatch(fptr, nargs, args), which invokes the STK_* wrapper.  Emitted
// directly as ~90 bytes of machine code in C so per-import thunks stay cheap.
//
// The two-frame rbp chain is deliberate: Caller()/__CallerBP() in Src/KDbg.HC
// walk it, and AOT import slots are patched with this address, so the ABI must
// stay identical to the old generated thunk.
//
//   +0:  push rbp; mov rbp,rsp; call body; mov rsp,rbp; pop rbp; ret
//   +32: push rbp; mov rbp,rsp; sub rsp,frame; stores; dispatch; epilogue
//
// Generated frames leave rsp%16==0 at every call site (push rbp = 8 plus a
// 16-aligned frame), and fresh tasks seed rsp%16==8 in Src/KTask.HC, so the
// old `and rsp,-16` was a no-op on all in-tree callers and is no longer
// emitted.  The two rbp frames stay -- Caller()/__CallerBP() walk them.

#define CL_FFI_BODY_OFF 32

#if AIWN_ARCH_E2K
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  void *exec = AiwnE2kStackThunk(heap, fptr, arity);
  CL_RegisterFFIThunk(exec);
  return exec;
}
#elif AIWN_ARCH_AARCH64
// ---- AAPCS64 C-import thunk -------------------------------------------------
//
// AOT code produced by the self-hosted HolyC compiler calls a C import with
// the HolyC argument convention (x0..x7, result x0 and v0).  The thunk is the
// ADDRESS stored in AOT reloc slots, so it must pack those registers into the
// int64_t[] the STK_* wrapper expects -- exactly like the x86 thunk.  The JIT
// path calls STK_* directly with an args array and never enters this thunk.
// x29/x30 form the Caller() backchain; x28 (TLS) is untouched; SP stays
// 16-byte aligned across the dispatch call.
static void cl_emit_movz_movk(uint32_t **q, unsigned reg, uint64_t v) {
  // Always emit MOVZ, even when imm16==0: MOVK only patches one halfword and
  // would otherwise leave the caller's argument value in the other bits.
  *(*q)++ = 0xD2800000u | ((uint32_t)(v & 0xffff) << 5) | reg; // movz
  for (unsigned hw = 1; hw < 4; hw++) {
    uint32_t imm = (uint32_t)((v >> (16 * hw)) & 0xffff);
    if (imm)
      *(*q)++ = 0xF2800000u | (imm << 5) | (hw << 21) | reg; // movk
  }
}

void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr (fptr); /* W^X-safe callee */
  int n = (int)arity;
  if (n < 0)
    n = 0;
  if (n > 8)
    n = 8; // AAPCS64 has eight integer argument registers
  int frame = (8 * n + 15) & ~15;
  if (frame < 16)
    frame = 16;
  // Worst case (8 args, 4 movk words each for fptr and dispatch): 2 prologue
  // + sub + 8 stores + mov + 4 + 1 + 4 + blr + fmov + add + ldp + ret = 26
  // words = 104 bytes.  Round up to 128 so the NOP padding never runs past the
  // allocation (the old 48-byte size let later code-heap users overwrite ret).
  size_t total = 128;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  if (!exec)
    return NULL;
#if defined(__APPLE__)
  int old = SetWriteNP(0);
#endif
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec);
  memset(base, 0, total);
  uint32_t *q = (uint32_t *)(void *)base;
  *q++ = 0xA9BF7BFDu; // stp x29,x30,[sp,#-16]!
  *q++ = 0x910003FDu; // mov x29,sp
  *q++ = 0xD10003FFu | ((uint32_t)frame << 10); // sub sp,sp,#frame
  for (int i = 0; i < n; i++)
    // STR (unsigned immediate) encodes the SCALED offset: imm12 = byte/8.
    *q++ = 0xF9000000u | ((uint32_t)i << 10) | (31u << 5) |
           (uint32_t)i; // str xI,[sp,#8*I]
  *q++ = 0x910003E2u; // mov x2,sp  (int64_t args[])
  cl_emit_movz_movk(&q, 0, (uint64_t)(uintptr_t)fptr); // x0 = fptr
  *q++ = 0x52800000u | ((uint32_t)n << 5) | 1u;        // w1 = nargs
  cl_emit_movz_movk(&q, 3, (uint64_t)(uintptr_t)&CL_FFI_Dispatch);
  *q++ = 0xD63F0060u;          // blr x3
  *q++ = 0x9E670000u;          // fmov d0,x0 (dual publication)
  *q++ = 0x910003FFu | ((uint32_t)frame << 10); // add sp,sp,#frame
  *q++ = 0xA8C17BFDu;          // ldp x29,x30,[sp],#16
  *q++ = 0xD65F03C0u;          // ret
  while ((size_t)((uint8_t *)q - base) < total)
    *q++ = 0xD503201Fu; // nop padding
  // invalidate the EXEC alias: on OpenBSD/NetBSD the RW alias used for
  // emission is a different virtual address from the one the CPU fetches.
  AIWN_CLEAR_CACHE(exec, (char *)exec + total);
#if defined(__APPLE__)
  SetWriteNP(old);
#endif
  static int a64_fault_trace = -1;
  if (aiwn_env_once_set(&a64_fault_trace, "AIWN_A64_FAULT"))
    fprintf(stderr, "AIWN_FFI_THUNK fptr=%p arity=%d at=%p\n", fptr, n, exec);
  CL_RegisterFFIThunk(exec);
  return exec;
}
#elif AIWN_ARCH_RISCV64
// ---- RISC-V SysV C-import thunk --------------------------------------------
//
// AOT HolyC code calls a C import with a0-a7 holding integer arguments and
// fa0-fa7 holding doubles.  The thunk is the ADDRESS in the reloc slot, so it
// must pack a0-a7 into the int64_t[] the STK_* wrapper expects and call
// CL_FFI_Dispatch(fptr, nargs, args) with the psABI argument registers.  The
// result is dual-published in a0 and fa0.  s0 (x8) is the frame pointer that
// Caller()/Misc_Caller walk, so establish it before the dispatch call.
static void rv_put32(uint32_t **q, uint32_t w) {
  *(*q)++ = w;
}
static void rv_movi64(uint32_t **q, unsigned rd, uint64_t v) {
  // Full 64-bit materialization; JIT/AOT code-heap addresses are far above
  // the signed 32-bit range.  t1 (x6) is caller-saved and not an argument.
  uint32_t lo2 = (uint32_t) v;
  // lui+addi sign-extends lo2 on RV64; compensate hi2 when bit 31 is set.
  uint32_t hi2 = (uint32_t) ((v - (uint64_t)(int64_t)(int32_t) lo2) >> 32);
  uint32_t hi20lo = (lo2 + 0x800u) >> 12;
  uint32_t hi20hi = (hi2 + 0x800u) >> 12;
  int32_t lo12lo = (int32_t) lo2 - ((int32_t) hi20lo << 12);
  int32_t lo12hi = (int32_t) hi2 - ((int32_t) hi20hi << 12);
  rv_put32(q, (hi20lo << 12) | (rd << 7) | 0x37);              /* lui rd,hi */
  rv_put32(q, ((uint32_t)lo12lo << 20) | (rd << 15) | (rd << 7) | 0x13); /* addi */
  rv_put32(q, (hi20hi << 12) | (6u << 7) | 0x37);              /* lui t1,hi */
  rv_put32(q, ((uint32_t)lo12hi << 20) | (6u << 15) | (6u << 7) | 0x13); /* addi */
  rv_put32(q, (32u << 20) | (1u << 12) | (6u << 15) | (6u << 7) | 0x13); /* slli t1,t1,32 */
  rv_put32(q, (6u << 20) | (rd << 15) | (rd << 7) | 0x33);     /* add rd,rd,t1 */
}
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr(fptr); /* W^X-safe callee */
  int n = (int) arity;
  if (n < 0)
    n = 0;
  if (n > 8)
    n = 8; // RISC-V SysV has eight integer argument registers
  int frame = (8 * n + 15) & ~15;
  if (frame < 16)
    frame = 16;
  // Worst case: 3 prologue + sub + 8 stores + 2 fptr movi + 1 argc + 1 args
  // + 3 dispatch movi + jalr + fmv + 5 epilogue = ~31 words.  Round up so NOP
  // padding can never run into the next code-heap allocation.
  size_t total = 192;
  void *exec = CL_CodeAlloc(heap, (int64_t) total);
  if (!exec)
    return NULL;
  uint8_t *base = (uint8_t *) CL_CodeWritePtr(exec);
  memset(base, 0, total);
  uint32_t *q = (uint32_t *)(void *) base;
  rv_put32(&q, 0xff010113u); // addi sp,sp,-16
  rv_put32(&q, 0x00813023u); // sd s0,0(sp)
  rv_put32(&q, 0x00113423u); // sd ra,8(sp)
  rv_put32(&q, 0x00010413u); // mv s0,sp   (addi s0,sp,0)
  rv_put32(&q, 0x00010113u | ((uint32_t)(-frame) << 20)); // addi sp,sp,-frame
  for (int i = 0; i < n; i++) {
    uint32_t off = (uint32_t)(8 * i);
    // S-type immediates are split: imm[4:0] at bits 11:7 and imm[11:5]
    // at bits 31:25.  Folding the whole byte offset into bits 11:7 worked
    // only for a0-a3; a4's offset 32 changed funct3 and was never stored.
    rv_put32(&q, ((off & 0xfe0u) << 20) | ((uint32_t)(10 + i) << 20) |
                     (2u << 15) | (3u << 12) | ((off & 0x1fu) << 7) | 0x23);
  } // sd aI,8*I(sp)
  rv_movi64(&q, 10, (uint64_t)(uintptr_t) fptr); // a0 = fptr
  rv_put32(&q, ((uint32_t)n << 20) | (11u << 7) | 0x13); // addi a1,zero,n
  rv_put32(&q, 0x00010613u); // mv a2,sp   (addi a2,sp,0)
  rv_movi64(&q, 5, (uint64_t)(uintptr_t) &CL_FFI_Dispatch); // t0 = dispatch
  rv_put32(&q, 0x000280e7u); // jalr ra,0(t0)
  // funct7 occupies bits 31:25, so 0x79 must be shifted by 25.
  rv_put32(&q, (0x79u << 25) | (10u << 15) | (10u << 7) | 0x53); // fmv.d.x fa0,a0
  rv_put32(&q, 0x00010113u | ((uint32_t)frame << 20)); // addi sp,sp,frame
  rv_put32(&q, 0x00013403u); // ld s0,0(sp)
  rv_put32(&q, 0x00813083u); // ld ra,8(sp) (funct3=3, rd=ra)
  rv_put32(&q, 0x01010113u); // addi sp,sp,16
  rv_put32(&q, 0x00008067u); // ret
  while ((uint8_t *)q - base < (ptrdiff_t)total)
    rv_put32(&q, 0x00000013u); // nop padding
  AIWN_CLEAR_CACHE(exec, (char *)exec + total);
  CL_RegisterFFIThunk(exec);
  return exec;
}
#elif AIWN_ARCH_S390X
// ---- Linux s390x ELF C-import thunk ----------------------------------------
//
// Packs incoming HolyC integer/register arguments (r2..r6 and caller stack
// slots 160(%r15)..) into an int64_t[] buffer on stack, invokes
// CL_FFI_Dispatch(fptr, nargs, args), dual-publishes r2 into f0 via ldgr, and
// preserves the s390x ELF r11/r15 backchain for Misc_Caller().
static void s390_put16(uint8_t **pp, uint16_t v) {
  uint8_t *p = *pp;
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)v;
  *pp = p + 2;
}
static void s390_put32(uint8_t **pp, uint32_t v) {
  uint8_t *p = *pp;
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)v;
  *pp = p + 4;
}
static void s390_rxy(uint8_t **pp, uint8_t op1, uint8_t op2, unsigned r1,
                     unsigned r3_or_x2, unsigned b2, int32_t disp20) {
  uint32_t d = (uint32_t)disp20 & 0xfffffu;
  uint8_t *p = *pp;
  p[0] = op1;
  p[1] = (uint8_t)((r1 << 4) | (r3_or_x2 & 0xfu));
  p[2] = (uint8_t)((b2 << 4) | ((d >> 8) & 0xfu));
  p[3] = (uint8_t)(d & 0xffu);
  p[4] = (uint8_t)((d >> 12) & 0xffu);
  p[5] = op2;
  *pp = p + 6;
}
static void s390_movi64(uint8_t **pp, unsigned reg, uint64_t v) {
  *(*pp)++ = 0xc0u;
  *(*pp)++ = (uint8_t)((reg << 4) | 0x8u); /* iihf */
  s390_put32(pp, (uint32_t)(v >> 32));
  *(*pp)++ = 0xc0u;
  *(*pp)++ = (uint8_t)((reg << 4) | 0x9u); /* iilf */
  s390_put32(pp, (uint32_t)v);
}
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr(fptr);
  int n = (int)arity;
  if (n < 0) n = 0;
  if (n > 12) n = 12;
  int frame = 160 + ((8 * n + 15) & ~15);
  size_t total = 256;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  if (!exec) return NULL;
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec);
  memset(base, 0, total);
  uint8_t *p = base;
  s390_rxy(&p, 0xebu, 0x24u, 6, 15, 15, 48);      /* stmg r6,r15,48(r15) */
  s390_put32(&p, 0xb904000fu);                    /* lgr r0, r15 */
  s390_put16(&p, 0xa7fbu);
  s390_put16(&p, (uint16_t)(int16_t)(-frame));    /* aghi r15, -frame */
  s390_rxy(&p, 0xe3u, 0x24u, 0, 0, 15, 0);        /* stg r0, 0(r15) */
  s390_put32(&p, 0xb90400bfu);                    /* lgr r11, r15 */
  for (int i = 0; i < n && i < 5; i++)
    s390_rxy(&p, 0xe3u, 0x24u, (unsigned)(2 + i), 0, 15, 160 + 8 * i);
  for (int i = 5; i < n; i++) {
    s390_rxy(&p, 0xe3u, 0x04u, 1, 0, 15, frame + 160 + 8 * (i - 5));
    s390_rxy(&p, 0xe3u, 0x24u, 1, 0, 15, 160 + 8 * i);
  }
  s390_movi64(&p, 2, (uint64_t)(uintptr_t)fptr);  /* r2 = fptr */
  s390_put16(&p, 0xa739u);
  s390_put16(&p, (uint16_t)n);                    /* lghi r3, n */
  s390_rxy(&p, 0xe3u, 0x71u, 4, 0, 15, 160);      /* lay r4, 160(r15) */
  s390_movi64(&p, 1, (uint64_t)(uintptr_t)&CL_FFI_Dispatch);
  s390_put16(&p, 0x0de1u);                        /* basr r14, r1 */
  s390_put32(&p, 0xb3c10002u);                    /* ldgr f0, r2 */
  s390_rxy(&p, 0xebu, 0x04u, 6, 15, 11, frame + 48); /* lmg r6,r15,off(r11) */
  s390_put16(&p, 0x07feu);                        /* br r14 */
  AIWN_CLEAR_CACHE(exec, (char *)exec + total);
  CL_RegisterFFIThunk(exec);
  return exec;
}
#else

static void cl_emit8(uint8_t **pp, uint8_t v) {
  *(*pp)++ = v;
}
static void cl_emit32(uint8_t **pp, uint32_t v) {
  memcpy(*pp, &v, 4);
  *pp += 4;
}
static void cl_emit64(uint8_t **pp, uint64_t v) {
  memcpy(*pp, &v, 8);
  *pp += 8;
}

#if defined(_WIN32) || defined(WIN32)
// ---- Win64 (Microsoft x64 ABI) thunk ----------------------------------------
//
// AIR emits native-ABI calls, so on x86_64 Windows the generated caller
// passes args 1-4 in rcx,rdx,r8,r9 and args 5-6 on the stack.  With the
// caller's `push rbp; mov rbp,rsp` frame those stack args live at
// [rbp+0x30]/[rbp+0x38] (32-byte home space + 8-byte return address).  The
// caller also reserves the stub's 32-byte home space before the call.
//
// Layout (two real rbp frames, so Caller()/__CallerBP() in Src/KDbg.HC still
// walk a valid backchain):
//
//   +0:  push rbp; mov rbp,rsp; sub rsp,32; call body;
//        mov rsp,rbp; pop rbp; ret
//        (No `and rsp,-16` is needed: generated callers arrive with rsp%16==8
//         at the call, so push rbp leaves 0 and `sub rsp,32` keeps it there.
//         Fresh tasks seed rsp%16==8 in Src/KTask.HC.  Win32 APIs use aligned
//         SSE stores such as `movaps` that fault unless rsp+8 is 16-byte
//         aligned at every call boundary -- that invariant is now maintained
//         by the callers rather than repaired here.  sub rsp,32 reserves the
//         body's Win64 home space.)
//
//   +32: push rbp; mov rbp,rsp; sub rsp,frame
//          store rcx,rdx,r8,r9 -> int64_t args[0..3] at [rsp+0x20..]
//          load  [rbp+0x60]/[rbp+0x68] -> args[4]/args[5]
//            ( (= outer rbp - 48) + 0x30/0x38 : the body's push rbp and the
//              outer sub rsp,32 + call shift the original stack args by 48)
//          rcx=fptr; rdx=nargs; r8=&args[0]; call CL_FFI_Dispatch
//          mov rsp,rbp; pop rbp; ret
//
// CL_FFI_Dispatch is compiled by MINGW, so it is called with the Win64 ABI:
// rcx/rdx/r8 hold the three args, the 32-byte home space is [rsp+0..0x20] and
// rsp is 16-byte aligned at the call.  Only volatile regs (rax,rcx,rdx,r8,r9,
// r10,r11) are touched; rbx/rsi/rdi/r12-r15 and XMM6-XMM15 are preserved.
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr (fptr); /* W^X-safe callee */
  int n = (int)arity;
  if (n < 0)
    n = 0;
  if (n > 6)
    n = 6; // all STK_* imports use at most six register arguments
  int nreg = n < 4 ? n : 4;
  int nstack = n > 4 ? n - 4 : 0;
  // args[] at [rsp+0x20] plus the 32-byte home space for CL_FFI_Dispatch.
  int frame = (8 * n + 32 + 15) & ~15;
  // body: prologue 8, register stores 5*nreg, stack stores 9*nstack,
  //       dispatch setup 10+5+5+10+2, movq xmm0,rax (5), epilogue 5.
  size_t body_len =
      (size_t)(8 + 5 * nreg + 9 * nstack + 10 + 5 + 5 + 10 + 2 + 5 + 5);
  size_t total = (CL_FFI_BODY_OFF + body_len + 15) & ~(size_t)15;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  if (!exec)
    return NULL;
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec);
  memset(base, 0x90, total);
  uint8_t *p = base;
  // Outer trampoline: keep the rbp chain, reserve the body's home space, call
  // it.
  cl_emit8(&p, 0x55); // push rbp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xe5); // mov rbp,rsp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x83);
  cl_emit8(&p, 0xec);
  cl_emit8(&p, 0x20); // sub rsp,32
  cl_emit8(&p, 0xe8); // call body
  cl_emit32(&p, (uint32_t)(CL_FFI_BODY_OFF - (int)((p - base) + 4)));
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xec); // mov rsp,rbp
  cl_emit8(&p, 0x5d); // pop rbp
  cl_emit8(&p, 0xc3); // ret

  p = base + CL_FFI_BODY_OFF;
  cl_emit8(&p, 0x55); // push rbp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xe5); // mov rbp,rsp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x83);
  cl_emit8(&p, 0xec);
  cl_emit8(&p, (uint8_t)frame); // sub rsp,frame
  // Win64 register args -> args[] at [rsp+0x20 + 8*i].
  static const uint8_t argregs[4][4] = {
      {0x48, 0x89, 0x4c, 0x24}, // [rsp+disp8] = rcx
      {0x48, 0x89, 0x54, 0x24}, // rdx
      {0x4c, 0x89, 0x44, 0x24}, // r8
      {0x4c, 0x89, 0x4c, 0x24}, // r9
  };
  for (int i = 0; i < nreg; i++) {
    memcpy(p, argregs[i], 4);
    p += 4;
    cl_emit8(&p, (uint8_t)(0x20 + 8 * i));
  }
  // Stack args 5 and 6: original [rbp_outer+0x30/+0x38] == [rbp+0x60/+0x68].
  for (int i = 4; i < n; i++) {
    if (i == 4) {
      cl_emit8(&p, 0x4c);
      cl_emit8(&p, 0x8b);
      cl_emit8(&p, 0x55);
      cl_emit8(&p, 0x60); // mov r10,[rbp+0x60]
      cl_emit8(&p, 0x4c);
      cl_emit8(&p, 0x89);
      cl_emit8(&p, 0x54);
      cl_emit8(&p, 0x24);
      cl_emit8(&p, (uint8_t)(0x20 + 8 * i)); // mov [rsp+..],r10
    } else {                                 // i == 5
      cl_emit8(&p, 0x4c);
      cl_emit8(&p, 0x8b);
      cl_emit8(&p, 0x5d);
      cl_emit8(&p, 0x68); // mov r11,[rbp+0x68]
      cl_emit8(&p, 0x4c);
      cl_emit8(&p, 0x89);
      cl_emit8(&p, 0x5c);
      cl_emit8(&p, 0x24);
      cl_emit8(&p, (uint8_t)(0x20 + 8 * i)); // mov [rsp+..],r11
    }
  }
  // Win64 call: rcx=fptr, rdx=nargs, r8=&args[0]; 32-byte home at
  // [rsp+0..0x20].
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0xb9);
  cl_emit64(&p, (uint64_t)(uintptr_t)fptr); // movabs rcx,fptr
  cl_emit8(&p, 0xba);
  cl_emit32(&p, (uint32_t)n); // mov edx,nargs
  cl_emit8(&p, 0x4c);
  cl_emit8(&p, 0x8d);
  cl_emit8(&p, 0x44);
  cl_emit8(&p, 0x24);
  cl_emit8(&p, 0x20); // lea r8,[rsp+0x20]
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0xb8);
  cl_emit64(&p, (uint64_t)(uintptr_t)&CL_FFI_Dispatch); // movabs rax,dispatch
  cl_emit8(&p, 0xff);
  cl_emit8(&p, 0xd0); // call rax
  cl_emit8(&p, 0x66);
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x0f);
  cl_emit8(&p, 0x6e);
  cl_emit8(&p, 0xc0); // movq xmm0,rax (dual-return for F64 callers)
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xec); // mov rsp,rbp
  cl_emit8(&p, 0x5d); // pop rbp
  cl_emit8(&p, 0xc3); // ret
  if ((size_t)(p - base) > total)
    abort();
  CL_RegisterFFIThunk(exec);
  return exec;
}
#else
void *CL_MakeFFIThunk(CHeapCtrl *heap, void *fptr, int64_t arity) {
  fptr = aiwn_publish_code_ptr (fptr); /* W^X-safe callee */
  int n = (int)arity;
  if (n < 0)
    n = 0;
  if (n > 6)
    n = 6; // all STK_* imports use at most six register arguments
  int frame = (8 * n + 15) & ~15;
  // body: prologue 1+3+7, arg stores 5*n (4-byte rex+op+modrm+sib + disp8),
  //       rdi 10, rsi 5, rdx 5 (48 8d 54 24 00), dispatch 10+2,
  //       movq xmm0,rax (5), epilogue 3+1+1
  size_t body_len =
      (size_t)(1 + 3 + 7 + 5 * n + 10 + 5 + 5 + 10 + 2 + 5 + 3 + 1 + 1);
  size_t total = (CL_FFI_BODY_OFF + body_len + 15) & ~(size_t)15;
  void *exec = CL_CodeAlloc(heap, (int64_t)total);
  if (!exec)
    return NULL;
  uint8_t *base = (uint8_t *)CL_CodeWritePtr(exec);
  memset(base, 0x90, total);
  uint8_t *p = base;
  // Trampoline: keep the rbp chain and call the body.  Generated callers
  // already have rsp%16==0 here (see the header comment), so no realignment.
  cl_emit8(&p, 0x55); // push rbp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xe5); // mov rbp,rsp
  // disp = BODY_OFF - (bytes-before-disp + 4) = BODY_OFF - (5 + 4).
  cl_emit8(&p, 0xe8);
  cl_emit32(&p, CL_FFI_BODY_OFF - 9); // call body
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xec); // mov rsp,rbp
  cl_emit8(&p, 0x5d); // pop rbp
  cl_emit8(&p, 0xc3); // ret

  p = base + CL_FFI_BODY_OFF;
  cl_emit8(&p, 0x55); // push rbp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xe5); // mov rbp,rsp
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x81);
  cl_emit8(&p, 0xec);
  cl_emit32(&p, (uint32_t)frame); // sub rsp,frame
  static const uint8_t argregs[6][4] = {
      {0x48, 0x89, 0x7c, 0x24}, // [rsp+disp8] = rdi
      {0x48, 0x89, 0x74, 0x24}, // rsi
      {0x48, 0x89, 0x54, 0x24}, // rdx
      {0x48, 0x89, 0x4c, 0x24}, // rcx
      {0x4c, 0x89, 0x44, 0x24}, // r8
      {0x4c, 0x89, 0x4c, 0x24}, // r9
  };
  for (int i = 0; i < n; i++) {
    memcpy(p, argregs[i], 4);
    p += 4;
    cl_emit8(&p, (uint8_t)(i * 8));
  }
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0xbf);
  cl_emit64(&p, (uint64_t)(uintptr_t)fptr); // movabs rdi,fptr
  cl_emit8(&p, 0xbe);
  cl_emit32(&p, (uint32_t)n); // mov esi,nargs
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x8d);
  cl_emit8(&p, 0x54);
  cl_emit8(&p, 0x24);
  cl_emit8(&p, 0); // lea rdx,[rsp]
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0xb8);
  cl_emit64(&p, (uint64_t)(uintptr_t)&CL_FFI_Dispatch); // movabs rax,dispatch
  cl_emit8(&p, 0xff);
  cl_emit8(&p, 0xd0); // call rax
  cl_emit8(&p, 0x66);
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x0f);
  cl_emit8(&p, 0x6e);
  cl_emit8(&p, 0xc0); // movq xmm0,rax (dual-return for F64 callers)
  cl_emit8(&p, 0x48);
  cl_emit8(&p, 0x89);
  cl_emit8(&p, 0xec); // mov rsp,rbp
  cl_emit8(&p, 0x5d); // pop rbp
  cl_emit8(&p, 0xc3); // ret
  if ((size_t)(p - base) > total)
    abort();
  CL_RegisterFFIThunk(exec);
  return exec;
}
#endif // _WIN32
#endif // AIWN_ARCH_AARCH64

#if AIWN_ARCH_X86_64 && !AIWN_ARCH_WASM
typedef struct {
  CHeapCtrl *heap;
  void *target;
  void *stub;
} CLNearStubEnt;

static CLNearStubEnt cl_near_stub_cache[64];
static size_t cl_near_stub_cnt = 0;
static int cl_near_stub_lock = 0;

void CL_InvalidateNearJumpStubs(CHeapCtrl *heap) {
  if (!heap)
    return;
  while (__atomic_test_and_set(&cl_near_stub_lock, __ATOMIC_ACQUIRE))
    PAUSE;
  size_t out = 0;
  for (size_t i = 0; i < cl_near_stub_cnt; i++) {
    if (cl_near_stub_cache[i].heap != heap)
      cl_near_stub_cache[out++] = cl_near_stub_cache[i];
  }
  cl_near_stub_cnt = out;
  __atomic_clear(&cl_near_stub_lock, __ATOMIC_RELEASE);
}

void *CL_MakeNearJumpStub(CHeapCtrl *heap, void *target) {
  if (!target || !heap)
    return target;
  /* HolyC AOT on x86_64 emits 32-bit PC-relative calls (IET_REL_I32) for
   * extern functions, so host targets in shared libraries (e.g. libm.so.6 at
   * 0x7f...) or high PIE mappings cannot be reached directly from the low-2GiB
   * code heap.  Emit a 14-byte PLT-style `jmp qword ptr [rip+0]` stub in the
   * code heap: zero stack traffic, zero register clobbers, native ABI
   * preserved verbatim, and NOT registered as an STK FFI thunk. */
  if ((uintptr_t)target < 0x70000000ULL)
    return target;
#  if !AIWN_ARCH_WASM && !AIWN_ARCH_E2K
  __atomic_store_n(&aiwn_tier_release_heap_hook, aiwn_tier_release_heap,
                   __ATOMIC_RELEASE);
#  endif
  while (__atomic_test_and_set(&cl_near_stub_lock, __ATOMIC_ACQUIRE))
    PAUSE;
  for (size_t i = 0; i < cl_near_stub_cnt; i++) {
    if (cl_near_stub_cache[i].heap == heap &&
        cl_near_stub_cache[i].target == target) {
      void *found = cl_near_stub_cache[i].stub;
      __atomic_clear(&cl_near_stub_lock, __ATOMIC_RELEASE);
      return found;
    }
  }
  uint8_t *exec = (uint8_t *)CL_CodeAlloc(heap, 16);
  if (!exec) {
    __atomic_clear(&cl_near_stub_lock, __ATOMIC_RELEASE);
    return target;
  }
  uint8_t code[16];
  code[0] = 0xff;
  code[1] = 0x25;
  code[2] = 0x00;
  code[3] = 0x00;
  code[4] = 0x00;
  code[5] = 0x00; /* jmp qword ptr [rip + 0] */
  uint64_t addr = (uint64_t)(uintptr_t)target;
  memcpy(code + 6, &addr, 8);
  code[14] = 0xcc;
  code[15] = 0xcc;
  /* Use WriteProtectMemCpy so single-mapping W^X regimes (e.g. Haiku
   * single_wx fallback) temporarily toggle protection instead of faulting on
   * direct writes to the RX alias. */
  WriteProtectMemCpy((char *)exec, (char *)code, 16);
  AIWN_CLEAR_CACHE(exec, exec + 16);
  if (cl_near_stub_cnt <
      sizeof(cl_near_stub_cache) / sizeof(cl_near_stub_cache[0]))
    cl_near_stub_cache[cl_near_stub_cnt++] = (CLNearStubEnt){heap, target, exec};
  __atomic_clear(&cl_near_stub_lock, __ATOMIC_RELEASE);
  return exec;
}
#else
void CL_InvalidateNearJumpStubs(CHeapCtrl *heap) {
  (void)heap;
}

void *CL_MakeNearJumpStub(CHeapCtrl *heap, void *target) {
  (void)heap;
  return target;
}
#endif

