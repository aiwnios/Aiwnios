# TLA+ source-binding report

`tests/specs/check_constants.py` enumerates **every** `.tla` in `tests/specs/` and every AIR
spec in `vendor/air/specs/` and requires each one to be either **source-bound**
or an **explicitly allowlisted abstract model** with a documented reason. A new
spec, cfg file, cfg constant or hardcoded numeric constant that is neither is a
hard failure. The dispositions live in `tests/specs/tla_bindings.json`.

```sh
python3 scripts/gen-tla-bindings.py          # regenerate tests/specs/GeneratedBindings.tla
python3 scripts/gen-tla-bindings.py --check  # fail if the checked-in module is stale
python3 tests/specs/check_constants.py             # full binding check
```

## Generated bindings

`tests/specs/GeneratedBindings.tla` is a generated TLA+ module (163 definitions)
produced by `scripts/gen-tla-bindings.py`. It is consumed with
`EXTENDS GeneratedBindings`; no spec hand-copies these numbers.

| Source | Definitions |
|---|---|
| `Src/KernelA.HH` + `Src/Sched.HC` | 92 - `CTRL_ALT_*`, `DOCf_*`, `JIFFY_FREQ`, `JOBf_*`, `JOBCf_*`, `JOBT_*`, `TASKf_*`, `SEMA_*` |
| `c/cir.h` + `c/aiwn_mem.h` + `c/mem.c` | 19 - `CIR_*`, `MEM_*`, `BC_*`, `AIWN_MEM_*` (slab orders, arena slots, size-class granule) |
| `vendor/air/include/air/*.h` | 41 - AIR types, exit codes, selected opcode indices, tier/PGO enums |
| `vendor/air/src/wasm.c` | 11 - word bits, `INT32_MAX`/bits, NULL guard/bits, access widths, max access, memory64 bound |

`Src/WinMgr.HC` is checked too: every `TASKf_*`/`SEMA_*` flag it references must
resolve in the generated module.

## Spec disposition

| Spec | Kind | Binding / reason |
|---|---|---|
| `AiwnSchedWasm.tla` | source | Extends `GeneratedBindings`; all 15 state-bit indices come from `KernelA.HH`/`Sched.HC`; no numeric literals remain. |
| `AiwnSrcFull.tla` | source | Extends `GeneratedBindings`; every referenced `TASKf_*`/`JOBCf_*`/`SEMA_*` symbol resolves to source. |
| `AiwnHeapOwnership.tla` | source | `Classes` is the first two real 64-byte-granule size classes from `c/mem.c`; the rest is an explicit ownership abstraction. |
| `AirInvariants.tla` | source | `WORD`/`GUARD`/`MEM_LIMIT`/`INT32_MAX_M` are defined from `wasm.c` anchors (below). |
| `AiwnMemCir.tla` | abstract | Structural model of the `c/mem.c` slab, `CHashTable` and `CIRArray`; shares no numeric constant with source; cfg values are bounds. |
| `AiwnWinMt.tla` | abstract | Waitable-object contract for the Win32 platform fragments; 1 normal + 3 adverse-control cfgs. |
| `AiwnBsdPosixOwnership.tla` | abstract | W^X twin-alias ownership and POSIX quiescence contracts; 2 modes x 2 client bounds. |
| `AirTierPgo.tla` (AIR) | abstract | CAS state machine for `tier.c`/`pgo.c`; AIR specs are read-only from this repo. |
| `GeneratedBindings.tla` | generated | The binding module itself; checked for drift against the generator. |

## `AirInvariants` constants

| TLA constant | wasm.c anchor | Value |
|---|---|---|
| `WORD` | address word bits (`uint64_t`, memory64) | 64 |
| `INT32_MAX_M` | bits of `INT32_MAX` (fold guard) | 31 |
| `GUARD` | largest memory access width / 8-byte shadow granule | 8 |
| `MEM_LIMIT` | log2 of the memory64 8 GiB bound | 33 |

`ToyWindow == WORD - 2 * GUARD` (48) is an explicitly labelled model parameter,
not a source constant. `GUARD` is the 8-byte access/shadow granule, not the
1024-byte NULL guard (which is generated separately as
`AIR_WASM_NULL_GUARD`/`AIR_WASM_NULL_GUARD_BITS`). The exhaustive enumeration
is a scaled instance; the real-value side conditions (`2^MEM_LIMIT + 2^INT32_MAX_M <= 2^WORD`,
`2^WORD - 2^INT32_MAX_M >= 2^MEM_LIMIT`, `2^GUARD <= 2^MEM_LIMIT`) are checked
with big integers by `check_constants.py` and as exponent relations by TLC.

## cfg constants

All 12 TLC configs are classified. No shipped cfg literal currently equals a
source constant: they are exploration bounds, mode selectors, model values or
client-set bounds, and each is listed in `tla_bindings.json` with a reason plus
a structural expectation (e.g. `SLAB_PAGS = 2 ^ MAX_ORDER`,
`MAX_ORDER < AIWN_MEM_SLAB_FREE_ORDERS`, `ArenaCount <= AIWN_MEM_ARENA_SLOTS`,
`Mode \in {"normal", "context", "init", "shutdown"}`). The registry supports an
exact `source` binding for future cfg values that mirror a generated constant.

## Residual uncertainty

- `AirInvariants` Part B is a qualitative scale model: the toy address domain
  is `0..WORD-1`, so the exhaustive TLA check is not a proof over all 2^64
  addresses. The real numeric side conditions are checked separately, but the
  case-split transfer from the toy to the real scale remains a documented
  meta-argument.
- Abstract specs remain models of protocols/designs. This report binds their
  *parameters*, not their transitions, to code.
- AIR specs live in the `vendor/air` submodule and are only classified here;
  any real AIR spec binding belongs in the AIR repository.
