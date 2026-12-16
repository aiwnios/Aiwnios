# Measuring HolyC linkage on Elbrus

**Best candidate:** mirror the top software frame in two GPRs and prepare
the leaf continuation early. At depth 32 this took 536 cycles versus 641
for the reference with exactly the same memory traffic. A general K-link
cache lost time. Measure with the real allocator before reserving lanes.

This is a calibration protocol, not a second ABI. See [the port notes](E2K_PORT.md)
for bring-up status. The measured target was E8C2 model 9 revision 3, 1.5 GHz,
ISET 5, Linux 6.1.0-1.13-e8c2, LCC 1.29.16. Reported line sizes are **32 B
L1D, 256 B L1I, 64 B L2**. A 256-byte alignment policy does not make a
256-byte data line. Separate native [prefetch and speculation
experiments](E2K_PREFETCH.md) isolate those effects from linkage.

## What was measured

[AIR's return benchmark](../vendor/air/tools/e2k_retbench/) runs alternating
guest continuations in one native activation. It checks a dependent result
hash, restored FP, SP and depth, and every touched stack word. The first
E8C2 run covered 11 variants and 430 checks; the follow-up covered 20
and 768, respectively. Two runs per round pinned to CPU 31 gave the
following rounded median **cycles per whole chain**, including the common
loop and hash work. These are not cycles per call or application speedups.

| Policy | Depth 0 | 1 | 2 | 4 | 8 | 32 |
|---|---:|---:|---:|---:|---:|---:|
| FP + PC in memory (`frame`), or PC only (`link`) | 33 | 52 | 71 | 109 | 185 | 641 |
| Either with caller-prepared leaf CT (`-ct`) | 24 | 43 | 62 | 100 | 176 | 632 |
| Four scalar links, statically bounded (`reg4`) | 33 | 49 | 65 | 97 | n/a | n/a |
| Two or four scalar links + overflow (`cache2/4`) | 33 | 53 | 73 | 113 | 193 | 673 |
| Two links in a packed register + overflow (`qp2`) | 33 | 53 | 73 | 121 | 217 | 793 |
| Top FP + PC mirrored, prepared leaf (`bypass-ct`) | 24 | 40 | 56 | 88 | 152 | 536 |

The mirror starts return-target preparation **before** reloading the next
record. At depth 128 its run medians were 2,082 and 2,072 cycles versus
2,468 and 2,474 for `frame`. It needs a readable 16-byte outer sentinel
and reconstruction on callbacks, task switches and guest unwinds. The
one-register `delay-ct` tied it through depth 32 but changes the stack
representation. Prefer the canonical chain when it is externally visible.

The prepared continuation saves about **nine cycles once per chain**, not
nine per level. At depth four, `reg4` moves zero link bytes; `frame` moves
128 (16 stored and 16 loaded at each level). Yet `cache4`, also at zero
link bytes there, loses four cycles to `frame`. Depth predicates, register
shifts, return-target readiness and competing work matter. This synthetic
loop does not model a cold stack or the cost of displacing live AIR values.

Reproduce on e2k from the Aiwnios root, with `CPU` set to an allowed core.
Use the normal correctness mode under emulation; **never time QEMU**.

```sh
r=vendor/air/tools/e2k_retbench
lcc -O2 -ffix-lcc-bug123567 -DAIR_E2K_RET_QP "$r/returns.c" "$r/returns.S" -o return-links
./return-links
taskset -c "${CPU:?select an allowed native core}" ./return-links --measure
```

The timing mode warms each case, subtracts 1,024 repetitions from 2,048,
and sorts nine deltas. The reported low/high are the second and eighth
order statistics, **not** p95/p99. The user-readable `%clkr` does not
serialize execution. Consume the final result and leave at least three
cycles before the end read. Keep both reads on the same core. Check that
changing chain length and interleaving variants gives the same conclusion.

## What to keep, specialize or reject

| Design | Consequence |
|---|---|
| Software FP + PC | Arbitrary depth up to the allocated guest stack. Supports backtraces, escaped frame addresses and suspension. Omit FP only if it can be reconstructed at every observable point. |
| Link GPR + leaf CT | A leaf need not spill its incoming PC. AIR prepares it with `movtd` at entry; the benchmark's `-ct` instead prepares a direct continuation at the caller. Do not equate the two timings. |
| Bounded GPR chain | Specialize acyclic, known-depth regions. A call to an unknown target invalidates the bound. Spill live links before leaving the specialized region. No indexed GPR stack exists. |
| Hybrid | Keep the top K in explicitly named registers, spill the oldest, refill on return. Charge the depth counter and all shifts, predicates, padding and allocator spills. Compare eager refill with delayed refill on deep recursion. |
| Paired or packed links | `%qrN` names two adjacent scalar lanes, not free storage. On v5 a QP register adds a high half **overlapping** a low GPR. Initialize both halves, use `nfx=0` throughout their live window and preserve both at a software save point. A scalar write is not a safe update of one packed half. |
| Rotating per-call windows, fixed per-call slabs | Reject. They either invoke the hardware procedure mechanism or charge every call for worst-case pressure. Select the live range and spill set per function and call site. |

[MCST's register guide][registers] gives 224 window lanes plus 32 globals.
Window size and base are counted in pairs. Direct `%r0..63` plus a
nonrotating `%b[0..127]` at `rbs=32` address 192 distinct lanes. The last
32 require remapping; none of those numbers is an allocation target.
Account for reserved ABI/scratch lanes and pressure at native transitions.
[Hardware probes][regs] show that high halves can disappear across a signal
or spill with `nfx=1`. On v5, `ldqp/stqp` need 16-byte alignment, and a
[packed load][qp] can cost an L2 hit; compare two `ldd` plus `qppackdl`.

A plain `ct` through one CTPR leaves another prepared. Native calls and
returns [empty all three][ct]. Never prepare and use the same CTPR in one
v5 packet. Treat `disp → ct` (5 cycles), unpredicated ALC0 `movtd → ct`
(9), and native `return → ct` (6) as [scheduling hypotheses][timing],
not correctness delays or proof that prefetch hit. A native call cannot
preserve a guest shortcut. Rematerialize it from software state.

Guest transfers, task switches and guest unwinds must not call libc context
routines, native setjmp/longjmp, or protected-stack services. A callback
creates a nested activation. Propagate a pending nonlocal transfer by normal
returns through native gates before resuming the owning guest activation.
Save guest PC, SP, FP, live links, guest TLS and observable registers at a
suspension boundary. Keep Linux `%g13` and static-chain `%g12` untouched;
reload the guest `%g16/%g17` cache from its thread shadow after native calls
and callback re-entry.

### A separate leaf entry for caller-prepared CTPR3

Keep the public entry unchanged: it sets the window and prepares CTPR3
from the ordinary return PC in `%r8`. An opt-in **direct** caller can
instead issue `disp %ctpr3, continuation`, then jump through CTPR1 to
the first body packet after that prologue and any placement padding.
Neither a function pointer nor a mutable import may name that private
entry. Check all three addresses (public, private, continuation) at their
final RX locations. This experiment is independent of the FP/PC mirror.

Require a pinned, immutable JIT image and exact integer signature (at most
eight words). Decode the final packets and re-encode them byte for byte.
Accept only straight-line integer operations and a final unconditional
`ct %ctpr3`. Check source initialization, caller window capacity and every
written register against the caller's live set. Reject stack accesses,
memory, division, predicates, TLS, FP, callbacks, safepoints and indirect
or nonlocal transfers. Otherwise use ordinary linkage; a leaf flag alone
proves none of these conditions.

A prototype with LCC 1.29.16 / QEMU v5 ran 3,969 guest invocations over
245 images, including 42 eligible and 154 ordinary call sites. One caller
shrank from 256 to 208 bytes (17 to 15 packets), including removal of a
disjoint live save/reload. This is a static size example, not a timing
result. Count eligible sites *after* normal inlining before investing in
a production resolver.

Two separate correctness tests ran on E8C2 hardware. The
[leaf fixture](../vendor/air/tools/e2k_retbench/leaf.c) exercised 1,568
public and 1,344 private returns and declined seven unsigned division
cases. The [task fixture](../vendor/air/tests/test_e2k_task.c) used 200
native root entries to check 100 detached stack resumes, each with a
two-frame guest backtrace from a native callback. Neither run measures
throughput.

## Packet correctness before speed

* [MCST #123567][bug] applies to E8C2 including rev 3. Between an intersecting
  store and load emit at least **one actual wide instruction**. Header
  `nop N` cycles on the store do not count. Use independent work or a
  separate empty packet. Check possible aliases across branches, loop
  backedges, continuation targets and fragment boundaries, not just
  adjacent source expressions. LCC flags do not repair generated bytes.
* MCST GAS `-mcpu=elbrus-8c2 -mptr64` checked all eight scalar combinations
  with distinct base registers. ALC2 `std` permits `ldd` in 0 or 5, not 3;
  ALC5 `std` permits 2 or 3, not 0. Same-slot pairs are impossible.
  [Slot legality][slots] says nothing about aliasing: never pack potentially
  intersecting accesses together.
* For ordinary branches and continuations apply the [kernel JIT layout
  rule][layout] to the **final RX address** modulo 4096. Exclude
  `[0xdc0,0xe00)` and `[0xee0,0x1000)`; move a call, not just its following
  code, if the return PC would land there. Test both sides of each boundary,
  re-layout after padding, and check JIT and relocated AOT images.
* Separate erratum safety from latency. [8C2 measurements][mem] report
  L2 service for loads two or three cycles after a same-line store when the
  load reads any byte not written. Probe distance 1–5 on disjoint addresses;
  for possible overlap keep the real-packet gap. Vary width, offset, same
  doubleword vs same 32-byte line vs different line, and bits 6–7 of
  dual-store addresses. Check loaded bytes against a reference every time.

A minimal LCC 1.29.16 cross-check: at `-O2` the last two byte stores to a
temporary immediately preceded its `ldd`. The workaround inserted a
standalone `nop` between the two packets.

```sh
cat >bytes.c <<'EOF'
#include <stdint.h>
#include <string.h>
uint64_t bytes(const unsigned char *p) {
    uint64_t x;
    memcpy(&x, p, sizeof x);
    return x;
}
EOF
lcc -O2 -S bytes.c -o base.s
lcc -O2 -ffix-lcc-bug123567 -S bytes.c -o fixed.s
diff -u base.s fixed.s
```

## Keep the counters separate

| Scope | Record |
|---|---|
| Emitted image | Set `AIWN_E2K_STATS=1` before compilation. [The reporter](../c/backend/e2k_publish.inc) emits `air-e2k-static`: packets, slots, padding, occupancy bins, GPR high-water, window, frame bytes and **loads/stores** by class. Check `sum(bins) = packets` and `sum(i × bins[i]) = slots`. Slot utilization is `slots / (6 × packets)`, not IPC. |
| Guest execution | In an instrumented build, count calls, returns, maximum logical depth, per-depth histogram, PC/FP link traffic, cache hits, overflow/refill words, caller saves, SSA spills and reloads **separately**. A tail transfer does not push a frame. |
| Host boundary | Count guest→native entries, callbacks, nested activation high-water, TLS reloads, poll/suspend/resume and pending-transfer propagation. Trace forbidden context/stack services in a separate correctness run. |
| Throughput | Disable tracing, logging and instrumentation. Report matched wall time or cycles, input hash, repetitions, CPU affinity, compiler, image revision and work completed. Report median and tails only with sufficient independent samples. |

Use per-thread 64-bit counters, collected after the timed region. Do not
insert a native logging call at every return: that invalidates the CTPRs
being measured. Dynamic rows above are a protocol, **not** output of
`AIWN_E2K_STATS`. Pressure-test the [actual allocator](../vendor/air/tools/e2k_retbench/pressure.c)
with and without reserved lanes at identical liveness.

Test depth 0, 1, K−1, K, K+1, 2K+1, 128 and a separate deep-recursion
stress case. Include mutual recursion, indirect calls, a ten-word and
variadic host call, nested callbacks, two guest tasks on the same thread,
multiple threads, signals while packed halves are live and a guest
exception crossing a callback. Check result, canaries, SP, FP, TLS, logical
depth and unwound guest PCs against the software reference. A bounded
implementation must decline a deeper input rather than silently wrap.

### Native I/O is a different experiment

Native `io_uring_setup` returned SQ=8, CQ=16, features=`0x1fff`. MCST QEMU
user 11.0.1 returned ENOSYS for the same probe. Neither setup result measures
throughput. Run [the ring harness](../tests/backend/e2k/test_uring.sh) on
hardware; compare baseline, consolidated POSIX fallback and genuine ring
with equal work. Keep lookup, batched scanning and scalar file loops
separate. Fewer submissions do not establish lower wall time.

```sh
CC=lcc bash tests/backend/e2k/test_uring.sh --require
CC=lcc bash tests/backend/e2k/test_uring.sh --counts
CC=lcc bash tests/backend/e2k/test_uring.sh --bench
```

## Reproducing the display dependency

Use the [MCST E8C2 1.29.16 SDK][sdk] with its [vendor SHA-512][sha].
Do **not** link an archive from the newer 1.31.05 v3 sysroot into this
target: its glibc uses `__isoc23_*` symbols absent here. Build against the
matching sysroot rather than aliasing libc symbols. The [SDL 2.32.10][sdl]
release tarball SHA-256 is
`5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165`.

The following Bash commands assume an extracted SDL release, a CMake
toolchain pointing to the matching MCST LCC, L++, binutils and sysroot,
and fresh absolute installation prefixes. For a dummy-only build use
`video=(-DSDL_X11=OFF)` instead. For X11, stage [X.Org][xorg] xorgproto
2026.1, xtrans 1.6.0, libXau 1.0.12, libXdmcp 1.1.5, libxcb 1.17.0,
libX11 1.8.14 and libXext 1.3.7 in that order under `$X`, with target
libraries in `$X/lib` and host xcb-proto 1.17.0 for code generation.

Configure libX11 itself with `--disable-loadable-xcursor` and
`--disable-loadable-i18n`. The latter is already off by default. Keep
**`SDL_X11_SHARED=OFF`** so SDL takes direct references to libX11 and
libXext. This does not require static glibc. A static SDL archive alone
does not guarantee direct X11 linkage.

The [SDL-only control](../tests/backend/e2k/test_x11_context.c) isolates
the two loader paths. Counts below are guest `e2k_longjmp2` entries
under MCST QEMU user with the matched E8C2 SDK and a host Xvfb, not timings.
All eight runs presented and exited successfully.

| SDL symbol resolution | Xlib cursor plugin | Keep cursor | Hide cursor |
|---|---|---:|---:|
| Dynamic | Enabled but absent | 34 | 43 |
| Dynamic | Disabled | 34 | 34 |
| Direct | Enabled but absent | 0 | 9 |
| Direct | Disabled | 0 | 0 |

[SDL's X11 lookup][sdldyn] tries 17 Xext-only symbols against libX11
first, [twice each][sdllookup]. The other nine unwinds originate in
`src/CrGlCur.c` in [libX11][xlib] as it tries three plugin names.
Check the **runtime** Xlib path and follow the [native trace
recipe](E2K_BRIDGE.md#a-passing-picture-is-not-a-clean-trace) after
relinking. Do not count resumed trace lines as fresh syscalls.

```bash
video=(-DSDL_X11=ON -DSDL_X11_SHARED=OFF -DCMAKE_PREFIX_PATH="$X"
       -DX_INCLUDEDIR="$X/include" -DX11_LIB="$X/lib/libX11.so"
       -DXEXT_LIB="$X/lib/libXext.so" -DCMAKE_EXE_LINKER_FLAGS="-Wl,-rpath-link,$X/lib"
       -DSDL_X11_{XCURSOR,XFIXES,XINPUT,XRANDR,XSCRNSAVER}=OFF)
cmake -S SDL2-2.32.10 -B "$B" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.10 -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS=-ffix-lcc-bug123567 -DCMAKE_INSTALL_PREFIX="$P" \
  -DCMAKE_INSTALL_LIBDIR=lib -DSDL_{STATIC,STATIC_PIC,DUMMYAUDIO,DUMMYVIDEO,OFFSCREEN}=ON \
  -DSDL_{SHARED,TEST,TESTS,OPENGL,OPENGLES,VULKAN,WAYLAND,KMSDRM,IBUS}=OFF \
  -DSDL_{JACK,PULSEAUDIO,PIPEWIRE,ALSA,HIDAPI,LIBUDEV,DBUS,FUSIONSOUND}=OFF "${video[@]}"
cmake --build "$B" --parallel 4 && cmake --install "$B"
```

Configure Aiwnios with `-DAIWN_BACKEND=AIR -DSDL2_DIR="$P/lib/cmake/SDL2"`
and that same toolchain. For an X11 smoke test set `PROGRAM` to an e2k
SDL executable which creates a window and validates a rendered frame.
Use **guest** loader paths. The emulator's default CPU can reject a binary
built specifically for 8C2.

```sh
SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy xvfb-run -a \
  -s '-screen 0 640x480x24 -extension GLX -nolisten tcp' \
  qemu-e2k -cpu elbrus-v5 -L "$SYSROOT" \
  -E "LD_LIBRARY_PATH=$X/lib:$SYSROOT/usr/lib64:$SYSROOT/lib64" \
  -E "XLOCALEDIR=$X/share/X11/locale" "$PROGRAM"
```

A two-pixel software-renderer readback and injected key-down/up exercise
SDL, X11 and event delivery. They do not prove that the Aiwnios desktop
boots or that any game passes its GUI workload.

## Evidence

MCST's [scheduling guide][sched], [registers][registers] and [native
procedure mechanism][proc] describe the architecture. Linux's [feature
list][bug] and [JIT workarounds][layout] establish the conservative errata
rules. The linked relcc2 probes are independent hardware observations,
not vendor specifications or timings of Aiwnios.

[registers]: https://dev.mcst.ru/book/chapter9.html#id22
[proc]: https://dev.mcst.ru/book/chapter9.html#procedure-mech
[sched]: https://dev.mcst.ru/book/chapter6.html#scheduling
[bug]: https://github.com/OpenE2K/linux/blob/51c316e1d5363e8266003b22df6d821ec07fc40c/arch/e2k/include/asm/cpu_features.h#L271-L278
[layout]: https://github.com/OpenE2K/linux/blob/51c316e1d5363e8266003b22df6d821ec07fc40c/arch/e2k/net/bpf_jit_comp_lib.h#L165-L193
[regs]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/abi/registers.md#L134-L191
[qp]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/isa/operations-v5.md#L34-L38
[ct]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/isa/control-transfer.md#L111-L125
[timing]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/isa/timing.md#L23-L89
[slots]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/isa/bundle.md#L565-L572
[mem]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/isa/timing.md#L1715-L1725
[sdk]: https://dev.mcst.ru/downloads/2026-03-13/cross-sp-public-osl-1.29.16.e2k-v5.8c2.linux-6.1_64.tgz
[sha]: https://dev.mcst.ru/downloads/2026-03-13/cross-sp-public-osl-1.29.16.e2k-v5.8c2.linux-6.1_64.tgz.sha512
[sdl]: https://github.com/libsdl-org/SDL/releases/tag/release-2.32.10
[xorg]: https://xorg.freedesktop.org/archive/individual/
[sdldyn]: https://github.com/libsdl-org/SDL/blob/release-2.32.10/src/video/x11/SDL_x11dyn.c#L64-L98
[sdllookup]: https://github.com/libsdl-org/SDL/blob/release-2.32.10/src/loadso/dlopen/SDL_sysloadso.c#L57-L76
[xlib]: https://xorg.freedesktop.org/archive/individual/lib/libX11-1.8.14.tar.xz
