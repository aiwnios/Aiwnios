# Aiwnios documentation

Start with the [README](../README.MD) or
[follow HolyC through the compiler](ARCHITECTURE.md).

## Build, run and change the compiler

- [Builds and tests](BUILD_AND_TEST.md): Bazel, CMake, native, Wasm and JVM.
- [Developer manual](../DEVMAN.md): CIR layout, calling conventions and adding an opcode.
- [WebAssembly](WASM_ARCHITECTURE.md): native Wasm64 JIT/AOT, JSPI, `exnref`, V8 codegen, and Binaryen optimization.
- [Model checking and formal verification](MODEL_CHECKING.md): TLA+ specs, C11 state-space verifiers, and [verification report](MODEL_CHECKING_REPORT.md).
- [Formal verification handoff](FORMAL_COVERAGE_HANDOFF.md): scope, verified evidence, and [bounded heap ownership](AIWN_HEAP_OWNERSHIP.md).
- [Haiku OS port](HAIKU_PORT.md): native `<OS.h>` areas, W^X cloning, and optional `low2g_driver`.
- [Linux-on-Z (`s390x`) port](S390X_PORT.md): big-endian ELF ABI, transparent sub-word windows, and `qemu-s390x` testing.
- [Elbrus e2k](E2K_PORT.md): native preflight, guest ABI, scheduling and validation gates (native 8SV/E8C2 build verified).
- [Elbrus E8C2 v5 pipeline optimizations](E2K_PIPELINE_OPTIMIZATIONS.md): RR allocation, `%g18..%g31` spill tier, 6-wide FP, cluster-balanced VLIW scheduling, nested PLS0 hyperblock if-conversion, `SS.ipd` control, and E8C2 hardware `lperf`/ALU measurements.
- [x86-64 UAsmX64 parity](TASKS.md): 100% (`264,290/264,290`) LTO `HCRT2.BIN` disassembly parity (VEX/EVEX/AVX-512/opmask/FMA3), audited by `tools/audit_uasm_parity.py`.
- [x86-64 scheduling & i-cache model](../vendor/air/docs/air-sched-model.md): Agner Fog opcode timing table and i-cache cost model v2.
- [Native sorting benchmark](SORT_BENCHMARK.md): Aiwnios, AIR, Powersort, pdqsort, Fluxsort, libc and HolyC.
- [Sort correctness proofs](AIWN_SORT_CORRECTNESS.md), [Win32 functional verifier](WIN32_FUNCTIONAL_VERIFIER.md), and [Win32 ownership audit](WIN32_OWNERSHIP_AUDIT.md).
- [Roadmap and verification snapshots](TASKS.md): known gaps and historical results.

## JVM

[HolyC on the JVM](../ports/jvm/README.md) is the consolidated guide: offline image,
live compilation, symbols, exceptions, host services and standalone
export. [Build and test the desktop](BUILD_AND_TEST.md#jvm-desktop) or
read the [dated verification results](TASKS.md#jvm-verification-snapshot).

## Performance notes

[Wasm SIMD](WASM_SIMD_PERFORMANCE.md),
[Wasm JIT](WASM_JIT_PERFORMANCE.md) and [browser workloads](WASM_PERFORMANCE.md)
record measurements for the builds named there. Results for the retired
MIR backend are not measurements of AIR.
