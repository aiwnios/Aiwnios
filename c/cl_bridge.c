// C <-> AIR backend bridge implementation. See cl_bridge.h.
#include "cl_bridge.h"
#include "aiwn_code_ptr.h"
#include "aiwn_hash.h"
#include "aiwn_lexparser.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_arch.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CL_IS_SET(p) ((p) && (void *)(p) != INVALID_PTR)
extern int64_t DoNothing(void);

// CAsmReloc and AsmRelocOut must stay byte-identical: CL_AsmRelocAt copies
// between them field-by-field, and the backend relies on the sizes matching.
_Static_assert(sizeof(CAsmReloc) == sizeof(AsmRelocOut),
               "CAsmReloc size changed");
_Static_assert(__builtin_offsetof(CAsmReloc, addend) ==
                   __builtin_offsetof(AsmRelocOut, addend),
               "CAsmReloc addend offset changed");
_Static_assert(__builtin_offsetof(CAsmReloc, name) ==
                   __builtin_offsetof(AsmRelocOut, name),
               "CAsmReloc name offset changed");


// Compartmentalized subsections compiled in one translation unit so static
// helpers stay private and inlineable while keeping each concern isolated.
#include "cl_bridge/ir.inc"
#include "cl_bridge/symbols.inc"
#include "cl_bridge/asm_relocs.inc"
#include "cl_bridge/runtime.inc"
#include "cl_bridge/ffi_thunks.inc"
