/* This file is a part of MIR project.
   Copyright (C) 2018-2024 Vladimir Makarov <vmakarov.gcc@gmail.com>.
*/

#ifndef MIR_GEN_H

#define MIR_GEN_H

#include "mir.h"

#ifndef MIR_NO_GEN_DEBUG
#define MIR_NO_GEN_DEBUG 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

extern void MIR_gen_init (MIR_context_t ctx);
extern void MIR_gen_set_debug_file (MIR_context_t ctx, FILE *f);
extern void MIR_gen_set_debug_level (MIR_context_t ctx, int debug_level);
extern void MIR_gen_set_optimize_level (MIR_context_t ctx, unsigned int level);
extern void *MIR_gen (MIR_context_t ctx, MIR_item_t func_item);
extern void MIR_set_gen_interface (MIR_context_t ctx, MIR_item_t func_item);
extern void MIR_set_lazy_gen_interface (MIR_context_t ctx, MIR_item_t func_item);
extern void MIR_set_lazy_bb_gen_interface (MIR_context_t ctx, MIR_item_t func_item);
extern void MIR_gen_finish (MIR_context_t ctx);

/* AIWN: caller-owned code placement.  When `alloc` is non-NULL, MIR_gen calls
   it with the exact generated code length instead of publishing code into
   MIR's own RX code heap; the returned buffer is written in place and becomes
   the function's entry address.  The buffer MUST already be executable and
   writable (e.g. mmap RWX).  MIR never changes its protection.  Pass NULL to
   restore MIR's default allocator.  `ud` is passed back to every call. */
extern void MIR_gen_set_code_sink (MIR_context_t ctx,
                                   uint8_t *(*alloc) (size_t len, void *ud), void *ud);
/* AIWN: direct code emission.  `reserve` is called once per generated
   function, *before* emission, with a capacity derived from MIR's own
   max-size estimate (sum of per-insn maximum encodings, switch tables,
   constant-pool entries, and alignment).  It must return a writable and
   executable buffer with at least `capacity` usable bytes and store the real
   usable size in `*actual_capacity`.  MIR then emits the function straight
   into that buffer -- there is no temporary code buffer and no memcpy -- and
   the buffer becomes the function's entry address.  The embedder owns the
   buffer's lifetime.  The final byte length is available from
   MIR_gen_get_code_size() after MIR_gen returns.  Returning NULL, or a buffer
   smaller than the request, falls back to the ordinary VARR + code_sink (or
   MIR's default publisher) path.  Pass NULL to disable direct emission. */
typedef uint8_t *(*MIR_code_reserve_t) (size_t capacity, size_t *actual_capacity, void *ud);
extern void MIR_gen_set_code_buffer_reserve (MIR_context_t ctx, MIR_code_reserve_t reserve,
                                             void *ud);
/* AIWN: byte length of the most recently generated function (valid after
   MIR_gen returns, including when a code sink is installed). */
extern size_t MIR_gen_get_code_size (MIR_context_t ctx);

/* AIWN: relocation/fixup site reporting for the most recently generated
   function.  Both functions return a count and set *offs and *vals (resp.
   *offs and *names) to malloc'd arrays that the caller must free().  Offsets are
   ABSOLUTE addresses in the generated code:
     - MIR_get_abs_imm_locs: every emitted absolute imm64 field; `vals[i]` is
       the final relocated 64-bit value stored there.
     - MIR_get_call_sites: every E8 rel32 call site produced by change_calls;
       `names[i]` is the name given to MIR_aiwn_call_named (or the callee item
       name / "" when unnamed).  `offs[i]` points at the disp32 field, i.e.
       one byte after the E8 opcode, ready to be patched in place. */
extern size_t MIR_get_abs_imm_locs (MIR_context_t ctx, size_t **offs, uint64_t **vals);
extern size_t MIR_get_call_sites (MIR_context_t ctx, size_t **offs, const char ***names);

/* AIWN: every MIR_AIWN_BLOB_REF site of the most recently generated function.
   Returns a count and sets *tokens and *offs to malloc'd arrays that the caller
   must free().  `offs[i]` is the absolute address of the disp32 field of the
   `lea` (one byte past the modrm); `tokens[i]` is the opaque token given to
   MIR_aiwn_blob_ref.  The embedder finalizes disp32 = item_addr - (site+4). */
extern size_t MIR_get_blob_ref_sites (MIR_context_t ctx, uint64_t **tokens, size_t **offs);

/* AIWN: select VEX VMOVQ (AVX) or legacy MOVQ (SSE2) for reg-reg bitcasts. */
extern void _MIR_aiwn_set_use_vex_movq (int on);

/* AIWN: relocation records carried inside a MIR_AIWN_RAW_BYTES blob (the
   HolyC inline assembler's AIWN header).  The emitter emits only the payload
   and reports each record's final patch site.  `site` is the ABSOLUTE address
   of the width-byte field in the generated code. */
typedef struct MIR_aiwn_asm_reloc {
  size_t site;
  uint32_t off;
  uint8_t width, kind, flags;
  int64_t addend;
  char name[64];
} MIR_aiwn_asm_reloc_t;

/* AIWN: returns the number of inline-asm relocations of the most recently
   generated function and allocates *out (caller must free()). */
extern size_t MIR_get_asm_reloc_sites (MIR_context_t ctx, MIR_aiwn_asm_reloc_t **out);
/* AIWN: internal hook used by the target generator to publish the records
   after the generated code has been placed at `base`. */
extern void _MIR_aiwn_add_asm_relocs (MIR_context_t ctx, uint8_t *base,
                                      const MIR_aiwn_asm_reloc_t *rels, size_t n);
/* AIWN: target generators publish call sites (code offset + symbol name) so
   the embedder can patch them; x86 reports E8 sites, RV64 reports AUIPC/JALR. */
extern void _MIR_aiwn_add_call_site (MIR_context_t ctx, size_t off, const char *name);
/* AIWN: 64-bit GOT slots holding absolute addresses (RV64 import calls). */
extern void _MIR_aiwn_add_got_slot (MIR_context_t ctx, size_t site, size_t slot);
extern size_t MIR_get_got_slots (MIR_context_t ctx, size_t **offs);

/* AIWN: first code offset per source line for the most recently generated
   function.  Returns a count and sets *lines and *offs to malloc'd arrays that
   the caller must free().  Entries are ordered by increasing offset. */
extern size_t MIR_gen_get_line_map (MIR_context_t ctx, size_t **lines, size_t **offs);

/* AIWN: cheap verifier hook.  When `on` is non-zero the generator checks every
   instruction of the function against its x86-64 patterns and the declared
   operand modes before emitting code, reporting a MIR error instead of
   translating an unmatched instruction.  Off by default. */
extern void MIR_gen_set_verify (MIR_context_t ctx, int on);

#ifdef __cplusplus
}
#endif

#endif /* #ifndef MIR_GEN_H */
