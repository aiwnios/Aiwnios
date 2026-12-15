// Each line is a separate prompt submission. The first three functions
// must be rejected at compile time. The fourth must work after recovery.
class AliasRecord { I64 n; } alias_record;
AliasRecord *alias_global;
AliasRecord *ReturnAlias() { AliasRecord t,*p=&t; return p; }
U0 StoreAlias() { AliasRecord t,*p=&t; alias_global=p; }
AliasRecord *AssignAlias() { AliasRecord t,*p; return (p=&t); }
I64 ReadAlias() { AliasRecord t,*p=&t; p->n=33; return t.n; }
if (ReadAlias()==33) "FRAME_ALIAS_PASS\n";
