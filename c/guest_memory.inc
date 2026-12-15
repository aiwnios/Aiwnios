/* Native STK_ imports with a bounded, synchronous guest implementation.
 * Keep registration and checked import prototypes together. Each type is
 * the compiler's canonical base name, pointer depth and raw type, not a
 * JVM carrier (a pointer and an ordinary I64 would both look like J). */
AIWN_MEMORY(MemCpy,    3, "U8i:1:2", "U8i:1:2", "U8i:1:2", "I64i:0:7")
AIWN_MEMORY(MemSet,    3, "U8i:1:2", "U8i:1:2", "U8i:0:2", "I64i:0:7")
AIWN_MEMORY(MemSetU16, 3, "U8i:1:2", "U16:1:9", "U16i:0:4", "I64i:0:7")
AIWN_MEMORY(MemSetU32, 3, "U8i:1:2", "U32:1:9", "U32i:0:6", "I64i:0:7")
AIWN_MEMORY(MemSetU64, 3, "U8i:1:2", "U64:1:9", "U64i:0:8", "I64i:0:7")
AIWN_MEMORY(MemSetI64, 3, "U8i:1:2", "I64:1:9", "I64i:0:7", "I64i:0:7")
AIWN_MEMORY(StrLen,    1, "I64i:0:7", "U8i:1:2")
AIWN_MEMORY(StrMatch,  2, "U8i:1:2", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrIMatch, 2, "U8i:1:2", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrCmp,    2, "I64i:0:7", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrNCmp,   3, "I64i:0:7", "U8i:1:2", "U8i:1:2", "I64i:0:7")
AIWN_MEMORY(StrCpy,    2, "U8i:1:2", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrICmp,   2, "I64i:0:7", "U8i:1:2", "U8i:1:2")
AIWN_MEMORY(StrNICmp,  3, "I64i:0:7", "U8i:1:2", "U8i:1:2", "I64i:0:7")
