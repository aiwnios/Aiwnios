#  include <emscripten.h>
#  include <pthread.h>
#  include <time.h>
int64_t mp_cnt();
CHashTable *glbl_table;
/* TempleOS core 0 stays on the main UI thread; core 1 is a real pthread.
 * The clock pthread is detached and invisible to HolyC. */
int64_t mp_cnt() {
  return AiwnWasmThreadsEnabled() ? AIWN_WASM_CORE_COUNT : 1;
}
void MPSetProfilerInt(void *fp, int c, int64_t feq) {
  (void)fp, (void)c, (void)feq;
}
/* CCPU layout from Src/KernelA.HH: ready is word 32 after CCPU.addr. */
#define AIWN_WASM_CPU_READY_WORD 32
static void aiwn_wasm_cpu_ready(void *gs) {
  if (gs)
    ((int64_t *)gs)[AIWN_WASM_CPU_READY_WORD] |= 1;
}
int aiwn_wasm_core_spawned[AIWN_WASM_CORE_COUNT];
typedef struct {
  void *fp, *gs, *fs;
  int64_t core;
} CThreadPair;
static void *aiwn_core_thread(void *p) {
  CThreadPair *pair = p;
  SetHolyGs(pair->gs);
  /* InitCPUs runs while the main thread links the image bundle.  Wait until
   * the shared-memory pointer is published before installing our copy. */
  for (int i = 0; i < 30000; i++) {
    size_t len = 0;
    if (AiwnWasmBundleBytes(&len) && len)
      break;
    struct timespec nap = {0, 1000000};
    nanosleep(&nap, NULL);
  }
  /* Emscripten pthreads share linear memory but not the wasm table or the
   * JS parked-task map.  Install this worker's copy of the AOT bundle before
   * its HolyC seth task makes its first indirect call. */
  AiwnWasmCoreSetup(pair->fp, pair->core, pair->fs);
  /* C-side helper state is TLS too: Boot() only created the main thread's
     Fs/heap.  Give this worker its own C task so allocator imports (e.g.
     AiwnWasmFrameCell) do not dereference a NULL Fs.  HolyC's Fs remains the
     boot task passed from the main thread. */
  Fs = calloc(1, 16384);
  VFsThrdInit();
  TaskInit(Fs, NULL, 0);
  SetHolyFs(pair->fs);
  FFI_CALL_TOS_0(pair->fp);
  free(pair);
  return NULL;
}
void SpawnCore(void *fp, void *gs, int64_t core) {
  if (core <= 0 || core >= AIWN_WASM_CORE_COUNT) {
    /* Core 0: Boot()/UI stays on the main thread, as on native. */
    SetHolyGs(gs);
    FFI_CALL_TOS_0(fp);
    return;
  }
  if (aiwn_wasm_core_spawned[core])
    return;
  aiwn_wasm_core_spawned[core] = 1;
  /* The image's InitCPUs() spins on CCPU.ready after this call.  Publish it
   * here so the main thread keeps booting while the worker starts up. */
  aiwn_wasm_cpu_ready(gs);
  CThreadPair *pair = calloc(1, sizeof *pair);
  if (!pair)
    return;
  pair->fp = fp, pair->gs = gs, pair->core = core;
  /* Fs is TLS: hand the worker the boot task that was current here, instead
   * of looking it up with the C symbol table from a second wasm instance
   * (that Abseil map is not safe to read concurrently with the main boot). */
  pair->fs = GetHolyFs();
  pthread_t tid;
  /* The seth task will set this too, but publishing it here keeps any
   * caller that waits on CCPU.ready from spinning while the worker starts. */
  aiwn_wasm_cpu_ready(gs);
  if (pthread_create(&tid, NULL, aiwn_core_thread, pair) != 0) {
    free(pair);
    return;
  }
  pthread_detach(tid);
}
void __bootstrap_tls() {
}
void MPSleepHP(int64_t ns) {
  /* Blocking the browser main thread would freeze the GUI; a worker may
   * sleep normally (Emscripten turns nanosleep into Atomics.wait there). */
  if (emscripten_is_main_runtime_thread() || ns <= 0)
    return;
  struct timespec ts = {0};
  ts.tv_nsec = (ns % 1000000) * 1000L;
  ts.tv_sec = ns / 1000000;
  nanosleep(&ts, NULL);
}
void MPAwake(int64_t core) {
  if (core >= 0 && core < AIWN_WASM_CORE_COUNT)
    __atomic_fetch_add(&aiwn_wasm_core_wake[core], 1, __ATOMIC_SEQ_CST);
  AiwnWasmAwake();
}
void InteruptCore(int64_t core) {
  (void)core;
  AiwnWasmInterrupt();
}
