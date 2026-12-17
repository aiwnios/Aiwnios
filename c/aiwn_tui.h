#pragma once
#include <stdint.h>
int64_t IsCmdLineMode2(void);
void TermSetKbCb(void *fptr, void *);
void AiwniosTUIEnable(void);
void AiwniosTUIDisable(void);
void TermSize(int64_t *a, int64_t *b);
void TermSetMsCb(void *);
void TUIInputLoop(int64_t *ul);
