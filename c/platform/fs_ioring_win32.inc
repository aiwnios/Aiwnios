/* Windows 11 IoRing fast-path for whole-file reads and writes (c/fs.c).
 *
 * Dynamically resolves kernelbase.dll IoRing exports (Windows 11 21H2+ for
 * ReadFile, 22H2+ IORING_VERSION_3 for WriteFile) with self-contained Win64 ABI
 * definitions so MinGW-w64 cross-builds work without newer SDK ioringapi.h.
 * Transparently falls back to NtReadFile/NtWriteFile on Windows 10 or any
 * unsupported handle/error. Set AIWN_IORING=0 to force fallback for A/B tests.
 */

#ifdef _WIN64

typedef struct AIWN_HIORING__ *AIWN_HIORING;

typedef enum {
  AIWN_IORING_VERSION_INVALID = 0,
  AIWN_IORING_VERSION_1 = 1,
  AIWN_IORING_VERSION_2 = 2,
  AIWN_IORING_VERSION_3 = 3,
} AIWN_IORING_VERSION;

typedef struct {
  UINT32 MaxVersion;
  UINT32 MaxSubmissionQueueSize;
  UINT32 MaxCompletionQueueSize;
  UINT32 FeatureFlags;
} AIWN_IORING_CAPABILITIES;

typedef struct {
  UINT32 Required;
  UINT32 Advisory;
} AIWN_IORING_CREATE_FLAGS;

typedef enum {
  AIWN_IORING_REF_RAW = 0,
  AIWN_IORING_REF_REGISTERED = 1,
} AIWN_IORING_REF_KIND;

typedef struct {
  AIWN_IORING_REF_KIND Kind;
  union {
    HANDLE Handle;
    UINT32 IndexPlusOne;
  } Handle;
} AIWN_IORING_HANDLE_REF;

typedef struct {
  AIWN_IORING_REF_KIND Kind;
  union {
    void *Address;
    struct {
      UINT32 BufferIndex;
      UINT32 Offset;
    } IndexAndOffset;
  } Buffer;
} AIWN_IORING_BUFFER_REF;

typedef struct {
  UINT_PTR UserData;
  HRESULT ResultCode;
  ULONG_PTR Information;
} AIWN_IORING_CQE;

typedef HRESULT(WINAPI *AiwnQueryIoRingCapsFn)(AIWN_IORING_CAPABILITIES *);
typedef HRESULT(WINAPI *AiwnCreateIoRingFn)(AIWN_IORING_VERSION,
                                            AIWN_IORING_CREATE_FLAGS, UINT32,
                                            UINT32, AIWN_HIORING *);
typedef HRESULT(WINAPI *AiwnCloseIoRingFn)(AIWN_HIORING);
typedef HRESULT(WINAPI *AiwnBuildIoRingReadFileFn)(AIWN_HIORING,
                                                   AIWN_IORING_HANDLE_REF,
                                                   AIWN_IORING_BUFFER_REF,
                                                   UINT32, UINT64, UINT_PTR,
                                                   UINT32);
typedef HRESULT(WINAPI *AiwnBuildIoRingWriteFileFn)(AIWN_HIORING,
                                                    AIWN_IORING_HANDLE_REF,
                                                    AIWN_IORING_BUFFER_REF,
                                                    UINT32, UINT64, UINT32,
                                                    UINT_PTR, UINT32);
typedef HRESULT(WINAPI *AiwnSubmitIoRingFn)(AIWN_HIORING, UINT32, UINT32,
                                            UINT32 *);
typedef HRESULT(WINAPI *AiwnPopIoRingCqeFn)(AIWN_HIORING, AIWN_IORING_CQE *);

static struct {
  int state; /* 0 = uninit, 1 = read-only (v1/v2), 2 = read+write (v3), -1 = off */
  AIWN_IORING_VERSION ver;
  AiwnQueryIoRingCapsFn query_caps;
  AiwnCreateIoRingFn create_ring;
  AiwnCloseIoRingFn close_ring;
  AiwnBuildIoRingReadFileFn build_read;
  AiwnBuildIoRingWriteFileFn build_write;
  AiwnSubmitIoRingFn submit;
  AiwnPopIoRingCqeFn pop_cqe;
} win_ioring_api;

static _Thread_local AIWN_HIORING thrd_win_ioring = NULL;
static _Thread_local int thrd_win_ioring_failed = 0;

static int win_ioring_init(void) {
  int st = __atomic_load_n(&win_ioring_api.state, __ATOMIC_ACQUIRE);
  if (st != 0)
    return st > 0 ? st : 0;
  static LONG lock = 0;
  while (InterlockedExchange(&lock, 1) != 0)
    YieldProcessor();
  st = win_ioring_api.state;
  if (st == 0) {
    const char *env = getenv("AIWN_IORING");
    if (env && env[0] == '0' && env[1] == '\0') {
      st = -1;
    } else {
      HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
      if (kb) {
        win_ioring_api.query_caps =
            (AiwnQueryIoRingCapsFn)(void *)GetProcAddress(
                kb, "QueryIoRingCapabilities");
        win_ioring_api.create_ring =
            (AiwnCreateIoRingFn)(void *)GetProcAddress(kb, "CreateIoRing");
        win_ioring_api.close_ring =
            (AiwnCloseIoRingFn)(void *)GetProcAddress(kb, "CloseIoRing");
        win_ioring_api.build_read =
            (AiwnBuildIoRingReadFileFn)(void *)GetProcAddress(
                kb, "BuildIoRingReadFile");
        win_ioring_api.build_write =
            (AiwnBuildIoRingWriteFileFn)(void *)GetProcAddress(
                kb, "BuildIoRingWriteFile");
        win_ioring_api.submit =
            (AiwnSubmitIoRingFn)(void *)GetProcAddress(kb, "SubmitIoRing");
        win_ioring_api.pop_cqe =
            (AiwnPopIoRingCqeFn)(void *)GetProcAddress(kb,
                                                       "PopIoRingCompletion");
      }
      if (win_ioring_api.query_caps && win_ioring_api.create_ring &&
          win_ioring_api.close_ring && win_ioring_api.build_read &&
          win_ioring_api.submit && win_ioring_api.pop_cqe) {
        AIWN_IORING_CAPABILITIES caps;
        memset(&caps, 0, sizeof(caps));
        if (SUCCEEDED(win_ioring_api.query_caps(&caps)) &&
            caps.MaxVersion >= AIWN_IORING_VERSION_1) {
          if (caps.MaxVersion >= AIWN_IORING_VERSION_3 &&
              win_ioring_api.build_write) {
            win_ioring_api.ver = AIWN_IORING_VERSION_3;
            st = 2;
          } else {
            win_ioring_api.ver = (AIWN_IORING_VERSION)caps.MaxVersion;
            st = 1;
          }
        } else {
          st = -1;
        }
      } else {
        st = -1;
      }
    }
    __atomic_store_n(&win_ioring_api.state, st, __ATOMIC_RELEASE);
  }
  InterlockedExchange(&lock, 0);
  return st > 0 ? st : 0;
}

static AIWN_HIORING win_ioring_thread_ring(void) {
  if (thrd_win_ioring)
    return thrd_win_ioring;
  if (thrd_win_ioring_failed || !win_ioring_init())
    return NULL;
  AIWN_IORING_CAPABILITIES caps;
  memset(&caps, 0, sizeof(caps));
  UINT32 sq = 32, cq = 64;
  if (SUCCEEDED(win_ioring_api.query_caps(&caps))) {
    if (caps.MaxSubmissionQueueSize && sq > caps.MaxSubmissionQueueSize)
      sq = caps.MaxSubmissionQueueSize;
    if (caps.MaxCompletionQueueSize && cq > caps.MaxCompletionQueueSize)
      cq = caps.MaxCompletionQueueSize;
  }
  if (sq < 8 || cq < 8) {
    thrd_win_ioring_failed = 1;
    return NULL;
  }
  AIWN_IORING_CREATE_FLAGS flags = {0, 0};
  AIWN_HIORING h = NULL;
  HRESULT hr = win_ioring_api.create_ring(win_ioring_api.ver, flags, sq, cq, &h);
  if (FAILED(hr) || !h) {
    thrd_win_ioring_failed = 1;
    return NULL;
  }
  thrd_win_ioring = h;
  return h;
}

/* Discard a poisoned thread-local ring so orphaned SQEs or undrained CQEs
 * referencing a caller's buffer can never execute on a future I/O call. */
static void win_ioring_discard_ring(void) {
  if (thrd_win_ioring) {
    win_ioring_api.close_ring(thrd_win_ioring);
    thrd_win_ioring = NULL;
  }
}

/* Read `total` bytes from `fh` starting at offset 0 using Windows IoRing.
 * Returns bytes read (>=0) on success, or -1 to fall back to NtReadFile. */
static int64_t win_ioring_read_all(HANDLE fh, char *buf, int64_t total) {
  if (total <= 0)
    return 0;
  AIWN_HIORING ring = win_ioring_thread_ring();
  if (!ring)
    return -1;
  AIWN_IORING_HANDLE_REF fref;
  fref.Kind = AIWN_IORING_REF_RAW;
  fref.Handle.Handle = fh;
  int64_t got = 0;
  while (got < total) {
    /* Batch up to 8 x 1 MiB SQEs per SubmitIoRing on large files. */
    UINT32 queued = 0;
    int64_t batch_off = got;
    while (batch_off < total && queued < 8) {
      int64_t rem = total - batch_off;
      UINT32 chunk = rem > (1LL << 20) ? (UINT32)(1U << 20) : (UINT32)rem;
      AIWN_IORING_BUFFER_REF bref;
      bref.Kind = AIWN_IORING_REF_RAW;
      bref.Buffer.Address = buf + batch_off;
      HRESULT hr = win_ioring_api.build_read(ring, fref, bref, chunk,
                                             (UINT64)batch_off, (UINT_PTR)queued,
                                             0);
      if (FAILED(hr)) {
        win_ioring_discard_ring();
        return -1;
      }
      batch_off += chunk;
      queued++;
    }
    UINT32 submitted = 0;
    HRESULT hr = win_ioring_api.submit(ring, queued, INFINITE, &submitted);
    if (FAILED(hr) || submitted != queued) {
      win_ioring_discard_ring();
      return -1;
    }
    int err = 0;
    for (UINT32 i = 0; i < queued; i++) {
      AIWN_IORING_CQE cqe;
      if (win_ioring_api.pop_cqe(ring, &cqe) != S_OK || FAILED(cqe.ResultCode))
        err = 1;
      else
        got += (int64_t)cqe.Information;
    }
    if (err) {
      win_ioring_discard_ring();
      return -1;
    }
    if (got < batch_off)
      break; /* Short read / EOF */
  }
  return got;
}

/* Write `len` bytes to `fh` starting at offset 0 using Windows 11 22H2+ IoRing.
 * Returns 1 on complete write, 0 to fall back to NtWriteFile. */
static int win_ioring_write_all(HANDLE fh, const char *buf, size_t len) {
  if (len == 0)
    return 1;
  if (win_ioring_init() < 2)
    return 0;
  AIWN_HIORING ring = win_ioring_thread_ring();
  if (!ring)
    return 0;
  AIWN_IORING_HANDLE_REF fref;
  fref.Kind = AIWN_IORING_REF_RAW;
  fref.Handle.Handle = fh;
  size_t done = 0;
  while (done < len) {
    UINT32 queued = 0;
    size_t batch_off = done;
    while (batch_off < len && queued < 8) {
      size_t rem = len - batch_off;
      UINT32 chunk = rem > (1ULL << 20) ? (UINT32)(1U << 20) : (UINT32)rem;
      AIWN_IORING_BUFFER_REF bref;
      bref.Kind = AIWN_IORING_REF_RAW;
      bref.Buffer.Address = (void *)(buf + batch_off);
      HRESULT hr = win_ioring_api.build_write(
          ring, fref, bref, chunk, (UINT64)batch_off, 0, (UINT_PTR)queued, 0);
      if (FAILED(hr)) {
        win_ioring_discard_ring();
        return 0;
      }
      batch_off += chunk;
      queued++;
    }
    UINT32 submitted = 0;
    HRESULT hr = win_ioring_api.submit(ring, queued, INFINITE, &submitted);
    if (FAILED(hr) || submitted != queued) {
      win_ioring_discard_ring();
      return 0;
    }
    int err = 0;
    for (UINT32 i = 0; i < queued; i++) {
      AIWN_IORING_CQE cqe;
      if (win_ioring_api.pop_cqe(ring, &cqe) != S_OK || FAILED(cqe.ResultCode))
        err = 1;
      else
        done += (size_t)cqe.Information;
    }
    if (err) {
      win_ioring_discard_ring();
      return 0;
    }
    if (done < batch_off)
      return 0;
  }
  return done == len;
}

#endif
