
/* ==== c/platform/fs_uring.inc ==== */
#if AIWN_USE_IO_URING
// Linux 5.6+ UAPI. No liburing build dependency and no SQPOLL privilege.
// The syscall numbers are architecture-specific (notably on MCST Linux).
#include <errno.h>
#include <linux/io_uring.h>
#include <linux/stat.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/syscall.h>

#ifndef AIWN_RING_DEPTH
#  define AIWN_RING_DEPTH 64
#endif
_Static_assert(AIWN_RING_DEPTH >= 4 && AIWN_RING_DEPTH <= 64,
               "ring depth must hold a linked chain and bound scan scratch");

#ifdef AIWN_IO_URING_METRICS
// Test-only, private to this owner. Never instrument production I/O.
static _Thread_local struct {
  uint64_t enters, batches, completed, cancelled;
  unsigned largest;
} aiwn_ring_metrics;
#endif

typedef struct {
  int fd, status; // 0 = unopened, 1 = ready, -errno = use POSIX on this thread
  volatile sig_atomic_t busy, slot_busy;
  bool direct;
  void *map;
  size_t mapsz, sqesz;
  struct io_uring_sqe *sqes;
  struct io_uring_cqe *cqes;
  unsigned *sq_head, *sq_tail, *cq_head, *cq_tail;
  unsigned sq_mask, cq_mask;
  bool supported[IORING_OP_LAST];
} AiwnRing;

// Keep ownership boundaries separated even on targets with wide cache lines.
// The kernel controls the offsets of the shared indices inside the mapping.
static _Thread_local _Alignas(256) AiwnRing aiwn_ring;
static pthread_once_t ring_once = PTHREAD_ONCE_INIT;
static pthread_key_t ring_key;
static int ring_key_error;

static void AiwnRingDestroy(void *ptr) {
  AiwnRing *r = ptr;
  if (r->sqes)
    munmap(r->sqes, r->sqesz);
  if (r->map)
    munmap(r->map, r->mapsz);
  if (r->fd >= 0)
    close(r->fd);
  r->fd = -1;
  r->sqes = NULL;
  r->map = NULL;
}

static void AiwnRingAfterFork(void) {
  // fork copies TLS but the MAP_SHARED queues remain shared with the
  // parent. Detach the child's references before it can become a producer.
  if (aiwn_ring.status == 1) {
    AiwnRingDestroy(&aiwn_ring);
    aiwn_ring.status = 0;
    aiwn_ring.busy = 0;
    aiwn_ring.slot_busy = 0;
  }
}

static void AiwnRingKeyInit(void) {
  ring_key_error = pthread_key_create(&ring_key, AiwnRingDestroy);
  if (!ring_key_error)
    ring_key_error = pthread_atfork(NULL, NULL, AiwnRingAfterFork);
}

// Set up only if the kernel supports the *whole* required operation set.
// A restricted kernel, old ABI or exhausted ring budget costs one probe per
// host thread, not a failing setup syscall on each subsequent file access.
static int AiwnRingInit(AiwnRing *r) {
  static const char *mode_env = AIWN_ENV_UNREAD;
  const char *mode = aiwn_env_once_str(&mode_env, "AIWN_IO_URING");
  if (mode && !strcmp(mode, "off"))
    return -ENOTSUP;
  pthread_once(&ring_once, AiwnRingKeyInit);
  if (ring_key_error)
    return -ring_key_error;

  struct io_uring_params p;
  r->fd = -1;
#if defined(IORING_SETUP_SINGLE_ISSUER) && defined(IORING_SETUP_DEFER_TASKRUN)
  memset(&p, 0, sizeof p);
  p.flags = IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN;
  r->fd = syscall(__NR_io_uring_setup, AIWN_RING_DEPTH, &p);
#endif
#if defined(IORING_SETUP_COOP_TASKRUN)
  if (r->fd < 0 && errno == EINVAL) {
    memset(&p, 0, sizeof p);
    p.flags = IORING_SETUP_COOP_TASKRUN;
    r->fd = syscall(__NR_io_uring_setup, AIWN_RING_DEPTH, &p);
  }
#endif
  if (r->fd < 0) {
    memset(&p, 0, sizeof p);
    r->fd = syscall(__NR_io_uring_setup, AIWN_RING_DEPTH, &p);
  }
  if (r->fd < 0)
    return -errno;
  int err = ENOTSUP;
  const unsigned need = IORING_FEAT_SINGLE_MMAP | IORING_FEAT_RW_CUR_POS;
  if ((p.features & need) != need || p.sq_entries < AIWN_RING_DEPTH)
    goto fail;

  // IORING_REGISTER_PROBE returns a flexible array of operation descriptors.
  union {
    struct io_uring_probe hdr;
    unsigned char raw[sizeof(struct io_uring_probe) +
                      IORING_OP_LAST * sizeof(struct io_uring_probe_op)];
  } probe_buf;
  memset(&probe_buf, 0, sizeof probe_buf);
  struct io_uring_probe *probe = &probe_buf.hdr;
  int rc = syscall(__NR_io_uring_register, r->fd, IORING_REGISTER_PROBE,
                   probe, IORING_OP_LAST);
  if (rc < 0) {
    err = errno;
    goto fail;
  }
  for (unsigned i = 0; i < probe->ops_len; ++i) {
    unsigned op = probe->ops[i].op;
    if (op < IORING_OP_LAST)
      r->supported[op] = (probe->ops[i].flags & IO_URING_OP_SUPPORTED) != 0;
  }
  if (!r->supported[IORING_OP_OPENAT] || !r->supported[IORING_OP_STATX] ||
      !r->supported[IORING_OP_READ] || !r->supported[IORING_OP_WRITE] ||
      !r->supported[IORING_OP_CLOSE])
    goto fail;

  size_t sqsz = p.sq_off.array + p.sq_entries * sizeof(unsigned);
  size_t cqsz = p.cq_off.cqes + p.cq_entries * sizeof(*r->cqes);
  r->mapsz = sqsz > cqsz ? sqsz : cqsz;
  r->sqesz = p.sq_entries * sizeof(*r->sqes);
  char *base = mmap(NULL, r->mapsz, PROT_READ | PROT_WRITE, MAP_SHARED, r->fd,
                    IORING_OFF_SQ_RING);
  if (base == MAP_FAILED) {
    err = errno;
    goto fail;
  }
  r->map = base;
  void *sqes = mmap(NULL, r->sqesz, PROT_READ | PROT_WRITE, MAP_SHARED,
                    r->fd, IORING_OFF_SQES);
  if (sqes == MAP_FAILED) {
    err = errno;
    goto fail;
  }
  r->sqes = sqes;
  r->cqes = (struct io_uring_cqe *)(base + p.cq_off.cqes);
  r->sq_head = (unsigned *)(base + p.sq_off.head);
  r->sq_tail = (unsigned *)(base + p.sq_off.tail);
  r->cq_head = (unsigned *)(base + p.cq_off.head);
  r->cq_tail = (unsigned *)(base + p.cq_off.tail);
  r->sq_mask = *(unsigned *)(base + p.sq_off.ring_mask);
  r->cq_mask = *(unsigned *)(base + p.cq_off.ring_mask);
  // One owner, no SQPOLL, never more than one batch outstanding. Slots
  // always use their own index, so the indirection table is immutable.
  unsigned *array = (unsigned *)(base + p.sq_off.array);
  for (unsigned i = 0; i < p.sq_entries; ++i)
    array[i] = i;

  err = pthread_setspecific(ring_key, r);
  if (err)
    goto fail;
  // Direct OPENAT/CLOSE arrived in 5.15. CQE_SKIP (5.17) is a conservative
  // kernel/header floor. Registration is optional: regular descriptors
  // still use the ring if the process has no fixed-file budget.
  r->direct = false;
#ifdef IORING_FEAT_CQE_SKIP
  static const char *fixed_env = AIWN_ENV_UNREAD;
  const char *fixed = aiwn_env_once_str(&fixed_env, "AIWN_IO_URING_FIXED");
  if ((p.features & IORING_FEAT_CQE_SKIP) && (!fixed || strcmp(fixed, "0"))) {
    int empty = -1;
    r->direct = !syscall(__NR_io_uring_register, r->fd, IORING_REGISTER_FILES,
                         &empty, 1u);
  }
#endif
  if (mode && !strcmp(mode, "trace"))
    fprintf(stderr, "Aiwnios: io_uring ready (SQ=%u CQ=%u features=%#x direct=%d)\n",
            p.sq_entries, p.cq_entries, p.features, r->direct);
  return 1;
fail:
  AiwnRingDestroy(r);
  return -err;
}

static void AiwnRingFallback(int error) {
  static int warned;
  if (!__atomic_exchange_n(&warned, 1, __ATOMIC_RELAXED))
    fprintf(stderr, "Aiwnios: io_uring unavailable (%s); using POSIX I/O\n",
            strerror(error));
}

// Synchronous at the FFI boundary: no borrowed path, output or byte buffer
// escapes its caller. user_data restores input order for independent SQEs.
// False means *nothing* was accepted, so the caller may safely use POSIX.
bool AiwnRingRun(const struct io_uring_sqe *sqes, unsigned count,
                 int *result) {
  AiwnRing *r = &aiwn_ring;
  if (!count || count > AIWN_RING_DEPTH || r->status < 0 || r->busy)
    return false;
  r->busy = 1;
  if (!r->status) {
    r->status = AiwnRingInit(r);
    if (r->status < 0) {
      AiwnRingFallback(-r->status);
      r->busy = 0;
      return false;
    }
  }
  const unsigned tail = __atomic_load_n(r->sq_tail, __ATOMIC_RELAXED);
  const unsigned head = __atomic_load_n(r->cq_head, __ATOMIC_RELAXED);
  for (unsigned i = 0; i < count; ++i) {
    // Optional network/directory opcodes arrived in later kernels. Never
    // submit even the prefix of a chain with an unsupported operation.
    if (sqes[i].opcode >= IORING_OP_LAST || !r->supported[sqes[i].opcode]) {
      r->busy = 0;
      return false;
    }
    struct io_uring_sqe *s = &r->sqes[(tail + i) & r->sq_mask];
    *s = sqes[i];
    s->user_data = i;
    result[i] = -ECANCELED;
  }
  __atomic_store_n(r->sq_tail, tail + count, __ATOMIC_RELEASE);
  unsigned submitted = 0;
  do {
    // The usual path submits both operations and waits in one transition.
    // EINTR can arrive after the kernel consumed the SQEs: inspect the
    // kernel's head, never replay a write based on the enter return alone.
#ifdef AIWN_IO_URING_METRICS
    ++aiwn_ring_metrics.enters;
#endif
    long rc = syscall(__NR_io_uring_enter, r->fd, submitted ? 0u : count,
                      count, IORING_ENTER_GETEVENTS, NULL, 0u);
    submitted = __atomic_load_n(r->sq_head, __ATOMIC_ACQUIRE) - tail;
    if (submitted < count && (submitted || rc >= 0 || errno != EINTR)) {
      // No SQPOLL: the kernel cannot consume an unsubmitted suffix after
      // enter returns. Mark the suffix cancelled, never replay a linked op.
      __atomic_store_n(r->sq_tail, tail + submitted, __ATOMIC_RELEASE);
      if (!submitted) {
        r->status = rc < 0 ? -errno : -EIO;
        AiwnRingFallback(-r->status);
        r->busy = 0;
        return false;
      }
      count = submitted;
    }
    if (submitted && rc < 0 && errno != EINTR && errno != EAGAIN) {
      // A broken ring with outstanding buffers cannot be retried via POSIX:
      // that could double-write or release storage still used by the kernel.
      perror("Aiwnios: lost io_uring completion");
      abort();
    }
  } while (!submitted ||
           __atomic_load_n(r->cq_tail, __ATOMIC_ACQUIRE) - head < count);
  for (unsigned i = 0; i < count; ++i) {
    const struct io_uring_cqe *cqe = &r->cqes[(head + i) & r->cq_mask];
    result[cqe->user_data] = cqe->res;
#ifdef AIWN_IO_URING_METRICS
    aiwn_ring_metrics.cancelled += cqe->res == -ECANCELED;
#endif
  }
#ifdef AIWN_IO_URING_METRICS
  ++aiwn_ring_metrics.batches;
  aiwn_ring_metrics.completed += count;
  if (count > aiwn_ring_metrics.largest)
    aiwn_ring_metrics.largest = count;
#endif
  __atomic_store_n(r->cq_head, head + count, __ATOMIC_RELEASE);
  r->busy = 0;
  return true;
}

bool AiwnRingOne(const struct io_uring_sqe *op, int *result) {
  if (!AiwnRingRun(op, 1, result))
    return false;
  if (*result < 0) {
    errno = -*result;
    *result = -1;
  }
  return true;
}

static int AiwnIoOpenAt(int dirfd, const char *path, int flags, mode_t mode) {
  struct io_uring_sqe op = {.opcode = IORING_OP_OPENAT, .fd = dirfd,
                            .addr = (uintptr_t)path, .open_flags = flags,
                            .len = mode};
  int result;
  do {
    if (!AiwnRingOne(&op, &result))
      result = openat(dirfd, path, flags, mode);
  } while (result < 0 && errno == EINTR);
  return result;
}

static int AiwnIoOpen(const char *path, int flags, mode_t mode) {
  return AiwnIoOpenAt(AT_FDCWD, path, flags, mode);
}

static int AiwnIoClose(int fd) {
  // On Linux an error from close does not license a retry on the same
  // descriptor number: another thread may already have reused it.
  struct io_uring_sqe op = {.opcode = IORING_OP_CLOSE, .fd = fd};
  int result;
  return AiwnRingOne(&op, &result) ? result : close(fd);
}

static int AiwnIoMkdir(const char *path) {
#ifdef IORING_FEAT_CQE_SKIP // UAPI new enough to declare MKDIRAT.
  struct io_uring_sqe op = {.opcode = IORING_OP_MKDIRAT, .fd = AT_FDCWD,
                            .addr = (uintptr_t)path, .len = 0700};
  int result;
  if (AiwnRingOne(&op, &result))
    return result;
#endif
  return mkdir(path, 0700);
}

static int AiwnIoUnlinkAt(int fd, const char *path, int flags) {
#ifdef IORING_FEAT_EXT_ARG // UAPI new enough to declare UNLINKAT.
  struct io_uring_sqe op = {.opcode = IORING_OP_UNLINKAT, .fd = fd,
                            .addr = (uintptr_t)path, .unlink_flags = flags};
  int result;
  if (AiwnRingOne(&op, &result))
    return result;
#endif
  return unlinkat(fd, path, flags);
}

// Regular files and links take one operation. Recurse only into directories
// opened relative to their parent, never through a symlink or a fixed-length
// buffer assembled from unchecked directory names.
static int AiwnIoRemoveAt(int parent, const char *name) {
  int rc = AiwnIoUnlinkAt(parent, name, 0);
  if (rc == 0 || errno != EISDIR)
    return rc;
  int fd = AiwnIoOpenAt(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC, 0);
  if (fd < 0)
    return -1;
  DIR *d = fdopendir(fd);
  if (!d) {
    AiwnIoClose(fd);
    return -1;
  }
  struct dirent *entry;
  while ((entry = readdir(d)))
    if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
      AiwnIoRemoveAt(fd, entry->d_name);
  closedir(d);
  return AiwnIoUnlinkAt(parent, name, AT_REMOVEDIR);
}

// Only the fields consumed by the VFS; do not assume stat and statx layouts
// agree on a particular architecture. For opened files use the descriptor,
// never a second path lookup that could race a rename or symlink replacement.
typedef struct {
  int64_t size, mtime;
  mode_t mode;
} AiwnIoInfo;
static struct io_uring_sqe AiwnStatOp(int fd, const char *path, struct statx *sx) {
  return (struct io_uring_sqe){.opcode = IORING_OP_STATX, .fd = fd,
                           .addr = (uintptr_t)(path ? path : ""),
                           .off = (uintptr_t)sx, .len = STATX_BASIC_STATS,
                           .statx_flags = path ? 0 : AT_EMPTY_PATH};
}

static AiwnIoInfo AiwnStatInfo(const struct statx *sx) {
  return (AiwnIoInfo){(int64_t)sx->stx_size, sx->stx_mtime.tv_sec, sx->stx_mode};
}

static int AiwnIoStat(int fd, const char *path, AiwnIoInfo *info) {
  struct statx sx;
  struct io_uring_sqe op = AiwnStatOp(fd, path, &sx);
  int result;
  do {
    if (!AiwnRingRun(&op, 1, &result)) {
      struct stat s;
      int rc;
      do {
        rc = path ? fstatat(fd, path, &s, 0) : fstat(fd, &s);
      } while (rc < 0 && errno == EINTR);
      if (rc < 0)
        return -1;
      *info = (AiwnIoInfo){s.st_size, s.st_mtime, s.st_mode};
      return 0;
    }
  } while (result == -EINTR);
  if (result < 0) {
    errno = -result;
    return -1;
  }
  *info = AiwnStatInfo(&sx);
  return 0;
}

// At most one ringful of independent lookups. Keep each result attached to
// its name even when the kernel completes the requests out of order.
typedef struct {
  struct io_uring_sqe ops[AIWN_RING_DEPTH];
  struct statx sx[AIWN_RING_DEPTH];
  int result[AIWN_RING_DEPTH];
} AiwnStatBatch;

static void AiwnIoStatBatch(AiwnStatBatch *batch, int fd, char **names,
                             unsigned n, AiwnIoInfo *info) {
  bool queued = false;
  if (batch) {
    for (unsigned i = 0; i < n; ++i)
      batch->ops[i] = AiwnStatOp(fd, names[i], &batch->sx[i]);
    queued = AiwnRingRun(batch->ops, n, batch->result);
  }
  for (unsigned i = 0; i < n; ++i) {
    if (!queued || batch->result[i] == -EINTR || batch->result[i] == -ECANCELED) {
      // A lookup is read-only. Reissue only interrupted/unsubmitted entries.
      if (AiwnIoStat(fd, names[i], &info[i]))
        info[i].mode = 0;
    } else if (batch->result[i] < 0)
      info[i].mode = 0;
    else
      info[i] = AiwnStatInfo(&batch->sx[i]);
  }
}

typedef enum {
  AIWN_IO_BLOCK,        // caller owns the fd and its seek position
  AIWN_IO_STREAM_CLOSE, // non-seekable descriptor
  AIWN_IO_FILE_CLOSE    // fresh, private whole-file descriptor
} AiwnIoPolicy;

static ssize_t AiwnIoTransfer(int fd, void *data, size_t len, bool writing,
                              AiwnIoPolicy policy) {
  bool finish = policy != AIWN_IO_BLOCK;
  const bool positioned = policy == AIWN_IO_FILE_CLOSE;
  // A zero-size block still validates the descriptor and access mode.
  // Leave this unusual no-payload call to POSIX, as with seek/truncate.
  if (!len && !finish)
    return writing ? write(fd, data, 0) : read(fd, data, 0);
  size_t done = 0;
  int err = 0;
  // Bound requests below Linux MAX_RW_COUNT (also on 64 KiB page kernels).
  // VFS block calls preserve the real descriptor's position across seeks.
  while (done < len) {
    size_t left = len - done;
    unsigned n = left > (1u << 30) ? (1u << 30) : (unsigned)left;
    bool link = finish && n == left;
    char *ptr = (char *)data + done;
    struct io_uring_sqe ops[2] = {
        {.opcode = writing ? IORING_OP_WRITE : IORING_OP_READ, .fd = fd,
         .addr = (uintptr_t)ptr, .len = n, .off = positioned ? done : UINT64_MAX,
         .flags = link ? IOSQE_IO_LINK : 0},
        {.opcode = IORING_OP_CLOSE, .fd = fd}};
    int result[2];
    ssize_t rc;
    if (AiwnRingRun(ops, 1u + link, result)) {
      if (link && result[1] != -ECANCELED) {
        finish = false;
        if (result[1] < 0)
          err = -result[1];
      }
      rc = result[0];
      if (rc < 0)
        errno = -rc;
    } else if (positioned && done) {
      rc = writing ? pwrite(fd, ptr, n, done) : pread(fd, ptr, n, done);
    } else {
      rc = writing ? write(fd, ptr, n) : read(fd, ptr, n);
    }
    if (rc < 0) {
      if (errno == EINTR && (!link || finish))
        continue;
      err = errno;
      break;
    }
    if (!rc) {
      if (writing)
        err = EIO;
      break;
    }
    done += rc;
    // The guest block API reports a short transfer as false. Retrying a
    // short current-position write can overwrite the prefix when the
    // kernel leaves f_pos unchanged, including under RLIMIT_FSIZE.
    if (policy == AIWN_IO_BLOCK && rc < n)
      break;
    // A soft link cancels CLOSE on a short transfer. Resume only if the
    // descriptor is still owned, including on kernels with older semantics.
    if (link && !finish)
      break;
  }
  if (finish && AiwnIoClose(fd) < 0 && !err)
    err = errno;
  if (err) {
    errno = err;
    if (writing || !done)
      return -1;
  }
  return (ssize_t)done;
}

#ifdef IORING_FEAT_CQE_SKIP
static void AiwnIoRetireSlot(AiwnRing *r) {
  // A direct descriptor is owned by the kernel's registered file table.
  // Never close(0): that would close stdin, not fixed file number zero.
  r->direct = false;
  if (syscall(__NR_io_uring_register, r->fd, IORING_UNREGISTER_FILES, NULL, 0u)) {
    AiwnRingDestroy(r);
    r->status = -EIO;
    AiwnRingFallback(EIO);
  }
}

// A per-thread direct descriptor lets the kernel issue OPENAT -> transfer
// -> CLOSE without returning the open result to userspace first. A normal
// open fd is still required for guest-visible handles and unknown sizes.
// False means OPENAT was never successful; a scalar open is safe to try.
static bool AiwnIoDirectEx(const char *path, char *data, unsigned len,
                           bool writing, bool trunc, ssize_t *result) {
  AiwnRing *r = &aiwn_ring;
  if (r->status == 0)
    r->status = AiwnRingInit(r);
  if (!r->direct || r->status != 1 || r->busy || r->slot_busy)
    return false;
  r->slot_busy = 1;
  // OPENAT/CLOSE encode the slot as one-based; READ/WRITE are zero-based.
  // A short write keeps its file open for the remainder. Hinted reads
  // check EOF separately on the same descriptor: a short read is not proof
  // of EOF. Hard-link CLOSE after the zero-byte probe so it always runs.
  const unsigned close_index = writing ? 2 : 3;
  struct io_uring_sqe ops[4] = {
      {.opcode = IORING_OP_OPENAT, .fd = AT_FDCWD, .addr = (uintptr_t)path,
       .open_flags = writing ? (O_CREAT | O_WRONLY | (trunc ? O_TRUNC : 0)) : O_RDONLY,
       .len = writing ? 0644 : 0, .file_index = 1, .flags = IOSQE_IO_LINK},
      {.opcode = writing ? IORING_OP_WRITE : IORING_OP_READ, .fd = 0,
       .addr = (uintptr_t)data, .len = len, .off = 0,
       .flags = IOSQE_FIXED_FILE | IOSQE_IO_LINK},
      {.opcode = IORING_OP_READ, .fd = 0, .addr = (uintptr_t)data + len,
       .len = 1, .off = len, .flags = IOSQE_FIXED_FILE | IOSQE_IO_HARDLINK},
      {.opcode = IORING_OP_CLOSE, .file_index = 1}};
  if (writing)
    ops[2] = ops[3];
  int rc[4];
  if (!AiwnRingRun(ops, close_index + 1, rc) || rc[0] < 0) {
    r->slot_busy = 0;
    return false;
  }
  int err = 0;
  unsigned done = 0;
  for (;;) {
    if (rc[1] > 0)
      done += rc[1];
    if (rc[close_index] != -ECANCELED) {
      if (rc[close_index] < 0) {
        err = -rc[close_index];
        AiwnIoRetireSlot(r);
      } else if (rc[1] < 0)
        err = -rc[1];
      break;
    }
    if (writing && done < len && (rc[1] > 0 || rc[1] == -EINTR)) {
      // A linked asynchronous short write need not have advanced f_pos
      // (observed under RLIMIT_FSIZE). Never overwrite the completed prefix.
      ops[1].off = done;
      ops[1].addr = (uintptr_t)(data + done);
      ops[1].len = len - done;
      if (AiwnRingRun(ops + 1, 2, rc + 1))
        continue;
      err = EIO;
    } else if (rc[1] < 0)
      err = -rc[1];
    // An error, short transfer or a partial submission cancelled the close.
    // The slot must be empty before a signal or a later access can reuse it.
    int closed;
    if (!AiwnRingOne(ops + close_index, &closed) || closed < 0) {
      AiwnIoRetireSlot(r);
      if (!err)
        err = EIO;
    }
    break;
  }
  r->slot_busy = 0;
  if (writing && done != len && !err)
    err = EIO;
  if (!writing && !err && rc[2] != 0)
    err = rc[2] < 0 ? -rc[2] : ESTALE;
  if (err)
    errno = err;
  *result = err ? -1 : (ssize_t)done;
  return true;
}
static inline bool AiwnIoDirect(const char *path, char *data, unsigned len,
                                bool writing, ssize_t *result) {
  return AiwnIoDirectEx(path, data, len, writing, false, result);
}
#endif

static char *AiwnIoReadFile(const char *path, int64_t *size, bool guest,
                            int64_t hint) {
  if (size)
    *size = 0;
  if (!path)
    return guest ? NULL : A_CALLOC(8, NULL);
#ifdef IORING_FEAT_CQE_SKIP
  // Treat the previous directory lookup as an allocation hint only. The
  // extra byte detects growth. On shrink, short/error or growth, discard
  // the *entire* speculative result and size a newly opened descriptor;
  // never splice bytes from two instances of a concurrently renamed file.
  if (aiwn_ring.status == 0)
    aiwn_ring.status = AiwnRingInit(&aiwn_ring);
  if (aiwn_ring.direct && hint > 0 && hint <= (1ll << 24)) {
    char *buf = A_MALLOC(hint + 1, NULL);
    if (buf) {
      ssize_t n;
      if (AiwnIoDirectEx(path, buf, (unsigned)hint, false, false, &n) && n == hint) {
        buf[n] = 0;
        if (size)
          *size = n;
        return buf;
      }
      A_FREE(buf);
    }
  }
#else
  (void)hint;
#endif
  AiwnIoInfo info;
  int fd = AiwnIoOpen(path, O_RDONLY, 0);
  if (fd < 0) {
    // VFsFileRead distinguishes a missing path/directory from an existing
    // but unreadable file. Preserve FileRead's zero-filled buffer in the
    // latter case, without adding an access() to every successful read.
    if (guest && (errno == ENOENT || errno == ENOTDIR ||
                  AiwnIoStat(AT_FDCWD, path, &info) || S_ISDIR(info.mode)))
      return NULL;
    return A_CALLOC(8, NULL);
  }
  if (AiwnIoStat(fd, NULL, &info) || info.size < 0 ||
      info.size > (1ll << 32)) {
    AiwnIoClose(fd);
    return A_CALLOC(8, NULL);
  }
  if (guest && S_ISDIR(info.mode)) {
    AiwnIoClose(fd);
    return NULL;
  }
  char *ret = A_MALLOC(info.size + 1, NULL);
  if (!ret) {
    AiwnIoClose(fd);
    return A_CALLOC(8, NULL);
  }
  ssize_t n = AiwnIoTransfer(fd, ret, (size_t)info.size, false,
      S_ISREG(info.mode) ? AIWN_IO_FILE_CLOSE : AIWN_IO_STREAM_CLOSE);
  if (n < 0)
    n = 0;
  ret[n] = 0;
  if (size)
    *size = n;
  return ret;
}
#elif defined(_WIN64)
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
#define LOAD_KB(field, type, name)                                             \
  ((win_ioring_api.field = (type)(void *)GetProcAddress(kb, (name))) != NULL)
        int ok = LOAD_KB(query_caps, AiwnQueryIoRingCapsFn, "QueryIoRingCapabilities") &
                 LOAD_KB(create_ring, AiwnCreateIoRingFn, "CreateIoRing") &
                 LOAD_KB(close_ring, AiwnCloseIoRingFn, "CloseIoRing") &
                 LOAD_KB(build_read, AiwnBuildIoRingReadFileFn, "BuildIoRingReadFile") &
                 LOAD_KB(submit, AiwnSubmitIoRingFn, "SubmitIoRing") &
                 LOAD_KB(pop_cqe, AiwnPopIoRingCqeFn, "PopIoRingCompletion");
        (void)LOAD_KB(build_write, AiwnBuildIoRingWriteFileFn, "BuildIoRingWriteFile");
#undef LOAD_KB
        AIWN_IORING_CAPABILITIES caps = {0};
        if (ok && SUCCEEDED(win_ioring_api.query_caps(&caps)) &&
            caps.MaxVersion >= AIWN_IORING_VERSION_1) {
          if (caps.MaxVersion >= AIWN_IORING_VERSION_3 && win_ioring_api.build_write) {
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

/* Batched whole-file read/write over Windows IoRing (up to 8 x 1 MiB SQEs
 * per SubmitIoRing). Returns bytes transferred (>=0), or -1 on fallback. */
static int64_t win_ioring_xfer(HANDLE fh, char *buf, size_t len, int is_write) {
  if (!len)
    return 0;
  if (is_write && win_ioring_init() < 2)
    return -1;
  AIWN_HIORING ring = win_ioring_thread_ring();
  if (!ring)
    return -1;
  AIWN_IORING_HANDLE_REF fref = {.Kind = AIWN_IORING_REF_RAW, .Handle.Handle = fh};
  size_t done = 0;
  while (done < len) {
    UINT32 queued = 0;
    size_t batch_off = done;
    while (batch_off < len && queued < 8) {
      size_t rem = len - batch_off;
      UINT32 chunk = rem > (1ULL << 20) ? (UINT32)(1U << 20) : (UINT32)rem;
      AIWN_IORING_BUFFER_REF bref = {.Kind = AIWN_IORING_REF_RAW,
                                     .Buffer.Address = buf + batch_off};
      HRESULT hr = is_write
          ? win_ioring_api.build_write(ring, fref, bref, chunk,
                                       (UINT64)batch_off, 0, (UINT_PTR)queued, 0)
          : win_ioring_api.build_read(ring, fref, bref, chunk,
                                      (UINT64)batch_off, (UINT_PTR)queued, 0);
      if (FAILED(hr)) {
        win_ioring_discard_ring();
        return -1;
      }
      batch_off += chunk;
      queued++;
    }
    UINT32 submitted = 0;
    if (FAILED(win_ioring_api.submit(ring, queued, INFINITE, &submitted)) ||
        submitted != queued) {
      win_ioring_discard_ring();
      return -1;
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
      return -1;
    }
    if (done < batch_off) {
      if (is_write)
        return -1;
      break; /* Short read / EOF */
    }
  }
  return (int64_t)done;
}

static int64_t win_ioring_read_all(HANDLE fh, char *buf, int64_t total) {
  return total <= 0 ? 0 : win_ioring_xfer(fh, buf, (size_t)total, 0);
}

static int win_ioring_write_all(HANDLE fh, const char *buf, size_t len) {
  return !len || win_ioring_xfer(fh, (char *)buf, len, 1) == (int64_t)len;
}

#endif
#endif /* _WIN64 */
