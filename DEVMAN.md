# Aiwnios Developer Manual

## 1. End-to-End Compiler Pipeline

[The architecture guide](docs/ARCHITECTURE.md) traces a program from
the C seed or HolyC compiler to a native entry, Wasm module or JVM
class. This manual covers the shared data structures and the extension
points. See [the JVM guide](ports/jvm/README.md) for the separate live
lowering inside the JAR.

## 2. Unified Flat IR (`c/cir.h` & `c/aiwn_backend.h`)

The legacy per-architecture `*_backend.c` emitters and RPN register-spilling passes (`SpillsTmpRegs`, `PushTmpDepthFirst`, `SetKeepTmps`) have been removed.

1. **Chunked arena layout (`c/cir.h`, `c/cir.c`)**:
   - IR nodes live in chunked contiguous arrays (`CIRArray`, `CIR_CHUNK_SZ = 32` nodes per chunk) of `CIRNode` structs. Chunks never move, so `CIRNode *` stays valid across appends; deleted nodes are tombstoned rather than freed.
   - Physical links (`next`, `prev`) are reverse execution order; `order[]` stores the dense **execution-order** list of live arena indices (`order[0] = 0` sentinel), and tree links (`fwd`, `arg1`, `arg2`, `callee`) are physical arena indices resolved via `CL_IrLink()`.
2. **Zero-copy backend view (`c/aiwn_backend.h`)**:
   - `CLFlatNode` is a byte-identical mirror of `CIRNode` enforced by `_Static_assert`s on `sizeof` and field offsets (`op`, `integer`, `misc3`, `misc4`).
   - `CL_IrNode(a, exec)` and `CL_IrPrevExec(a, exec)` walk the live execution order directly without copying node data.
3. **Stage 3 direct IR handoff (`c/direct_handoff.c`, `c/hc_ir_mirror.h`)**:
   - The old per-node `__HC_ICAdd_*` FFI builders are **completely gone**.
   - HolyC's self-hosted compiler (`Src/AIWNIOS_CodeGen.HC:AiwniosCompile()`) builds the exact same `CIRArray` / `CIRNode` layout directly in HolyC (layout-checked against `c/hc_ir_mirror.h`), fills a `CHandoffMeta` (`HcHandoffMeta`), and crosses into C **once** via `__HC_DirectHandoff(&meta)`.
   - `__HC_DirectHandoff()` adopts the HolyC `CIRArray` as `cc2->ir` (registered via `CIR_BorrowAdd()` so `CIR_Del()` never frees HolyC-owned chunks), attaches inline-asm relocations (`asm_reloc_take()`) to `IC_RAW_BYTES` nodes, and hands straight off to `__HC_Compile()` → `OptPassFinal()`.
4. **Single `OptPassFinal` boundary (`c/backend/runtime.inc`)**:
   - `OptPassFinal()` wraps `CL_Compile()` with macOS Apple Silicon `MAP_JIT` write-protection (`SetWriteNP(0)` / `SetWriteNP(old)`) and hardware instruction-cache invalidation (`AIWN_CLEAR_CACHE`) for all native targets.

---

## 3. Code Generation Backends

Select `-DAIWN_BACKEND=AIR` (default) or `-DAIWN_BACKEND=CRANELIFT`
in CMake. The Cranelift backend targets native platforms only and is
disabled on OpenBSD and NetBSD.

### 3.1 AIR backend

[The C bridge](c/backend.c) includes the private helpers in `c/backend/`:

- [compile.inc](c/backend/compile.inc) dispatches a typed CIR view.
- [block_lower.inc](c/backend/block_lower.inc) builds AIR blocks, values
  and exits. [calls.inc](c/backend/calls.inc) and [data.inc](c/backend/data.inc)
  handle call and data conventions.
- [wasm.inc](c/backend/wasm.inc) manages Wasm bundle state.
  [jvm_image.inc](c/backend/jvm_image.inc) writes JVM image artifacts.

The actual code generators live in [the pinned submodule](docs/BUILD_AND_TEST.md#air-submodule).

### 3.2 Cranelift Backend (`cranelift_backend/`)

- Rust staticlib (`libcranelift_backend.a`) built via Cargo from `c/CMakeLists.txt` using the vendored `cranelift-codegen` fork (`cranelift_backend/vendor/`) with inline-asm, explicit register-variable pinning, and Cranelift-owned relocation finalization.
- Key modules:
  - `src/lib.rs`: `CL_Compile` entrypoint, `CIR` → CLIF lowering, relocation finalization, `IC_NOP` fast path.
  - `src/arch.rs`: Rust mirror of `c/aiwn_arch.h` (`CallConv`, `TLS_REG`, `TLS_SCRATCH_REG`, `PINNED_GPR`, `regvar_reg`).
  - `src/inline.rs`: HolyC function inlining heuristics on CLIF.
  - `src/hash.rs`: Per-task symbol table (`hashbrown`).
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
2. **Lower to AIR**:
   - Map `IC_SQR` to a multiplication in `c/backend/block_lower.inc`.
     Use the same operand twice so an expression with side effects runs once.
   - If the live JVM accepts this node, mirror its semantics in
     `ports/jvm/runtime/boot/loop/CirLoopLowering.java`.
3. **Lower in Cranelift**:
   - `cranelift_backend/build.rs` automatically imports `IC_SQR` from `c/aiwn_lexparser.h`.
   - Handle `IC_SQR` in `cranelift_backend/src/lib.rs`.
4. **Verify both backends**:
   - `./scripts/test-native.sh --backend AIR`
   - `./scripts/test-native.sh --backend CRANELIFT`
   - `(cd cranelift_backend && cargo test --lib)`
   - `./scripts/build-wasm.sh && ./scripts/test-wasm.sh`
