#pragma once
/* Non-bytecode WebAssembly saved contexts and debugger register ABI. */
#include <stddef.h>
#include <stdint.h>

#ifdef __EMSCRIPTEN__
#  include <emscripten/em_macros.h>
#  define AIWN_WASM_IMPORT(name) EM_IMPORT(name)
#else
#  define AIWN_WASM_IMPORT(name)
#endif

#define AIWN_WASM_STATE_MAGIC UINT64_C(0x4149574e594c4431) /* AIWNYLD1 */
#define AIWN_WASM_YIELD_RESULT INT64_C(0x5949454c44)
#define AIWN_WASM_LONGJMP_RESULT INT64_C(0x4c4f4e474a4d50)
#define AIWN_WASM_STATE_PC 8
#define AIWN_WASM_STATE_FUNC 16
#define AIWN_WASM_STATE_RBP 24
#define AIWN_WASM_STATE_RESUME 32
#define AIWN_WASM_STATE_FRAME_TOP 40
#define AIWN_WASM_STATE_LOCALS 48
/* CTask: 24 eight-byte fields precede the 11-word window/scroll group;
   context_save_area starts at byte 280 in Src/KernelA.HH. */
/* class CTask (KernelA.HH:3392): context_save_area is at 280 (11 I64s in the
 * derived-geometry block).  Live-verified: with 272 the MakeContext keys came
 * out as task+8, so 280 it is. */
#define AIWN_WASM_TASK_CONTEXT_OFFSET 280
#define AIWN_WASM_DEBUG_WORDS 33

/* The AOT image carries an ABSOLUTE data base so a native-built image and a
 * wasm-built one are interchangeable, and wasm-opt cannot shift it. */
#define AIWN_WASM_DATA_FIXED_BASE UINT64_C(0x02000000)
#define AIWN_WASM_DATA_ARENA_SIZE (64u << 20)

typedef struct AiwnWasmDebugFrame {
  int64_t words[AIWN_WASM_DEBUG_WORDS];
} AiwnWasmDebugFrame;

void AiwnWasmSnapshot(void *task, AiwnWasmDebugFrame *out);
void AiwnWasmDebuggerSetGreg(void *task, int64_t which, int64_t value);
void AiwnWasmDebuggerStart(void *task, void **write_regs_to);
void AiwnWasmDebuggerEnd(void *task, int64_t wants_singlestep);
int64_t AiwnWasmTaskContextGetRIP(const int64_t *state);
int64_t AiwnWasmTaskContextGetRBP(const int64_t *state);
void AiwnWasmTaskContextSetRIP(int64_t *state, void *function);
int64_t AiwnWasmSetFsTask(int64_t task);
int64_t AiwnWasmTaskSwitch(int64_t next);
void *AiwnWasmMakeContext(int64_t *state, void *function, void *stack);
/* Park the calling task's wasm stack and resume `next` (0 = park only). */
void AiwnWasmYield(int64_t self, int64_t next);
/* Spinlock hint for HolyC PAUSE. */
void AiwnWasmPause(void);
/* Last module buffer emitted by the wasm AOT backend (serialised into the
   image by the writer; the table index alone cannot be reloaded). */
uint8_t *AiwnWasmLastModuleBytes(void);
/* Stable linear-memory arena for AOT absolute data (module data blobs and
   code-heap statics).  It is a BSS array, so its address is identical in the
   build process and in the process that loads the image; the image carries a
   byte copy and the loader restores it verbatim. */
void *AiwnWasmDataAlloc(size_t n);
void *AiwnWasmDataBase(void);
size_t AiwnWasmDataUsed(void);
void AiwnWasmDataMark(void);
size_t AiwnWasmDataStart(void);
void AiwnWasmDataLoad(size_t start, const void *src, size_t n);
/* Chromium JS self-profiling bridge.  Each wrapper writes a NUL-terminated
 * string into [dst,dst+cap) and returns its length; <0 means the text is an
 * error message.  Start returns 0 on success.  EM_ASYNC_JS: call only from a
 * JSPI-capable (suspendable) HolyC task. */
int64_t AiwnWasmProfStart(int64_t dst, int64_t cap)
    AIWN_WASM_IMPORT(AiwnWasmProfStart);
int64_t AiwnWasmProfStop(int64_t dst, int64_t cap, int64_t min_hits)
    AIWN_WASM_IMPORT(__asyncjs__AiwnWasmProfStop);
/* Start the JS-driven EMMainLoop pump (JSPI-capable entry). */
void AiwnWasmStartMainLoop(void) AIWN_WASM_IMPORT(AiwnWasmStartMainLoop);
int64_t AiwnWasmTaskContextGetFP(void);
int AiwnWasmLateLink(void) AIWN_WASM_IMPORT(AiwnWasmLateLink);
#if defined(__EMSCRIPTEN__)
int AiwnWasmAirJitEnabled(void) AIWN_WASM_IMPORT(AiwnWasmAirJitEnabled);
int AiwnWasmAirLateLink(const void *p, size_t n) AIWN_WASM_IMPORT(AiwnWasmAirLateLink);
#endif
/* Late-link one serialised module at the table index it had when the image
   was built (padding the table when earlier build-time entries were JIT
   modules).  want < 0 appends at the current length. */
int64_t AiwnWasmLinkImageModuleAt(void *ptr, int64_t len, int64_t want);
/* AOT bundle: one module for the whole image. */
void CL_AotBundleBegin(void);
uint8_t *CL_AotBundleFinish(size_t *len, int *nfuncs);
int CL_AotBundleActive(void);
uint64_t CL_AotBundleBase(void);
/* C imports bound through PrsAddSymbol are STK_* wrappers that take one
   `int64_t *stk` argument.  The wasm FFI has to build that array. */
void AiwnWasmRegisterCImport(void *fun_ptr, const char *name, int64_t arity,
                             int64_t naked, int64_t ret_void);
void AiwnWasmRegisterFuncName(int64_t idx, const char *name);
void AiwnWasmDoldocSlot(int64_t addr);
void CL_AotSlotReset(void);
void CL_AotFuncAdd(const char *name, uint64_t index);
int CL_AotFuncCount(void);
const char *CL_AotFuncName(int k);
uint64_t CL_AotFuncIndex(int k);
int CL_AotSlotCount(void);
const char *CL_AotSlotName(int k);
void *CL_AotSlotAddress(int k);
int AiwnWasmLinkBundle(void *ptr, int64_t len, int64_t data_base,
                       int64_t data_len, int64_t base, int64_t nfuncs);
int AiwnWasmIsCodePtr(void *ptr) AIWN_WASM_IMPORT(AiwnWasmIsCodePtr);
int64_t AiwnWasmCall(void *function);
int64_t AiwnWasmCallArgs(void *function, int64_t argc, int64_t *argv);
int64_t AiwnWasmAwake(void);
void AiwnWasmInterrupt(void);
/* Shared-memory IRQ clock: linear-memory address of the atomic word the
 * dedicated pthread publishes and HolyC time imports read. */
/* Maximum TempleOS cores on WASM (matches MP_PROCESSORS_NUM).  Core 0 stays
 * on the main UI thread; cores 1..mp_cnt()-1 run on real Emscripten pthreads
 * sized dynamically to the host's hardwareConcurrency.  The detached clock
 * pthread is not a TempleOS core. */
#define AIWN_WASM_MAX_CORES 128
#define AIWN_WASM_CORE_COUNT AIWN_WASM_MAX_CORES
/* Shared-memory wake counters, one per HolyC core.  MPAwake() bumps the
 * target core's word; a JS tick in that worker resolves its parked JSPI
 * stacks, so a core thread can be woken from the main thread without a
 * cross-worker promise. */
extern int64_t aiwn_wasm_core_wake[AIWN_WASM_MAX_CORES];
int64_t AiwnWasmCoreWakeAddress(void);
/* Core ownership of a CTask, recorded when its context is made.  Yield()
 * refuses to start a task belonging to another worker: Emscripten gives each
 * pthread its own wasm table and its own JS parked-task map, so a stolen
 * task would be started twice. */
int64_t AiwnWasmTaskCore(int64_t task);
int64_t AiwnWasmYieldCoresAddress(void);
/* Called once in a core pthread before its HolyC entry runs.  Instantiates
 * the AOT bundle into the worker's own table (Emscripten pthreads share
 * memory but not tables) and installs the JS task/wake plumbing. */
void AiwnWasmCoreSetup(void *fp, int64_t core, void *fs)
    AIWN_WASM_IMPORT(AiwnWasmCoreSetup);
int AiwnWasmThreadsEnabled(void) AIWN_WASM_IMPORT(AiwnWasmThreadsEnabled);
int AiwnWasmHostCores(void) AIWN_WASM_IMPORT(AiwnWasmHostCores);
/* One spawn per TempleOS core (InitCPUs and the C fallback may both ask). */
extern int aiwn_wasm_core_spawned[AIWN_WASM_MAX_CORES];
/* Called at JIT loop backedges to ask the scheduler to handle Ctrl+Alt+C/X. */
int64_t AiwnWasmBreakCheck(void);
int64_t AiwnWasmPollFlagAddr(void);
void AiwnWasmTouchYield(void);
/* Native-style backtrace for CallerRep(): fill dst with a NUL-terminated
 * list of wasm frames (offset:name), one per line.  Returns its byte length. */
int64_t AiwnWasmCallStack(int64_t dst, int64_t cap);
/* Resolved value of an image symbol (bundle_base+ordinal for functions). */
int64_t AiwnWasmSymVal(const char *name);
/* Disassemble a generated function by table index. Caller frees with Free. */
uint8_t *AiwnWasmUfIndex(int64_t index);
/* Browser clipboard bridge (navigator.clipboard + DOM paste events). */
void AiwnWasmSetClipboard(const char *text)
    AIWN_WASM_IMPORT(AiwnWasmSetClipboard);
int64_t AiwnWasmGetClipboard(char *dst, int64_t cap)
    AIWN_WASM_IMPORT(AiwnWasmGetClipboard);
int64_t AiwnWasmBundleBase(void);
int64_t AiwnWasmBundleCount(void);
int64_t AiwnWasmClockAddress(void);
int64_t *AiwnWasmSingleStepFlag(void);
/* Worker-side AOT bundle setup helpers (linear-memory snapshots read by the
 * JS glue, which cannot see the main thread's JS Maps). */
int64_t AiwnWasmBundleDescAddress(void);
int64_t AiwnWasmCImportBufAddress(void);
int64_t AiwnWasmCImportDump(int64_t dst, int64_t cap);
int64_t AiwnWasmAdamTask(void);

#undef AIWN_WASM_IMPORT
