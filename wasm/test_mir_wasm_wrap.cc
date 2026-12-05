/* Standalone compile wrapper: reproduces the include context of mir-gen.cc
 * so mir-gen-wasm.c can be compiled and linked against the native backend. */
#include <cassert>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

typedef struct gen_ctx *gen_ctx_t;
#include "mir.h"
#include "mir-dlist.h"
#include "mir-gen.h"
#include "mir-gen-wasm.c"
