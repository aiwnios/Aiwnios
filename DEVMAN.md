# Aiwnios Developer Manual

## 1. End-to-End Compiler Pipeline

[The architecture guide](docs/ARCHITECTURE.md) traces a program from
the C seed or HolyC compiler to a native entry or Wasm64 module. This
manual covers the shared data structures and extension points.

## 2. Unified Flat IR (`c/cir.h` & `c/aiwn_backend.h`)

The legacy per-architecture `*_backend.c` emitters, RPN register-spilling passes (`SpillsTmpRegs`, `PushTmpDepthFirst`, `SetKeepTmps`), MIR, and Cranelift backends have been removed. **AIR** (`vendor/air`) is the sole code-generation backend.

1. **Chunked arena layout (`c/cir.h`, `c/cir.c`)**:
   - IR nodes live in chunked contiguous arrays (`CIRArray`, `CIR_CHUNK_SZ = 256` nodes per chunk via `CIR_CHUNK_BITS = 8`) of `CIRNode` structs. Chunks never move, so `CIRNode *` stays valid across appends; deleted nodes are tombstoned rather than freed.
   - Physical links (`next`, `prev`) are reverse execution order; `order[]` stores the dense **execution-order** list of live arena indices (`order[0] = 0` sentinel), and tree links (`fwd`, `arg1`, `arg2`, `callee`) are physical arena indices resolved via `CL_IrLink()`.
2. **Zero-copy backend view (`c/aiwn_backend.h`)**:
   - `CLFlatNode` is a byte-identical mirror of `CIRNode` enforced by `_Static_assert`s on `sizeof` and field offsets (`op`, `integer`, `misc3`, `misc4`).
   - `CL_IrNode(a, exec)` and `CL_IrPrevExec(a, exec)` walk the live execution order directly without copying node data.
3. **Stage 3 direct IR handoff (`c/cir.c`, `c/hc_ir_mirror.h`)**:
   - The old per-node `__HC_ICAdd_*` FFI builders are gone.
   - HolyC's self-hosted compiler (`Src/AIWNIOS_CodeGen.HC:AiwniosCompile()`) builds the exact same `CIRArray` / `CIRNode` layout directly in HolyC (layout-checked against `c/hc_ir_mirror.h`), fills a `CHandoffMeta` (`HcHandoffMeta`), and crosses into C once via `__HC_DirectHandoff(&meta)`.
   - `__HC_DirectHandoff()` adopts the HolyC `CIRArray` as `cc2->ir` (marking it borrowed so `CIR_Del()` never frees HolyC-owned chunks), attaches inline-asm relocations (`asm_reloc_take()`) to `IC_RAW_BYTES` nodes, and hands straight off to `__HC_Compile()` → `OptPassFinal()`.
4. **Single `OptPassFinal` boundary (`c/backend/runtime.inc`)**:
   - `OptPassFinal()` wraps `CL_Compile()` with macOS Apple Silicon `MAP_JIT` write-protection (`SetWriteNP(0)` / `SetWriteNP(old)`) and hardware instruction-cache invalidation (`AIWN_CLEAR_CACHE`) for all native targets.

---

## 3. AIR Code Generation, Tiered JIT, PGO & Sorting

[The C bridge](c/backend.c) forms one translation unit from the private helper fragments in `c/backend/` (`c/aiwn_backend.h`):

- [`core.inc`](c/backend/core.inc), [`bridge.inc`](c/backend/bridge.inc), & [`targets.inc`](c/backend/targets.inc): shared state, options, symbols, inline-asm relocs, runtime hooks, AOT/JIT bridge, x64 vararg specialization, HCRT LLVM LTO emission, E2K publishing, and `OptPassFinal` publication.
- [`block_lower.inc`](c/backend/block_lower.inc): lowers typed `CIRArray` nodes into AIR blocks, values, loops, switches, branchless `AIR_SELECT` ternaries/Elvis, and exits (`vendor/air/include/air/block_ir.h`), using compact `air_dsl.h`-style `AE_*` lowering macros.
- [`tier.inc`](c/backend/tier.inc) & `vendor/air/include/air/tier.h`: multi-arch multi-tier JIT (`T0` baseline → `T1` lean flags + certified SLP + `FAST` list schedule + live PGO instrumentation → `T2` adds PGO/unroll-gated `CFG_THREAD | VECTOR_SSA | VAR_HOME_REUSE | ICACHE_LAYOUT`, LICM, and `EGRAPH` on non-x86; opt-in `T3` adds remat, graph regalloc, and jump-threading) across `x86_64` SysV/Win64, `aarch64`, `riscv64`, `s390x`, and `e2k`.
- `c/aiwn_pgo.h`, `c/runtime.c` (merged PGO/sound/dbg), [`targets.inc`](c/backend/targets.inc), and `vendor/air/include/air/pgo.h`: 3-phase `AIPGO001` basic-block count + Q16 branch probability PGO pipeline for both AOT (`AIWN_PGO=1`) and live Tier-1→Tier-2 JIT promotion.
- `vendor/air/include/air/sort.h` (`AIR_DEFINE_SORT`): single-source-of-truth stable branchless **Powersort + `probe8` run scanner + adaptive galloping merge + 4-way ping-pong Fluxsort**, included directly across `c/`.
- `c/aiwn_dsl.h`: clean, readable Whitney-style C23 / GNU-C DSL (modeled on `vendor/air/apl/{apl,air}_dsl.h`): `P`/`PV`/`PG`, variadic `DO`/`DOi`/`DOr`/`DO_REV`/`FOREACH_QUE`/`LIST_WALK`/`LIST_WALK_BY`, `SW`/`CS`/`CD`, `ZERO_OBJ`/`ZERO_N`/`ARRAY_LEN`, `AIWN_MIN`/`MAX`/`CLAMP`/`BETWEEN`/`IN`/`SWAP`, `AIWN_LOAD_AS`/`STORE_AS`, `AIWN_VEC_GROW`/`AIWN_VEC_GROW_MIN`, and `AIWN_AUTO_FREE`.

The target code generators themselves live in [the pinned `vendor/air` submodule](docs/BUILD_AND_TEST.md#air-submodule).

---

## 4. Architecture & OS Abstractions

Target capabilities are centralized in pure GNU C23 (`-std=gnu23`) headers rather than generated config files (and the window icon uses `img/aiwnios_logo.bmp` via C23 `#embed` with a `.incbin` fallback for E2K LCC 1.29.16, loaded directly by `SDL_LoadBMP_RW`; `<SDL2/SDL.h>` is decoupled from `c/aiwn.h` into only the 4 files that call SDL):

- **Target/OS predicates**: `c/aiwn_arch.h` derives `AIWN_ARCH_*`, `AIWN_OS_*`, `AIWN_CAP_*`, `AIWN_CLEAR_CACHE`, and `aiwn_regvar_valid()` directly from compiler-predefined macros (zero generated headers).
- **Platform runtime**: `c/platform/` isolates OS-specific memory, VFS, multicore, and debugger implementations:
  - Memory/W^X: `mem_unix.inc` (POSIX/Haiku/Wasm), `mem_bsd_wx.inc` (OpenBSD/NetBSD seqlock L1 + dual B-trees), `mem_win32.inc`.
  - Multicore/Timing: `multic_posix.inc` (3-state futex), `multic_other.inc` (E2K/Haiku/Wasm), `multic_win32.inc` (`NtCreateTimer2`).
  - VFS/I/O: `c/fs.c` + `c/platform/fs_async.inc` (Linux `io_uring` + Windows 11 `IoRing`) + native `ntdll.dll` (`NtCreateFile` / `NtQueryDirectoryFile`) fast path on Windows.
  - Debuggers: `dbg_unix.inc` (POSIX/Haiku/Wasm), `dbg_win32.inc`.
- **Calling conventions & TLS**:
  - `x86_64`: SysV on Linux/FreeBSD/OpenBSD/NetBSD (`%gs:0xF0`/`0xF8`, or `%fs` on OpenBSD/NetBSD/Haiku W^X); Microsoft x64 fastcall on Win64.
  - `aarch64`: AAPCS64 on Linux, `AppleAarch64` on Darwin; `x28` is globally reserved (`-ffixed-x28`) for HolyC `__fsgs[2]` TLS (`x18` is additionally reserved on Darwin).
  - `riscv64`: RV64IMAFDC / LP64D SysV; `Fs`/`Gs` live in native `tp`-relative `__thread` slots.
  - `e2k`: Elbrus 6-wide VLIW with hardware register windows (`%dr0..%dr7`), `e2k_gateway.S`, and NUMA-aware slabs (`e2k_numa.inc`).
  - `s390x`: Big-endian 64-bit ELF ABI with transparent `.u8[0]` sub-word union index reversal (`(N - 1) - k`).
  - `wasm64`: Native wasm64 (zero x86 emulation) using `memory64`, `table64`, JSPI, shared-memory pthreads, `exnref`, `multi-memory`, `tail-call`, and `simd128`; `Fs`/`Gs` are per-worker `_Thread_local` slots (see [docs/WASM_ARCHITECTURE.md](docs/WASM_ARCHITECTURE.md)).

---

## 5. Adding a New `IC_*` Opcode

Because `__HC_ICAdd_*` builders no longer exist and both frontends emit `CIRNode` directly, adding a new opcode (for example `IC_SQR`) is self-contained:

1. **Declare the opcode & emit `CIRNode` in both frontends**:
   - Add `IC_SQR` to the `IC_*` enum in `c/aiwn_lexparser.h` and handle it in `c/parser.c` (`ICFwd`, `ParserDumpIR`, `DolDocDumpIR`, `AssignRawTypeToNode`, and the parser/optpass emission site).
   - Emit the matching `CIRNode` (`op = IC_SQR`) in `Src/AIWNIOS_CodeGen.HC` (`AiwniosCompile`). No per-opcode C/HolyC FFI binding is needed because `__HC_DirectHandoff` passes the `CIRArray` directly.
2. **Lower to AIR**:
   - Map `IC_SQR` in `c/backend/block_lower.inc` (evaluating any side-effecting operand once).
3. **Verify across native, Wasm64, and model checking**:
   - `./scripts/test-native.sh`
   - `./scripts/build-wasm.sh && ./scripts/test-wasm.sh`
   - `./scripts/verify-models.sh --real-only`
