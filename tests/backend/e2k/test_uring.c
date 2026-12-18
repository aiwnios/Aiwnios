// Exercise the real fs.c entry points without booting a guest. Include the
// implementation to verify that a test advertised as "ring" did not silently
// take its POSIX fallback; only the guest heap and throw hook are substituted.
#ifdef NDEBUG
#  undef NDEBUG // Tests check the result of each actual call in an assertion.
#endif
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#define AIWN_VFS_STANDALONE_TEST 1
#include "../../../c/fs.c"
#if AIWN_USE_RING_SOCKETS
#  include "../../../c/socket.c"
#endif

void *__AIWNIOS_MAlloc(int64_t n, void *task) {
  (void)task;
  return malloc(n);
}
void *__AIWNIOS_CAlloc(int64_t n, void *task) {
  (void)task;
  return calloc(1, n);
}
char *__AIWNIOS_StrDup(const char *s, void *task) {
  (void)task;
  return strdup(s);
}
void __AIWNIOS_Free(void *p) {
  free(p);
}
void AIWNIOS_throw(uint64_t code) {
  (void)code;
  abort();
}

#if AIWN_ARCH_E2K
static uint64_t pending;
int AiwnE2kTryThrow(uint64_t code) {
  pending = code;
  return 1;
}
#endif

static char root[] = "/tmp/aiwn-vfs-XXXXXX";
static const char payload[] = "abc\0\3770123456789";
static int want_ring;

static int FDCount(void) {
  DIR *d = opendir("/proc/self/fd");
  assert(d);
  int count = 0;
  while (readdir(d))
    ++count;
  closedir(d);
  return count;
}
static void CheckMode(void) {
#if AIWN_USE_IO_URING
  assert((aiwn_ring.status == 1) == want_ring);
  assert(!aiwn_ring.busy && !aiwn_ring.slot_busy);
  if (want_ring) {
    assert(*aiwn_ring.sq_head == *aiwn_ring.sq_tail);
    assert(*aiwn_ring.cq_head == *aiwn_ring.cq_tail);
  }
#else
  assert(!want_ring);
#endif
}

static void *Worker(void *arg) {
  int id = (int)(intptr_t)arg;
  char name[64], bytes[8192];
  snprintf(name, sizeof(name), "worker-%d", id);
  VFsThrdInit();
  memset(bytes, id, sizeof(bytes));
  for (int i = 0; i < 50; ++i) {
    bytes[0] = i;
    assert(VFsFileWrite(name, bytes, sizeof(bytes)));
    int64_t n;
    char *got = (void *)VFsFileRead(name, &n);
    assert(got && n == (int64_t)sizeof(bytes) && !got[n]);
    assert(!memcmp(got, bytes, sizeof(bytes)));
    free(got);
  }
  assert(VFsDel(name));
  CheckMode();
  return NULL;
}

#if AIWN_USE_IO_URING
static volatile sig_atomic_t delivered;
static void Interrupted(int sig) {
  (void)sig;
  delivered = 1;
}
struct Writer {
  pthread_t reader;
  int fd;
};
static void *FragmentedWriter(void *arg) {
  struct Writer *w = arg;
  usleep(10000);
  assert(!pthread_kill(w->reader, SIGUSR1));
  usleep(10000);
  assert(write(w->fd, "ab", 2) == 2);
  usleep(10000);
  assert(write(w->fd, "cde", 3) == 3);
  assert(!close(w->fd));
  return NULL;
}

static void CheckFork(void) {
  unsigned head = want_ring ? *aiwn_ring.sq_head : 0;
  pid_t child = fork();
  assert(child >= 0);
  if (!child) {
    assert(!VFsFileExists("child-probe"));
    CheckMode();
    _exit(0);
  }
  int status;
  assert(waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  if (want_ring)
    assert(*aiwn_ring.sq_head == head);
}

static void CheckShortAndInterrupted(void) {
  int fds[2];
  assert(!pipe(fds));
  struct sigaction action = {.sa_handler = Interrupted};
  sigemptyset(&action.sa_mask);
  assert(!sigaction(SIGUSR1, &action, NULL));
  struct Writer arg = {pthread_self(), fds[1]};
  pthread_t writer;
  assert(!pthread_create(&writer, NULL, FragmentedWriter, &arg));
  char out[8] = {0};
  // Two short reads and EOF: a cancelled linked CLOSE must neither leak
  // nor close a recycled descriptor, and a signal must not replay a read.
  ssize_t n = AiwnIoTransfer(fds[0], out, sizeof(out), false, AIWN_IO_STREAM_CLOSE);
  assert(!pthread_join(writer, NULL));
  assert(delivered && n == 5 && !memcmp(out, "abcde", 5));
  assert(fcntl(fds[0], F_GETFD) == -1 && errno == EBADF);
  int fd = AiwnIoOpen("/dev/full", O_WRONLY, 0);
  assert(fd >= 0);
  assert(AiwnIoTransfer(fd, out, sizeof(out), true, AIWN_IO_FILE_CLOSE) < 0);
  assert(errno == ENOSPC);
  assert(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
  assert(!VFsFBlkWrite(out, -1, fd));
  assert(!VFsFBlkRead(NULL, 4, fd));
  assert(!VFsFileWrite("invalid", out, -1));
  assert(!VFsFileExists("invalid"));
  assert(AiwnIoClose(-1) == -1 && errno == EBADF);
  CheckMode();
}
#endif

static void FreeNames(char **names) {
  for (size_t i = 0; names[i]; ++i)
    free(names[i]);
  free(names);
}

#if AIWN_USE_IO_URING
static void CheckSlotVacant(void) {
#  ifdef IORING_FEAT_CQE_SKIP
  if (want_ring && aiwn_ring.direct) {
    // Closing a currently empty direct slot must fail, not close a leftover
    // file after a short transfer or a cancelled link.
    struct io_uring_sqe close_slot = {.opcode = IORING_OP_CLOSE, .file_index = 1};
    int result;
    assert(AiwnRingOne(&close_slot, &result));
    assert(result == -1 && errno == EBADF);
  }
#  endif
}

static void CheckDirectErrors(void) {
#  ifdef IORING_FEAT_CQE_SKIP
  bool direct = want_ring && aiwn_ring.direct;
  if (direct) {
    ssize_t n;
    assert(AiwnIoDirect("/dev/full", "abc", 3, true, &n));
    assert(n == -1 && errno == ENOSPC);
    CheckSlotVacant();
  }
  // Force a short write followed by EFBIG. The committed prefix must be
  // intact and the fixed slot reusable, even when both close links cancel.
  struct rlimit saved;
  assert(!getrlimit(RLIMIT_FSIZE, &saved));
  struct rlimit cap = saved;
  cap.rlim_cur = 5;
  void (*prev)(int) = signal(SIGXFSZ, SIG_IGN);
  assert(prev != SIG_ERR && !setrlimit(RLIMIT_FSIZE, &cap));
  int ok = VFsFileWrite("partial", "abcdefghij", 10);
  int err = errno;
  int fd = VFsFOpen("block-short", true);
  assert(fd >= 0);
  int block_ok = VFsFBlkWrite("abcdefghij", 10, fd);
  VFsFClose(fd);
  assert(!setrlimit(RLIMIT_FSIZE, &saved));
  assert(signal(SIGXFSZ, prev) != SIG_ERR);
  assert(!ok && err == EFBIG);
  CheckSlotVacant();
  int64_t len;
  char *data = (char *)VFsFileReadSized("partial", &len, 5);
  assert(data && len == 5 && !memcmp(data, "abcde", 5));
  free(data);
  assert(VFsDel("partial"));
  assert(!block_ok);
  data = (char *)VFsFileRead("block-short", &len);
  assert(data && len == 5 && !memcmp(data, "abcde", 5));
  free(data);
  assert(VFsDel("block-short"));
  assert(aiwn_ring.direct == direct);
#  endif
}

static void *ReplaceFile(void *unused) {
  (void)unused;
  VFsThrdInit();
  char data[4096], next[128], current[128];
  snprintf(next, sizeof(next), "%s/next", root);
  snprintf(current, sizeof(current), "%s/current", root);
  for (int i = 0; i < 128; ++i) {
    memset(data, (i & 1) ? 'a' : 'b', sizeof(data));
    assert(VFsFileWrite("next", data, (i & 1) ? 64 : 4096));
    assert(!rename(next, current));
  }
  CheckMode();
  return NULL;
}

static void CheckSizedReads(void) {
  int64_t size;
  assert(!VFsFileReadSized("gone", &size, 10) && !size);
  assert(!VFsFileReadSized(".", &size, 1) && !size);
  CheckSlotVacant();
  assert(VFsFileWrite("current", (char *)payload, sizeof(payload)));
  const int64_t hints[] = {1, sizeof(payload), 256, 0, -1, INT64_MAX};
  for (size_t i = 0; i < sizeof(hints) / sizeof(*hints); ++i) {
    char *data = (char *)VFsFileReadSized("current", &size, hints[i]);
    assert(data && size == sizeof(payload) && !data[size]);
    assert(!memcmp(data, payload, size));
    free(data);
    CheckSlotVacant();
  }
  char first[64];
  memset(first, 'a', sizeof(first));
  assert(VFsFileWrite("current", first, sizeof(first)));
  pthread_t t;
  assert(!pthread_create(&t, NULL, ReplaceFile, NULL));
  // A successful result must be one full generation, never a mixture.
  for (int i = 0; i < 128; ++i) {
    char *data = (char *)VFsFileReadSized("current", &size, (i & 1) ? 64 : 4096);
    assert(data && (size == 64 || size == 4096) && !data[size]);
    for (int64_t j = 0; j < size; ++j)
      assert(data[j] == (size == 64 ? 'a' : 'b'));
    free(data);
  }
  assert(!pthread_join(t, NULL));
  assert(VFsDel("current"));
  CheckSlotVacant();
}

static void CheckBatch(void) {
  assert(VFsDirMk("outside"));
  assert(VFsFileWrite("outside/keep", "x", 1));
  assert(VFsDirMk("scan"));
  VFsSetPwd("/scan");
  char bytes[96] = {0}, name[64], path[128];
  for (int i = 1; i <= 79; ++i) {
    snprintf(name, sizeof(name), "file-%d", i);
    assert(VFsFileWrite(name, bytes, i));
  }
  assert(VFsFileWrite("a-name-that-is-too-long-for-a-CDirEntry", "x", 1));
  snprintf(path, sizeof(path), "%s/scan/dirlink", root);
  assert(!symlink("../outside", path));
  snprintf(path, sizeof(path), "%s/scan/link", root);
  assert(!symlink("file-35", path));
  snprintf(path, sizeof(path), "%s/scan/gone", root);
  assert(!symlink("missing", path));
  assert(VFsDirMk("sub"));
  int64_t *meta;
  char **names = VFsDirInfo(&meta);
  int files = 0, dirs = 0, missing = 0;
  for (int i = 0; names[i]; ++i) {
    int64_t scalar[3];
    if (!VFsFileInfo(names[i], scalar)) {
      assert(!strcmp(names[i], "gone") && meta[3 * i + 2] == -1);
      assert(!meta[3 * i] && !meta[3 * i + 1]);
      ++missing;
    } else {
      assert(!memcmp(scalar, &meta[3 * i], sizeof(scalar)));
      if (scalar[2])
        ++dirs;
      else
        ++files;
    }
  }
  assert(files == 80 && dirs == 4 && missing == 1);
  // A nested scan has its own output storage; releasing it cannot invalidate
  // the parent's snapshot. This also covers a partial final ring batch.
  VFsSetPwd("/scan/sub");
  int64_t *nested;
  char **sub = VFsDirInfo(&nested);
  assert(nested && nested != meta);
  FreeNames(sub);
  assert(names[0] && meta[1] > 0);
  FreeNames(names);
  VFsSetPwd("/");
  assert(!VFsDel("scan/.") && !VFsDel("scan/dirlink/"));
  assert(VFsFileExists("scan/file-1"));
  assert(VFsDel("scan"));
  assert(VFsFileExists("outside/keep"));
  assert(VFsDel("outside"));
  CheckMode();
}
#endif

#if AIWN_USE_RING_SOCKETS
static void BindLoopback(int fd, struct sockaddr_in *address) {
  *address = (struct sockaddr_in){.sin_family = AF_INET,
                                 .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  socklen_t len = sizeof(*address);
  assert(!bind(fd, (struct sockaddr *)address, len));
  assert(!getsockname(fd, (struct sockaddr *)address, &len));
}

static void CheckSockets(void) {
  struct sockaddr_in dst;
  int listener = NetSocketNew(4);
  int client = NetSocketNew(4);
  assert(listener >= 0 && client >= 0);
  BindLoopback(listener, &dst);
  NetListen(listener, 1);
  struct addrinfo ai = {.ai_family = AF_INET, .ai_addrlen = sizeof(dst),
                        .ai_addr = (struct sockaddr *)&dst};
  CNetAddr address = {.ai = &ai};
  NetConnect(client, &address);
  CNetAddr *peer = &address;
  int server = NetAccept(listener, &peer);
  assert(server >= 0 && !peer);
  int64_t fds[] = {server};
  char out[64] = {0};
  assert(NetPollForRead(1, fds) == -1);
  assert(NetPollForWrite(1, fds) == 0);
  assert(NetWrite(client, (char *)payload, sizeof(payload)) == sizeof(payload));
  assert(NetRead(server, out, sizeof(out)) == sizeof(payload));
  assert(!memcmp(out, payload, sizeof(payload)));
  assert(NetWrite(client, out, -1) == -1);
  assert(NetRead(server, NULL, 1) == -1);
  NetClose(client);
  assert(NetRead(server, out, sizeof(out)) == 0);
  NetClose(server);
  NetClose(listener);

  int sender = NetUDPSocketNew(4);
  int receiver = NetUDPSocketNew(4);
  assert(sender >= 0 && receiver >= 0);
  CInAddr udp = {0}, *from = NULL;
  BindLoopback(receiver, &udp.sa);
  assert(NetUDPSendTo(sender, "test", 4, &udp) == 4);
  assert(NetUDPRecvFrom(receiver, out, sizeof(out), &from) == 4);
  assert(!memcmp(out, "test", 4) && from && from->port > 0);
  assert(!strcmp(from->address, "127.0.0.1"));
  NetUDPAddrDel(from);
  from = &udp;
  assert(NetUDPRecvFrom(receiver, out, sizeof(out), &from) == -1);
  assert(!from && (errno == EAGAIN || errno == EWOULDBLOCK));
  NetClose(sender);
  NetClose(receiver);
  assert(fcntl(sender, F_GETFD) == -1 && errno == EBADF);
  CheckMode();
}

#endif
static void Verify(void) {
  int64_t n;
  int count = FDCount();
  assert(!VFsFileExists("not-here"));
#if AIWN_ARCH_E2K
  // The guest gateway consumes a pending exception only after the C import
  // returns. Falling through to the fatal throw hook aborts this test.
  assert(!VFsFileWrite("not-here/child", "x", 1));
  assert(!memcmp(&pending, "OpenFile", 8));
#endif
  assert(!VFsFileRead("not-here", &n) && !n);
  assert(!VFsFileRead(NULL, &n) && !n);
#if AIWN_USE_IO_URING
  char longname[1024];
  memset(longname, 'x', sizeof(longname));
  longname[sizeof(longname) - 1] = 0;
  assert(!VFsFileRead(longname, &n) && !n);
  int64_t meta[3];
  assert(!VFsFileInfo(longname, meta));
  assert(!VFsFileInfo("not-here", meta));
#endif
  char path[128];
  snprintf(path, sizeof(path), "%s/not-here", root);
  char *missing = FileRead(path, &n);
  assert(missing && !n && !memcmp(missing, "\0\0\0\0\0\0\0", 8));
  free(missing);
  assert(VFsFOpen("not-here", false) == -1);
  assert(!VFsFBlkRead(NULL, 0, -1) && errno == EBADF);
  assert(!VFsFBlkWrite(NULL, 0, -1) && errno == EBADF);
  assert(VFsFSize("not-here") == -1);
  assert(VFsUnixTime("not-here") == 0);
  assert(VFsDirMk("child"));
  assert(VFsIsDir("child") && VFsFSize("child") == 0);
  assert(!VFsFileRead("child", &n) && !n);
  VFsSetPwd("/child");
  assert(VFsFileWrite("blob", (char *)payload, sizeof(payload)));
  assert(VFsFSize("blob") == (int64_t)sizeof(payload));
  assert(!VFsIsDir("blob") && VFsUnixTime("blob") > 0);
#if AIWN_USE_IO_URING
  assert(VFsFileInfo("blob", meta));
  assert(meta[0] == sizeof(payload) && meta[1] == VFsUnixTime("blob") && !meta[2]);
  assert(VFsFileInfo(".", meta));
  assert(meta[0] == 1 && meta[1] == VFsUnixTime(".") && meta[2]);
#endif
  char *buf = (char *)VFsFileRead("blob", &n);
  assert(buf && n == sizeof(payload) && !memcmp(buf, payload, n) && !buf[n]);
  free(buf);
  // Whole writes in the native API are not implicitly truncating.
  assert(VFsFileWrite("blob", "A", 1));
  assert(VFsFSize("blob") == (int64_t)sizeof(payload));
  assert(VFsTrunc("blob", 0));
  buf = (char *)VFsFileRead("blob", &n);
  assert(buf && !n && !*buf);
  free(buf);
  int fd = VFsFOpen("blob", true);
  assert(fd >= 0);
  assert(VFsFBlkWrite(NULL, 0, fd) && VFsFBlkRead(NULL, 0, fd));
  assert(VFsFBlkWrite((void *)payload, 5, fd));
  assert(VFsFBlkWrite((void *)(payload + 5), sizeof(payload) - 5, fd));
  assert(lseek(fd, 0, SEEK_CUR) == sizeof(payload));
  assert(VFsFSeek(2, fd));
  char bytes[128] = {0};
  assert(VFsFBlkRead(bytes, 5, fd));
  assert(!memcmp(bytes, payload + 2, 5));
  assert(lseek(fd, 0, SEEK_CUR) == 7);
  assert(!VFsFBlkRead(bytes, sizeof(bytes), fd));
  assert(!memcmp(bytes, payload + 7, sizeof(payload) - 7));
  assert(VFsFSeek(-1, fd));
  assert(VFsFBlkWrite("!", 1, fd));
  VFsFClose(fd);
  assert(VFsFSize("blob") == (int64_t)sizeof(payload) + 1);
  assert(VFsTrunc("blob", (1ll << 32) + 1));
  buf = (char *)VFsFileRead("blob", &n);
  assert(buf && !n && !*buf);
  free(buf);
  assert(VFsDel("blob"));
  VFsSetPwd("/");
  assert(VFsDel("child"));
#if AIWN_USE_IO_URING
  CheckShortAndInterrupted();
  CheckFork();
  CheckDirectErrors();
  CheckSizedReads();
  CheckBatch();
#endif
#if AIWN_USE_RING_SOCKETS
  CheckSockets();
#endif
  pthread_t threads[4];
  for (int i = 0; i < 4; ++i)
    assert(!pthread_create(&threads[i], NULL, Worker, (void *)(intptr_t)i));
  for (int i = 0; i < 4; ++i)
    assert(!pthread_join(threads[i], NULL));
  assert(FDCount() == count);
  CheckMode();
}

static void StartMetrics(void) {
#if AIWN_USE_IO_URING && defined(AIWN_IO_URING_METRICS)
  memset(&aiwn_ring_metrics, 0, sizeof(aiwn_ring_metrics));
#endif
}

static void ReportMetrics(void) {
#if AIWN_USE_IO_URING && defined(AIWN_IO_URING_METRICS)
  if (want_ring) {
    printf("ring enters=%" PRIu64 " batches=%" PRIu64 " cqes=%" PRIu64
           " cancelled=%" PRIu64 " max_batch=%u\n",
           aiwn_ring_metrics.enters, aiwn_ring_metrics.batches,
           aiwn_ring_metrics.completed, aiwn_ring_metrics.cancelled,
           aiwn_ring_metrics.largest);
    assert(aiwn_ring_metrics.completed && !aiwn_ring_metrics.cancelled);
  }
#endif
}

static uint64_t Nanoseconds(void) {
  struct timespec t;
  assert(!clock_gettime(CLOCK_MONOTONIC, &t));
  return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

// Equivalent host lookups for VirtFileFind(..., FUF_JUST_FILES).
static void BenchmarkLookup(int n) {
  assert(VFsFileWrite("bench", "ok", 2));
  int64_t checksum = 0;
  StartMetrics();
  uint64_t start = Nanoseconds();
  for (int i = 0; i < n; ++i) {
#if AIWN_USE_IO_URING
    int64_t meta[3];
    assert(VFsFileInfo("bench", meta));
    assert(!meta[2] && meta[1] > 0);
    checksum += meta[0];
#else
    assert(VFsFileExists("bench"));
    assert(!VFsIsDir("bench")); // attr
    assert(!VFsIsDir("bench")); // FUF_JUST_FILES
    checksum += VFsFSize("bench");
    assert(VFsUnixTime("bench") > 0);
#endif
  }
  printf("lookup iterations=%d checksum=%" PRId64 " ns/iteration=%" PRIu64 "\n",
         n, checksum, (Nanoseconds() - start) / n);
  ReportMetrics();
  assert(checksum == 2ll * n);
  assert(VFsDel("bench"));
  CheckMode();
}

static void BenchmarkScan(int n) {
  assert(VFsDirMk("scan"));
  VFsSetPwd("/scan");
  char bytes[32] = {0}, name[64];
  for (int i = 1; i <= 32; ++i) {
    snprintf(name, sizeof(name), "file-%d", i);
    assert(VFsFileWrite(name, bytes, i));
  }
  int64_t checksum = 0;
  StartMetrics();
  uint64_t start = Nanoseconds();
  for (int i = 0; i < n; ++i) {
#if AIWN_USE_IO_URING
    int64_t *meta;
    char **names = VFsDirInfo(&meta);
    for (int j = 0; names[j]; ++j) {
      assert(meta[3 * j + 2] >= 0 && meta[3 * j + 1] > 0);
      if (!meta[3 * j + 2])
        checksum += meta[3 * j];
    }
#else
    char **names = VFsDir();
    for (int j = 0; names[j]; ++j) {
      assert(VFsFileExists(names[j]));
      int dir = VFsIsDir(names[j]);
      int64_t size = VFsFSize(names[j]);
      assert(VFsUnixTime(names[j]) > 0);
      if (!dir)
        checksum += size;
    }
#endif
    FreeNames(names);
  }
  printf("scan iterations=%d checksum=%" PRId64 " ns/iteration=%" PRIu64 "\n",
         n, checksum, (Nanoseconds() - start) / n);
  ReportMetrics();
  assert(checksum == 528ll * n);
  VFsSetPwd("/");
  assert(VFsDel("scan"));
  CheckMode();
}

#if AIWN_USE_RING_SOCKETS
static void BenchmarkSockets(int n) {
  char bytes[8] = {0};
  int64_t checksum = 0;
  StartMetrics();
  uint64_t start = Nanoseconds();
  for (int i = 0; i < n; ++i) {
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    assert(NetWrite(pair[0], "abc", 3) == 3);
    assert(NetRead(pair[1], bytes, sizeof(bytes)) == 3);
    checksum += bytes[2];
    NetClose(pair[0]);
    NetClose(pair[1]);
  }
  printf("stream iterations=%d checksum=%" PRId64 " ns/iteration=%" PRIu64 "\n",
         n, checksum, (Nanoseconds() - start) / n);
  ReportMetrics();
  assert(checksum == 99ll * n);
  CheckMode();
}

#endif
static void Benchmark(int n) {
  char data[4096] = {42};
  int64_t len, checksum = 0;
  StartMetrics();
  uint64_t start = Nanoseconds();
  for (int i = 0; i < n; ++i) {
    data[1] = i & 127;
    assert(VFsFileWrite("bench", data, sizeof(data)));
    int64_t hint = VFsFSize("bench");
    assert(hint == sizeof(data));
#if AIWN_USE_IO_URING
    char *got = (char *)VFsFileReadSized("bench", &len, hint);
#else
    char *got = (char *)VFsFileRead("bench", &len);
#endif
    assert(got && len == sizeof(data) && !memcmp(got, data, len));
    checksum += got[0] + got[1];
    free(got);
  }
  printf("iterations=%d checksum=%" PRId64 " ns/iteration=%" PRIu64 "\n",
         n, checksum, (Nanoseconds() - start) / n);
  ReportMetrics();
  assert(VFsDel("bench"));
  CheckMode();
}

int main(int argc, char **argv) {
  assert(argc >= 2 && argc <= 4);
  want_ring = !strcmp(argv[1], "ring");
  assert(mkdtemp(root));
  assert(VFsMountDrive('T', root));
  VFsThrdInit();
  assert(!VFsFileExists("warmup"));
#if AIWN_USE_IO_URING
  if (want_ring && aiwn_ring.status != 1) {
    fprintf(stderr, "SKIP: ring not available on this kernel or sandbox\n");
    want_ring = 0;
    Verify();
    printf("PASS mode=kernel-fallback\n");
    assert(!rmdir(root));
    return 77;
  }
#endif
  CheckMode();
  if (argc == 4 && atoi(argv[2]) > 0 && !strcmp(argv[3], "lookup"))
    BenchmarkLookup(atoi(argv[2]));
  else if (argc == 4 && atoi(argv[2]) > 0 && !strcmp(argv[3], "scan"))
    BenchmarkScan(atoi(argv[2]));
#if AIWN_USE_RING_SOCKETS
  else if (argc == 4 && atoi(argv[2]) > 0 && !strcmp(argv[3], "stream"))
    BenchmarkSockets(atoi(argv[2]));
#endif
  else if (argc == 3 && atoi(argv[2]) > 0)
    Benchmark(atoi(argv[2]));
  else
    Verify();
  assert(!rmdir(root));
  printf("PASS mode=%s\n", argv[1]);
}
