# Elbrus e2k port

Status: bring-up, **not an Aiwnios release target yet**. The first native
baseline is Linux, little-endian e2k with 64-bit pointers and LCC. Aiwnios
uses AIR and Thin CIR on this target; guest inline assembly and explicit
`reg`/`noreg` directives are not supported. Cranelift is not a fallback.

## Probe the actual target first

Run `bash scripts/probe-e2k.sh` after obtaining a shell on the assigned
machine. Pass an empty output directory to keep the C source, LCC assembly,
ELF object, and executable. The probe checks the 64-bit C ABI, a ten-argument
call, RW-to-RX plus the instruction-cache builtin, and `io_uring_setup`.
It doesn't execute generated AIR code or claim the ring data path works.
The same probe can use `CC=cc AIWN_PROBE_ALLOW_NON_E2K=1` for script smoke
only. Record the native ISA revision, CPU model, LCC version, kernel, cache
values, and SDL2/Xvfb availability before picking a performance baseline.

As of 2026-12-16 on the development machine: MCST binutils 2.41.0-29.023
(`b4bebd9`) assembled e2k v3/v5/v6 reference bundles, and MCST QEMU user
11.0.1 (`82620f4f`) built successfully. Native MCST hardware access is
unverified; do not infer CPU model, measured throughput, GUI parity, or
kernel I/O features from local x86 tests, MCST GAS, or the emulator.

## Guest ABI and layout

- Keep guest calls jump-only. The runner enters/exits through a real
  native bridge; guest return PCs, guest frame pointers and guest SP are
  explicit, independent of the hardware chain stack. Native call/return
  follows LCC. Don't jump over pending native callback frames or modify the
  chain stack to implement a HolyC exception.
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
   support it.

## References

- [MCST's official Elbrus programming guide, release 1.2](https://dev.mcst.ru/book/),
  especially the scheduling and calling-convention chapters.
- [relcc2 ABI, ISA, empirical timing and errata notes](https://github.com/OpenE2K/relcc2/tree/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec);
  experiments cover other Elbrus systems, not the assigned machine.
- [e2k-ports libffi patch](https://github.com/ilyakurdyukov/e2k-ports/blob/3ee0dc73369ebed2fdb450b3521fc078f187e167/libffi-3.4.2-e2k.patch)
  and [additional Elbrus manuals](https://github.com/nrdmn/elbrus-docs).
