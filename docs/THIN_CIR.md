# CIR as the HolyC frontend handoff

The C bootstrap parser and the self-hosted HolyC parser still emit CIR. CIR keeps
source order and records typed operands, lvalues, calls, labels, source locations
and symbols. The parser does not choose physical registers, combine runtime
expressions, or generate machine code.

For AIR and Cranelift, CIR preparation only resolves semantic details that the
lowering contract requires:

- Determine operand types and widths and preserve HolyC conversions.
- Populate default/variadic call operands and resolve symbol relocation kinds.
- Legalize indexing and member addresses, assign simple frame homes, and
  preserve explicit register bindings and debugger metadata.
- Evaluate values required at compile time, such as dimensions and defaults.
  This is language semantics, separate from optimization of runtime CIR.

The AIR and Cranelift paths do not run CIR runtime constant folding,
commutative-expression rewrites, redundant arithmetic/cast deletion, combined
address rewrites, or heuristic register selection. Their optimizers see the
lowered program. The self-hosted compiler also leaves the ordinary signed
integer-to-float literal conversion to backend lowering when it owns
optimization. Explicit relocations and layout are still recorded before the
handoff.

MIR's older compatibility passes are unchanged. To compare the old CIR pass
order under the same AIR or Cranelift binary, set `AIWN_CIR_LEGACY_OPT=1` for both
bootstrap and subsequent invocations. Do not share generated HCRT images across
benchmark arms.

For a native stage-0 check of CIR shape and language semantics:

```sh
python3 tests/backend/check_thin_cir.py /path/to/aiwnios --backend air
python3 tests/backend/check_thin_cir.py /path/to/cranelift-aiwnios --backend cranelift
```

This is still one typed CIR representation for the production parser. It is
not an alternate grammar, a direct-to-AIR scanner, or AIR-to-MIR conversion.

## Experimental declaration-backed locals

Set `AIWN_CIR_TYPED_LOCALS=1` for AIR or Cranelift to opt in. Unset or `0`
keeps ordinary thin CIR. The legacy CIR optimizer takes precedence; this is
not register scoring. Both frontends attach a function-local declaration ID
and exact scalar type to a private 64-bit local or pointer. The shared lowering
contract accepts or rejects that identity before either backend sees it. AIR
consumes it as an AirVar; Cranelift consumes it as an SSA Variable. No machine
register number is part of the contract. Frame layout, parameters, and call
ABIs stay unchanged.

The experimental metadata occupies the unused, opcode-specific `length`
union member on zero-arity BASE_PTR leaves. Negative values encode a candidate's
declaration ordinal and raw type. Accepted tags contain a distinct high-bit
signature plus the ID. The original displacement is retained as a fallback;
a consumer that does not understand the annotation uses ordinary FRAME.
HolyC's separate code-context owner tag is unchanged.

This is deliberately conservative. No subword or aggregate promotion and
no parameters, statics, named registers, or explicitly `noreg` locals.
Forwarded scalar wrappers such as HolyC's 8-byte I64 union qualify only for
consistent whole-slot accesses. A different-width view or competing owner of
the same storage disqualifies the slot; address-taking, raw assembly, bit
operations with memory semantics, subroutines, explicit casts, and lock
operations make the entire function fall back. The proof is bounded (127
declaration ordinals, 4 KiB positive frame offsets, 4,095 execution entries).
Set the option to 0 when a debugger needs values in their traditional frame
homes: no debugger register-location maps are emitted.

Correctness, through the C bootstrap compiler and an independently rebuilt,
self-hosted HCRT, including an AOT module compiled **and loaded**:

```sh
python3 tests/backend/check_typed_cir.py /path/to/aiwnios --backend air
python3 tests/backend/check_typed_cir.py /path/to/cranelift-aiwnios --backend cranelift
```

To time JIT kernels, keep one HCRT fixed and alternate just the local-storage
mode. The driver takes an address so its own locals stay on the fallback path.
It checks independent per-kernel integer checksums and omits the first full
pair and the first two in-guest samples.

```sh
taskset -c 3 python3 tests/backend/bench_typed_cir.py /path/to/aiwnios /path/to/boot-dir --backend air
```

## Experimental incoming arguments as values

Set `AIWN_CIR_VALUE_ARGS=1` for AIR or Cranelift. It is off by default and
independent of `AIWN_CIR_TYPED_LOCALS` (which controls non-parameter locals).
A fixed signed/unsigned 64-bit scalar or pointer can be initialized from the
existing ABI argument directly into a backend virtual variable. A subsequent
assignment updates that same variable; the backend handles joins, spills and
live ranges across calls. Arguments passed on the caller's stack still arrive
through that ABI. This removes the redundant copy into a *callee* frame home,
not the caller's stack-passed arguments or the backend's choice to spill.

The parsers tag the source declaration ordinal and type without choosing a
storage location. The shared handoff checks that every use sees the same
nonoverlapping home and exact declared type. AIR and Cranelift use the
per-function result to lower the entry definition and its uses together.
The check does not rewrite CIR or alter the frame offsets, types used by the
ABI, or argument ordering. An address escape, asm, explicit physical
registers, cast/overlay, lock, or alternate entry path keeps original homes.
Varargs, `noreg`, defaulted parameters, narrow integers, floating-point
parameters, and unusual calling conventions retain their existing handling.
The check is bounded to 64 incoming arguments and 4,095 execution entries.
Set the option to 0 for debugging that reads actual frame homes; this
experiment emits no debugger register-location maps.

On Linux/x86-64, verify both frontend stages, fresh HCRT, self-hosted JIT, and
an AOT module compiled **and loaded**, first off and then on:

```sh
python3 tests/backend/check_value_args.py /path/to/aiwnios --backend air
python3 tests/backend/check_value_args.py /path/to/cranelift-aiwnios --backend cranelift
```

With `--out /path/to/results`, the checker retains both boot images,
the selection traces, and native JIT dumps. The microbenchmark uses a fixed
HCRT, compares only the JIT argument-storage mode, checks independent sums,
and discards the first pair and the first two samples within each kernel:

```sh
taskset -c 11 python3 tests/backend/bench_value_args.py /path/to/aiwnios /path/to/boot-dir --backend air
```
