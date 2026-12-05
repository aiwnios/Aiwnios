# WASM feature set for the MIR WASM backend — flags, encodings, support, utility

Worktree `/tmp/opencode/wasm-impl`.  Toolchain: emcc 7.0.1-git
(`ac0578743420bcbe9a4f77d0b6599c25f8d43702`), WABT 1.0.42, Chromium
158.0.8127.88, Firefox 161.0, Node v26.13.1.  All browser results below were
captured on `DISPLAY=:99` (Xvfb) only, never `:0`.  Evidence:
`wasm/evidence/features-chromium.txt`, `wasm/evidence/features-firefox.png`,
`wasm/features_sync.html`, `wasm/features/*.wat` / `*.wasm`.

## 1. What was actually tested

For each feature, `wasm/features/<name>.wat` defines the minimal feature
encoding; `wat2wasm --enable-all` produces the module; `features_sync.html`
decodes an embedded base64 copy, calls `WebAssembly.validate()` **and**
`new WebAssembly.Instance()` (with the required imports).  Because Firefox's
headless screenshot fires before `fetch()` resolves, the page uses embedded
module bytes so the result is fully synchronous.

| Feature module | Chromium 158 result | Firefox 161 result |
|---|---|---|
| mutable_globals | validate=true instantiate=OK | validate=true instantiate=OK |
| multi_value | OK / OK | OK / OK |
| sign_ext | OK / OK | OK / OK |
| sat_fp_to_int (nontrapping fptoint) | OK / OK | OK / OK |
| bulk_memory | OK / OK | OK / OK |
| reference_types | OK / OK | OK / OK |
| simd128 | OK / OK | OK / OK |
| relaxed_simd | OK / OK | OK / OK |
| tail_call | OK / OK | OK / OK |
| extended_const | OK / OK | OK / OK |
| exceptions_exnref | OK / OK | OK / OK |
| threads (shared memory + atomic) | OK / OK | OK / OK |
| memory64 | OK / OK | OK / OK |
| multi_memory | OK / OK | OK / OK |
| js_string_builtins | OK / OK | OK / OK |
| typed_funcrefs | OK / OK | OK / OK |

JS-API facts captured in the same runs: `crossOriginIsolated=true` on the
COOP/COEP server (`wasm/serve.py ... isolated`), `typeof SharedArrayBuffer ===
'function'`, `typeof Atomics.wait === 'function'`, and
`typeof WebAssembly.Suspending === 'function'` in **both** browsers.  The
GC feature could not be encoded by the installed WABT 1.0.42 (`struct.new`
is rejected even with `--enable-all`), so no browser claim is made for GC;
the §3 assessment is based on source-level evidence and official docs only.

Published support (web.status.dev / WebAssembly feature matrix, checked
2026-11-30): exnref since Chrome 137 / Firefox "not available" in that
matrix but **present in the installed Firefox 161 test**; JSPI since Chrome
137 (Firefox behind a flag in the 2025 article, but the installed Firefox
161 exposes `WebAssembly.Suspending`); memory64 since Chrome 133 / Firefox
133; multi-memory since Chrome/Firefox 120; typed function references since
119/120; GC since 119; JS string builtins since 130/134; SIMD since 91;
bulk-memory since 75/79; reference types since 96/79; mutable globals since
~79/70; tail-call since Chrome 112 / Firefox 121; relaxed SIMD since Chrome
114 / Firefox 116; sign-ext and nontrapping fptoint shipped in 2019–2020.
Our measured 158/161 results cover the user's target floor of Chromium 137+
/ Firefox 145+ except where noted.

## 2. Encodings / flags per feature

"Emitter encoding" means what `vendor/mir/mir-gen-wasm.c` or the WAT probe
actually writes; "emcc flag" is the compiler/linker flag used or planned.

| Feature | Emitter encoding / WAT | emcc / em++ flag used by this tree |
|---|---|---|
| bulk-memory | `memory.copy`, `memory.fill`, passive elem; `table.init` = misc `0xfc 0x0c`, `table.grow` = `0xfc 0x0f` (§`MIR_wasm_emit_module` patch fn) | `-mbulk-memory` (LLVM default in emcc 7; explicit flag planned), linker `-sWASM=1` |
| multivalue | blocktype index into type section (`type 1` has one result); probe uses `(func (result i32 i32))` | `-mmultivalue` |
| mutable-globals | `global` section with mutability byte `0x01`; emitted patch fn keeps `base` as a **local**, not global | LLVM emits mutable globals by default; no flag needed |
| reference-types | `ref.null funcref` (`0xd0 0x70`), funcref table import (`0x01 0x70`), `call_indirect 0x11 <type> 0x00` | `-mreference-types` (default in emcc 7) |
| sign-ext | `i64.extend_i32_s` opcode `0xad` (probe) | `-msign-ext` (clang default) |
| nontrapping-fptoint | `i32.trunc_sat_f64_s` (probe) | `-mnontrapping-fptoint` (clang default) |
| relaxed-simd | `i8x16.relaxed_swizzle` (probe) | `-mrelaxed-simd -msimd128` |
| simd128 | `v128.const` / `v128` valtype `0x7b` (probe) | `-msimd128` |
| tail-call | `return_call` opcode `0x12` (probe) | `-mtail-call` |
| extended-const | `global.get` inside a global init expr (probe imports an immutable global) | `-mextended-const` |
| exception-handling + exnref | `tag` section `0x0d`; `throw` `0x08`; `try_table` `0x1f` with `catch_ref` clause `0x01`; exnref valtype `0x69`; MIR tag payload `(i64 state,i64 code)` | `-fwasm-exceptions` (final EH) / clang `-mexception-handling` |
| threads | shared memory limits flags `0x03`, `i32.atomic.load` (`0xfe 0x10 0x02 0x00`) | `-pthread -sUSE_PTHREADS=1 -mbulk-memory -sWASM=1` plus COOP/COEP |
| memory64 | memory valtype `i64`, `i64.load` `0x29`, `memory64` limits flag; **required by this port** because HolyC pointers are 64-bit (`c/hc_ir_mirror.h` static assertions) | `-sMEMORY64=1` (added globally in `CMakeLists.txt`; verified: without it the layout assertions fail under emcc) |
| promise integration (JSPI) | JS API `WebAssembly.Suspending` / `WebAssembly.promising` (probe) | `-sJSPI=1` (planned for Worker glue) |
| JS string builtins | import `"wasm:js-string" "concat"` (probe) | `-sWASM=1 -sJS_STRING_BUILTINS=1` (planned) |
| typed function refs | `(ref $t)` type, `call_ref $t` opcode `0x14` (probe) | `-mreference-types -mtyped-function-references` |
| multi-memory | second `memory` in module, `memory.copy 1 0` (probe) | `-mmulti-memory` |
| GC | `struct` type + `struct.new` (probe could not be encoded by WABT 1.0.42) | `-mgc` (not used; see §3) |

Late-link modules from `mir-gen-wasm.c` currently import `env.memory` and
`env.__indirect_function_table`, emit a passive element segment (section 9,
flags `0x01`) and a `start` section (id 8) whose patch function grows the
table and writes the new index into linear memory.  The generated module's
The generated `jit` signature is `(i64 x16) -> i64`; arguments and results use
i64 bit containers and unused slots are zero-filled. Standalone probes use an
i32 table; full Emscripten memory64 modules import its table64 and therefore
use i64 table indices for `table.grow`/`table.init` and `call_indirect` (the
relocation slot still stores the small index as i32).

## 3. Utility assessment for Aiwnios

### 3.1 Rejected: WASM GC

The user's suspicion is correct, and source-level evidence confirms it.
Aiwnios' allocator is an explicit, pointer-identity-based heap: `c/mem.c`
implements `MAlloc`/`Free`/`MSize` over `CMemUnused`/`CMemBlk` headers, `CGuard`
pages and per-task heaps; `CHeapCtrl` is passed through `A_CALLOC`/`A_FREE`
and the compiler's IR arena (`c/aiwn_lexparser.h`'s `CIRArray`).  HolyC code
stores raw 64-bit pointers in `CHashFun.fun_ptr`, `CTask.context_save_area`,
`CBpt.addr`, etc., and relies on stable addresses across `Free`/realloc of
unrelated objects, on `MemGetWritePtr`/`MemGetExecPtr` aliasing, and on
explicit `Free` of `CTask`/`ABCState`-like saved contexts.  Wasm GC offers
only `struct`/`array` heap types with automatic collection; it cannot model
pointer arithmetic into the middle of an allocation, manual lifetime, the
linear-memory frame, or relocations into generated code.  Hybrid use would
require a tracing bridge between GC-managed and linear-memory objects — the
same problem TempleOS-style explicit memory management is designed to avoid.

**Possible exception (investigated, still rejected for now):** short-lived
compiler IR nodes (`CRPN`/`CLFlatNode`) are allocated then bulk-freed per
function, so they superficially look GC-friendly.  But `WASM_Compile`
borrows them through `CL_IrArrayBuild()` into chunks that must remain live
until JS late-linking completes asynchronously; a GC-managed IR arena would
either need explicit roots (defeating the point) or force a full barrier
protocol across the C/Rust/JS boundary.  Keep IR in linear memory.

### 3.2 Essential: exception handling (exnref) + JSPI for `Yield()`/debugger

`Src/Sched.HC:57-142` implements `Yield()` with
`AIWNIOS_SetJmp(Fs->context_save_area)` / `AIWNIOS_LongJmp(...)` over a
saved context struct in linear memory; `Src/KDbg.HC:208-282` (`AiwniosDbgCB`)
unwinds into a debugger task, restores 24 registers and resumes.  In WASM
there is no cross-stack `setjmp`; use two cooperating mechanisms:

1. **exnref EH** carries HolyC `throw('<tag>')` semantics across generated
   functions.  The MIR emitter now has `MIR_AIWN_THROW(state,code)`, a
   module-local tag with `(i64 WasmState*,i64 code)` payload, and a
   `try_table`/`catch_ref` wrapper.  The handler preserves a typed exnref
   local and snapshots state/code at linear-memory offsets 8/16 for the
   debugger.  Browser execution confirms a non-null exnref and exact payload;
   connecting `Src/KExcept.HC` and `AiwniosDbgCB` to this MIR operation is
   still runtime-integration work, not claimed complete.
2. **JSPI** (`WebAssembly.Suspending`/`promising` detected in both browsers)
   lets host asynchronously pause a generated module at a `Yield()`/`Sleep`
   point without rewriting the whole task as CPS.  The Worker owns
   `SharedArrayBuffer` flags for scheduler decisions; JSPI suspends the
   wasm call until the Worker signals resumption.  Fallback (non-isolated):
   poll a shared flag at compiler-inserted backedges/calls, matching stock's
   `bc_interupt`/`BCAwake` design (`c/w_bytecode.c:1813-1880`).

### 3.3 High value: simd128 / relaxed-simd

Concrete targets in this tree:

- `vendor/mir/mir-gen-x86_64.c:3680-3810` — `aiwn_out_memcpy_small`,
  `aiwn_out_memset_small`, `aiwn_out_memcmp_small` (AIWN's <=128-byte builtins,
  currently YMM/SSE2 + GPR tails).  The WASM emitter now lowers these to
  `v128.load`/`v128.store`, `v128.xor`/`v128.or`/`v128.any_true` and exact
  8/4/2/1-byte tails.  `memcpy` selects backward/forward order at runtime for
  memmove overlap safety.  Strict SIMD is intentional for these exact-memory
  operations; relaxed swizzle is not needed by the XOR/OR memcmp accumulator.
- `c/backend.c:529-620, 679-860` — F64 bit-pattern handling (`to_f64`,
  `int_to_f64`, `box_float`, F64 parameter forwarding).  `f64x2` ops plus
  `i64x2.extract_lane` can process two F64 values per instruction in
  generated vector loops; relaxed-simd `f64x2.relaxed_madd` could fuse
  multiply-add in tight math loops.
- Loop unrolling: MIR's optimization level 2 already clones BBs
  (`mir-gen.cc:9829+` `clone_bbs`) and the AIWN egraph combines ops; simd128
  lets the WASM emitter pack consecutive `MIR_ADD`/`MIR_MUL` of independent
  vars into `i64x2.add`/`i64x2.mul` after the egraph exposes the parallelism.

### 3.4 High value: threads / SharedArrayBuffer / Atomics

Stock WASM uses `mp_cnt()==1`; the assessment §7.1 requires real
`Yield()`/task cycling.  The emitter now supports shared memory64 imports
(limits `0x07`) and `MIR_AIWN_YIELD(state)`: it saves the dispatch pc and all
MIR pseudo locals into a `WasmState`, returns `MIR_WASM_YIELD_RESULT`, and
resumes them when the host selects that state through memory slot 32.  A
Worker scheduler under COOP/COEP alternates two contexts and records counts
with `Atomics` in a SharedArrayBuffer.  Both browsers complete three yields
per task followed by the correct final value 4; completed states are cleared.

This proves generated-code context round-trips and Worker scheduling.  It is
not yet wired to `Src/Sched.HC`'s task queue, and JSPI is not required by this
cooperative path.  `Atomics.wait` remains Worker-only; main-thread GUI code
must use messages/events rather than blocking.

### 3.5 Required: memory64

The native tree assumes 64-bit pointers: `c/hc_ir_mirror.h` asserts
`sizeof(HcCHash)==24`, `HcCHashClass.size==72`, etc.  Under plain wasm32
these static assertions fail (see `wasm/evidence/wasm-build-memory64.log`);
`-sMEMORY64=1` restores 64-bit `uintptr_t` and makes the layout mirrors
match.  Browser cap is 16 GiB, but Aiwnios' slabs are far below that.
Address-space cost: generated modules use `i64` memory indices and
`i64.load`/`i64.store`.  The MIR emitter now imports a memory64 memory
(limits flag `0x04`), computes base/index/displacement entirely in i64, and
uses an i64 address for the patch function's relocation store.  Function-table
indices remain i32, as required by the table instructions.  The regression
harness stores/reloads at `0x1_0000_0010` in a 4-GiB+64-KiB memory and checks
that offset `0x10` is not aliased; it passes in Chromium 158 and Firefox 161.

### 3.6 Mostly useful: multi-memory, tail-call, typed function refs, extended-const

- **Multi-memory**: a second memory isolates the debugger's saved
  `WasmState` area and the generated-module relocation area from HolyC's
  `T:`-drive/heap; `memory.copy 1 0` bulk-transfers snapshots.  Useful but
  optional — a single memory with reserved regions works.

  **STATUS (2026-12-03): not used yet, and this is now the top
  fragmentation hazard.**  Everything currently shares memory 0: Emscripten's
  stack and libc heap, the 64 MiB wasm stack, the aux scratch/`WasmState`
  area below 1 KiB, the late-link table-index slot at linear address 0, the
  MIR `wasm_data` blobs and the generated code heap.  That overlap is not
  theoretical: the `AIWNDBG` probe slots at 72-272 were overwritten with
  `0x2018B0002018B`-shaped garbage during the HCRT compile, and a failed
  allocation that returns `NULL` scribbles the same region (address 0 is
  valid linear memory in wasm).  The plan is two memories: (1) a
  "runtime/aux" memory for the state areas, reloc scratch and late-link
  metadata, (2) the current C heap/stack, with `memory.copy` for the few
  cross-memory moves.  `multi_memory` is in the required feature baseline
  (Chromium/Firefox OK), and our host glue already builds the aux modules'
  import object, so only the emitter's memory index and the glue need to
  change.
- **Tail-call**: `Src/Sched.HC`'s `TaskContextRestore` and HolyC's
  `return Foo(...)` idiom map to `return_call`; prevents growing the wasm
  call stack across long task chains.  Enable for generated modules.
- **Typed function refs**: `call_ref (ref $t)` removes the `call_indirect`
  bounds/type check for intra-HolyC calls whose signature is known at
  compile time; the late-link table remains untyped for dynamically
  resolved symbols.  Good fit, no semantic conflict.
- **Extended-const**: lets a generated module's data segment initializers
  refer to imported globals (table base, TLS slot offset), reducing the
  patch function's work; validate with the probe's `global.get` init.

### 3.7 Niche but planned: JS string builtins, multivalue, reference-types,
sign-ext, nontrapping-fptoint

- **JS string builtins**: HolyC strings are byte pointers into linear memory;
  no direct mapping to JS strings.  Use only for host-glue paths (converting
  DOM/file names in IDBFS glue) — avoids a JS trampoline per `concat`.
- **Multivalue**: native HolyC `I64/F64` pair returns are already modelled as
  i64 bit patterns (both XMM0 and RAX in the MIR ABI, AGENTS.md); multivalue
  can express `(i64, i64)` returns directly and remove the frame-slot
  workaround in `c/backend.c:830-860`.  Adopt for generated wrappers.

  **STATUS (2026-12-03): not used; the emitter still returns one `i64` and
  rejects `nres > 1` ("multi-result calls are not implemented").**  Concretely
  it would buy: (a) an F64 result returned as `f64` instead of a bit pattern
  that the caller re-interprets, (b) `(state, code)` pairs for the EH
  throw/longjmp payload instead of two linear-memory stores at offsets 8/16,
  (c) the multi-result call cases HolyC currently lowers through a frame
  slot.  It does **not** reduce linear-memory fragmentation — that is the
  multi-memory item above.  Both memories and multivalue are already in the
  minimum feature baseline, so enabling them costs no compatibility.
- **Reference-types**: already mandatory for the late-link `funcref` table.
- **Sign-ext / nontrapping-fptoint**: required for correct `I8/I16` loads and
  `F64 -> I64` conversions without host traps; use the native opcodes
  instead of helper calls.

### 3.8 Not yet usable: promise integration fallback

`WebAssembly.Suspending` exists in both installed browsers, so JSPI is
viable; however `-sJSPI=1` has not been exercised in our emcc build yet.
Until then, Yield uses the cooperative `SharedArrayBuffer` flag + compiler
poll sites described in §3.2/§3.4.  No claim of JSPI correctness is made
beyond the JS API probe.

## 4. Next steps tied to these features

1. ~~Replace the Phase-1 emitter's i32 address truncation with i64 addresses
   (`-sMEMORY64=1`) and re-run the late-link harness.~~ **DONE**, including a
   >4-GiB non-aliasing runtime test in both browsers.
2. ~~Add `tag`/`try_table` and a `WasmState` payload for HolyC exceptions and
   debugger unwind (Phase 3).~~ **Emitter + browser regression DONE**;
   `Src/KExcept.HC`/`AiwniosDbgCB` integration remains.
3. ~~Add v128 lowering for the three small-memory builtins (§3.3).~~ **DONE**,
   including overlap and 127-byte tail tests in both browsers.
4. ~~Wire the Worker + SAB scheduler under COOP/COEP and test Yield cycling.~~
   **DONE** for two generated-MIR tasks; connect it to `Src/Sched.HC` next.
