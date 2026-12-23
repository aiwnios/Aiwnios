# Elbrus e2k port

Status: native CMake/lcc build, full test suite, and Talons-headless
verified on Elbrus 8SV `e2k-8c2` (`__iset__ == 5`). Linux, little-endian
e2k with 64-bit pointers and LCC; guest inline assembly and explicit
`reg`/`noreg` directives are not supported. Cranelift is not a fallback.
Run only native e2k code on the target: no RTC/Lintel, no x86 JIT payloads,
no x86-assist instructions, and no binary-translation service. The audit
checks the executable's e2k64 ELF type and rejects `el_binary` (e2k syscall
260). [MCST's QEMU e2k](https://www.mcst.ru/2025-12-25_qemu-e2k) is only a
test runner on other hosts, executing *e2k* images, never a deployment path.

## Probe the actual target first

Run `bash scripts/probe-e2k.sh` after obtaining a shell on the assigned
machine. Pass an empty output directory to keep the C source, LCC assembly,
ELF object, and executable. The probe checks the 64-bit C ABI, a ten-argument
call, RW-to-RX plus the instruction-cache builtin, and `io_uring_setup`.
It doesn't execute generated AIR code or claim the ring data path works.
The same probe can use `CC=cc AIWN_PROBE_ALLOW_NON_E2K=1` for script smoke
only. Record the native ISA revision, CPU model, LCC version, kernel, cache
values, and SDL2/Xvfb availability before picking a performance baseline.

## Build and run the native gates

On e2k, the build and test scripts default to CMake, `lcc` and `l++`.
Provide SDL2 built for the target system's LCC/glibc; a newer cross-SDK's
static SDL may require symbols that the host libc does not provide. For
X11, build SDL2 with `SDL_X11_SHARED=OFF` and libX11 with
`--disable-loadable-xcursor --disable-loadable-i18n`. The usual dynamic
symbol/cursor probes trigger MCST loader context calls, even when the
HolyC gateway never uses them. The e2k build rejects SDL2's dynamic X11
configuration. See [the dependency control](E2K_BRIDGE.md) for reproduction.

```sh
AIWN_CMAKE_ARGS="-DSDL2_DIR=/path/to/SDL2/lib/cmake/SDL2" \
  scripts/build-native.sh --bootstrap --build-dir build-e2k
```

With a matching X11 SDL build and an isolated X display, run
`scripts/test-native.sh --build-dir build-e2k --talons --workloads`.
The workload run repeats raster under native `strace -f -n` and rejects
context and protected-stack syscall IDs. For a headless check without X11,
omit `--workloads`. A successful dummy driver run does not validate X11
presentation or host keyboard input.

## Verified hardware and current gates

The native MCST development container is on E8C2 model 9, revision 3,
1.5 GHz; Linux 6.1.0-1.13-e8c2; `__iset__ == 5`; LCC 1.29.16
(GCC 11.3.0-compatible). Reported lines: L1 data 32 B, L1 instruction
256 B, L2 64 B. The native preflight passed the C call ABI and RW-to-RX
cache-clear test. `io_uring_setup` succeeded (SQ 8, CQ 16, features
0x1fff); the separate ring harness passed genuine ring and POSIX modes.

The native LCC 1.29.16 build passed the freestanding gateway plus seven AIR
executables: encoder, allocation, scheduling, bridge, thunk, backend and
arithmetic. The backend ran 24 emitted images / 49 guest calls; arithmetic
ran 217 functions / 116,555 vectors with reference hash `fb63e6cadcd3c1f3`.
E2K defaults (`AIWN_E2K_DEFAULT_AOT_SSA=1`, `AOT_UNROLL=4`, `JIT_UNROLL=1`,
`PACKED=0`/`PACKED_BANKS=0` stock, `aligned-aot-trial` `32/4`; Tier-1 JIT
uses `SCHED_L1`, AOT uses `SCHED_L2`) are hoisted once into
`aiwn_env_snapshot()`. Full native Elbrus 8SV (`e2k-8c2`) verification on
Dec 23: `./scripts/build-native.sh --cmake` linked cleanly, full
`./scripts/test-native.sh --cmake` passed (including `test_uring.sh
--require`), and `tests/gui/talons_headless.py --video dummy` passed 3/3
(`roll`, `pitch`, `banked`).
Separately, the Aiwnios baseline `f36e996` / AIR `fb3e613f` produced a
6,404,082-byte HCRT on E8C2 with the LCC 1.29.16 SDL dummy build. Loading it
and JIT-compiling a HolyC function returned `51` for `7*7+2`. The same
baseline compiled a 457-byte AOT module with zero errors and loaded it
successfully. For the JIT run, native `strace -f -n` recorded 1,611 ordinary
syscalls (41 distinct), none from
the forbidden context/protected-stack list. This sample covers headless
startup and a JIT call, not fast traps, all shared-library paths, or GUI.
See [linkage experiments](E2K_LINKAGE_EXPERIMENTS.md) for controlled native
return benchmarks and instrumentation.

MCST binutils 2.41.0-29.023 (`b4bebd9`) assembled reference bundles for
v3/v5/v6. The development setup also cross-builds with MCST LCC 1.31.05
and runs MCST QEMU user 11.0.1 (`82620f4f`). Explicitly point the e2k guest
loader at its SDK libraries, not host `/usr/lib64`. Keep QEMU and hardware
results separate, especially for ring support and CPU errata.

For E2K optimization defaults: AIR build options `AIR_EXPERIMENTAL_E2K_SSA`,
`UNROLL`, and `PACKED` default `ON`, with stock `AIWN_E2K_DEFAULT_AOT_SSA=1`,
`AOT_UNROLL=4`, `JIT_UNROLL=1`, `PACKED=0`/`PACKED_BANKS=0`, and Tier-1 JIT
using single-pass `SCHED_L1` while AOT keeps `SCHED_L2`. All `AIWN_E2K_*`
environment knobs are read once into `aiwn_env_snapshot()`.

In a single untraced native I/O microbenchmark, the genuine ring improved
combined lookup and batched scan over the original baseline but was slower
than the consolidated POSIX path, and slowed scalar write/size/read loops
relative to both. Keep the requested ring path and improve amortization;
do not infer speed from syscall counts alone.

## Inspect native HolyC code

`Uf("Name")` uses [the HolyC e2k disassembler](../Src/UAsmE2K.HC).
It consumes the actual wide instructions, not a reconstruction from AIR.
It displays channel syllables, predicate and speculation flags, MAS and
ALES, window/control and prefetch fields, block targets, and names for
known function, global, thunk and import-slot addresses. A named import
slot is marked `@slot`; it is not the final call target. Anonymous block
labels are relative to the function, so they are usable across runs.

JIT debug metadata bounds the scan at the last instruction, before the
literal pool. New e2k AOT modules carry exact exported text lengths.
Older modules can still load, but an export with no known text extent
cannot be disassembled safely.

```sh
CC=lcc tests/backend/e2k/test_aot_text.sh build-e2k/HCRT2.BIN
python3 -B tests/backend/e2k/check_uf.py build-e2k/aiwnios --hcrt build-e2k/HCRT2.BIN
```

On real E8C2 all three Uf checks passed: named JIT/HCRT/thunk targets,
a compiled then loaded AOT module, and real per-packet v5 fixtures. A
surviving source label is printed with its scoped name, for example
`ibranch .L0098 <UfNamedGoto::Again>`. Labels target public packet
entries, never the private body of a prepared loop. Folded-away labels
are not manufactured. HCRT labels are available even without its
`.DBG.Z` companion.

The labelled HCRT sweep validated 1,642 functions, 287,120 packets,
21,841 local control targets, and 166 source labels in 93 functions.
Native X11 raster also stayed pixel-exact with that build. Its trace
counted 12,506 ordinary syscalls, zero forbidden.

## Native rendering baseline

Measured on E8C2 with Aiwnios `80623bb`, AIR `848cc7c6`, native LCC
1.29.16, the default (non-mirrored) linkage, direct SDL2/X11 and an
isolated 640×480 Xvfb screen with the SDL software renderer.

| Game | SDL presents/s at 30 target | SDL presents/s at 60 target | Guest frames/s at 30 / 60 target |
|---|---:|---:|---:|
| Collision | 29.1 | 54.6 | 29.0 / 54.4 |
| Varoom | 9.9 | 12.0 | 9.9 / 12.0 |
| Talons | 26.5 | 32.1 | 14.9 / 18.2 |

One 8-second sample per condition, after 2 seconds of warm-up. The 60 target
was selected with `-6`. Each scene used seed 12345; the test moved the car
and pulled the airplane up before sampling. The host counted completed
`SDL_RenderPresent` calls through a benchmark-only link wrapper and a shared
counter, without strace, per-frame logging, or readback inside the window.
The guest counted completed draw iterations, or active terrain iterations
for Talons. The before/after captures confirmed motion in all six samples.
These are not scanout measurements. In particular, counting only SDL
presents overstates the rate of new terrain frames in Talons.

A later paired run compared that binary with `090cb81` / AIR
`1ec3111b` (native return-PC coissue and the prepared loop backedge
included). With the 60 FPS target, two 8-second runs per build in
baseline→optimized→optimized→baseline order averaged 54.75→54.56
SDL presents/s for Collision, 12.00→11.75 for Varoom, and
32.25→32.37 for Talons. All motion checks passed. These short runs
did not show an application FPS gain; Varoom presented two fewer
frames in each eight-second optimized sample. The isolated cycle
wins in [the AIR scheduling tests](../vendor/air/tools/e2k_retbench/SCHEDULING.md)
should not be interpreted as game-frame speedups.

## Guest ABI and layout

- Keep guest calls jump-only. The runner enters/exits through a real
  native bridge; guest return PCs, guest frame pointers and guest SP are
  explicit, independent of the hardware chain stack. Native call/return
  follows LCC. Don't jump over pending native callback frames or modify the
  chain stack to implement a HolyC exception. No `getcontext`, `setcontext`,
  `makecontext`, `swapcontext`, native `setjmp`/`longjmp`, or kernel
  backtrace/stack operations in these paths, whether via libc or a raw/fast
  syscall. A guest context is software-owned; an opaque C frame must return
  normally before an older guest activation can resume.
- Candidate guest register convention: r0–r7 argument/result words,
  r8 return PC, r9 overflow arguments, r10 native gateway anchor,
  r11/r12 guest FP/SP, r13–r15 scratch, allocator from r16 upward.
  Reserve native g12 (static chain) and g13 (Linux TLS); g16/g17
  are the guest Fs/Gs cache, with a thread shadow and reloads at native,
  callback and signal boundaries. Don't assume native code preserves them.
- Use one guest window and no native window rotation for guest-to-guest
  calls. The ISA counts several window operands in register pairs.
  Liveness and spill cost control the high-water mark and call saves.
  Don't allocate every register for every small function or assume a fixed
  per-call mapping. A window-size change and based-register references
  in the same packet must honor the old base on actual silicon.
- Bundle formation is resource- and latency-constrained. Preserve real
  RAW/WAW, memory and control dependencies, and branch preparation
  distance. `movtd` is unpredicated in channel 0; never prepare and
  commit the same CTPR in one packet. Don't rely on QEMU accepting
  forbidden combinations. Ordinary guest branches and native calls do
  not have the same CTPR lifetime.
- Code placement is part of relocation. Keep JIT entry page congruence;
  for AOT, preserve the emitter's 4 KiB-relative position in the file
  and at load time, including inner targets and continuation PCs.
  Avoid erratum-sensitive offsets 0xdc0–0xdff and 0xee0–0xfff until
  the target-specific rule is validated. Finish patches before calling
  the target cache-clear routine. Use 256-byte alignment for e2k
  code/cache-sensitive ownership as appropriate; measure actual L1D/L2
  line sizes separately rather than assuming both are 256 bytes.

## Correctness and performance gates

1. Byte-compare emitter packets against MCST GAS, and review LCC
   `-O2/-O3 -S` output at symbol offsets. GAS may insert padding; disassembly
   alone doesn't reconstruct every wait field. Test official QEMU as a
   functional second oracle, not as evidence for physical hazard timing.
2. Differential-test AIR arithmetic, control flow, loads/stores, calls,
   callbacks, thread TLS and exception/unwind behavior. Include saturating
   FP conversion with NaN, signed/unsigned division extremes, unaligned
   memory, and atomic ordering; the host ISA's defaults are not always the
   AIR semantics.
3. On real e2k, run native boot, guest workloads and GUI tests with
   Cranelift disabled. Keep only the requested guest asm/reg/noreg
   exclusions. Validate ring operations with the native UAPI: the
   emulator cannot establish native `io_uring` support.
4. Report hardware model and compare syscall counts, bytes/bundle, issued
   packets, spills and branch preparation stalls on matched inputs against
   a named baseline. Don't call codegen faster until repeated real runs
   support it. `AIWN_E2K_STATS=1` emits `air-e2k-static` per compiled
   function (packet occupancy, frame and GPR sizes, call/linkage memory,
   spills); these are emitted instructions, not runtime event counts.

See [the selective register-window experiment](E2K_REGISTER_WINDOWS.md)
for native call-chain measurements and the immutable-callee requirement,
and [the E8C2 v5 pipeline optimization log](E2K_PIPELINE_OPTIMIZATIONS.md)
for the default-on `c/e2kconfig.h` switches (RR allocation, `%g18..%g31`
scratch/spill tier, 6-wide v5 FP, multi-pass scheduling, predicated
if-conversion, and `SS.ipd` prefetch control).

## References

- [MCST's official Elbrus programming guide, release 1.2](https://dev.mcst.ru/book/),
  especially the scheduling and calling-convention chapters.
- [relcc2 ABI, ISA, empirical timing and errata notes](https://github.com/OpenE2K/relcc2/tree/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec);
  experiments cover other Elbrus systems, not the assigned machine.
- [e2k-ports libffi patch](https://github.com/ilyakurdyukov/e2k-ports/blob/3ee0dc73369ebed2fdb450b3521fc078f187e167/libffi-3.4.2-e2k.patch)
  and [additional Elbrus manuals](https://github.com/nrdmn/elbrus-docs).
