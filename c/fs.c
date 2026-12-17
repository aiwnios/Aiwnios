#include "aiwn_except.h"
#include "aiwn_fs.h"
#include "aiwn_mem.h"
#if AIWN_ARCH_E2K
#  include "e2k_runtime.h"
#endif
#if !defined(__EMSCRIPTEN__) && !defined(AIWN_VFS_STANDALONE_TEST)
#  include <SDL_messagebox.h>
#endif
#include <ctype.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
// clang-format off
#include <sys/types.h>
#include <sys/stat.h>
// clang-format on
#include <fcntl.h>
#include <unistd.h>

#if AIWN_USE_IO_URING
#  include "platform/fs_uring.inc"
#endif

#if !AIWN_USE_IO_URING
//__builtin_stpcpy was reducing down to stpcpy on my windows machine
static char *StPCpy(char *a, const char *b) {
  size_t i = strlen(b);
  return memcpy(a, b, i + 1) + i;
}
#endif
#ifndef _WIN64
#  ifndef O_BINARY
#    define O_BINARY 0
#  endif
#else
#  include <windows.h>
#  include <direct.h>
#  include <io.h>
#  include <libloaderapi.h>
#  include <processthreadsapi.h>
#  include <shlwapi.h>
#  include <synchapi.h>
#  define open(a...)  _open(a)
#  define close(a...) _close(a)
#  define write(a...) _write(a)
#  define mkdir(a, b) _mkdir(a)
#  define lseek(a...) _lseeki64(a)

static void MakePathSane(char *ptr) {
  char *dst = ptr;
  while (*ptr) {
    if (*ptr == '/' && ptr[1] == '/') {
      *dst++ = *ptr++;
      while (*ptr == '/')
        ptr++;
      continue;
    }
    *dst++ = *ptr++;
  }
  *dst = '\0';
}
#endif

static char mount_points['z' - 'a' + 1][0x200];
_Thread_local char thrd_pwd[0x200];
_Thread_local char thrd_drv;

/* Bounded stpcpy-style cursor helpers: advance within [p, end), always
 * NUL-terminate when p < end, and return end on overflow so callers can check
 * `p == end` after chaining without printf format-parsing overhead. */
static char *buf_append(char *p, char *end, const char *s) {
  if (!s || p >= end)
    return p;
  size_t len = strlen(s);
  size_t avail = (size_t)(end - p);
  if (len >= avail) {
    if (avail > 1)
      memcpy(p, s, avail - 1);
    end[-1] = '\0';
    return end;
  }
  memcpy(p, s, len + 1);
  return p + len;
}

static char *buf_append_ch(char *p, char *end, char ch) {
  if (p >= end)
    return p;
  if (p + 1 >= end) {
    end[-1] = '\0';
    return end;
  }
  *p++ = ch;
  *p = '\0';
  return p;
}

static char *__VFsFileNameAbs(char *name) {
  int di = toupper((unsigned char)thrd_drv) - 'A';
  if (di < 0 || di > 'z' - 'a')
    di = 0;
  char ret[0x200];
  char *end = ret + sizeof ret;
  char *p = buf_append(ret, end, mount_points[di]);
  p = buf_append(p, end, thrd_pwd);
  if (name) {
    p = buf_append_ch(p, end, '/');
    p = buf_append(p, end, name);
  }
  if (p == end)
    return NULL; // path does not fit; never overflow the fixed buffer
  return strdup(ret);
}

static int __FExists(const char *path) {
#ifdef _WIN64
  return PathFileExistsA(path);
#elif AIWN_USE_IO_URING
  AiwnIoInfo info;
  return path && !AiwnIoStat(AT_FDCWD, path, &info);
#else
  return !access(path, F_OK);
#endif
}

static int __FIsDir(char *path) {
#ifdef _WIN64
  return PathIsDirectoryA(path);
#elif AIWN_USE_IO_URING
  AiwnIoInfo info;
  return path && !AiwnIoStat(AT_FDCWD, path, &info) && S_ISDIR(info.mode);
#else
  struct stat s;
  if (stat(path, &s))
    return 0;
  return S_ISDIR(s.st_mode);
#endif
}

char *FileRead(char *fn, int64_t *sz) {
#if AIWN_USE_IO_URING
  return AiwnIoReadFile(fn, sz, false, 0);
#else
  int fd = open(fn, O_BINARY | O_RDONLY);
  if (-1 == fd) {
    if (sz)
      *sz = 0;
    return A_CALLOC(8, 0);
  }
  struct stat st;
  // Keep the caller's "missing file" contract (8 zero bytes, sz=0), but do
  // not trust fstat or assume one read() fills the buffer.
  if (fstat(fd, &st) || st.st_size < 0 || st.st_size > (1ll << 32)) {
    close(fd);
    if (sz)
      *sz = 0;
    return A_CALLOC(8, 0);
  }
  char *ret = A_MALLOC(st.st_size + 1, NULL);
  if (!ret) {
    close(fd);
    if (sz)
      *sz = 0;
    return A_CALLOC(8, 0);
  }
  int64_t got = 0;
  while (got < st.st_size) {
    ssize_t r = read(fd, ret + got, st.st_size - got);
    if (r <= 0)
      break;
    got += r;
  }
  close(fd);
  ret[got] = 0;
  if (sz)
    *sz = got;
  return ret;
#endif
}

void VFsThrdInit(void) {
  strcpy(thrd_pwd, "/");
  thrd_drv = 'T';
}

void VFsSetDrv(char d) {
  if (!isalpha(d))
    return;
  thrd_drv = toupper(d);
}

#if !AIWN_USE_IO_URING
static bool VFsCd(char *to, bool make) {
  to = __VFsFileNameAbs(to);
  if (__FExists(to) && __FIsDir(to))
    goto success;
  else if (make) {
    mkdir(to, 0700);
    goto success;
  }
  free(to);
  return false;
success:
  free(to);
  return true;
}

static void DelDir(char *p) {
  DIR *d = opendir(p);
  if (!d)
    return;
  struct dirent *d2;
  char od[0x200];
  while ((d2 = readdir(d)) != NULL) {
    if (!strcmp(".", d2->d_name) || !strcmp("..", d2->d_name))
      continue;
    char *dst = StPCpy(od, p);
    *dst++ = '/';
    strcpy(dst, d2->d_name);
    if (__FIsDir(od)) {
      DelDir(od);
    } else {
      remove(od);
    }
  }
  closedir(d);
  rmdir(p);
}
#endif

int VFsFOpen(char *f, bool b) {
  char *path = __VFsFileNameAbs(f);
#if AIWN_USE_IO_URING
  int fd = path ? AiwnIoOpen(path, b ? O_RDWR | O_CREAT : O_RDONLY, b ? 0666 : 0)
                : -1;
#else
  int fd = open(path, O_BINARY | (b ? O_RDWR | O_CREAT : O_RDONLY), 0666);
#endif
  free(path);
  return fd;
}

void VFsFClose(int fd) {
#if AIWN_USE_IO_URING
  AiwnIoClose(fd);
#else
  close(fd);
#endif
}

int64_t VFsDel(char *p) {
#if AIWN_USE_IO_URING
  // The target must name an entry, never the listing itself. A trailing
  // slash would also change unlinkat/openat symlink semantics.
  const char *leaf = p ? strrchr(p, '/') : NULL;
  leaf = leaf ? leaf + 1 : p;
  if (!leaf || !*leaf || !strcmp(leaf, ".") || !strcmp(leaf, ".."))
    return 0;
  char *path = __VFsFileNameAbs(p);
  int ok = path && !AiwnIoRemoveAt(AT_FDCWD, path);
  free(path);
  return ok;
#else
  int r;
  p = __VFsFileNameAbs(p);
  if (!__FExists(p)) {
    free(p);
    return 0;
  }
  if (__FIsDir(p)) {
    DelDir(p);
  } else
    remove(p);
  r = !__FExists(p);
  free(p);
  return r;
#endif
}

int64_t VFsUnixTime(char *name) {
  char *fn = __VFsFileNameAbs(name);
#if AIWN_USE_IO_URING
  AiwnIoInfo info;
  int64_t mtime = fn && !AiwnIoStat(AT_FDCWD, fn, &info) ? info.mtime : 0;
  free(fn);
  return mtime;
#else
  struct stat s;
  if (!fn || stat(fn, &s))
    s.st_mtime = 0;
  free(fn);
  return s.st_mtime;
#endif
}

#ifdef _WIN64

int64_t VFsFSize(char *name) {
  char *fn = __VFsFileNameAbs(name), *delim;
  int64_t s64;
  DWORD h32;
  if (!fn)
    return 0;
  if (!__FExists(fn)) {
    free(fn);
    return 0;
  }
  if (__FIsDir(fn)) {
    WIN32_FIND_DATAA data;
    HANDLE dh;
    char buffer[strlen(fn) + 4];
    strcpy(buffer, fn);
    strcat(buffer, "/*");
    MakePathSane(buffer);
    while (delim = strchr(buffer, '/'))
      *delim = '\\';
    s64 = 0;
    dh = FindFirstFileA(buffer, &data);
    do
      s64++;
    while (FindNextFileA(dh, &data));
    free(fn);
    // https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-findfirstfilea
    if (dh != INVALID_HANDLE_VALUE)
      FindClose(dh);
    return s64;
  }
  HANDLE fh = CreateFileA(fn, GENERIC_READ, 0, NULL, OPEN_EXISTING,
                          FILE_FLAG_BACKUP_SEMANTICS, NULL);
  s64 = GetFileSize(fh, &h32);
  s64 |= (int64_t)h32 << 32;
  free(fn);
  CloseHandle(fh);
  return s64;
}

char **VFsDir(void) {
  char *fn = __VFsFileNameAbs(""), **ret = NULL, *delim;
  if (!fn)
    return A_CALLOC(8, NULL); // Just an empty array
  if (!__FExists(fn) || !__FIsDir(fn)) {
    free(fn);
    return A_CALLOC(8, NULL); // Just an empty array
  }
  int64_t cap = 16, s64 = 0;
  ret = A_CALLOC((cap + 2) * sizeof(char *), NULL);
  WIN32_FIND_DATAA data;
  HANDLE dh;
  char buffer[strlen(fn) + 4];
  strcpy(buffer, fn);
  strcat(buffer, "/*");
  MakePathSane(buffer);
  while (delim = strchr(buffer, '/'))
    *delim = '\\';
  dh = FindFirstFileA(buffer, &data);
  if (dh != INVALID_HANDLE_VALUE) {
    while (FindNextFileA(dh, &data)) {
      // CDIR_FILENAME_LEN  is 38(includes nul terminator)
      if (strlen(data.cFileName) <= 37) {
        if (s64 >= cap) {
          int64_t ncap = cap * 2;
          char **nret = A_CALLOC((ncap + 2) * sizeof(char *), NULL);
          memcpy(nret, ret, (size_t)s64 * sizeof(char *));
          A_FREE(ret);
          ret = nret;
          cap = ncap;
        }
        ret[s64++] = A_STRDUP(data.cFileName, NULL);
      }
    }
    FindClose(dh);
  }
  ret[s64++] = A_STRDUP(".", NULL);
  ret[s64] = NULL;
  free(fn);
  return ret;
}

#else

#if AIWN_ARCH_E2K || AIWN_USE_IO_URING
static void VFsCollectInfo(int fd, char **names, int64_t count, int64_t *meta,
                           int64_t children);

char **VFsDir(void) {
  return VFsDirInfo(NULL);
}

char **VFsDirInfo(int64_t **meta) {
  if (meta)
    *meta = NULL;
  const size_t stride = sizeof(char *) + (meta ? 3 * sizeof(int64_t) : 0);
  int64_t children = 0;
#else
char **VFsDir(void) {
  const size_t stride = sizeof(char *);
#endif
  int64_t sz = 0, cap = 16;
  char **ret;
  char *fn = __VFsFileNameAbs("");
  if (!fn)
    return A_CALLOC(8, 0);
  char *end_fn = fn + strlen(fn);
  while (end_fn > fn && *--end_fn == '/')
    *end_fn = 0;
  DIR *dir = opendir(fn);
  if (!dir) {
    free(fn);
    return A_CALLOC(8, 0);
  }
  struct dirent *ent;
  ret = A_MALLOC((cap + 1) * stride, NULL);
  while ((ent = readdir(dir)) != NULL) {
#if AIWN_ARCH_E2K || AIWN_USE_IO_URING
    // Include long names in the directory's size, even if the guest cannot
    // represent them in a CDirEntry. No need to reopen "." to recount it.
    if (meta && strcmp(ent->d_name, ".") && strcmp(ent->d_name, ".."))
      ++children;
#endif
    // CDIR_FILENAME_LEN  is 38(includes nul terminator)
    if (strlen(ent->d_name) <= 37) {
      if (sz >= cap) {
        int64_t ncap = cap * 2;
        char **nret = A_MALLOC((ncap + 1) * stride, NULL);
        memcpy(nret, ret, (size_t)sz * sizeof(char *));
        A_FREE(ret);
        ret = nret;
        cap = ncap;
      }
      ret[sz++] = A_STRDUP(ent->d_name, NULL);
    }
  }
  ret[sz] = 0;
#if AIWN_ARCH_E2K || AIWN_USE_IO_URING
  if (meta) {
    // Metadata belongs to the returned list, not to the current directory
    // or to TLS. Recursive listings never invalidate a parent's snapshot.
    *meta = (int64_t *)(ret + sz + 1);
    VFsCollectInfo(dirfd(dir), ret, sz, *meta, children);
  }
#endif
  free(fn);
  closedir(dir);
  return ret;
}

static int64_t VFsDirSize(const char *path) {
  DIR *d = opendir(path);
  if (!d)
    return 0;
  int64_t count = 0;
  struct dirent *entry;
  while ((entry = readdir(d)))
    if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
      ++count;
  closedir(d);
  return count;
}

#if AIWN_ARCH_E2K || AIWN_USE_IO_URING
static void VFsCollectInfo(int fd, char **names, int64_t count, int64_t *meta,
                           int64_t children) {
#  if AIWN_USE_IO_URING
  // Keep the large statx array off guest stacks; one bounded allocation per
  // listing, not per file. Allocation failure degrades to scalar lookups.
  AiwnStatBatch *batch = aiwn_ring.status < 0 ? NULL : malloc(sizeof(*batch));
  while (count) {
    unsigned n = count < AIWN_RING_DEPTH ? (unsigned)count : AIWN_RING_DEPTH;
    AiwnIoInfo info[AIWN_RING_DEPTH];
    AiwnIoStatBatch(batch, fd, names, n, info);
    for (unsigned i = 0; i < n; ++i, meta += 3) {
      if (!info[i].mode) {
        meta[0] = meta[1] = 0;
        meta[2] = -1; // Gone or inaccessible; never use its size or time.
        continue;
      }
      meta[2] = S_ISDIR(info[i].mode);
      meta[0] = info[i].size;
      meta[1] = info[i].mtime;
      if (meta[2] && !strcmp(names[i], "."))
        meta[0] = children;
      else if (meta[2]) {
        char *path = __VFsFileNameAbs(names[i]);
        meta[0] = path ? VFsDirSize(path) : 0;
        free(path);
      }
    }
    names += n;
    count -= n;
  }
  free(batch);
#  else
  (void)fd;
  (void)children;
  for (int64_t i = 0; i < count; ++i, meta += 3)
    if (!VFsFileInfo(names[i], meta)) {
      meta[0] = meta[1] = 0;
      meta[2] = -1;
    }
#  endif
}

// VirtFileFind needs all three fields together. A single statx gives them
// one snapshot and avoids reconstructing the path for every guest query.
int64_t VFsFileInfo(char *name, int64_t meta[3]) {
  if (!name || !meta)
    return 0;
  char *path = __VFsFileNameAbs(name);
  if (!path)
    return 0;
#  if AIWN_USE_IO_URING
  AiwnIoInfo info;
  int ok = !AiwnIoStat(AT_FDCWD, path, &info);
  if (ok) {
    meta[2] = S_ISDIR(info.mode);
    meta[0] = meta[2] ? VFsDirSize(path) : info.size;
    meta[1] = info.mtime;
  }
#  else
  struct stat s;
  int ok = !stat(path, &s);
  if (ok) {
    meta[2] = S_ISDIR(s.st_mode);
    meta[0] = meta[2] ? VFsDirSize(path) : s.st_size;
    meta[1] = s.st_mtime;
  }
#  endif
  free(path);
  return ok;
}
#endif

int64_t VFsFSize(char *name) {
#if AIWN_USE_IO_URING
  int64_t meta[3];
  return VFsFileInfo(name, meta) ? meta[0] : -1;
#else
  char *fn = __VFsFileNameAbs(name);
  int64_t size = -1;
  if (fn && __FExists(fn)) {
    if (__FIsDir(fn))
      size = VFsDirSize(fn);
    else {
      struct stat s;
      if (!stat(fn, &s))
        size = s.st_size;
    }
  }
  free(fn);
  return size;
#endif
}
#endif

static int64_t VFsOpenFailed(void) {
  uint64_t code;
  memcpy(&code, "OpenFile", sizeof(code));
#if AIWN_ARCH_E2K
  // The pending guest transfer is applied at the outer import gateway.
  // The path has been released; return straight to the gateway.
  if (AiwnE2kTryThrow(code))
    return 0;
#endif
  throw(code);
  return 0;
}

int64_t VFsFileWrite(char *name, char *data, int64_t len) {
  if (!name)
    return 0;
  name = __VFsFileNameAbs(name);
#if AIWN_USE_IO_URING
  if (!name || len < 0 || (len && !data)) {
    free(name);
    return 0;
  }
#  ifdef IORING_FEAT_CQE_SKIP
  ssize_t direct;
  if (len > 0 && len <= (1ll << 30) &&
      AiwnIoDirect(name, data, (unsigned)len, true, &direct)) {
    free(name);
    return direct == len;
  }
#  endif
  int fd = AiwnIoOpen(name, O_CREAT | O_WRONLY, 0644);
  free(name);
  if (fd < 0)
    return VFsOpenFailed();
  ssize_t written = AiwnIoTransfer(fd, data, (size_t)len, true, AIWN_IO_FILE_CLOSE);
  return written == len && written > 0;
#else
  int fd = open(name, O_BINARY | O_CREAT | O_WRONLY, 0644), res = 0;
  free(name);
  if (-1 != fd) {
    res = write(fd, data, len);
    close(fd);
  } else
    return VFsOpenFailed();
  return !!res;
#endif
}

int64_t VFsIsDir(char *name) {
  int64_t ret;
  name = __VFsFileNameAbs(name);
  if (!name)
    return 0;
  ret = __FIsDir(name);
  free(name);
  return ret;
}

#if AIWN_ARCH_E2K || AIWN_USE_IO_URING
int64_t VFsFileReadSized(char *name, int64_t *len, int64_t hint) {
#  if AIWN_USE_IO_URING
  char *path = name ? __VFsFileNameAbs(name) : NULL;
  int64_t res = (int64_t)AiwnIoReadFile(path, len, true, hint);
  free(path);
  return res;
#  else
  (void)hint;
  return VFsFileRead(name, len);
#  endif
}
#endif

int64_t VFsFileRead(char *name, int64_t *len) {
#if AIWN_USE_IO_URING
  return VFsFileReadSized(name, len, 0);
#else
  if (!name) {
    if (len)
      *len = 0;
    return 0;
  }
  name = __VFsFileNameAbs(name);
  if (!__FExists(name) || __FIsDir(name)) {
    free(name);
    if (len)
      *len = 0;
    return 0;
  }
  int64_t res = (int64_t)FileRead(name, len);
  free(name);
  return res;
#endif
}

int VFsFileExists(char *path) {
  if (!path)
    return 0;
  path = __VFsFileNameAbs(path);
  int e = __FExists(path);
  free(path);
  return e;
}

int VFsMountDrive(char let, char *path) {
  int idx = toupper((unsigned char)let) - 'A';
  if (idx < 0 || idx > 'z' - 'a')
    return 0;
  char *dst = mount_points[idx];
  char *end = dst + sizeof mount_points[idx];
  char *p = buf_append(dst, end, path);
  p = buf_append_ch(p, end, '/');
  return p != end;
}

int64_t VFsFBlkRead(void *d, int64_t sz, int f) {
#if AIWN_USE_IO_URING
  return sz >= 0 && (d || !sz) &&
         sz == AiwnIoTransfer(f, d, (size_t)sz, false, AIWN_IO_BLOCK);
#else
  return sz == read(f, d, sz);
#endif
}

int64_t VFsFBlkWrite(void *d, int64_t sz, int f) {
#if AIWN_USE_IO_URING
  return sz >= 0 && (d || !sz) &&
         sz == AiwnIoTransfer(f, d, (size_t)sz, true, AIWN_IO_BLOCK);
#else
  return sz == write(f, d, sz);
#endif
}

int64_t VFsFSeek(int64_t off, int f) {
  if (off == -1)
    return -1 != lseek(f, 0, SEEK_END);
  return -1 != lseek(f, off, SEEK_SET);
}

int64_t VFsTrunc(char *fn, int64_t sz) {
  fn = __VFsFileNameAbs(fn);
  if (!fn)
    return 0;
  int fail = truncate(fn, sz);
  free(fn);
  return fail != -1;
}

void VFsSetPwd(char *pwd) {
  if (!pwd)
    pwd = "/";
  buf_append(thrd_pwd, thrd_pwd + sizeof thrd_pwd, pwd);
}

int64_t VFsDirMk(char *f) {
#if AIWN_USE_IO_URING
  char *path = __VFsFileNameAbs(f);
  int ok = path && (!AiwnIoMkdir(path) || (errno == EEXIST && __FIsDir(path)));
  free(path);
  return ok;
#else
  return VFsCd(f, 1);
#endif
}

// Creates a virtual drive by a template
static void CopyDir(char *dst, char *src) {
#ifdef _WIN64
  char delim = '\\';
#else
  char delim = '/';
#endif
  if (!__FExists(dst))
    mkdir(dst, 0700);
  char buf[1024], sbuf[1024], buffer[0x10000];
  int64_t root, sroot, r;
  strcpy(buf, dst);
  buf[root = strlen(buf)] = delim;
  buf[++root] = 0;

  strcpy(sbuf, src);
  sbuf[sroot = strlen(sbuf)] = delim;
  sbuf[++sroot] = 0;

  DIR *d = opendir(src);
  if (!d)
    return;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
      continue;
    buf[root] = 0;
    sbuf[sroot] = 0;
    strcat(buf, ent->d_name);
    strcat(sbuf, ent->d_name);
    if (__FIsDir(sbuf)) {
      CopyDir(buf, sbuf);
    } else {
      FILE *read = fopen(sbuf, "rb"), *write = fopen(buf, "wb");
      if (!read || !write) {
        if (read)
          fclose(read);
        if (write)
          fclose(write);
        continue;
      }
      while ((r = fread(buffer, 1, sizeof(buffer), read)) > 0) {
        fwrite(buffer, 1, r, write);
        if (r < (int64_t)sizeof(buffer))
          break;
      }
      fclose(read);
      fclose(write);
    }
  }
  closedir(d);
}

static int __FIsNewer(char const *fn, char const *fn2) {
#ifndef _WIN64
  struct stat s = {0}, s2 = {0};
  stat(fn, &s), stat(fn2, &s2);
  int64_t r = mktime(localtime(&s.st_ctime)),
          r2 = mktime(localtime(&s2.st_ctime));
  return r > r2;
#else
  uint64_t s64, s64_2;
  FILETIME t;
  HANDLE fh = CreateFileA(fn, GENERIC_READ, FILE_SHARE_READ, NULL,
                          OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL),
         fh2 = CreateFileA(fn2, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
  GetFileTime(fh, NULL, NULL, &t);
  s64 = (uint64_t)t.dwLowDateTime | ((uint64_t)t.dwHighDateTime << 32);
  GetFileTime(fh2, NULL, NULL, &t);
  s64_2 = (uint64_t)t.dwLowDateTime | ((uint64_t)t.dwHighDateTime << 32);
  CloseHandle(fh), CloseHandle(fh2);
  return s64 > s64_2;
#endif
}

int64_t IsCmdLineMode(void);

#if defined(__EMSCRIPTEN__) || defined(AIWN_VFS_STANDALONE_TEST)
#  define DUMB_MESSAGE(FMT, ...)                                               \
    do {                                                                       \
      int64_t l = snprintf(NULL, 0, FMT, __VA_ARGS__) + 1;                     \
      char buffer3[l];                                                         \
      snprintf(buffer3, (size_t)l, FMT, __VA_ARGS__);                          \
      fprintf(AIWNIOS_OSTREAM, "%s", buffer3);                                 \
    } while (0)
#else
#  define DUMB_MESSAGE(FMT, ...)                                               \
    do {                                                                       \
      int64_t l = snprintf(NULL, 0, FMT, __VA_ARGS__) + 1;                     \
      char buffer3[l];                                                         \
      snprintf(buffer3, (size_t)l, FMT, __VA_ARGS__);                          \
      if (!IsCmdLineMode()) {                                                  \
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Aiwnios",        \
                                 buffer3, NULL);                               \
      } else {                                                                 \
        fprintf(AIWNIOS_OSTREAM, "%s", buffer3);                               \
      }                                                                        \
    } while (0)
#endif
int CreateTemplateBootDrv(char *to, const char *template) {
  char buffer[1024], buffer2[1024];
  if (!__FExists(template)) {
    DUMB_MESSAGE(
        "Template directory %s doesn't exist. You probably didnt install "
        "Aiwnios\n",
        template);
    return 0;
  }
  if (__FExists(to)) {
    int64_t _try;
    for (_try = 0; _try != 0x10000; _try++) {
      sprintf(buffer, "%s_BAKCUP.%ld", to, _try);
      if (!__FExists(buffer)) {
        DUMB_MESSAGE(
            "Newer Template drive found,backing up old drive to \"%s\".\n",
            buffer);
// Rename the old boot drive to something else
#ifdef _WIN64
        MoveFile(to, buffer);
#else
        rename(to, buffer);
#endif
        break;
      }
    }
  }
#ifdef _WIN64
  strcpy(buffer2, template);
  strcat(buffer2, "\\");
#else
  strcpy(buffer2, template);
#endif
  if (!__FExists(buffer2)) {
    fprintf(AIWNIOS_OSTREAM,
            "Use \"./aiwnios -t T\" to specify the T drive.\n");
    return 0;
  }
  if (!__FExists(to)) {
    char *next, *old;
    char delim;
    strcpy(buffer, to);
    old = buffer;
#ifdef _WIN64
    const char fdelim = '\\';
#else
    const char fdelim = '/';
#endif
    while ((next = strchr(old, fdelim)) != NULL) {
      delim = *next;
      *next = 0;
      mkdir(buffer, 0700);
      *next = delim;
      old = next + 1;
    }
    if (!__FExists(buffer)) {
      mkdir(buffer, 0700);
    }
    CopyDir(to, buffer2);
    return 1;
  }
  return 0;
}

const char *ResolveBootDir(char *use, int make_new_dir,
                           const char *template_dir) {
  if (!make_new_dir && __FExists("HCRT2.BIN"))
    return ".";
  if (!make_new_dir && __FExists("T/HCRT2.BIN"))
    return "T";
  if (__FExists(use) && !make_new_dir) {
    if (template_dir)
      if (__FIsNewer(template_dir, use))
        goto new;
    ;
    return strdup(use);
  }
  new :;
  // CreateTemplateBootDrv will return existing boot dir if missing
  if (!CreateTemplateBootDrv(use, template_dir)) {
    fprintf(AIWNIOS_OSTREAM, "I don't know where the HCRT2.BIN is!!!\n");
    fprintf(AIWNIOS_OSTREAM, "Use \"aiwnios -b\" in the root of the source "
                             "directory to build a boot binary.\n");
    fprintf(AIWNIOS_OSTREAM, "Or Use \"aiwnios -n\" to make a new boot "
                             "drive(if installed on your system).\n");
    exit(-1);
  }
  return use;
}
