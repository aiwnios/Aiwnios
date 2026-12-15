# Replay CIR through the HolyC constant folder on the JVM

The JVM probe runs the original chunked HolyC CIR arena and
`Src/AIWNIOS_PrsExp.HC`'s `LexConstFold` without any native compiler at
execution time. It allocates new nodes, checks each node's ownership tag,
physical linkage, and dense execution order, and calls the original folder.
It compares success, type, and bits/bytes with native HCRT. The corpus
includes integer arithmetic, bitwise operations, nested parentheses in the
original source, floating literals, copied strings, and rejection of
unsupported or nonfoldable expressions.

The native reference is offline: HCRT parses the test sources and emits a
fresh operation stream while separately calculating the oracle. The JVM
receives only operation records and literal data. It does **not** parse the
input source yet and does not receive expected fold values. The probe's
packed pointer/object layout is internal to this build, not a new serialized
CIR format.

```sh
python3 tests/backend/jvm/fold/probe.py /path/to/aiwnios /path/to/boot \
    --jdk "$JAVA_HOME" --output /tmp/holyc-fold
"$JAVA_HOME/bin/java" -Xverify:all --illegal-native-access=deny \
    -cp /tmp/holyc-fold aiwnios.runtime.HolyCFoldHost /tmp/holyc-fold/runtime-only/fold.cir.tsv
```

As with the lexer probe, the emitted class uses trusted AIR Unsafe guest
memory. The Java helper supplies allocation, bounded byte copy, and fixture
loading, not a second folding implementation.

For live source expressions, see the [combined lexer/parser/folder probe](HOLYC_JVM_EXPRESSIONS.md).
