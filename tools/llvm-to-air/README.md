# Experimental LLVM IR to AIR bridge

`llvm2air.py` accepts LLVM IR, emits x86-64 SysV functions via AIR, and uses
LLVM's native tooling only to lay out global data. This is separate from the
HolyC build. Unsupported operations and ABIs fail rather than falling back.
The pinned stock TinyCC revision `79ba990875c3c316f8cd06672896063e38f40887`
builds on x86-64 Linux, without any native compiler fallback for its functions.
The link includes a separate host-compiled floating-point shim, libc and CRT.

Use Python with `requirements.txt`, matching LLVM tools (`llvm-extract`,
`llc`, and `clang-23`), and the `airc` built from `vendor/air`.

```sh
cmake -S vendor/air -B /tmp/aiwn-air
cmake --build /tmp/aiwn-air
cd tools/llvm-to-air
AIRC=/tmp/aiwn-air/airc python3 -m unittest -v test_llvm_switch test_llvm_switch_fuzz test_llvm_lowering
python3 float_tests/air_smoke.py /tmp/aiwn-air/airc
```

See [float_tests](float_tests/README.md) for runtime shim flags and coverage.

## Vector bitwise memory operations

A contiguous pair of nonvolatile 128-bit vector loads, a single-use
`and`/`or`/`xor`, and a store lowers to the shared `v128_bin_mem` opcode.
Both reads are retained before the write, including for overlapping buffers.
Other vector data flow and vector parameters are still unsupported. This
recognizes vector IR already emitted by Clang; it does not vectorize loops.

## Compare-exchange

Naturally aligned LLVM `cmpxchg` on 8-, 16-, 32- or 64-bit integers or
64-bit pointers lowers to AIR's `atomic_cas`. LLVM's `extractvalue` uses
the old value or the success bit, including across basic blocks. Weak CAS
is implemented with strong CAS and supported memory orders are strengthened
to sequential consistency. Volatile CAS, explicit sync scopes and other
atomic operations are not lowered by this bridge.

## Whole TinyCC

Point `TINYCC_SOURCE` to an unmodified TinyCC Git checkout at the pinned revision.
The driver exports its committed source to a fresh directory, captures LLVM IR
for every stock TinyCC object, and checks symbols and archive bytes before linking.

```sh
export AIRC=/tmp/aiwn-air/airc
python3 whole_gate.py --source "$TINYCC_SOURCE" --out /tmp/tinycc-air \
  --converter "python3 $PWD/llvm2air.py" -j 4
python3 -m unittest -v test_whole_gate
```

In the reported `tinycc-*` directory, `summary.json` records object provenance:

```sh
cd /tmp/tinycc-air/tinycc-EXAMPLE/src
make -j4 libtcc1.a
make -j4 test LDFLAGS="$PWD/../air-float-runtime.o"
```

The test flag supplies the same separate shim to native programs that link
`libtcc.a`. It does not replace compiler functions in the archive.

## Optional C++ LLVM reader

The native reader verifies and walks the module once, then hands immutable
metadata to the existing Python lowering. It does not change AIR codegen or
replace the rest of the Python bridge. Build it with LLVM 23 development
headers and libraries:

```sh
c++ $(llvm-config --cxxflags) -O2 llvm_snapshot.cc \
  $(llvm-config --ldflags --libs core irreader --system-libs) \
  -o /tmp/llvm-snapshot
export LLVM_SNAPSHOT=/tmp/llvm-snapshot
python3 -m unittest -v test_llvm_snapshot test_llvm_switch test_llvm_switch_fuzz test_llvm_lowering
```

The whole-build command above uses the C++ reader when this environment
variable is set, and the original llvmlite reader otherwise.
