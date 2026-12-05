# WASM AOT: one module per image instead of one per statement

Status: design note (not implemented). The shipped-image path currently emits
one auxiliary WebAssembly module per AOT compile (one per function or
top-level statement), which is the wrong shape for AOT.

## Why per-function modules are wrong for AOT

Measured on the current bootstrap image (`HCRT2.BIN`, 18.5 MB):

- 7698 modules, average 2.3 KB (types/imports/elem/start repeated per module).
  wasm-validate passes on every sampled module.
- Instantiating them at load costs 7698 `new WebAssembly.Module` +
  `new WebAssembly.Instance` calls.
- Every non-C call goes through the JS `__aiwn_ffi` import, because the wasm
  emitter classifies any call whose callee is a `MIR_import_item` (the AOT
  short-call form) as a host call. For generated callees that is avoidable:
  they share the uniform i64 ABI and can use `call_indirect` (or a direct
  `call` inside a bundle).
- Absolute data addresses (module data and `.STATIC_0` statics) are baked into
  the code, so the loading process must reproduce the build process's linear
  memory layout. We currently do that with a fixed BSS arena
  (`aiwn_wasm_data_arena`, `IET_WASM_DATA`). A bundle makes this unnecessary:
  the module's own data segment is placed at the same offset by the wasm
  engine at instantiation, in both processes.

JIT is different: MIR compiles one function at a time and the function has to
be callable as soon as `MIR_gen` returns, so one module per JIT body is the
natural unit there. AOT has the whole image available before anything runs.

## Target design

- AOT assignments a **stable function id** instead of a live table index:
  `machine_code = AIWN_WASM_BUNDLE_BASE + id`, with `AIWN_WASM_BUNDLE_BASE`
  a constant known to build and load (e.g. 4096; the main module's table is
  ~1025 and JIT appends after the bundle at load).
- The backend keeps the per-thread MIR context (already process-lifetime) and
  accumulates AOT MIR modules/functions. `MIR_gen` still lowers each function
  (level-2 mid-end runs per function), but the wasm emitter appends the
  function body to a bundle builder instead of emitting a fresh module.
- At image write, the bundle builder emits **one** module:
  - one type section (the existing uniform signatures),
  - one import section (env.memory, table, table index, stack pointer, resume
    state, scratch memory, shared exn tag, `__aiwn_ffi`),
  - N function entries (one per AOT function id) plus the single start
    function that publishes `__aiwn_table_index`,
  - one elem section that installs all N functions at
    `AIWN_WASM_BUNDLE_BASE + id`,
  - one code section with all bodies,
  - exports for symbol lookup (`aiwn_symbol_name` -> function index).
- Calls whose callee id is inside the bundle become direct wasm `call`s
  (no table, no JS). Calls to C imports still use `__aiwn_ffi` (they need the
  host signature adapter). Calls to JIT bodies use `call_indirect`.
- Data: emit the bundle's data as one wasm data segment at a fixed offset
  (`AIWN_WASM_DATA_BASE + off`), and keep the encoder's absolute constants in
  that range. Then `IET_WASM_DATA`/the BSS arena can be retired for AOT.

## Migration steps

1. Split `MIR_wasm_emit_module_ex` into a builder (`wb_module_begin`,
   `wb_add_func`, `wb_finish`) so bodies can accumulate. Keep the existing
   single-function entry point on top of it for JIT.
2. In `c/backend.c`, for `b.is_aot`:
   - take the next id from a counter and return `BUNDLE_BASE + id` as
     `machine_code` (no late-link, no table growth);
   - stash the lowered function (or its MIR item) in the bundle builder;
   - do not call the current per-function module emission.
3. Teach AOT call emission to use the callee's bundle id when the target is a
   defined AOT HolyC function (`CHashFun` with a bundle id), emitting a direct
   MIR call. Forward calls remain symbol refs resolved when the bundle is
   finished.
4. Serialise the finished bundle as one `IET_WASM_MODULE`-style entry with
   `want_index = AIWN_WASM_BUNDLE_BASE`; the loader grows the table once,
   instantiates once, and every `IET_MAIN` index resolves through the map.
5. Move data into a data segment (fixed base) and delete the arena entry.
6. Verify: bootstrap twice with `Errs:0 Warns:1696`, native suites, then the
   GUI sprite-spin check on Xvfb `:99` in Chromium and Firefox.

## Interim state

Until this lands, the shipped image uses:
- table padding (`Module.aiwnLateLink(..., wantIndex)` grows the host table to
  each recorded build index, keeping every later index stable), and
- the fixed BSS data arena (`IET_WASM_DATA`), restored before any `IET_MAIN`.

Both are mechanical consequences of per-function modules and disappear with
the bundle.
