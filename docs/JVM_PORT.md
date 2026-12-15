# The Aiwnios JVM port

This branch keeps the original HolyC sources and adds a JVM target. At runtime,
the desktop JAR needs a JDK and the guest files you want to open. It does not
run a native Aiwnios subprocess, a Wasm runtime, or `javac` for HolyC commands.

## Two points where bytecode is emitted

**Image build (AOT).** The native Aiwnios executable is the offline seed
compiler. During the normal `-db` compile, the original HolyC `Cmp` parses
`STAGE1.HC`, with the original includes and preprocessor. The JVM sink sees
typed CIR and function identities from that compile. AIR lowers the functions
and links resolved calls into class files. There is no separate source parser
or regex reconstruction of function bodies and dependencies on this path.
Without the JVM sink, the ordinary native build writes no JVM classes; a
regression checks that the native `HCRT2.BIN` is byte-identical with or without
the additional output. The packaging step keeps compatible classes and
writes their export manifest. Some desktop/compiler modules still use the
older explicit build recipes.

**Live HolyC (JIT).** The lexer and parser run inside the JVM. The live
compiler lowers a command or function from CIR, emits a class in memory,
defines it, and links it through method handles. HotSpot may then compile hot
bytecode to machine code. Java host code provides the environment, not the
game logic. The JVM-resident compiler does not yet rebuild the entire boot
image; the AOT build still needs the offline native seed.

## Types and the environment

HolyC types, record layouts, pointer depth, native defaults, and callable
signatures are available to the emitter or binding generator. The JVM method
descriptor is only a calling convention: many of those different values
share the `J` carrier. A record pointer may refer to a different guest
allocation after reading a pointer field. Its static type gives the layout,
not the allocation's liveness. The host resolves guest storage and keeps
ownership/lifetime checks at the boundary. An invalid caller must not turn a
guest fault into an arbitrary JVM process-memory access.

The explicit environment list is
[`hcrt_environment.tsv`](../tests/backend/jvm/prompt/hcrt_environment.tsv).
It reserves host memory, scheduler, clock, sound/terminal, mounted virtual
drives, and operations that cannot be used as physical hardware on JVM.
For example, the host supplies `SndFreq`, while the HolyC `Snd`, `Beep` and
`Play` wrappers remain guest code. The generator reports missing host
dependencies; it does not pretend to implement them with no-op stubs.
The desktop fallback linker admits known AIR-produced owner classes against
the native typed ABI and reviewed effect families, not arbitrary name matches.

## Status and verification

The 13 December build has **325 of 1,723 HCRT symbols callable from the
shell**. Its AOT pass captures 1,644 named definitions; 116 ABI-compatible
exports survive the filter (87 earlier scalar/checked exports, 28 record-graph
exports, and one verified pointer cursor). Existing adapters can supersede an
automatic export, so those numbers are not additive. The 46 reserved
environment/hardware symbols get no generated class.

The graph mode follows a pointer only when code reads a typed pointer field
from kernel metadata or an explicitly verified pointer slot. It checks the
target's live view in the same guest heap and preserves the allocation identity
for the duration of the call. A field overwritten during the call does not
grant a new capability. For the one supported recursive `T**` cursor shape, AIR
proves that the same local is updated only by the single pointer load; this is
not general `T**` support. The original strict checked mode still permits
only its explicit operands and frames.

Native differential cases include `LinkedLstCnt` following three separate
allocations, `FileCnt` following file-directory links, and the FIFO backing
buffer. Null dereferences, truncated/foreign targets, revoked views, cycles,
and scalar writes that try to create a pointer grant were exercised. An
invalid access leaves the live prompt usable. The artifact tests distinguish
registration from verified calls.

Verified in real desktop sessions: Talons accepts flight input and returns to
the prompt; the controlled replay has matched the native terrain plus 18
PAL8/depth pairs (37 files). RawHide opens its dialog and animates the herd,
TicTacToe accepts mouse clicks and keeps X/O marks, and Collision runs as a
demo. This is not a full playthrough matrix. The game files are unchanged.

Known remaining examples: TOOM needs `FramePtrAdd`; zRun needs `Ellipse` with
a callback; AfterEgypt needs variadic `DocPrint`; Titanium reaches `JobQue`.
The linked `DocDel` path is limited to owned empty documents; ZoneOut has a
live drawing-context problem. More generally, pointer-result lifetimes,
guest globals, indirect callbacks, and varargs are not fully supported by the
automatic AOT linker. Boot tests exercise the ordered HCRT startup prefix,
original `KMain` and selected desktop services; they do not prove complete
x64 bootstrap or every TempleOS hardware service.

## Build and run

Tested with Linux x86-64, Clang LTO, CMake/Ninja, and OpenJDK 27:

```sh
git submodule update --init --recursive
CC=clang CXX=clang++ cmake -G Ninja -B build-jvm-native -S . \
  -DCMAKE_BUILD_TYPE=Release -DAIWN_SKIP_BOOTSTRAP=ON \
  -DAIWN_BOOT_DEBUG=ON -DAIWN_JVM_HCRT_PROBE=ON -DAIWN_LTO=ON -DBUILD_HCRT=OFF
cmake --build build-jvm-native --target aiwnios -j4
mkdir -p build-jvm
python3 tools/build-jvm-image.py --native "$PWD/aiwnios" --jdk /path/to/jdk27 \
  --output "$PWD/build-jvm/AiwniosGraphics.jar"
java -Xverify:all --illegal-native-access=deny -jar build-jvm/AiwniosGraphics.jar \
  --guest-desktop-complete
```

The desktop uses the current directory as read-only virtual drive `T:`.
For a smoke test, enter `#include "T:/Demo/Games/TicTacToe.HC";` and use the
mouse, then Ctrl+Alt+C to return. Add `-Dhcrt.registryFile=` before `-jar` if
you want an in-memory registry.

See [HOLYC_JVM.md](HOLYC_JVM.md) for the HCRT image, native differential, and
desktop-link test commands.

## AIR dependency

`vendor/air` is the only AIR source checkout. It pins a commit on
[AIR's `feature/jvm-aot-guest` branch](https://github.com/aiwnios/AIR/tree/feature/jvm-aot-guest).
See [AIR's JVM backend guide](https://github.com/aiwnios/AIR/blob/feature/jvm-aot-guest/docs/jvm-backend.md)
for bytecode emission and the checked-memory ABI. The Aiwnios build and the
Java host bindings described here live in Aiwnios.
