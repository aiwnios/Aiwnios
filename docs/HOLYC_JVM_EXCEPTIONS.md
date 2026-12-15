# HolyC exceptions in live JVM modules

The real HolyC `PrsTryBlk` and `PrsStmt` still parse the source. Their
JVM profile replaces the native setjmp/longjmp setup with protected CIR
labels. The live AIR backend emits typed JVM exception-table ranges:
inner ranges take priority, caught control resumes with the same locals,
and ordinary returns leave no exception handler to dismantle. As in native
HolyC, a return expression runs outside the current function's protected
range; a failure there can still be handled by its caller.

The original `throw`, `PutExcept` acknowledgement flag and `EndCatch`
automatic propagation semantics use Java runtime bindings. The original
64-bit payload is preserved through calls and rethrows. A real guest
task uses its own `Fs->except_ch` and `Fs->catch_except`; standalone
module invocations use thread-local state. The JVM tables catch only
`GuestExceptions.Thrown`. An unrelated Java arithmetic, memory or linkage
failure cannot be mistaken for a HolyC exception.

The live compiler probe cross-checks the ordinary path, early returns,
nested handlers, explicit and automatic rethrows, and exceptions from
another generated method against native HolyC. The running JVM accepts
fresh source after readiness and runs without a native compiler. The
additional Java oracle verifies the uncaught code, non-guest exceptions
and independent task state.

This is the live compiler's JVM profile, not whole-HCRT exception
coverage. It does not generate native caller-pointer backtraces or the
native `PutExcept` formatting. The existing offline HCRT class emitter
and post-KMain command recovery use their separate paths.
