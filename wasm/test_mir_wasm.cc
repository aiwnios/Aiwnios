/* Phase 1 harness: build a tiny MIR function, emit a WebAssembly module with
 * MIR_wasm_emit_module(), write it to a .wasm file for wasm-validate and the
 * browser late-link test.  Links against the native backend_c static lib
 * (mir.cc / mir-gen.cc) -- the emitter itself is target-independent C++. */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "mir.h"
#include "mir-gen.h"

uint8_t *MIR_wasm_emit_module(MIR_context_t ctx, MIR_item_t func, size_t *out_len);
uint8_t *MIR_wasm_emit_module_ex(MIR_context_t ctx, MIR_item_t func, size_t *out_len,
                                  unsigned flags);

int main(int argc, char **argv) {
  int memory64 = argc > 2 && strcmp(argv[2], "memory64") == 0;
  int eh = argc > 2 && strcmp(argv[2], "eh") == 0;
  int simd = argc > 2 && strcmp(argv[2], "simd") == 0;
  int yield = argc > 2 && strcmp(argv[2], "yield") == 0;
  int setjmp = argc > 2 && strcmp(argv[2], "setjmp") == 0;
  int alloca = argc > 2 && strcmp(argv[2], "alloca") == 0;
  const char *out = argc > 1 ? argv[1] : memory64 ? "wasm/evidence/memory64.wasm"
                                : eh ? "wasm/evidence/eh.wasm"
                                : simd ? "wasm/evidence/simd.wasm"
                                : yield ? "wasm/evidence/yield.wasm"
                                : setjmp ? "wasm/evidence/setjmp.wasm" : "wasm/evidence/phase1-add.wasm";
  MIR_context_t ctx = MIR_init();
  MIR_module_t m = MIR_new_module(ctx, "wasm_probe");
  MIR_type_t res[] = {MIR_T_I64};
  MIR_var_t args[] = {{MIR_T_I64, "a", 0}, {MIR_T_I64, "b", 0}};
  MIR_item_t f = MIR_new_func_arr(ctx, "WasmAdd", 1, res, 2, args);
  MIR_reg_t a = MIR_reg(ctx, "a", f->u.func);
  MIR_reg_t b = MIR_reg(ctx, "b", f->u.func);
  MIR_reg_t r = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "r");
  MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, r),
                                        MIR_new_int_op(ctx, 7)));
  MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_ADD, MIR_new_reg_op(ctx, r),
                                        MIR_new_reg_op(ctx, r), MIR_new_int_op(ctx, 5)));
  if (alloca) {
    MIR_reg_t dst = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "dst");
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_ALLOCA, MIR_new_reg_op(ctx, dst),
                                          MIR_new_int_op(ctx, 16)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, r),
                                          MIR_new_reg_op(ctx, dst)));
  } else if (setjmp) {
    MIR_reg_t state = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "state");
    MIR_reg_t yield_state = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "yield_state");
    MIR_reg_t again = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "again");
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, state),
                                          MIR_new_int_op(ctx, 0x2000)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, yield_state),
                                          MIR_new_int_op(ctx, 0x3000)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, r),
                                          MIR_new_int_op(ctx, 0)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_AIWN_SETJMP,
                                          MIR_new_reg_op(ctx, again), MIR_new_reg_op(ctx, state)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV,
      _MIR_new_var_mem_op(ctx, MIR_T_I64, 0x4000, MIR_NON_VAR, MIR_NON_VAR, 0),
      MIR_new_reg_op(ctx, again)));
    MIR_label_t resumed = MIR_new_label(ctx);
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_BT, MIR_new_label_op(ctx, resumed),
                                          MIR_new_reg_op(ctx, again)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_ADD, MIR_new_reg_op(ctx, r),
                                          MIR_new_reg_op(ctx, r), MIR_new_int_op(ctx, 1)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_AIWN_YIELD, MIR_new_reg_op(ctx, yield_state)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_AIWN_LONGJMP, MIR_new_reg_op(ctx, state)));
    MIR_append_insn(ctx, f, resumed);
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_ADD, MIR_new_reg_op(ctx, r),
                                          MIR_new_reg_op(ctx, r), MIR_new_int_op(ctx, 10)));
  } else if (yield) {
    MIR_reg_t state = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "state");
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, state),
      _MIR_new_var_mem_op(ctx, MIR_T_I64, 32, MIR_NON_VAR, MIR_NON_VAR, 0)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, r),
                                          MIR_new_int_op(ctx, 0)));
    for (int i = 0; i < 3; i++) {
      MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_ADD, MIR_new_reg_op(ctx, r),
                                            MIR_new_reg_op(ctx, r), MIR_new_int_op(ctx, 1)));
      MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_AIWN_YIELD, MIR_new_reg_op(ctx, state)));
    }
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_ADD, MIR_new_reg_op(ctx, r),
                                          MIR_new_reg_op(ctx, r), MIR_new_int_op(ctx, 1)));
  } else if (simd) {
    MIR_reg_t dst = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "dst");
    MIR_reg_t src = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "src");
    MIR_reg_t equal = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "equal");
    auto addr = [&](MIR_reg_t reg, int64_t value) {
      MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, reg),
                                            MIR_new_int_op(ctx, value)));
    };
    auto small = [&](MIR_insn_code_t code, MIR_reg_t x, MIR_reg_t y,
                     uint64_t size, uint64_t byte = 0) {
      MIR_insn_t ins = code == MIR_AIWN_MEMCMP_SMALL
        ? MIR_new_insn(ctx, code, MIR_new_reg_op(ctx, equal), MIR_new_reg_op(ctx, x),
                       MIR_new_reg_op(ctx, y))
        : code == MIR_AIWN_MEMCPY_SMALL
        ? MIR_new_insn(ctx, code, MIR_new_reg_op(ctx, x), MIR_new_reg_op(ctx, y))
        : MIR_new_insn(ctx, code, MIR_new_reg_op(ctx, x));
      ins->aiwn_imm0 = size;
      ins->aiwn_imm1 = byte;
      MIR_append_insn(ctx, f, ins);
    };
    addr(dst, 0x1000); addr(src, 0x1100);
    small(MIR_AIWN_MEMCPY_SMALL, dst, src, 127);
    addr(dst, 0x1208); addr(src, 0x1200);
    small(MIR_AIWN_MEMCPY_SMALL, dst, src, 127); /* backward overlap */
    addr(dst, 0x1300); addr(src, 0x1308);
    small(MIR_AIWN_MEMCPY_SMALL, dst, src, 127); /* forward overlap */
    addr(dst, 0x1400);
    small(MIR_AIWN_MEMSET_SMALL, dst, 0, 127, 0xa5);
    addr(dst, 0x1000); addr(src, 0x1100);
    small(MIR_AIWN_MEMCMP_SMALL, dst, src, 127);
    /* Preserve the equal (0) result in the debugger/snapshot scratch page. */
    addr(dst, 24);
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV,
      _MIR_new_var_mem_op(ctx, MIR_T_I64, 0, dst, MIR_NON_VAR, 0), MIR_new_reg_op(ctx, equal)));
    /* Reuse the output operand for the unequal comparison. */
    MIR_reg_t ne = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "ne");
    addr(dst, 0x1400); addr(src, 0x1100);
    MIR_insn_t cmp = MIR_new_insn(ctx, MIR_AIWN_MEMCMP_SMALL, MIR_new_reg_op(ctx, ne),
                                   MIR_new_reg_op(ctx, dst), MIR_new_reg_op(ctx, src));
    cmp->aiwn_imm0 = 127;
    MIR_append_insn(ctx, f, cmp);
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, r),
                                          MIR_new_reg_op(ctx, ne)));
  } else if (eh) {
    MIR_reg_t state = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "state");
    MIR_reg_t code = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "code");
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, state),
                                          MIR_new_int_op(ctx, 0x1234)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, code),
                                          MIR_new_int_op(ctx, 7)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_AIWN_THROW, MIR_new_reg_op(ctx, state),
                                          MIR_new_reg_op(ctx, code)));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, r),
                                          MIR_new_int_op(ctx, 0)));
  } else if (memory64) {
    /* Store and reload above 4 GiB.  An i32.truncating emitter aliases this
       to offset 0x10 and the browser test detects the wrong result. */
    MIR_reg_t addr = MIR_new_func_reg(ctx, f->u.func, MIR_T_I64, "addr");
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, addr),
                                          MIR_new_int_op(ctx, INT64_C(0x100000010))));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV,
                                          _MIR_new_var_mem_op(ctx, MIR_T_I64, 0, addr, MIR_NON_VAR, 0),
                                          MIR_new_int_op(ctx, INT64_C(0x1122334455667788))));
    MIR_append_insn(ctx, f, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, r),
                                          _MIR_new_var_mem_op(ctx, MIR_T_I64, 0, addr, MIR_NON_VAR, 0)));
  }
  MIR_append_insn(ctx, f, MIR_new_ret_insn(ctx, 1, MIR_new_reg_op(ctx, r)));
  MIR_finish_func(ctx);
  MIR_finish_module(ctx);

  size_t len = 0;
  uint8_t *bytes = MIR_wasm_emit_module_ex(ctx, f, &len,
                                            yield || setjmp ? MIR_WASM_EMIT_SHARED_MEMORY : 0);
  if (!bytes || !len) {
    fprintf(stderr, "MIR_wasm_emit_module failed\n");
    return 1;
  }
  FILE *fp = fopen(out, "wb");
  if (!fp) { perror("fopen"); return 1; }
  fwrite(bytes, 1, len, fp);
  fclose(fp);
  printf("wrote %s: %zu bytes\n", out, len);
  MIR_finish(ctx);
  return 0;
}
