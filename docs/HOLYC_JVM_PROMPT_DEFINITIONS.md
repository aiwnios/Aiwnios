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

A session accepts up to 24 new functions and 256 globals. Function parameters
can be integers of all HolyC widths, `F64`, typed data pointers or scalar-backed
records such as `CColorROPU32`. A `Bool` parameter preserves its entire word;
`ToBool(x)` explicitly converts a number to 0 or 1, including fractional input.
Redefinition, forward declarations and user-defined variadic or default
arguments remain unsupported. Definitions disappear at EOF.

Packed record layouts referenced by persistent declarations survive a
compiler reset. For example, enter each line in the same terminal:

```holyc
class TinyRecord{U8 tag;I64 value;I16 flags[3];}; TinyRecord state;
sizeof(TinyRecord);
offset(state.value);
I64 Bump(I64 *p){*p+=2;return *p;}
I64 Test(I64 n){TinyRecord r;r.value=n;return Bump(&r.value);}
Test(49);
```

The two layout queries give 15 and 1. `Test(49)` returns 51 through an
unaligned pointer into its own managed call frame. Returning a local address
is rejected. The compiler also supports fixed multidimensional arrays;
brace initialization is restricted to one-dimensional scalar arrays.

F64 globals preserve the stored IEEE bits, including signed zero. Loads,
assignment and updates use typed AIR memory operations.
