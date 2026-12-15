# Tinkwanios compiler compatibility

The HolyC files here are unchanged from [Tinkwanios 5.25.2](https://github.com/tinkeros/Tinkwanios/tree/bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1)
by The Tinkerer. See [LICENSE](LICENSE). No upstream checkout or network
access is needed to run them.

```sh
bazel test //tests:tinkwanios_tests
bazel test --config=cranelift //tests:tinkwanios_tests
./scripts/test-wasm.sh tinkwanios
./scripts/test-jvm.sh tinkwanios
```

[The native harness](../../../scripts/test-native.sh) runs the same cases
with either Bazel or CMake. A HolyC error can leave the shell exit code
at zero, so the [runner](../run-tinkwanios.sh) checks a completion marker
and the result of each program.

| Original path | Required outcome |
| --- | --- |
| `Demo/Bitfield.HC` | All 65 checks pass, including packed layout, truncation, adjacent fields and single evaluation of a write target. |
| `Demo/FirstSize.HC` | Sizes of 48 and 40 bytes, one copied and zeroed student, and three correctly copied array entries. |
| `Demo/Tests/CompilerFix.HC` | Clearing the low bit of −200 with `&=~1` leaves it unchanged. |
| `Demo/Compiler/RmParTest.HC` | `RmParens.HC` transforms `RmParTestCases.HC` into the exact 2,255 bytes of `RmParExpected.HC` on a temporary drive. |

Aiwnios also checks pointer depth, explicit overrides and side effects
in [FirstSizeEdge.HC](../FirstSizeEdge.HC), and signed fields, full-width
values and comma-separated declarations in [BitfieldEdges.HC](../BitfieldEdges.HC).
These two regression tests are local, not upstream files.

### Backend coverage

The Wasm harness mounts the original `Bitfield.HC` and `FirstSize.HC`
in one guest. It requires all 65 bitfield checks plus the copied and
zeroed records before the guest can write its pass marker.

The JVM harness [loads](../TinkPrompt.HC) the original `FirstSize.HC`,
`Bitfield.HC` and `CompilerFix.HC` in the headless prompt. It checks all
65 assertions and the copied records. It also checks the packed members
in two stock `ClassRep` dumps: first in the upstream demo, then after
the original compiler context was freed. Reflective layouts are owned
by the terminal; they do not retain pointers to compiler allocations.

A writable test drive runs the unchanged `RmParTest.HC`. The JVM uses
stock HolyC `VirtFilesDel` to replace files and the managed HolyC lexer
with operator tables initialized by `CmpFillTables`. CI compares all
2,255 resulting bytes to `RmParExpected.HC`. A separate
[alias check](../FrameAlias.HC) rejects an escaping local pointer but
accepts one used in the same frame.

The JVM prompt spells the internal signed word type `I64`; the native
`FirstSizeEdge.HC` probe expects `I64i`.

### Language scope

A default of `firstsize` uses the size of the first argument's base
type, even if a later parameter has another default. An explicit
argument overrides the default. Packed integer members support reads
and plain assignment through `.` and `->`. Use member assignments, not
aggregate initialization. Taking a field's address, compound updates
and locked accesses are unsupported.

### Desktop suite

`Misc/OSTestSuite.HC` is a scripted, interactive desktop tour that
spawns tasks, posts keyboard and mouse events, plays audio, and writes
the guest registry and files. Upstream runs it with
`#include "/Misc/OSTestSuite";` from the desktop of the
[pinned Tinkwanios release](https://github.com/tinkeros/Tinkwanios/tree/bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1),
using that release's boot image and matching `Adam/`, `Apps/`, `Demo/`
and other guest files on a disposable writable drive.

Copying the assets alone into Aiwnios's drive does not suffice.
The exact suite stops before its first demo on native Aiwnios:
`FindTaskByTitle` is missing, its fallback
`/Adam/Opt/Utils/MakeUtils.HC` is absent from the pinned tree, and line
167 fails to compile at `IsFileZorNotZ`. These APIs come from
Tinkwanios's Adam and kernel layers. The Aiwnios JVM headless prompt
also fails before the tour begins: it cannot use the suite's first
`adam_task->hash_table` lookup without the expected desktop state.
The vendored desktop driver is reference only. CI checks the compiler
fixtures above, not the full desktop tour on any backend.
