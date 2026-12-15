#include "FirstSize.HC";
#include "Bitfield.HC";
#include "CompilerFix.HC";

// Resolve the class members and inferred defaults again after the compiler
// has retired the original source contexts.
I64 TinkSize(U8 *p,I64 size=firstsize) { return size; }
I64 TinkRecords() { return TinkSize(&a)==48 && TinkSize(&s)==40 && TinkSize(&a,7)==7 && !b.age && backup[2].age==2; }
if (TinkRecords() && bf_pass==65 && !bf_fail && bf_pk.lo==3 && bf_pk.hi==10)
  "TINKWANIOS_PROMPT_PASS\n";
ClassRep(&bf_pk);
