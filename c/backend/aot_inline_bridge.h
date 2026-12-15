/* Native AOT leaf inlining, shared by the direct handoff and AIR. */
#pragma once
#include <stdint.h>
#include <stddef.h>
struct CCmpCtrl;

void AiwnSetBootstrapCompiler(int (*read_only_import)(const char *name));
int AiwnIsBootstrapBuild(void);
int AiwnBootstrapReadOnlyImport(const char *name);
int AiwnAotInlineEnabled(void);
int64_t AiwnAotInlineScope(int64_t *args);
enum { AIWN_JIT_INLINE_CALLER_VALUES = 2048 };
int AiwnJitInlineEnabled(void);
void AiwnJitInlineSaveHcrt(const char *drive);
void AiwnJitInlineBindHcrt(const void *image, size_t size, const void *base,
                          size_t code_size);
char *AiwnLoadHcrt(char *image, int64_t size);
