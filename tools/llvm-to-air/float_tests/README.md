# Floating-point lowering for the Linux/x86-64 prototype

Run from the C-to-AIR directory:

```sh
sh float_tests/run-native.sh
python float_tests/air_smoke.py /path/to/airc
```

The native differential compiles the ABI runtime with each of GCC and Clang,
runs each against both reference compilers, checks native rounding/boundary
behavior and verifies that the six x87 object padding bytes remain untouched.
The AIR smoke compiles the LLVM probe through the same importer as TinyCC,
runs emitted machine code, and checks x87 libc calls, a result finer than
binary64, f80 loop-carried PHI swaps, and binary32/binary64 operations.

For the host compiler link, build the separate helper object with
`cc -std=c17 -O2 -frounding-math -ffp-contract=off -c c2air_float_runtime.c`
and link with `-lm`. Record this object separately. It contains only scalar
FP primitives and ABI marshaling, no TinyCC function bodies. The whole-source
gate must not substitute host-compiled project objects.

The bridge does not define a general external FP ABI, FP function entry,
binary128, constrained FP intrinsics, or variant targets. The ELF runtime
helpers deliberately use x86-64 Linux's 10-byte extended precision payload.
f80 memory transfer uses a 64-bit load/store plus a 16-bit load/store.
Float varargs are only marshaled for the exact stock TinyCC stats format.
Integer conversions require a representable truncated result, as in LLVM.
`llvm.fmuladd.f80` uses its allowed unfused evaluation; `llvm.fma` is not
silently mapped to it.
