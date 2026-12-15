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
Closing a publication removes its name/token immediately, rebinds its dependent
imports to any older compatible export, and lets calls that already acquired
a target finish. Tokens are never recycled. A module keeps its data owner alive
through unpublication; the linker does not own the caller's arena.

The live compiler's `CompiledModule.publish(linker, name)` uses this namespace,
and the managed task probe declares its imports before it receives the fresh
source. After publication, a peer task calls the compiled functions through
the linked slots. The ordered HCRT boot probe also resolves its real
`SetFs` relocation through the namespace, before invoking the original
bootstrap thunk. No additional HCRT records are claimed by this change.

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
