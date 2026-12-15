/* Private bridge between the self-hosted compiler and native AIR module
 * capture. The common runtime also builds without the native AIR backend. */
#pragma once
#include <stdint.h>

// Keep in sync with JVM_GLOBAL_* and JVM_MODULE_TOP_LEVEL in KernelA.HH.
enum {
  JVM_GLOBAL_ZERO = 0,
  JVM_GLOBAL_INITIALIZER = 1,
  JVM_GLOBAL_CONSTANT = 2,
  JVM_GLOBAL_BAD_TYPE = 3,
  JVM_MODULE_TOP_LEVEL = 4,
  JVM_GLOBAL_TYPED_ZERO = 5,
  JVM_GLOBAL_TYPED_INIT = 6,
  JVM_GLOBAL_ELEMENT = 16, // event = base + 16 * byte offset + byte width
};

typedef int64_t (*AiwnJvmScopeFn)(void *table, int64_t op);
typedef void (*AiwnJvmGlobalFn)(void *table, void *symbol, int64_t event,
                               uint64_t bits);
void AiwnJvmRegisterBridge(AiwnJvmScopeFn scope, AiwnJvmGlobalFn global);
void AiwnJvmEmbeddedRequest(const char *methods, const char *class_name, const char *output,
                            int unsafe_memory);
int64_t AiwnJvmModuleScope(int64_t *args);
int64_t AiwnJvmModuleGlobal(int64_t *args);
