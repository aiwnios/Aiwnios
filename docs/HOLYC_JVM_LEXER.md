# Lex HolyC source inside the JVM

The plain-buffer lexer reads fresh source **after** the JVM starts. It runs the
token-selection code in `Src/Lex.HC`, including `LexGetChar`, `LexInStr`,
lookahead and putback, nested comments, and the original `CmpFillTables`
operator setup. No native compiler library, compiler subprocess, or HCRT image
is needed **at tokenization time**. This does not compile or execute the input.
The lexer itself is cross-compiled ahead of time using native Aiwnios and AIR.

Build and test on Linux x86-64 (AIR submodule initialized; matching HCRT boot
directory; JDK 24+). `--output` must name a new directory:

```sh
python3 tests/backend/jvm/lexer/probe.py /path/to/aiwnios /path/to/boot \
    --jdk "$JAVA_HOME" --output /tmp/holyc-lexer
"$JAVA_HOME/bin/java" --illegal-native-access=deny -Xverify:all \
    -cp /tmp/holyc-lexer aiwnios.runtime.HolyCLexHost example.HC
```

Rows contain token ID, source line, literal value (signed 64-bit bits for
floating-point numbers), byte count, then the actual string/identifier bytes
including the terminator. The test compares these fields to native HCRT for
seven files, including all of `Src/AIWNIOS_PrsExp.HC`. It also checks that the
JVM raises an error on an oversized identifier.

**Scope:** trusted plain input with no symbol lookup. The compiler's own
`CCF_KEEP_SIGN_NUM` mode returns a literal `#`; it does not preprocess or
resolve macros, types, declarations or includes. Document/editor/interactive
input and the exception/reporting runtime are not bound. Unavailable host
services throw rather than silently returning a dummy value. Ordinary memory
uses the JVM-hosted guest heap and AIR's existing Unsafe loads; “native-free”
here means **no native HolyC compiler**, not a sandbox for hostile input.

The native entry keeps its existing stack scratch. The managed entry takes
per-invocation guest scratch because identifiers and string temporaries are
passed to other HolyC routines. No AIR private frame escapes. The source buffer,
compile-control structures, bitmaps from `Src/StrA.HC`, and compiler globals
are live guest data; Java does not implement a replacement tokenizer.

Beyond this checkpoint, a source-to-class compiler still needs the HCRT
parser's symbol/type environment, parsing and CIR construction, plus the
`__HC_*` compiler/CIR-to-AIR services and a JVM-hosted emitter or equivalent.

The independent [CIR-fold probe](HOLYC_JVM_CIR_FOLD.md) runs the original HCRT folder on the JVM, using CIR operations captured separately from the native parser.
