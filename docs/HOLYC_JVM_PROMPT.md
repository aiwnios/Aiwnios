# The HolyC terminal session on the JVM

Run the optional terminal after the original HolyC `KMain`:

```sh
python3 tests/backend/jvm/probe.py --run /path/to/offline/aiwnios \
    --jdk "$JAVA_HOME" --heap --tables --strings --task-init \
    --compiler-tables --compiler-init --keyboard --mouse --kmain --prompt \
    --bundle /tmp/AiwniosJvmPrompt.jar
"$JAVA_HOME/bin/java" -Xverify:all --illegal-native-access=deny \
    -jar /tmp/AiwniosJvmPrompt.jar --prompt
```

At the prompt, enter `21*2+9;`, `0.25;`, `1 + ;`, then `5*17;` on
separate lines. One session prints `51`, a floating answer of `0.25`, a
compiler error without exiting, and `85`. EOF closes the session;
blank lines do not.

The generated `UserTaskCont` retains its HolyC loop, compiler queue,
`Lex`, `ExeCmdLine` and catch block. The offline JVM profile lowers
the native setjmp/longjmp *region* to a Java catch for typed compiler
diagnostics and re-enters the original guest catch. The interrupted
compiler context and any temporary callable are retired before the next
iteration. Unexpected host failures are not swallowed as source errors.

The original `CmdLinePmt` prints the answer and prompts for input. Its
ordinary lexer pads the line for lookahead; `LexStmt2Bin` invokes the
actual statement parser and appends the CIR return. At the native
`COCCompile` boundary, the JVM host lowers that **live CIR** to AIR,
defines a class, and publishes one managed callable token. The guest
`ExeCmdLine` invokes the token, updates `Fs->answer` and retires it.
The CIR return type chooses `()J` or `()D`, and the F64 path passes
the actual Java `double` result as raw bits to the original guest answer
word, marked `ST_F64`. The unmodified `CmdLinePmt` then selects the
floating answer format.
The terminal is not a second parser or a Java command loop.

The host API is `PromptHost.runSession(GuestEnvironment)`. It requires
an entered terminal I/O scope and a live HolyC task with its initialized
compiler queue. `runPrompt` remains the single-command oracle entry.
The test submits each command after the running JVM has printed the
actual guest prompt. It checks 11 word results and five F64 results
(including NaN and signed zero) against native `ExePutS2` and stresses
256 recovery cycles in one JVM. Native
Aiwnios is used only for the offline cross-export and comparison; the
packaged session runs entirely in the JVM, without a native compiler.

The terminal supports [persistent scalar functions and globals](HOLYC_JVM_PROMPT_DEFINITIONS.md).
The interactive compiler still does not expose arbitrary HCRT calls, DolDoc
editing/recovery, wider types or all CIR instructions. It uses isolated
compiler tables and the existing trusted guest memory path, not a
sandbox for untrusted HolyC. Full JVM lowering for arbitrary HolyC
`try/catch` is separate from the scoped `UserTaskCont` adapter.
