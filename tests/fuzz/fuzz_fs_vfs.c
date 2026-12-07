#include <stdint.h>
#include "c/aiwn_fs.h"
#include "c/aiwn_hash.h"
#include "c/aiwn_mem.h"

#include <pthread.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NTHREADS 2

static _Thread_local jmp_buf tls_vfs_jmp;

static void vfs_throw_handler(uint64_t code) {
  /* Expected VFS exceptions (e.g. concurrent delete -> OpenFile) are caught;
     any heap/memory error like BadFree still aborts immediately. */
  uint64_t open_file = 0;
  memcpy(&open_file, "OpenFile", 8);
  if (code == open_file)
    longjmp(tls_vfs_jmp, 1);
  fprintf(stderr, "Unexpected throw(%.8s) in fuzz_fs_vfs\n", (char *)&code);
  abort();
}

typedef struct Pool {
  int inited;
  pthread_barrier_t start_bar;
  pthread_barrier_t end_bar;
  pthread_t th[NTHREADS];
  const uint8_t *data;
  size_t size;
} Pool;

static Pool g_pool;
static char g_root[64];
static CTask g_main_task;

static void make_path(char *out, size_t cap, uint8_t b1, uint8_t b2) {
  const char *dirs[] = {"/", "/a", "/b", "/a/sub"};
  const char *names[] = {"f0", "f1", "f2", "f3", "tmp.DD", "x.HC"};
  snprintf(out, cap, "%s/%s", dirs[b1 & 3], names[b2 % 6]);
}

static void *worker_main(void *vp) {
  int tid = (int)(intptr_t)vp;
  CTask local_task;
  CHashExport throw_sym;
  memset(&throw_sym, 0, sizeof(throw_sym));
  Fs = &local_task;
  TaskInit(Fs, NULL, 0);
  throw_sym.base.str = "throw";
  throw_sym.base.type = HTT_EXPORT_SYS_SYM;
  throw_sym.val = (char *)(void *)vfs_throw_handler;
  HashAdd((CHash *)&throw_sym, Fs->hash_table);
  VFsThrdInit();
  VFsSetDrv('T');

  char path[64];
  char buf[128];

  for (;;) {
    pthread_barrier_wait(&g_pool.start_bar);

    const uint8_t *all = g_pool.data;
    size_t total = g_pool.size;
    size_t chunk = total / NTHREADS;
    const uint8_t *data = all + (size_t)tid * chunk;
    size_t size = (tid == NTHREADS - 1) ? (total - (size_t)tid * chunk) : chunk;

    size_t pos = 0;
    while (pos + 3 <= size) {
      uint8_t op = data[pos++];
      uint8_t b1 = data[pos++];
      uint8_t b2 = data[pos++];
      make_path(path, sizeof(path), b1, b2);

      if (setjmp(tls_vfs_jmp))
        continue;
      switch (op & 0x07) {
      case 0:
        (void)VFsDirMk("/a");
        (void)VFsDirMk("/b");
        (void)VFsDirMk("/a/sub");
        break;
      case 1: {
        size_t wlen = b2 % sizeof(buf);
        memset(buf, (int)b1, wlen);
        (void)VFsFileWrite(path, buf, (int64_t)wlen);
        break;
      }
      case 2: {
        int64_t rlen = 0;
        char *p = (char *)(uintptr_t)VFsFileRead(path, &rlen);
        if (p)
          __AIWNIOS_Free(p);
        break;
      }
      case 3:
        (void)VFsFileExists(path);
        (void)VFsFSize(path);
        (void)VFsIsDir(path);
        break;
      case 4:
        (void)VFsDel(path);
        break;
      case 5: {
        int fd = VFsFOpen(path, (b1 & 1) != 0);
        if (fd >= 0) {
          (void)VFsFSeek(b2 % 32, fd);
          (void)VFsFBlkRead(buf, b2 % 32, fd);
          VFsFClose(fd);
        }
        break;
      }
      case 6:
        (void)VFsTrunc(path, b2 % 64);
        break;
      case 7: {
        char **list = VFsDir();
        if (list) {
          for (int i = 0; list[i]; i++)
            __AIWNIOS_Free(list[i]);
          __AIWNIOS_Free(list);
        }
        break;
      }
      }
    }

    pthread_barrier_wait(&g_pool.end_bar);
  }
  return NULL;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size < 8 || size > 2048)
    return 0;
  if (!g_pool.inited) {
    Fs = &g_main_task;
    TaskInit(Fs, NULL, 0);
    strcpy(g_root, "/tmp/aiwn-vfs-fuzz-XXXXXX");
    if (!mkdtemp(g_root))
      return 0;
    VFsThrdInit();
    VFsMountDrive('T', g_root);
    VFsSetDrv('T');
    pthread_barrier_init(&g_pool.start_bar, NULL, NTHREADS + 1);
    pthread_barrier_init(&g_pool.end_bar, NULL, NTHREADS + 1);
    for (int i = 0; i < NTHREADS; i++)
      pthread_create(&g_pool.th[i], NULL, worker_main, (void *)(intptr_t)i);
    g_pool.inited = 1;
  }

  g_pool.data = data;
  g_pool.size = size;
  pthread_barrier_wait(&g_pool.start_bar);
  pthread_barrier_wait(&g_pool.end_bar);
  return 0;
}
