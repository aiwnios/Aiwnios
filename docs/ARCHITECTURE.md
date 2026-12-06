# Aiwnios Architecture Overview

## Compiler Pipeline

Aiwnios compiles HolyC from both the stage-0 C frontend and the self-hosted
HolyC compiler through a unified flat IR (`c/cir.h` / `CLFlatNode`) into either
**MIR** (default) or **Cranelift** (`-DAIWN_BACKEND=CRANELIFT`):

```
HolyC Source (.HC)
  └─► Parser & Flat CIR (c/parser.c, c/optpass.c, Src/AIWNIOS_CodeGen.HC)
        └─► OptPassFinal() → CL_Compile()
              ├─► MIR (c/backend.c, vendor/mir/ — C++17 + Abseil aegraph)
              │     ├─► Native x86_64 / AArch64 / RISC-V (mir-gen-*.c)
              │     └─► WebAssembly 64-bit (mir-gen-wasm.c)
              └─► Cranelift (c/cl_bridge.c, cranelift_backend/)
                    ├─► Native x86_64 / AArch64 / RISC-V
                    └─► WebAssembly 64-bit (wasm_export.rs)
```

- **AOT Bootstrap (`-b` / `-db`)**: Compiles `Src/` into `HCRT2.BIN` + `HCRT2.DBG.Z`.
  - When built with `-DAIWN_WASM_HCRT=ON`, the native compiler emits a single bundled WebAssembly module (`HCRT2.BIN`, magic `WASM`) containing all ~8,482 kernel functions starting at table base `0x100000`.
- **JIT Compilation**: At runtime (both native and WASM), HolyC code is compiled on demand via MIR. On WASM, newly JITted functions are instantiated into the shared `WebAssembly.Table` and lazily linked into worker threads when called.

### MIR backend layout

`c/backend.c` owns `CL_Compile` and includes the private implementation
under `c/backend/` as one translation unit. This keeps state and helper symbols
private and preserves the compiler's ability to inline hot builders without LTO.

| Files | Responsibility |
|---|---|
| `options.inc`, `state.inc`, `context.inc` | Compiler options, private types, error handling, and per-thread MIR context |
| `mir_builder.inc`, `values.inc` | Instruction construction, scratch space, value representation, registers and arithmetic |
| `data.inc`, `calls.inc`, `wasm.inc` | Inline assembly and data relocation, ABI and call metadata, WASM bundles and backedge polling |
| `compile.inc`, `lower.inc`, `codegen.inc` | Compile lifecycle and frame preparation, RPN lowering, then generation and publication |

## WebAssembly Runtime Design

### Memory & Threading
- Compiled with Emscripten (`memory64`, `multi_memory`, `pthreads`, `JSPI`, `exnref`, `simd128`, `tail_call`).
- Core 0 runs on the main browser/Node thread; additional TempleOS cores (`MP`) run on Web Workers / `worker_threads` sharing the linear memory and `wasmTable`.
- Platform-specific concurrency, memory, and debugger backends are isolated under `c/platform/`:
  - `c/platform/multic_wasm.inc`, `multic_posix.inc`, `multic_win32.inc`
  - `c/platform/mem_wasm.inc`, `mem_bsd_wx.inc`, `mem_win32.inc`, `mem_posix.inc`
  - `c/platform/dbg_wasm.inc`, `dbg_posix.inc`, `dbg_win32.inc`

### Timer-Driven Break Polling (Zero Spin-Counter Overhead)
- Instead of counting loop iterations on every backedge, `aiwn_clock_thread` (`c/main.c`) tracks `aiwn_wasm_last_yield_us` and sets a shared atomic byte `aiwn_wasm_poll_flag = 1` only if a core runs >50 ms without yielding.
- Keyboard `Ctrl+Alt+C` / `Ctrl+Alt+X` in `wasm/runtime_glue.js` also sets `aiwn_wasm_poll_flag = 1` immediately.
- Hot JIT loop backedges (`c/backend/wasm.inc`) emit a single byte load + branch; normal yielding code (`Sleep`, `Yield`, frame boundaries) resets the timestamp via `AiwnWasmTouchYield()`.

### Fast WASM FFI (`c/wasm_state.c`)
- **Pure-WASM direct calls**: Calls to generated code pointers (`>= 0x100000`) invoke the WASM table directly without JS trampoline overhead (with a worker late-link guard for Core 1 JIT slots).
- **Direct-indexed C-import table**: `aiwn_cimport_fast[4096]` provides O(1) lookup for C runtime imports without hash probing or double `argv` copies.
- **Direct C dispatch for naked math/call imports**: `CL_Sin`, `CL_Cos`, `CL_Tan`, `CL_Atan`, `CL_Pow`, `GetRBP`, `Call`, and `CallArgs` dispatch directly in C.

### Slim Runtime & Gzipped Runtime Assets
- `aiwnios.wasm` (~1.7 MB) contains only compiled C/C++ runtime code — no embedded filesystem assets.
- `HCRT2.BIN.gz` (~3.8 MB) and `assets.pack.gz` (~21 MB, `APAK` binary archive built by `wasm/pack_assets.py`) are fetched and gunzipped in parallel (`DecompressionStream('gzip')` in browsers, `zlib.gunzipSync` in Node) and mounted into `Module.FS` during `preRun`.
