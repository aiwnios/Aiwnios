#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#if defined(__OpenBSD__) && !defined(_BSD_SOURCE)
#  define _BSD_SOURCE 1
#endif
/* Core C runtime helpers: task bootstrap, host exception pads, symbol lookup,
 * and cached environment toggles. */
#include "aiwn_arch.h"
#include "aiwn_asm.h"
#include "aiwn.h"
#include "aiwn_hash.h"
#include "aiwn_mem.h"
#include "aiwn_multic.h"
#include "aiwn_que.h"
#if AIWN_ARCH_E2K
#  include "e2k_runtime.h"
#  include "e2k_bridge.h"
#else
#  include <setjmp.h>
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Task bootstrap ----------------------------------------------------- */
_Thread_local struct CTask *Fs;

void TaskExit(void) {
  exit(0);
}

void TaskInit(CTask *task, void *addr, int64_t stk_sz) {
  if (!stk_sz)
    stk_sz = 512 * (1 << 9);
  memset(task, 0, sizeof(CTask));
  task->heap = HeapCtrlInit(NULL, task, 0);
  task->code_heap = HeapCtrlInit(NULL, task, 1);
#if AIWN_ARCH_WASM
  /* HolyC code reads CTask through its own class layout: code_heap at +32 and
   * data_heap at +40.  Publish both heaps at those offsets for guest MAlloc(). */
  *(CHeapCtrl **)((char *)task + 32) = task->code_heap;
  *(CHeapCtrl **)((char *)task + 40) = task->heap;
#endif
  task->except = A_MALLOC(sizeof(CQue), task);
  task->stack = A_MALLOC(stk_sz, task);
  QueInit(task->except);
  CExcept *except = A_MALLOC(sizeof(CExcept), task);
#if !AIWN_ARCH_WASM
  AIWNIOS_makecontext(
      &task->ctx, addr,
      (void *)(~(uintptr_t)0xf &
               ((uintptr_t)task->stack + (uintptr_t)MSize(task->stack))));
#endif
  QueIns(&except->base, task->except);
  task->hash_table = HashTableNew();
  if (Fs && Fs != task)
    HashTableChain(task->hash_table, Fs->hash_table);
}

/* ---- Host exception pads ------------------------------------------------ */
#if !AIWN_ARCH_E2K
jmp_buf *__enter_try(void) {
  CExcept *ex = A_MALLOC(sizeof(CExcept), Fs);
  QueIns(&ex->base, Fs->except->last);
  Fs->catch_except = 0;
  return &ex->ctx;
}

jmp_buf *__throw(uint64_t code) {
  Fs->except_ch = code;
  Fs->catch_except = 0;
  /* With no active try, except->last is the sentinel itself: unlinking it
   * would corrupt the queue and read garbage as a jmp_buf. */
  if (Fs->except->last == Fs->except)
    abort();
  CExcept *ex = (CExcept *)Fs->except->last;
  QueRem(&ex->base);
  memcpy(Fs->throw_pad, ex->ctx, sizeof(ex->ctx));
  A_FREE(ex);
  return &Fs->throw_pad;
}

void AIWNIOS_ExitCatch(void) {
  if (Fs->catch_except) {
    Fs->catch_except = 0;
  } else {
    throw(Fs->except_ch);
  }
}

int64_t AIWNIOS_enter_try(void) {
  return !setjmp(*__enter_try());
}
#else
int AiwnE2kTryThrow(uint64_t code) {
  AirE2kThread *t = air_e2k_thread();
  if (!t->active || !Fs || !Fs->hash_table)
    return 0;
  if (t->pending.pc || t->stop)
    return 1;
  CHashExport *handler =
      (CHashExport *)HashFind("throw", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
  if (!handler || !handler->val)
    return 0;
  /* HolyC throw() copies its pad before freeing the handler.  The inner
   * gateway retires first; the outer C import returns immediately so its own
   * gateway resumes the saved guest PC. */
  FFI_CALL_TOS_2(handler->val, code, 0);
  if (t->pending.pc || t->stop)
    return 1;
  fprintf(stderr, "Aiwnios: e2k guest throw returned without an exception pad\n");
  abort();
}
#endif

void AIWNIOS_throw(uint64_t c) {
  static _Thread_local CHashExport *exp;
  if (!exp)
    exp = (CHashExport *)HashFind("throw", Fs->hash_table, HTT_EXPORT_SYS_SYM, 1);
  if (exp && exp->val)
    FFI_CALL_TOS_1(exp->val, c);
  fprintf(stderr, "AIWNIOS_throw(%.8s) with no throw handler\n", (char *)&c);
  abort();
}

/* ---- Nearest-symbol lookup ---------------------------------------------- */
typedef struct WhichFunState {
  char *fptr;
  int64_t best_dist;
  CHash *best;
} WhichFunState;

static void which_fun_cb(CHash *h, void *ud) {
  WhichFunState *st = ud;
  int64_t dist;
  if (h->type & HTT_FUN) {
    CHashFun *fun = (CHashFun *)h;
    if ((char *)fun->fun_ptr <= st->fptr) {
      dist = st->fptr - (char *)fun->fun_ptr;
      if (dist < st->best_dist) {
        st->best = h;
        st->best_dist = dist;
      }
    }
  }
  if (h->type & HTT_EXPORT_SYS_SYM) {
    CHashExport *exp = (CHashExport *)h;
    if ((char *)exp->val <= st->fptr) {
      dist = st->fptr - (char *)exp->val;
      if (dist < st->best_dist) {
        st->best = h;
        st->best_dist = dist;
      }
    }
  }
}

__attribute__((visibility("default"), used)) char *WhichFun(char *fptr) {
  WhichFunState st = {fptr, 0x1000000, NULL};
  HashTableForEach(Fs->hash_table, which_fun_cb, &st);
  return st.best ? st.best->str : NULL;
}

/* ---- Cached environment knobs (no getenv() on hot compile paths) -------- */
static int64_t g_cl_debug = -1, g_dump_ir = -1;

/* Each knob is published with relaxed atomics: concurrent first readers may
 * both call getenv(), but they store the same value and never tear. */
#define AIWN_CACHED_FLAG(var, name)                                          \
  do {                                                                       \
    int64_t v_ = __atomic_load_n(&(var), __ATOMIC_RELAXED);                  \
    if (v_ < 0) {                                                            \
      v_ = !!getenv(name);                                                   \
      __atomic_store_n(&(var), v_, __ATOMIC_RELAXED);                        \
    }                                                                        \
    return v_;                                                               \
  } while (0)

int64_t AiwnClDebugCached(void) { AIWN_CACHED_FLAG(g_cl_debug, "AIWN_CL_DEBUG"); }

int64_t AiwnCirLegacyOpt(void) {
#if AIWN_ARCH_E2K
  return 0;
#else
  static _Thread_local int cached;
  if (!cached) {
    const char *v = getenv("AIWN_CIR_LEGACY_OPT");
    cached = v && *v && strcmp(v, "0") ? 1 : -1;
  }
  return cached > 0;
#endif
}

int64_t AiwnDumpIRCached(void) { AIWN_CACHED_FLAG(g_dump_ir, "AIWN_DUMP_IR"); }

const char *AiwnDumpIRFnCached(void) {
  /* (const char *)1 = not read yet; NULL is a valid cached answer. */
  static const char *cached = (const char *)1;
  const char *v = __atomic_load_n(&cached, __ATOMIC_ACQUIRE);
  if (v == (const char *)1) {
    v = getenv("AIWN_DUMP_IR_FN");
    __atomic_store_n(&cached, v, __ATOMIC_RELEASE);
  }
  return v;
}

int64_t AiwnNoImportCached(void) {
  static int64_t cached = -1;
  AIWN_CACHED_FLAG(cached, "AIWN_NO_IMPORT");
}

int64_t DoNothing(void) {
  return 0;
}

/* ==== pgo.c ==== */
/* End-to-end Profile-Guided Optimization (AIWN_PGO) runtime & HCRT map glue.
 *
 * Why this splits responsibility with AIR (`air/pgo.h`):
 *   - AIR owns `AIPGO001` v2 profile loading, lossless saturating accumulation,
 *     `air_pgo_fn_fingerprint()`, Q16 `branch_prob` derivation
 *     (`air_pgo_derive_hints`), atomic merge-save (`air_pgo_profile_merge_save`),
 *     `AirPgoMap` / `AirPgoSession` / `AIRPGO02` LE serialization, and generic
 *     AOT IR counter splicing (`air_pgo_instrument_fn` / `air_pgo_emit_counter_ptr`).
 *   - Aiwnios owns only what is specific to the HCRT2.BIN AOT/boot format:
 *     the 2 MiB BSS `__aiwn_pgo_counters` symbol, appending/binding the
 *     temporary `AIRPGO02` trailer in `HCRT2.BIN`, and the `AIWN_PGO_*`
 *     environment variable plumbing. */
#include "aiwn_pgo.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Global runtime counter buffer exported as "__aiwn_pgo_counters". */
static uint64_t aiwn_pgo_counters[AIWN_PGO_MAX_COUNTERS];

uint64_t *AiwnPgoCounterArray(void) { return aiwn_pgo_counters; }

/* ---- Environment queries (cached once per process) ---- */

typedef struct {
  int instrument;
  int trace;
  const char *gen_path;
  const char *use_path;
} PgoEnv;

static PgoEnv pgo_env_get(void) {
  /* 0 = unread, 1 = being read, 2 = published. One thread fills `cached`;
   * others wait so no reader observes a half-written struct. */
  static _Atomic int inited = 0;
  static PgoEnv cached;
  int st = atomic_load_explicit(&inited, memory_order_acquire);
  if (st != 2) {
    int expect = 0;
    if (!atomic_compare_exchange_strong_explicit(&inited, &expect, 1,
                                                 memory_order_acquire,
                                                 memory_order_acquire)) {
      while (atomic_load_explicit(&inited, memory_order_acquire) != 2)
        ;
      return cached;
    }
    const char *inst = getenv("AIWN_PGO_INSTRUMENT");
    int instrument = (inst && *inst && strcmp(inst, "0") != 0);
    const char *tr = getenv("AIWN_PGO_TRACE");
    int trace = (tr && *tr && strcmp(tr, "0") != 0);
    const char *gp = getenv("AIWN_PGO_GEN");
    const char *gen_path = (gp && *gp) ? gp : NULL;
    const char *up = getenv("AIWN_PGO_USE");
    const char *use_path = (up && *up) ? up : NULL;
    /* AIWN_PGO_USE and AIWN_PGO_INSTRUMENT are mutually exclusive: INSTRUMENT
     * produces unprofiled training images, USE consumes collected profiles. */
    if (instrument) use_path = NULL;
    cached = (PgoEnv){instrument, trace, gen_path, use_path};
    atomic_store_explicit(&inited, 2, memory_order_release);
  }
  return cached;
}

int AiwnPgoInstrumentEnabled(void) { return pgo_env_get().instrument; }
int AiwnPgoGenEnabled(void) { return pgo_env_get().gen_path != NULL; }
int AiwnPgoUseEnabled(void) { return pgo_env_get().use_path != NULL; }
int AiwnPgoTraceEnabled(void) { return pgo_env_get().trace; }

/* ---- Shared AIR PGO session (block-map + flush + lazy profile load) ---- */

static AirPgoSession pgo_session;
static uint32_t pgo_session_lock;
static int pgo_session_inited;
static atomic_int pgo_use_warned;

static void pgo_session_ensure_init(void) {
  if (__atomic_load_n(&pgo_session_inited, __ATOMIC_ACQUIRE)) return;
  while (__atomic_exchange_n(&pgo_session_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
  }
  if (!pgo_session_inited) {
    air_pgo_session_init(&pgo_session, aiwn_pgo_counters, AIWN_PGO_MAX_COUNTERS);
    const char *up = pgo_env_get().use_path;
    if (up) (void)air_pgo_session_set_use_path(&pgo_session, up);
    __atomic_store_n(&pgo_session_inited, 1, __ATOMIC_RELEASE);
  }
  __atomic_store_n(&pgo_session_lock, 0u, __ATOMIC_RELEASE);
}

AirPgoMap *AiwnPgoBlockMap(void) {
  pgo_session_ensure_init();
  return &pgo_session.map;
}

int AiwnPgoAllocCounters(const char *name, uint32_t nb, uint64_t cfg_hash,
                         uint32_t *base_idx_out) {
  pgo_session_ensure_init();
  return air_pgo_map_alloc(&pgo_session.map, name, nb, cfg_hash, base_idx_out);
}

void AiwnPgoSaveMap(const char *drive) {
  if (!AiwnPgoInstrumentEnabled() || !drive) return;
  pgo_session_ensure_init();
  if (!pgo_session.map.count) return;

  size_t plen = strlen(drive) + sizeof "/HCRT2.BIN";
  char *path = (char *)malloc(plen);
  if (!path) return;
  snprintf(path, plen, "%s/HCRT2.BIN", drive);

  size_t trailer_bytes = 0;
  int ok = air_pgo_map_append_file(&pgo_session.map, path, &trailer_bytes);
  free(path);
  if (ok && AiwnPgoTraceEnabled()) {
    fprintf(stderr,
            "[AIWN_PGO] instrumented %u AOT functions (%u basic blocks, %llu B map trailer)\n",
            pgo_session.map.count, pgo_session.map.total_counters,
            (unsigned long long)trailer_bytes);
  }
}

void AiwnPgoBindHcrt(const void *image, size_t size) {
  if (!image || size < AIR_PGO_MAP_FOOTER_SIZE) return;
  pgo_session_ensure_init();
  if (pgo_session.map.count != 0) return;
  (void)air_pgo_map_deserialize(&pgo_session.map, image, size);
}

void AiwnPgoFlushProfile(void) {
  const char *path = pgo_env_get().gen_path;
  if (!path) return;
  pgo_session_ensure_init();
  if (!pgo_session.map.count) return;

  AirPgoFlushStats st = {0};
  int ok = air_pgo_session_flush(&pgo_session, path, &st);
  if (st.total_fns && AiwnPgoTraceEnabled()) {
    fprintf(stderr,
            "[AIWN_PGO] %s profile '%s': %u/%u functions executed this run (%llu block execs)\n",
            ok ? "flushed" : "FAILED to flush", path,
            st.executed_fns, st.total_fns, (unsigned long long)st.run_execs);
  }
}

static AirPgoProfile *pgo_use_ensure_loaded(void) {
  pgo_session_ensure_init();
  AirPgoProfile *prof = air_pgo_session_use_profile(&pgo_session);
  if (!prof && AiwnPgoTraceEnabled() && pgo_env_get().use_path &&
      atomic_exchange(&pgo_use_warned, 1) == 0) {
    fprintf(stderr, "[AIWN_PGO] warning: could not load profile '%s'\n",
            pgo_env_get().use_path);
  }
  return prof;
}

int AiwnPgoAttach(AirFunction *f, const char *name, AirPgoHints *hints_out) {
  if (!AiwnPgoUseEnabled() || !f || !name || !*name || !f->nb || !hints_out)
    return 0;
  (void)pgo_use_ensure_loaded();
  return air_pgo_session_attach(&pgo_session, f, name, hints_out);
}

AirPgoProfile *AiwnPgoUseProfile(void) {
  if (!AiwnPgoUseEnabled()) return NULL;
  return pgo_use_ensure_loaded();
}

void AiwnPgoReportUseStats(void) {
  if (!AiwnPgoUseEnabled() || !AiwnPgoTraceEnabled()) return;
  pgo_session_ensure_init();
  AirPgoUseStats st = {0};
  air_pgo_session_use_stats(&pgo_session, &st);
  fprintf(stderr,
          "[AIWN_PGO] applied profile '%s': matched %u/%u AOT functions (%u hot, %u cold, %u unmatched, %llu cumulative execs)\n",
          pgo_env_get().use_path, st.matched, st.matched + st.missed,
          st.hot, st.cold, st.missed, (unsigned long long)st.total_execs);
}

/* ==== sound.c ==== */
#include "aiwn_arch.h"
#if !AIWN_ARCH_WASM
// mingw's SDL headers pull in x86intrin.h, which needs the AVX types that
// this define suppresses on Linux.
#  if !defined(_WIN32) && !defined(WIN32)
#    define _IMMINTRIN_H_INCLUDED
#  endif
#  include <SDL.h>
#else
#  include <SDL2/SDL.h>
#  include <emscripten.h>
#endif

#include <math.h>
#include <stdatomic.h>

static SDL_AudioDeviceID output;
static int64_t sample;
// Written from HolyC on the main thread, read by the SDL audio thread:
// use relaxed atomics so there is no C data race (UB) even though x86-64
// happens to make aligned 8-byte accesses atomic.
static _Atomic int64_t freq;
static _Atomic double vol = .2;
static SDL_AudioSpec have;
void AiwniosSetVolume(double v) {
  if (!(v >= 0.))
    v = 0.; // clamp NaN and negatives
  if (v > 100.)
    v = 100.;
  atomic_store_explicit(&vol, v / 100., memory_order_relaxed);
}
double AiwniosGetVolume(void) {
  return atomic_load_explicit(&vol, memory_order_relaxed) * 100;
}
static uint8_t *WriteSample(uint8_t *out, int8_t v) {
  int64_t big = v;
  double volume = atomic_load_explicit(&vol, memory_order_relaxed);
  size_t bitsz = (size_t)SDL_AUDIO_BITSIZE(have.format) >> 3;
  union {
    int32_t i;
    float f; // iee754 single Precision if you are sane
  } f32u;
  union {
    int64_t i;
    double f; // iee754 single Precision if you are sane
  } f64u;
  if (SDL_AUDIO_ISFLOAT(have.format)) {
    if (SDL_AUDIO_BITSIZE(have.format) == 32) {
      f32u.f = v * volume / 127;
      big = f32u.i;
    } else if (SDL_AUDIO_BITSIZE(have.format) == 64) {
      f64u.f = v * volume / 127;
      big = f64u.i;
    }
  } else {
    /* Scale the int8 amplitude to the format's full range in both cases;
     * unsigned formats are centered at 1<<(bits-1) instead of zero (the old
     * unsigned path added the raw int8, i.e. near-silence above 8 bits). */
    int64_t half = 1ll << (SDL_AUDIO_BITSIZE(have.format) - 1);
    int64_t scaled = (int64_t)((double)v / 127. * volume * (double)(half - 1));
    big = SDL_AUDIO_ISSIGNED(have.format) ? scaled : half + scaled;
  }
  if (SDL_AUDIO_ISBIGENDIAN(have.format))
    switch (bitsz) {
    case 2: {
      uint16_t b = __builtin_bswap16(big);
      __builtin_memcpy(&big, &b, 2);
    } break;
    case 4: {
      uint32_t b = __builtin_bswap32(big);
      __builtin_memcpy(&big, &b, 4);
    } break;
    case 8: {
      uint64_t b = __builtin_bswap64(big);
      __builtin_memcpy(&big, &b, 8);
    } break;
    }
  __builtin_memcpy(out, &big, bitsz);
  out += bitsz;
  return out;
}
static void AudioCB(void *ul, Uint8 *out, int len) {
  unsigned int i, i2;
  int bits = SDL_AUDIO_BITSIZE(have.format);
  if (!have.channels || !have.freq || !bits)
    return;
  int64_t f = atomic_load_explicit(&freq, memory_order_relaxed);
  int64_t fpb = len / have.channels / (bits / 8);
  for (i = 0; i < fpb; i++) {
    double t = (double)++sample / have.freq;
    double amp = sin(2.0 * M_PI * t * f);
    int64_t maxed = copysign(127, amp);
    if (!f)
      maxed = 0;
    for (i2 = 0; i2 != have.channels; i2++)
      out = WriteSample(out, maxed);
  }
}
void SndFreq(int64_t f) {
  atomic_store_explicit(&freq, f, memory_order_relaxed);
  if (!f) {
    SDL_PauseAudioDevice(output, 1);
  } else
    SDL_PauseAudioDevice(output, 0);
}
static int audio_init = 0;
void InitSound(void) {
  SDL_AudioSpec want;
  if (0 > SDL_Init(SDL_INIT_AUDIO))
    return;
  audio_init = 1;
  want = (SDL_AudioSpec){0};
  want.freq = 24000;
  want.format = AUDIO_F32;
  want.channels = 2;
  want.samples = 256;
  want.callback = AudioCB;
  output =
      SDL_OpenAudioDevice(NULL, 0, &want, &have, SDL_AUDIO_ALLOW_ANY_CHANGE);
  if (!output) {
    audio_init = 0;
    return;
  }
  SDL_PauseAudioDevice(output, 0);
}

void DeinitSound(void) {
  if (!audio_init)
    return;
  SDL_PauseAudioDevice(output, 1);
  SDL_CloseAudioDevice(output);
}

/* ==== dbg.c ==== */
/* Darwin's signal/ucontext extensions are required below. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif

/* OpenBSD hides SIGWINCH/SIGINFO behind __BSD_VISIBLE as soon as
   _XOPEN_SOURCE is defined.  The debugger needs those signals on every POSIX
   host, so request the BSD extensions explicitly. */
#if defined(__OpenBSD__) && !defined(_BSD_SOURCE)
#  define _BSD_SOURCE 1
#endif

#if defined(_WIN32) || defined(WIN32) || defined(_WIN64)
#  include "platform/dbg_win32.inc"
#else
#  include "platform/dbg_unix.inc"
#endif
