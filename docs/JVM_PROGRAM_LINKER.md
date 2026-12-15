# Java runtime program linker

`ProgramLinker` publishes and resolves program symbols on the JVM. It uses
Java method handles and owned Java memory, never native executable pointers.

| Guest operation | Java runtime implementation |
|---|---|
| Instantiate the new module before publication | AIR defines and verifies the JVM class; publish its verified Java exports into a per-runtime `ProgramLinker`. |
| Make generated code callable | Allocate an opaque AIR managed-call token for each exact (J, F, D) descriptor using the existing registry. |
| Resolve HCRT named imports (`LoadOneImport`, `SysSymImportsResolve2`) | Validate required typed imports transactionally; retain deferred typed slots until a compatible export is published. |
| Heap storage exports | Export a live guest `MemorySegment`, check minimum extent and request writes explicitly. |
| Published entries used by scheduled tasks | Resolve under the namespace lock; invoke acquired targets outside that lock, so a guest call can re-enter the runtime. |

Names are case-sensitive. Duplicate names default to rejection. When a caller
explicitly uses shadow publication, new lookups prefer the newest compatible
symbol, while already-bound imports keep the old target. This mirrors patched
HCRT imports rather than making every call an uncontrolled name lookup.

Publishing or retiring an export checks only the import slots indexed under
its name. Closing a publication removes its name and revokes its managed
tokens before returning. Its dependent slots rebind to the newest remaining
compatible export, or become unresolved. Tokens are never recycled.

The namespace lock protects lookup and acquisition, not guest execution.
The linker captures an immutable Java target under that lock. A running
call keeps its own reference until it returns, so retirement can revoke the
token immediately, even for generated AIR code calling the registry directly.
A queued task checks its original token again when it starts. Data exports
are different: callers own the arena and must keep it alive until all
borrowers finish. Closing the publication does not close the arena.

The live compiler's `CompiledModule.publish(linker, name)` uses this namespace,
and the managed task probe declares its imports before it receives the fresh
source. After publication, a peer task calls the compiled functions through
the linked slots. The ordered HCRT boot probe also resolves its real
`SetFs` relocation through the namespace, before invoking the original
bootstrap thunk. No additional HCRT records are claimed by this change.

### Deferred guest calls

The desktop `Spawn` path gives the scheduler a one-shot `GuestJobs` ticket.
It records the defining publication and the receiving task binding, not a
native PC. Reusing the same task address or argument cannot revive a ticket.
Guest payloads that cross tasks must name live, separately owned allocations.
A queued record and its payload stay pinned until completion, cancellation or
fault. Frame storage and ephemeral compiler allocations cannot be transferred.
Publication retirement cancels pending dispatch; an acquired call may finish.

`tests/backend/jvm/test_symbol_callbacks.py` also exercises a live HolyC
`I64(U8 *)` callback through a `JOBT_CALL` record. It queues the record,
closes the checked call scope, retires the compiler heap, then runs the body
in a peer task and reads the result from the done list. This checks the
handoff boundary, not the full guest `JobQue` or `JobRunOne` implementation.
The single-CPU scheduler does not supply per-CPU Seth tasks or `MPAwake`.

Quick production-linker oracle (JDK 24+ and the initialized AIR submodule):

```sh
javac --release 24 -d /tmp/aiwn-linker-classes \
  vendor/air/runtime/java22/air/runtime/NativeCalls.java \
  runtime/jvm/aiwnios/runtime/ProgramLinker.java \
  tests/backend/jvm/ProgramLinkerOracle.java
java -Xverify:all --illegal-native-access=deny -cp /tmp/aiwn-linker-classes \
  aiwnios.runtime.ProgramLinkerOracle
```

This does not replace the guest's complete system-symbol hash table or add
arbitrary external-symbol syntax to
the bounded live HolyC compiler. The runtime can bind typed platform or
application exports explicitly; the original frontend still needs a
general JVM linker hook for external imports throughout full HCRT.
