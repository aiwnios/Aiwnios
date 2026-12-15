# Definitions in a live HolyC JVM terminal

A terminal session can define a scalar function or a scalar global on one line
and use it on later lines. Each definition goes through the real HolyC type, function and
statement parsers. The live CIR becomes AIR and JVM bytecode. The original
`ExeCmdLine` and `UserTaskCont` still read commands and publish answers.

```holyc
I64 SquarePlus(I64 n){return n*n+3;}
SquarePlus(6);
I64 Both(I64 x){return SquarePlus(x)+7;}
Both(4);
I64 Saved=Both(4);
Saved+=10;
Saved;
```

The example returns 39, 26, 36 and 36. Functions can call earlier definitions or
themselves. The terminal keeps the callable and its typed signature across
compiler errors. If `UserTaskCont` replaces its compiler context, only the
committed signatures are restored in the new guest hash table; old source is
not reparsed, and no retired compiler memory is reused. The global cells
live in a checked heap owned by the session, not by an individual compiler
context. A scalar initializer runs the real parsed CIR; a failed initializer
does not publish the new name or retain the cell. Each Java class
imports the exact old method handles; there is no ambient native lookup.

The prompt currently accepts up to 24 new functions with I64/F64 signatures
and 256 I64/F64 globals, with optional scalar initializers.
Redefinition, forward declaration, variadic/default arguments, and persistent
class/type declarations are outside this profile. Definitions belong to the
terminal session and disappear at EOF.

F64 globals preserve the stored IEEE bits, including signed zero. Loads,
assignment and updates use typed AIR memory operations.
