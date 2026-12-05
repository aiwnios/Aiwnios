# WASM instrumentation inventory (remove before integration)

The objective requires excess instrumentation to be removed.  This is the
authoritative list as of the bundle work; line numbers shift, so grep the
markers.  Nothing here may be shipped in the final tree.

## Must remove

| Where | Marker | What it does |
|---|---|---|
| `vendor/mir/mir-gen-wasm.c` | `AIWNDBG: publish this aux function's table index`, `module-entry chain`, `reset per-call dispatch-pass counter`, `pc=0`, `iteration counter + pc for the hang poller` | Writes probe words 72/80/88/96/264/272 in **program linear memory** on every function entry and every dispatch iteration.  This is a large hot-path cost (unguarded stores/loads around every MIR instruction) and must go. |
| `vendor/mir/mir-gen-wasm.c` | `CDBG` MIR dump (CirOrderEnsure/COCPopNoFree) | Per-function MIR dump on stderr. |
| `vendor/mir/mir-gen-wasm.c` | `AIWN_FFI_IMM callee=` | Debug print in the call lowering. |
| `c/main.c` | `AIWN STMT %s ln=...` in `BootAiwnios` | Per-statement bootstrap marker (also floods the console). |
| `c/main.c` | `AIWN ExitAiwnios code=...`, `AIWN BootAiwnios returned`, `AIWN Load returned` | Bootstrap exit-path instrumentation.  Keep a single clear fatal only if a real error path needs it. |
| `c/wasm_state.c` | `AiwnWasmDumpTasks` / `TD[TRAP]` ring dump | CTask ring dump for traps. |
| `c/wasm_state.c` | `AiwnWasmSetCompileName` + `Module.aiwnCompileName`/`aiwnCompileRing` | BADFFI diagnostics. |
| `c/loader.c` | `IMPORTSYM` probe | Symbol-resolution probe. |
| `wasm/runtime_glue.js` | `BADFFI`, `BIGMOD`, `MODB64`, `aiwnFfiRing`/`aiwnFfiLog`, `aiwnLinkCount` | FFI/module diagnostics; the base64 module dump is very expensive. |
| `wasm/runtime-bootstrap.html` / `wasm/run.html` | `SLOTS`, `FFIRING`, `TD dump`, hang poller output | Page-level probes.  A minimal error banner may stay, but no per-frame dumps. |
| `Src/LexLib.HC` | `AIWNDBG: cyclic tree walk` | Parser probe. |
| `Src/AIWNIOS_PrsExp.HC` | `AIWNDBG: integer-only probe` | Expression probe. |
| `Src/PrsStmt.HC` | `AIWNDBG: label/keyword lookup probe` | Resolution probe. |
| `Src/CMain.HC`, `Src/AIWNIOS_CodeGen.HC` | `AOTWRITE pre/post`, `AOTERRS pre` | Writer progress prints. |

## Keep (real diagnostics, not probes)

- `AIWN MALLOC-OOM` / `AIWN PAG-OOM` / `AIWN MALLOC-BIG-OOM` (`c/mem.c`):
  genuine allocation failures; rate-limited.  Keep.
- `AIWN FATAL: ...` messages added for arena/bundle/loader failures: these are
  hard errors, keep (message text should be user-facing, not debug).
- `AIWN_SCDBG` / `AIWN_CL_DEBUG` / `AIWN_DUMP_IR` env-gated developer flags:
  off by default; keep.
- `CIR`/`CirOrder` CDBG dump for `CirOrderEnsure` is part of the above CDBG
  removal (delete the whole block).

## Probe ABI to delete with the probes

The aux module probe slots are part of the generated code's memory layout only
by convention (absolute addresses in program memory):

```
72  = this module's table index
80  = current dispatch pc
88  = per-call iteration counter
96  = dispatch-pass counter
264 = last entered function index
272 = previous entered function index
```

Nothing outside the probes reads them; after removal, `__aiwn_table_index`
(the imported global) is still needed for self-references, but the
scratch[0] late-link index is written by the module start function (JIT can
keep it; the bundle has no start function and does not need it).

## After removal

1. `wasm/build.sh` (must relink so embedded sources update).
2. `wasm/run_bootstrap.sh` → `Errs:0`, one-module image.
3. `wasm/run_gui.sh` → no trap; screenshot.
4. Measure: bootstrap wall time and a GUI frame budget before/after; removing
   the per-instruction probes is expected to be a visible win.
