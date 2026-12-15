# Parse and fold live HolyC expressions inside the JVM

This probe runs the actual HolyC `Lex`, `PrsExpression`, CIR arena and
`LexConstFold` together. The JVM reads source lines at run time, constructs
and validates the CIR nodes, then prints the original constant folder's
result. It does not read tokens, CIR or values calculated in advance.
No native HolyC compiler, compiler subprocess or HCRT image is used by
that JVM process. The host supplies guest memory, the original lexical and
operator metadata, and the numeric type descriptors.

Build and compare against an offline native HCRT oracle (Linux x86-64,
JDK 24+, AIR submodule with compact JVM temporaries and packed imports):

```sh
python3 tests/backend/jvm/expression/probe.py /path/to/aiwnios /path/to/boot \
    --jdk "$JAVA_HOME" --output /tmp/holyc-expressions
"$JAVA_HOME/bin/java" -Xverify:all --illegal-native-access=deny \
    -cp /tmp/holyc-expressions aiwnios.runtime.ExpressionHost my-expressions.HC
```

The test uses 114 live expressions, including a deterministic randomized
integer corpus, and compares all 611 CIR operations and their immediate
bits with the native compiler. It also checks structural/dense CIR
consistency and the original folder's result or refusal. The runtime
takes one trusted expression per line. CIR opcodes in its output are
internal to this source build.

**Scope:** plain numeric expressions, including arithmetic, bit operations,
comparisons, parentheses, floating literals and character constants.
Declarations, variable lookup, function calls, strings, casts, preprocessing
and full compiler semantics are not enabled. The offline profile redirects
two unavailable, scratch-taking source string/type calls to explicit failures;
other unbound services throw if reached. Native frontend source is unchanged
and the JVM frame check stays in place. The JVM uses AIR's trusted Unsafe
guest memory, not a sandbox for untrusted source.

This is source-to-CIR and optional constant folding. It does not implement
JVM-resident CIR-to-AIR lowering or emit a new classfile at run time.

## Runtime class emission for signed-word expressions

The same probe can pass supported live CIR to a JVM-resident i64 AIR
compiler. It lowers operations to AIR instead of calling the constant
folder, then asks AIR's JDK Class-File backend to generate and load a new
class. The native oracle separately compiles the corresponding integer
expressions to native code and compares the values. Chained comparisons
are not yet lowered, and the emitter profile does not support floating
point, full function definitions or calls.

```sh
"$JAVA_HOME/bin/java" -Xverify:all --illegal-native-access=deny \
    -cp /tmp/holyc-expressions aiwnios.runtime.ExpressionHost my-expressions.HC --compile
```

For a function with loops and runtime class emission, see [HOLYC_JVM_LIVE_COMPILER.md](HOLYC_JVM_LIVE_COMPILER.md).
