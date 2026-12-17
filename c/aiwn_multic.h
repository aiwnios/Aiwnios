#pragma once
#include <stdint.h>
extern _Thread_local struct CTask *Fs;
void InstallDbgSignalsForThread(void);

void *GetHolyFs(void);
void *GetHolyGs(void);
void *GetHolyFsPtr(void);
void *GetHolyGsPtr(void);
void SetHolyFs(void *);
void SetHolyGs(void *);

int64_t mp_cnt(void);
void SpawnCore(void *fp, void *gs, int64_t core);
#if AIWN_ARCH_E2K
void AiwnE2kBoot(void (*boot)(int64_t *), int background);
#  if defined(__linux__)
/* Startup-verified CPU node/logical owner. Neither implies page residency.
 * Return -1 outside assigned guest threads or when NUMA placement is off. */
int AiwnE2kCurrentNumaNode(void);
int AiwnE2kCurrentCore(void);
#  endif
#endif
void MPSleepHP(int64_t ns);
void MPAwake(int64_t core);
void InteruptCore(int64_t core);
// Uses TempleOS ABI
// f is delay in nano seconds
extern void MPSetProfilerInt(void *fp, int c, int64_t f);
void __ShutdownCore(int core);
void DebuggerClientStart(void *, void **);
void DebuggerClientSetGreg(void *, int64_t, int64_t);
void DebuggerClientEnd(void *, int64_t);
void DebuggerClientWatchThisTID(void);
void TaskInit(struct CTask *, void *, int64_t);

void __bootstrap_tls(void);
