# Guest code profiling on QEMU user-mode
Use normal (uninstrumented) paired trials for elapsed time. The trace run is
different: it disables translation block chaining and emits one record per
block entry, which can run much slower. Counts show which guest code paths
execute, not instruction counts, native PMU events, or cycle estimates. A host
perf record instead profiles the host translator/emulation and host runtime.
A translated guest block can contain several instructions and has no fixed cost.

```sh
qemu-riscv64 -d exec,nochain -D profile.log ./guest
python3 guest_tb_profile.py profile.log --top 20
```

For dynamic guest code, supply `--map functions.tsv` populated from the same
guest execution with guest-IP function ranges (hex start and size, name).
Do not use the leading host translation pointer in a Trace record.
For long runs limit by guest address range (`-dfilter 0xSTART+SIZE`), a short
deterministic replay, and/or stream through a FIFO as opposed to disk.
QEMU can resolve static ELF symbols directly on binaries with debug symbols.

This prototype is outside both source repositories; it adds no overhead to
normal benchmark runs. For a permanent low-overhead implementation, build
QEMU with plugin support and add one inline per-vCPU execution counter per
guest TB, then aggregate by guest function ranges at exit. The local Debian
QEMU 10.0.13 does not recognize `-plugin`.

`benchmarks/profile_rv.py` is the Aiwnios experiment: it instruments an
isolated 12-tick Talons replay with the existing HolyC debug-table walker and
joins the emitted function ranges to guest TB addresses from the same
trace run. The profile currently includes startup and JIT translation;
standalone game-only collection would use an explicit start/end signal or
gate a plugin counter rather than compare these inclusive totals directly.

For matched profile runs build separate HCRT artifacts with the selected
backend and supply their directory via `RV_PROFILE_BOOT` in the container.
Symbols from a different run, or profiles with startup coverage that differs,
must not be treated as direct cycle or frame-time comparisons.

Smoke evidence: `profile-smoke.tsv` was produced from an existing RV64
emitter fixture with dynamically exercised generated code: 13,580 executed
TB entries. The standalone fixture's generated functions lack ELF `.size`
metadata, so its `[unmapped]` entries are expected.

## Lower-overhead sampled host-cost attribution
QEMU 10.0.13 also supports `-perfmap`: each map entry has a host TCG IP range
and a guest instruction address, so it avoids the per-TB log and preserves
chaining. Run outside a restrictive PID namespace, or save the map from the
container matching the sampled QEMU process. Unrelated map files may be stale.

```sh
perf record -e cycles:u -c 100000 -o samples.data -- qemu-riscv64 -perfmap ./guest
perf script -i samples.data -F period,ip >samples.txt
python3 guest_perfmap.py qemu-same-run.map samples.txt --guest-map symbols.tsv
```

These are sampled x86 host cycles from QEMU execution, not RV64 hardware
cycles. `[outside TCG map]` can include translation/runtime helpers, libraries
and unresolved samples. Compare to the TB-count profile: the first attributes
estimated emulated host cost, the second counts guest control-flow entries.
