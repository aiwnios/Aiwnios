# Aiwnios Architecture Overview

## Compiler Pipeline

Aiwnios compiles HolyC from both the stage-0 C frontend and the self-hosted
HolyC compiler through a unified flat IR (`c/cir.h` / `CLFlatNode`) into either
MIR (default) or Cranelift (`-DAIWN_BACKEND=CRANELIFT`):

```
HolyC Source (.HC)
  └─► Parser & Flat CIR (c/parser.c, c/optpass.c, Src/AIWNIOS_CodeGen.HC)
        └─► OptPassFinal() -> CL_Compile()
              ├─► MIR (c/backend.c, vendor/mir/: C++17 + Abseil aegraph)
              │     ├─► Native x86_64 / AArch64 / RISC-V (mir-gen-*.c)
              │     └─► NATIVE wasm64 (mir-gen-wasm.c)
              └─► Cranelift (c/cl_bridge.c, cranelift_backend/)
                    ├─► Native x86_64 / AArch64 / RISC-V
                    └─► NATIVE wasm64 (wasm_export.rs)
```

- AOT Bootstrap (`-b` / `-db`): Compiles `Src/` into `HCRT2.BIN` + `HCRT2.DBG.Z`.
  - When built with `-DAIWN_WASM_HCRT=ON`, the native compiler emits a single bundled WebAssembly module (`HCRT2.BIN`, magic `WASM`) containing all ~8,482 kernel functions starting at table base `0x100000`.
- JIT Compilation: At runtime (both native and WASM), HolyC code is compiled on demand via MIR or Cranelift. There is no CPU emulator or bytecode interpreter on any target.

### MIR Backend Layout

`c/backend.c` owns `CL_Compile` and includes the private implementation
under `c/backend/` as one translation unit. This keeps state and helper symbols
private and preserves the compiler's ability to inline hot builders without LTO.

| Files | Responsibility |
|---|---|
| `options.inc`, `state.inc`, `context.inc` | Compiler options, private types, error handling, and per-thread MIR context |
| `mir_builder.inc`, `values.inc` | Instruction construction, scratch space, value representation, registers and arithmetic |
| `data.inc`, `calls.inc`, `wasm.inc` | Inline assembly and data relocation, ABI and call metadata, WASM bundles and backedge polling |
| `compile.inc`, `lower.inc`, `codegen.inc` | Compile lifecycle and frame preparation, RPN lowering, then generation and publication |

### Platform Runtime Isolation

Platform-specific concurrency, memory, and debugger backends are isolated under `c/platform/`:
- `c/platform/multic_wasm.inc`, `multic_posix.inc`, `multic_win32.inc`
- `c/platform/mem_wasm.inc`, `mem_bsd_wx.inc`, `mem_win32.inc`, `mem_posix.inc`
- `c/platform/dbg_wasm.inc`, `dbg_posix.inc`, `dbg_win32.inc`

## WebAssembly Architecture (NATIVE wasm64)

The full NATIVE wasm64 runtime design (on-demand runtime JIT via `WebAssembly.Module` + `table64`, worker late-linking from the shared `aiwn_jit_reg` linear-memory registry, passive data rewriting for worker AOT instantiation, JSPI cooperative task stacks and per-task frame-top isolation, `exnref` `try_table`/`catch_ref` exception unwinding, timer-driven hot-loop break polling, host signature recovery via `aiwnWasmReader`, and slim 1.7 MB packaging) has its own dedicated document:

See **[WASM_ARCHITECTURE.md](WASM_ARCHITECTURE.md)**.
