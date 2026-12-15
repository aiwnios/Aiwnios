# Phase-scoped native Aiwnios profiling

These scripts collect a Linux perf call-graph capture and attribute samples to generated HolyC functions alongside host symbols. They add no instrumentation to compiled AIR or default benchmark runs.

## Capture

Stage a fresh drive with the benchmark workload and its usual boot task. In that workload:

1. Finish setup and dump `ProfileFuncs` (rows: `entry_hex lo_hex hi_hex name`; intervals are half-open).
2. Write `PMUReady`, wait for `PMUGo`, then begin the measured body.
3. End the measured body, write `PMUDone`, and wait for `PMUStop` before hashing/saving state and exiting.

Example, with a staged Collision raster drive (repeat separately for MIR/AIR and simulation/raster/full):

```sh
python3 record_phase.py --drive /tmp/drive --out /tmp/air-raster-prof \
  --target x64-linux --backend AIR --phase raster --cpu 4 \
  --event cycles:u --event instructions:u --input Replay.HC \
  --result ReplayState.BIN --result ReplayRaster.BIN \
  --env AIWN_BLOCK_BACKEND=1 --env AIWN_BLOCK_STRICT=1 \
  --env SDL_VIDEODRIVER=dummy --env SDL_AUDIODRIVER=dummy \
  -- /absolute/path/to/aiwnios -d -t .
python3 native_profile.py --perf-data /tmp/air-raster-prof/samples.perf \
  --guest-map /tmp/air-raster-prof/ProfileFuncs > /tmp/air-raster-prof/report.json
```

Compare phase hashes and inputs before comparing samples. For full provenance pass `--input` for the binary and HCRT image; absolute paths also work. Record `perf stat` in separate runs for exact counter totals and multiplex diagnostics. Sampling periods estimate distribution; counts in one run do not establish benchmark speedup. `handshake_wall_ns` includes parent polling latency and is not a benchmark timing.

The report weights each sample by its period, grouped by perf event. **Self** uses the first PC before walking callers; **inclusive** counts each function at most once per sample even on recursive stacks. Unknown leaves stay in the denominator. Ranges with competing names are flagged rather than forcing a match. Raw addresses are useful within one capture. Guest offsets are relative to the function entry and intended for same-build annotation. `guest_offset` does not fabricate offsets when multiple map rows match. Existing debug ranges may omit a function's prologue or have no entry at all, so retain the unresolved share.

Prefer direct execution on matching Linux architectures. Under QEMU user-mode or Wine the captured PMU/time data describes the actual host process being measured; raw host PCs under QEMU do not map to emulated guest PCs. Use native hosts or separate guest-side profiling; label emulated timings separately. This runner does not collect browser Wasm samples.

## Verification

`python3 -m unittest -v` checks boundaries, nested overlaps, per-event weighting, recursive inclusive accounting, and unresolved leaves. A synthetic marker-driven capture on Linux recorded both `cycles:u` and `instructions:u`, wrote manifest and output hash, and decoded without syntax errors. Historical Aiwnios Collision capture decoded 33,353 records and 8,389,536,954 weighted cycles, matching the prior total. Top self shares: GrPlot0 37.47%, ReplayTick 28.13%, GrPlot1 14.16%, Circle 7.71%.
