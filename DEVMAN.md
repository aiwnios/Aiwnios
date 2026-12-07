# Aiwnios Developer Manual

This manual describes the current compiler and runtime architecture of Aiwnios: the unified flat IR (`CIR`), the shared `CL_*` bridge, the two selectable codegen backends (**MIR** and **Cranelift**), target capability abstractions, and the native/WebAssembly runtime layers.

For build/test scripts and benchmarks, see [docs/INDEX.md](docs/INDEX.md) and [docs/BUILD_AND_TEST.md](docs/BUILD_AND_TEST.md). For the full NATIVE wasm64 runtime and in-browser JIT architecture, see [docs/WASM_ARCHITECTURE.md](docs/WASM_ARCHITECTURE.md).

---

## 1. End-to-End Compiler Pipeline

Aiwnios has two frontends (the stage-0 C bootstrap compiler in `c/` and the self-hosted HolyC compiler in `Src/`) that both emit the **same unified flat IR** and compile through a single backend contract (`OptPassFinal` → `CL_Compile`):

```
HolyC Source (.HC)
  ├─► Stage-0 C frontend:      c/lex.c -> c/parser.c -> c/optpass.c
  └─► Self-hosted frontend:    Src/Lex.HC -> Src/Prs*.HC -> Src/AIWNIOS_CodeGen.HC
                                         │
                                         ▼
                       Unified Flat IR (c/cir.h / CLFlatNode)
                       Zero-copy arena (CIRArray / CLIrArray)
                                         │
                                         ▼
                  Shared Bridge (c/cl_bridge.c, c/cl_bridge/*.inc)
                  OptPassFinal() -> SetWriteNP / CL_Compile / AIWN_CLEAR_CACHE
                         ┌───────────────┴───────────────┐
                         ▼                               ▼
             AIWN_BACKEND=MIR (default)      AIWN_BACKEND=CRANELIFT
             c/backend.c + c/backend/*.inc   cranelift_backend/src/lib.rs
             vendor/mir/ (strict C++17 +     vendored cranelift-codegen +
             Abseil aegraph mid-end)         wasm_export.rs
                         │                               │
                         └───────────────┬───────────────┘
                                         ▼
           x86_64 | aarch64 | riscv64 | wasm64-unknown-unknown (AOT + JIT)
```

- **AOT Bootstrap (`aiwnios -b` / `-db`)**: Stage-0 compiles `Src/` into `HCRT2.BIN` + `HCRT2.DBG.Z`. With `-DAIWN_WASM_HCRT=ON`, a native host build emits a single-module WebAssembly `HCRT2.BIN` bundle (`~8,482` kernel functions starting at table base `0x100000`).
- **JIT Compilation**: Runtime statements, `#exe` blocks, and games (`Talons`, `Varoom`, `zRun`, `TOOM`, etc.) compile on demand through the exact same `OptPassFinal` → `CL_Compile` entrypoint.

---

## 2. Unified Flat IR (`c/cir.h` & `c/cl_bridge.h`)

The legacy per-architecture `*_backend.c` emitters and RPN register-spilling passes (`SpillsTmpRegs`, `PushTmpDepthFirst`, `SetKeepTmps`) have been removed.

1. **Chunked arena layout (`c/cir.h`, `c/cir.c`)**:
   - IR nodes live in chunked contiguous arrays (`CIRArray`, `CIR_CHUNK_SZ = 32` nodes per chunk) of `CIRNode` structs. Chunks never move, so `CIRNode *` stays valid across appends; deleted nodes are tombstoned rather than freed.
   - Physical links (`next`, `prev`) are reverse execution order; `order[]` stores the dense **execution-order** list of live arena indices (`order[0] = 0` sentinel), and tree links (`fwd`, `arg1`, `arg2`, `callee`) are physical arena indices resolved via `CL_IrLink()`.
2. **Zero-copy backend view (`c/cl_bridge.h`)**:
   - `CLFlatNode` is a byte-identical mirror of `CIRNode` enforced by `_Static_assert`s on `sizeof` and field offsets (`op`, `integer`, `misc3`, `misc4`).
   - `CL_IrNode(a, exec)` and `CL_IrPrevExec(a, exec)` walk the live execution order directly without copying node data.
3. **Stage 3 direct IR handoff (`c/direct_handoff.c`, `c/hc_ir_mirror.h`)**:
   - The old per-node `__HC_ICAdd_*` FFI builders are **completely gone**.
   - HolyC's self-hosted compiler (`Src/AIWNIOS_CodeGen.HC:AiwniosCompile()`) builds the exact same `CIRArray` / `CIRNode` layout directly in HolyC (layout-checked against `c/hc_ir_mirror.h`), fills a `CHandoffMeta` (`HcHandoffMeta`), and crosses into C **once** via `__HC_DirectHandoff(&meta)`.
   - `__HC_DirectHandoff()` adopts the HolyC `CIRArray` as `cc2->ir` (registered via `CIR_BorrowAdd()` so `CIR_Del()` never frees HolyC-owned chunks), attaches inline-asm relocations (`asm_reloc_take()`) to `IC_RAW_BYTES` nodes, and hands straight off to `__HC_Compile()` → `OptPassFinal()`.
4. **Single `OptPassFinal` boundary (`c/cl_bridge/runtime.inc`)**:
   - `OptPassFinal()` wraps `CL_Compile()` with macOS Apple Silicon `MAP_JIT` write-protection (`SetWriteNP(0)` / `SetWriteNP(old)`) and hardware instruction-cache invalidation (`AIWN_CLEAR_CACHE`) for all native targets.

---

## 3. Code Generation Backends

Select the backend at CMake configure time with `-DAIWN_BACKEND=MIR` (default) or `-DAIWN_BACKEND=CRANELIFT`. Both backends are supported across `x86_64-linux` (GCC and Clang), `x86_64-mingw-w64`, `x86_64-freebsd`, `aarch64-linux`, `aarch64-darwin`, `riscv64-linux`, and `wasm64-unknown-unknown`. The **only** targets that reject `AIWN_BACKEND=CRANELIFT` are `x86_64-openbsd` and `x86_64-netbsd` (whose mandatory W^X dual RX/RW mapping is implemented only in MIR).

### 3.1 MIR Backend (`c/backend.c`, `c/backend/*.inc`, `vendor/mir/`)

- `c/backend.c` is a single translation unit that includes `c/backend/*.inc`:
  - `options.inc`, `state.inc`, `context.inc`: options, per-thread MIR context, error handling.
  - `mir_builder.inc`, `values.inc`: MIR instruction builders, value/register representation, arithmetic, bitops.
  - `data.inc`, `calls.inc`, `wasm.inc`: inline-asm/data relocations, native ABI calls, WASM bundle/epoch-poll hooks.
  - `compile.inc`, `lower.inc`, `codegen.inc`: compile lifecycle, `CIR` → MIR lowering, codegen, and publication.
- `vendor/mir/mir.cc` and `vendor/mir/mir-gen.cc` compile as **strict C++17** (no `-fpermissive`) under GCC, Clang, AppleClang, and Emscripten.
- **Unconditional aegraph mid-end**: `vendor/mir/mir-egraph.h` (backed by Abseil's `flat_hash_map`/`flat_hash_set`) is the sole level-2 mid-end; MIR's legacy GVN, copy-propagation, DSE, SSA-DCE, and LICM passes have been stripped.
- **Target generators**: `vendor/mir/mir-gen-x86_64.c`, `mir-gen-aarch64.c`, `mir-gen-riscv64.c`, `mir-gen-wasm.c`.

### 3.2 Cranelift Backend (`cranelift_backend/`)

- Rust staticlib (`libcranelift_backend.a`) built via Cargo from `c/CMakeLists.txt` using the vendored `cranelift-codegen` fork (`cranelift_backend/vendor/`) with inline-asm, explicit register-variable pinning, and Cranelift-owned relocation finalization.
- Key modules:
  - `src/lib.rs`: `CL_Compile` entrypoint, `CIR` → CLIF lowering, relocation finalization, `IC_NOP` fast path.
  - `src/arch.rs`: Rust mirror of `c/aiwn_arch.h` (`CallConv`, `TLS_REG`, `TLS_SCRATCH_REG`, `PINNED_GPR`, `regvar_reg`).
  - `src/inline.rs`: HolyC function inlining heuristics on CLIF.
  - `src/hash.rs`: Per-task symbol table (`hashbrown`).
  - `src/wasm_export.rs`: Standalone CLIF → WebAssembly emitter for both AOT bundles (`--features wasm-hcrt`) and `wasm64-unknown-unknown` in-browser JIT.
- `build.rs` extracts `IC_*`, `ICF_*`, `CMT_*`, `RT_*`, `CLSF_*`, and `HTT_*` constants directly from `c/aiwn_lexparser.h` and `c/aiwn_hash.h` so Rust and C never drift.

---

## 4. Architecture & OS Abstractions

Target capabilities are centralized rather than scattered across ad-hoc checks:

- **C/C++**: `c/aiwn_arch.h` (fed by `c/generated.h` from CMake) defines `AIWN_ARCH_*`, `AIWN_OS_*`, `AIWN_CAP_*`, `AIWN_CLEAR_CACHE`, and `aiwn_regvar_valid()`.
- **Rust**: `cranelift_backend/src/arch.rs` mirrors the same target ABI and register rules.
- **Platform runtime**: `c/platform/` isolates OS-specific multicore and debugger implementations (`multic_posix.inc`, `multic_win32.inc`, `multic_wasm.inc`, `dbg_wasm.inc`).
- **Calling conventions & TLS**:
  - `x86_64`: SysV on Linux/FreeBSD/OpenBSD/NetBSD (`%gs:0xF0`/`0xF8`, or `%fs` on OpenBSD/NetBSD W^X); Microsoft x64 fastcall on Win64.
  - `aarch64`: AAPCS64 on Linux, `AppleAarch64` on Darwin; `x28` is globally reserved (`-ffixed-x28`) for HolyC `__fsgs[2]` TLS (`x18` is additionally reserved on Darwin).
  - `riscv64`: RV64IMAFDC / LP64D SysV; `Fs`/`Gs` live in native `tp`-relative `__thread` slots.
  - `wasm64`: NATIVE wasm64 (zero CPU emulation) using `memory64`, `table64`, JSPI, shared-memory pthreads, `exnref`, `multi-memory`, `tail-call`, and `simd128`; `Fs`/`Gs` are per-worker `_Thread_local` slots (see [docs/WASM_ARCHITECTURE.md](docs/WASM_ARCHITECTURE.md) for full details).

---

## 5. Adding a New `IC_*` Opcode

Because `__HC_ICAdd_*` builders no longer exist and both frontends emit `CIRNode` directly, adding a new opcode (for example `IC_SQR`) is self-contained:

1. **Declare the opcode & emit `CIRNode` in both frontends**:
   - Add `IC_SQR` to the `IC_*` enum in `c/aiwn_lexparser.h` and handle it in `c/parser.c` (`ICFwd`, `ParserDumpIR`, `DolDocDumpIR`, `AssignRawTypeToNode`, and the parser/optpass emission site).
   - Emit the matching `CIRNode` (`op = IC_SQR`) in `Src/AIWNIOS_CodeGen.HC` (`AiwniosCompile`). No per-opcode C/HolyC FFI binding is needed because `__HC_DirectHandoff` passes the `CIRArray` directly.
2. **Lower in MIR**:
   - Handle `IC_SQR` in `c/backend/lower.inc` (and `c/backend/wasm.inc` if it needs custom WASM lowering).
3. **Lower in Cranelift**:
   - `cranelift_backend/build.rs` automatically imports `IC_SQR` from `c/aiwn_lexparser.h`.
   - Handle `IC_SQR` in `cranelift_backend/src/lib.rs` (and `cranelift_backend/src/wasm_export.rs` if it requires a special WASM lowering).
4. **Verify both backends**:
   - `./scripts/test-native.sh --backend MIR`
   - `./scripts/test-native.sh --backend CRANELIFT`
   - `(cd cranelift_backend && cargo test --lib)`
   - `./scripts/build-wasm.sh && ./scripts/test-wasm.sh`
