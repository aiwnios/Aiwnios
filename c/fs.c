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
#include <errno.h>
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

/* Native NT file/directory APIs (resolved once from ntdll.dll): bypass
 * Win32 FindFirstFile/CreateFile/GetFileAttributesEx thunking, repeated
 * DOS->NT conversions, and small FindNextFile buffers during -db bootstrap.
 * Private AIWN_* structs avoid version-specific <winternl.h> collisions. */
#  define AIWN_OBJ_CASE_INSENSITIVE          0x00000040UL
#  define AIWN_FILE_DIRECTORY_FILE           0x00000001UL
#  define AIWN_FILE_SEQUENTIAL_ONLY          0x00000004UL
#  define AIWN_FILE_SYNCHRONOUS_IO_NONALERT  0x00000020UL
#  define AIWN_FILE_NON_DIRECTORY_FILE       0x00000040UL
#  define AIWN_FILE_OPEN                     0x00000001UL
#  define AIWN_FILE_OPEN_IF                  0x00000003UL
#  define AIWN_FILE_OVERWRITE_IF             0x00000005UL
#  define AIWN_FILE_LIST_DIRECTORY           0x00000001UL
#  define AIWN_FILE_SHARE_ALL                                                  \
    (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
#  define AIWN_STATUS_PENDING                ((LONG)0x00000103L)
#  define AIWN_STATUS_NO_MORE_FILES          ((LONG)0x80000006L)
#  define AIWN_STATUS_END_OF_FILE            ((LONG)0xC0000011L)
#  define AIWN_FILE_DIRECTORY_INFO_CLASS     1UL
#  define AIWN_FILE_STANDARD_INFO_CLASS      5UL
#  define AIWN_NT_EPOCH_DIFF_100NS           116444736000000000ULL

typedef struct {
  USHORT Length;
  USHORT MaximumLength;
  PWSTR Buffer;
} AIWN_UNICODE_STRING;

typedef struct {
  ULONG Length;
  HANDLE RootDirectory;
  AIWN_UNICODE_STRING *ObjectName;
  ULONG Attributes;
  PVOID SecurityDescriptor;
  PVOID SecurityQualityOfService;
} AIWN_OBJECT_ATTRIBUTES;

typedef struct {
  union {
    LONG Status;
    PVOID Pointer;
  };
  ULONG_PTR Information;
} AIWN_IO_STATUS_BLOCK;

typedef struct {
  LARGE_INTEGER CreationTime;
  LARGE_INTEGER LastAccessTime;
  LARGE_INTEGER LastWriteTime;
  LARGE_INTEGER ChangeTime;
  ULONG FileAttributes;
} AIWN_FILE_BASIC_INFORMATION;

typedef struct {
  LARGE_INTEGER CreationTime;
  LARGE_INTEGER LastAccessTime;
  LARGE_INTEGER LastWriteTime;
  LARGE_INTEGER ChangeTime;
  LARGE_INTEGER AllocationSize;
  LARGE_INTEGER EndOfFile;
  ULONG FileAttributes;
} AIWN_FILE_NETWORK_OPEN_INFORMATION;

typedef struct {
  LARGE_INTEGER AllocationSize;
  LARGE_INTEGER EndOfFile;
  ULONG NumberOfLinks;
  BOOLEAN DeletePending;
  BOOLEAN Directory;
} AIWN_FILE_STANDARD_INFORMATION;

typedef struct {
  ULONG NextEntryOffset;
  ULONG FileIndex;
  LARGE_INTEGER CreationTime;
  LARGE_INTEGER LastAccessTime;
  LARGE_INTEGER LastWriteTime;
  LARGE_INTEGER ChangeTime;
  LARGE_INTEGER EndOfFile;
  LARGE_INTEGER AllocationSize;
  ULONG FileAttributes;
  ULONG FileNameLength;
  WCHAR FileName[1];
} AIWN_FILE_DIRECTORY_INFORMATION;

typedef LONG(WINAPI *AiwnNtQueryAttributesFileFn)(
    AIWN_OBJECT_ATTRIBUTES *, AIWN_FILE_BASIC_INFORMATION *);
typedef LONG(WINAPI *AiwnNtQueryFullAttributesFileFn)(
    AIWN_OBJECT_ATTRIBUTES *, AIWN_FILE_NETWORK_OPEN_INFORMATION *);
typedef LONG(WINAPI *AiwnNtOpenFileFn)(HANDLE *, ACCESS_MASK,
                                       AIWN_OBJECT_ATTRIBUTES *,
                                       AIWN_IO_STATUS_BLOCK *, ULONG, ULONG);
typedef LONG(WINAPI *AiwnNtCreateFileFn)(HANDLE *, ACCESS_MASK,
                                         AIWN_OBJECT_ATTRIBUTES *,
                                         AIWN_IO_STATUS_BLOCK *,
                                         PLARGE_INTEGER, ULONG, ULONG, ULONG,
                                         ULONG, PVOID, ULONG);
typedef LONG(WINAPI *AiwnNtQueryDirectoryFileFn)(HANDLE, HANDLE, PVOID, PVOID,
                                                 AIWN_IO_STATUS_BLOCK *, PVOID,
                                                 ULONG, ULONG, BOOLEAN,
                                                 AIWN_UNICODE_STRING *,
                                                 BOOLEAN);
typedef LONG(WINAPI *AiwnNtQueryInformationFileFn)(HANDLE,
                                                   AIWN_IO_STATUS_BLOCK *,
                                                   PVOID, ULONG, ULONG);
typedef LONG(WINAPI *AiwnNtReadFileFn)(HANDLE, HANDLE, PVOID, PVOID,
                                       AIWN_IO_STATUS_BLOCK *, PVOID, ULONG,
                                       PLARGE_INTEGER, PULONG);
typedef LONG(WINAPI *AiwnNtWriteFileFn)(HANDLE, HANDLE, PVOID, PVOID,
                                        AIWN_IO_STATUS_BLOCK *, PVOID, ULONG,
                                        PLARGE_INTEGER, PULONG);
typedef LONG(WINAPI *AiwnNtCloseFn)(HANDLE);
typedef LONG(WINAPI *AiwnRtlDosPathToNtPathFn)(PCWSTR, AIWN_UNICODE_STRING *,
                                               PCWSTR *, PVOID);
typedef VOID(WINAPI *AiwnRtlFreeUnicodeStringFn)(AIWN_UNICODE_STRING *);

static struct {
  int state; /* 0 = uninit, 1 = ready, -1 = unavailable */
  AiwnNtQueryAttributesFileFn query_attrs;
  AiwnNtQueryFullAttributesFileFn query_full_attrs;
  AiwnNtOpenFileFn open_file;
  AiwnNtCreateFileFn create_file;
  AiwnNtQueryDirectoryFileFn query_dir;
  AiwnNtQueryInformationFileFn query_info;
  AiwnNtReadFileFn read_file;
  AiwnNtWriteFileFn write_file;
  AiwnNtCloseFn close_handle;
  AiwnRtlDosPathToNtPathFn dos_to_nt;
  AiwnRtlFreeUnicodeStringFn free_ustr;
} win_nt_fs;

static int win_nt_fs_init(void) {
  int st = __atomic_load_n(&win_nt_fs.state, __ATOMIC_ACQUIRE);
  if (st != 0)
    return st > 0;
  static LONG init_lock = 0;
  while (InterlockedExchange(&init_lock, 1) != 0)
    YieldProcessor();
  st = win_nt_fs.state;
  if (st == 0) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
      win_nt_fs.query_attrs = (AiwnNtQueryAttributesFileFn)(void *)GetProcAddress(
          ntdll, "NtQueryAttributesFile");
      win_nt_fs.query_full_attrs =
          (AiwnNtQueryFullAttributesFileFn)(void *)GetProcAddress(
              ntdll, "NtQueryFullAttributesFile");
      win_nt_fs.open_file =
          (AiwnNtOpenFileFn)(void *)GetProcAddress(ntdll, "NtOpenFile");
      win_nt_fs.create_file =
          (AiwnNtCreateFileFn)(void *)GetProcAddress(ntdll, "NtCreateFile");
      win_nt_fs.query_dir = (AiwnNtQueryDirectoryFileFn)(void *)GetProcAddress(
          ntdll, "NtQueryDirectoryFile");
      win_nt_fs.query_info = (AiwnNtQueryInformationFileFn)(void *)GetProcAddress(
          ntdll, "NtQueryInformationFile");
      win_nt_fs.read_file =
          (AiwnNtReadFileFn)(void *)GetProcAddress(ntdll, "NtReadFile");
      win_nt_fs.write_file =
          (AiwnNtWriteFileFn)(void *)GetProcAddress(ntdll, "NtWriteFile");
      win_nt_fs.close_handle =
          (AiwnNtCloseFn)(void *)GetProcAddress(ntdll, "NtClose");
      win_nt_fs.dos_to_nt = (AiwnRtlDosPathToNtPathFn)(void *)GetProcAddress(
          ntdll, "RtlDosPathNameToNtPathName_U_WithStatus");
      win_nt_fs.free_ustr = (AiwnRtlFreeUnicodeStringFn)(void *)GetProcAddress(
          ntdll, "RtlFreeUnicodeString");
    }
    int ok = win_nt_fs.query_attrs && win_nt_fs.query_full_attrs &&
             win_nt_fs.open_file && win_nt_fs.create_file &&
             win_nt_fs.query_dir && win_nt_fs.query_info &&
             win_nt_fs.read_file && win_nt_fs.write_file &&
             win_nt_fs.close_handle && win_nt_fs.dos_to_nt &&
             win_nt_fs.free_ustr;
    st = ok ? 1 : -1;
    __atomic_store_n(&win_nt_fs.state, st, __ATOMIC_RELEASE);
  }
  InterlockedExchange(&init_lock, 0);
  return st > 0;
}

/* Convert a UTF-8/ASCII DOS path into an NT OBJECT_ATTRIBUTES name via stack
 * UTF-16 buffer for typical paths (0 heap allocs on our side), falling back to
 * malloc only for very long paths. Caller releases nt_name via free_ustr(). */
static int win_nt_init_oa(const char *path, AIWN_UNICODE_STRING *nt_name,
                          AIWN_OBJECT_ATTRIBUTES *oa) {
  if (!path || !*path || !win_nt_fs_init())
    return 0;
  WCHAR wstack[512];
  WCHAR *wbuf = wstack;
  int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, wstack,
                              (int)(sizeof(wstack) / sizeof(wstack[0])));
  if (n <= 0) {
    int need = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (need <= 0)
      return 0;
    wbuf = (WCHAR *)malloc((size_t)need * sizeof(WCHAR));
    if (!wbuf)
      return 0;
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wbuf, need) <= 0) {
      free(wbuf);
      return 0;
    }
  }
  for (WCHAR *p = wbuf; *p; p++) {
    if (*p == L'/')
      *p = L'\\';
  }
  nt_name->Length = 0;
  nt_name->MaximumLength = 0;
  nt_name->Buffer = NULL;
  LONG st = win_nt_fs.dos_to_nt(wbuf, nt_name, NULL, NULL);
  if (wbuf != wstack)
    free(wbuf);
  if (st < 0 || !nt_name->Buffer)
    return 0;
  oa->Length = sizeof(*oa);
  oa->RootDirectory = NULL;
  oa->ObjectName = nt_name;
  oa->Attributes = AIWN_OBJ_CASE_INSENSITIVE;
  oa->SecurityDescriptor = NULL;
  oa->SecurityQualityOfService = NULL;
  return 1;
}

static int win_nt_query_basic(const char *path,
                              AIWN_FILE_BASIC_INFORMATION *out) {
  AIWN_UNICODE_STRING nt_name;
  AIWN_OBJECT_ATTRIBUTES oa;
  if (!win_nt_init_oa(path, &nt_name, &oa))
    return 0;
  LONG st = win_nt_fs.query_attrs(&oa, out);
  win_nt_fs.free_ustr(&nt_name);
  return st >= 0;
}

static int win_nt_query_full(const char *path,
                             AIWN_FILE_NETWORK_OPEN_INFORMATION *out) {
  AIWN_UNICODE_STRING nt_name;
  AIWN_OBJECT_ATTRIBUTES oa;
  if (!win_nt_init_oa(path, &nt_name, &oa))
    return 0;
  LONG st = win_nt_fs.query_full_attrs(&oa, out);
  win_nt_fs.free_ustr(&nt_name);
  return st >= 0;
}

static int win_nt_open_dir(const char *path, HANDLE *out_h) {
  AIWN_UNICODE_STRING nt_name;
  AIWN_OBJECT_ATTRIBUTES oa;
  if (!win_nt_init_oa(path, &nt_name, &oa))
    return 0;
  AIWN_IO_STATUS_BLOCK iosb;
  memset(&iosb, 0, sizeof(iosb));
  LONG st = win_nt_fs.open_file(
      out_h, AIWN_FILE_LIST_DIRECTORY | SYNCHRONIZE, &oa, &iosb,
      AIWN_FILE_SHARE_ALL,
      AIWN_FILE_DIRECTORY_FILE | AIWN_FILE_SYNCHRONOUS_IO_NONALERT);
  win_nt_fs.free_ustr(&nt_name);
  return st >= 0;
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
  if (!path)
    return 0;
  AIWN_FILE_BASIC_INFORMATION info;
  if (win_nt_fs_init())
    return win_nt_query_basic(path, &info);
  return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#elif AIWN_USE_IO_URING
  AiwnIoInfo info;
  return path && !AiwnIoStat(AT_FDCWD, path, &info);
#else
  return !access(path, F_OK);
#endif
}

static int __FIsDir(char *path) {
#ifdef _WIN64
  if (!path)
    return 0;
  AIWN_FILE_BASIC_INFORMATION info;
  if (win_nt_fs_init())
    return win_nt_query_basic(path, &info) &&
           (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  DWORD attr = GetFileAttributesA(path);
  return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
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

#ifdef _WIN64
/* Single-handle read preferring direct ntdll NtOpenFile + NtQueryInformationFile
 * + NtReadFile (skipping Win32 CreateFileA/ByHandle wrappers), with Win32
 * fallback if ntdll syscalls cannot be resolved. */
static char *win_read_file_raw(const char *fn, int64_t *sz, int null_on_fail) {
  if (sz)
    *sz = 0;
  if (!fn)
    return null_on_fail ? NULL : A_CALLOC(8, 0);
  if (win_nt_fs_init()) {
    AIWN_UNICODE_STRING nt_name;
    AIWN_OBJECT_ATTRIBUTES oa;
    if (!win_nt_init_oa(fn, &nt_name, &oa))
      return null_on_fail ? NULL : A_CALLOC(8, 0);
    AIWN_IO_STATUS_BLOCK iosb;
    memset(&iosb, 0, sizeof(iosb));
    HANDLE fh = NULL;
    LONG st = win_nt_fs.open_file(
        &fh, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb, AIWN_FILE_SHARE_ALL,
        AIWN_FILE_SYNCHRONOUS_IO_NONALERT | AIWN_FILE_NON_DIRECTORY_FILE |
            AIWN_FILE_SEQUENTIAL_ONLY);
    win_nt_fs.free_ustr(&nt_name);
    if (st < 0 || !fh)
      return null_on_fail ? NULL : A_CALLOC(8, 0);
    AIWN_FILE_STANDARD_INFORMATION std_info;
    memset(&std_info, 0, sizeof(std_info));
    st = win_nt_fs.query_info(fh, &iosb, &std_info, sizeof(std_info),
                              AIWN_FILE_STANDARD_INFO_CLASS);
    if (st < 0 || std_info.Directory || std_info.EndOfFile.QuadPart < 0 ||
        (uint64_t)std_info.EndOfFile.QuadPart > (1ULL << 32)) {
      win_nt_fs.close_handle(fh);
      return null_on_fail ? NULL : A_CALLOC(8, 0);
    }
    int64_t total = (int64_t)std_info.EndOfFile.QuadPart;
    char *ret = A_MALLOC(total + 1, NULL);
    if (!ret) {
      win_nt_fs.close_handle(fh);
      return null_on_fail ? NULL : A_CALLOC(8, 0);
    }
    int64_t got = 0;
    while (got < total) {
      int64_t rem = total - got;
      ULONG chunk = rem > 0x40000000LL ? 0x40000000UL : (ULONG)rem;
      iosb.Status = 0;
      iosb.Information = 0;
      st = win_nt_fs.read_file(fh, NULL, NULL, NULL, &iosb, ret + got, chunk,
                               NULL, NULL);
      if (st == AIWN_STATUS_PENDING) {
        WaitForSingleObject(fh, INFINITE);
        st = iosb.Status;
      }
      if (st == AIWN_STATUS_END_OF_FILE || st < 0 || iosb.Information == 0)
        break;
      got += (int64_t)iosb.Information;
    }
    win_nt_fs.close_handle(fh);
    ret[got] = 0;
    if (sz)
      *sz = got;
    return ret;
  }
  HANDLE fh = CreateFileA(
      fn, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
      NULL);
  if (fh == INVALID_HANDLE_VALUE)
    return null_on_fail ? NULL : A_CALLOC(8, 0);
  BY_HANDLE_FILE_INFORMATION bhfi;
  if (!GetFileInformationByHandle(fh, &bhfi) ||
      (bhfi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
    CloseHandle(fh);
    return null_on_fail ? NULL : A_CALLOC(8, 0);
  }
  uint64_t fsz = ((uint64_t)bhfi.nFileSizeHigh << 32) | bhfi.nFileSizeLow;
  if (fsz > (1ULL << 32)) {
    CloseHandle(fh);
    return null_on_fail ? NULL : A_CALLOC(8, 0);
  }
  int64_t total = (int64_t)fsz;
  char *ret = A_MALLOC(total + 1, NULL);
  if (!ret) {
    CloseHandle(fh);
    return null_on_fail ? NULL : A_CALLOC(8, 0);
  }
  int64_t got = 0;
  while (got < total) {
    int64_t rem = total - got;
    DWORD chunk = rem > 0x40000000LL ? 0x40000000U : (DWORD)rem;
    DWORD nread = 0;
    if (!ReadFile(fh, ret + got, chunk, &nread, NULL) || nread == 0)
      break;
    got += (int64_t)nread;
  }
  CloseHandle(fh);
  ret[got] = 0;
  if (sz)
    *sz = got;
  return ret;
}
#endif

char *FileRead(char *fn, int64_t *sz) {
#ifdef _WIN64
  return win_read_file_raw(fn, sz, 0);
#elif AIWN_USE_IO_URING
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
  size_t plen = strlen(p);
  while ((d2 = readdir(d)) != NULL) {
    if (!strcmp(".", d2->d_name) || !strcmp("..", d2->d_name))
      continue;
    size_t nlen = strlen(d2->d_name);
    if (plen + 1 + nlen >= sizeof(od))
      continue;
    memcpy(od, p, plen);
    od[plen] = '/';
    memcpy(od + plen + 1, d2->d_name, nlen + 1);
#ifdef _WIN64
    DWORD attr = GetFileAttributesA(od);
    int is_dir = (attr != INVALID_FILE_ATTRIBUTES) &&
                 (attr & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                 (attr & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
#else
    struct stat st;
    int is_dir = (lstat(od, &st) == 0) && S_ISDIR(st.st_mode);
#endif
    if (is_dir) {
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
#elif defined(_WIN64)
  AIWN_FILE_NETWORK_OPEN_INFORMATION info;
  if (fn && win_nt_fs_init() && win_nt_query_full(fn, &info)) {
    free(fn);
    uint64_t t = (uint64_t)info.LastWriteTime.QuadPart;
    return t >= AIWN_NT_EPOCH_DIFF_100NS
               ? (int64_t)((t - AIWN_NT_EPOCH_DIFF_100NS) / 10000000ULL)
               : 0;
  }
  struct stat s;
  if (!fn || stat(fn, &s))
    s.st_mtime = 0;
  free(fn);
  return s.st_mtime;
#else
  struct stat s;
  if (!fn || stat(fn, &s))
    s.st_mtime = 0;
  free(fn);
  return s.st_mtime;
#endif
}

#ifdef _WIN64

/* Batch-enumerate directory entries via NtQueryDirectoryFile using a single
 * 64 KiB buffer per scan instead of per-entry Win32 FindNextFileA round-trips. */
static int64_t win_nt_count_dir_entries(const char *fn) {
  HANDLE dh = NULL;
  if (!win_nt_open_dir(fn, &dh))
    return -1;
  enum { NT_DIR_BUF_SZ = 65536 };
  char *buf = (char *)malloc(NT_DIR_BUF_SZ);
  if (!buf) {
    win_nt_fs.close_handle(dh);
    return -1;
  }
  int64_t count = 0;
  BOOLEAN first = TRUE;
  for (;;) {
    AIWN_IO_STATUS_BLOCK iosb;
    memset(&iosb, 0, sizeof(iosb));
    LONG st = win_nt_fs.query_dir(dh, NULL, NULL, NULL, &iosb, buf,
                                  NT_DIR_BUF_SZ, AIWN_FILE_DIRECTORY_INFO_CLASS,
                                  FALSE, NULL, first);
    first = FALSE;
    if (st == AIWN_STATUS_PENDING) {
      WaitForSingleObject(dh, INFINITE);
      st = iosb.Status;
    }
    if (st == AIWN_STATUS_NO_MORE_FILES || st < 0 || iosb.Information == 0)
      break;
    size_t hdr_sz = offsetof(AIWN_FILE_DIRECTORY_INFORMATION, FileName);
    size_t off = 0;
    for (;;) {
      if (off + hdr_sz > iosb.Information)
        break;
      const AIWN_FILE_DIRECTORY_INFORMATION *e =
          (const AIWN_FILE_DIRECTORY_INFORMATION *)(buf + off);
      if (e->FileNameLength > iosb.Information - off - hdr_sz)
        break;
      count++;
      if (!e->NextEntryOffset || e->NextEntryOffset > iosb.Information - off)
        break;
      off += e->NextEntryOffset;
    }
  }
  free(buf);
  win_nt_fs.close_handle(dh);
  return count;
}

int64_t VFsFSize(char *name) {
  char *fn = __VFsFileNameAbs(name), *delim;
  int64_t s64;
  if (!fn)
    return 0;
  AIWN_FILE_NETWORK_OPEN_INFORMATION nfo;
  if (win_nt_fs_init()) {
    if (!win_nt_query_full(fn, &nfo)) {
      free(fn);
      return 0;
    }
    if (nfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      s64 = win_nt_count_dir_entries(fn);
      free(fn);
      return s64 < 0 ? 0 : s64;
    }
    free(fn);
    return (int64_t)nfo.EndOfFile.QuadPart;
  }
  WIN32_FILE_ATTRIBUTE_DATA fad;
  if (!GetFileAttributesExA(fn, GetFileExInfoStandard, &fad)) {
    free(fn);
    return 0;
  }
  if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
    WIN32_FIND_DATAA data;
    HANDLE dh;
    char buffer[strlen(fn) + 4];
    strcpy(buffer, fn);
    strcat(buffer, "/*");
    MakePathSane(buffer);
    while ((delim = strchr(buffer, '/')) != NULL)
      *delim = '\\';
    s64 = 0;
    dh = FindFirstFileA(buffer, &data);
    if (dh != INVALID_HANDLE_VALUE) {
      do
        s64++;
      while (FindNextFileA(dh, &data));
      FindClose(dh);
    }
    free(fn);
    return s64;
  }
  free(fn);
  s64 = ((int64_t)fad.nFileSizeHigh << 32) | (int64_t)fad.nFileSizeLow;
  return s64;
}

char **VFsDir(void) {
  char *fn = __VFsFileNameAbs(""), **ret = NULL, *delim;
  if (!fn)
    return A_CALLOC(8, NULL); // Just an empty array
  int64_t cap = 16, s64 = 0;
  if (win_nt_fs_init()) {
    HANDLE dh = NULL;
    if (!win_nt_open_dir(fn, &dh)) {
      free(fn);
      return A_CALLOC(8, NULL);
    }
    enum { NT_DIR_BUF_SZ = 65536 };
    char *buf = (char *)malloc(NT_DIR_BUF_SZ);
    if (!buf) {
      win_nt_fs.close_handle(dh);
      free(fn);
      return A_CALLOC(8, NULL);
    }
    ret = A_CALLOC((cap + 2) * sizeof(char *), NULL);
    BOOLEAN first = TRUE;
    int seen_dot = 0;
    const size_t hdr_sz = offsetof(AIWN_FILE_DIRECTORY_INFORMATION, FileName);
    for (;;) {
      AIWN_IO_STATUS_BLOCK iosb;
      memset(&iosb, 0, sizeof(iosb));
      LONG st = win_nt_fs.query_dir(
          dh, NULL, NULL, NULL, &iosb, buf, NT_DIR_BUF_SZ,
          AIWN_FILE_DIRECTORY_INFO_CLASS, FALSE, NULL, first);
      first = FALSE;
      if (st == AIWN_STATUS_PENDING) {
        WaitForSingleObject(dh, INFINITE);
        st = iosb.Status;
      }
      if (st == AIWN_STATUS_NO_MORE_FILES || st < 0 || iosb.Information == 0)
        break;
      size_t off = 0;
      for (;;) {
        if (off + hdr_sz > iosb.Information)
          break;
        const AIWN_FILE_DIRECTORY_INFORMATION *e =
            (const AIWN_FILE_DIRECTORY_INFORMATION *)(buf + off);
        if (e->FileNameLength > iosb.Information - off - hdr_sz)
          break;
        int wchars = (int)(e->FileNameLength / sizeof(WCHAR));
        /* CDIR_FILENAME_LEN is 38 (max 37 UTF-8 bytes + NUL). */
        if (wchars > 0 && wchars <= 37) {
          char name8[160];
          int u8len = WideCharToMultiByte(CP_UTF8, 0, e->FileName, wchars,
                                          name8, (int)(sizeof(name8) - 1), NULL,
                                          NULL);
          if (u8len > 0 && u8len <= 37) {
            name8[u8len] = '\0';
            if (strcmp(name8, ".") == 0)
              seen_dot = 1;
            if (s64 >= cap) {
              int64_t ncap = cap * 2;
              char **nret = A_CALLOC((ncap + 2) * sizeof(char *), NULL);
              memcpy(nret, ret, (size_t)s64 * sizeof(char *));
              A_FREE(ret);
              ret = nret;
              cap = ncap;
            }
            ret[s64++] = A_STRDUP(name8, NULL);
          }
        }
        if (!e->NextEntryOffset || e->NextEntryOffset > iosb.Information - off)
          break;
        off += e->NextEntryOffset;
      }
    }
    free(buf);
    win_nt_fs.close_handle(dh);
    if (!seen_dot)
      ret[s64++] = A_STRDUP(".", NULL);
    ret[s64] = NULL;
    free(fn);
    return ret;
  }
  if (!__FExists(fn) || !__FIsDir(fn)) {
    free(fn);
    return A_CALLOC(8, NULL); // Just an empty array
  }
  ret = A_CALLOC((cap + 2) * sizeof(char *), NULL);
  WIN32_FIND_DATAA data;
  HANDLE dh;
  char buffer[strlen(fn) + 4];
  strcpy(buffer, fn);
  strcat(buffer, "/*");
  MakePathSane(buffer);
  while ((delim = strchr(buffer, '/')) != NULL)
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
  int fd = AiwnIoOpen(name, O_CREAT | O_WRONLY | O_TRUNC, 0644);
  free(name);
  if (fd < 0)
    return VFsOpenFailed();
  if (len == 0) {
    close(fd);
    return 1;
  }
  ssize_t written = AiwnIoTransfer(fd, data, (size_t)len, true, AIWN_IO_FILE_CLOSE);
  return written == len;
#elif defined(_WIN64)
  if (!name || len < 0 || (len && !data)) {
    free(name);
    return 0;
  }
  if (win_nt_fs_init()) {
    AIWN_UNICODE_STRING nt_name;
    AIWN_OBJECT_ATTRIBUTES oa;
    if (!win_nt_init_oa(name, &nt_name, &oa)) {
      free(name);
      return VFsOpenFailed();
    }
    AIWN_IO_STATUS_BLOCK iosb;
    memset(&iosb, 0, sizeof(iosb));
    HANDLE fh = NULL;
    LONG st = win_nt_fs.create_file(
        &fh, FILE_WRITE_DATA | SYNCHRONIZE, &oa, &iosb, NULL,
        FILE_ATTRIBUTE_NORMAL, AIWN_FILE_SHARE_ALL, AIWN_FILE_OVERWRITE_IF,
        AIWN_FILE_SYNCHRONOUS_IO_NONALERT | AIWN_FILE_NON_DIRECTORY_FILE, NULL,
        0);
    win_nt_fs.free_ustr(&nt_name);
    free(name);
    if (st < 0 || !fh)
      return VFsOpenFailed();
    int64_t written = 0;
    while (written < len) {
      int64_t rem = len - written;
      ULONG chunk = rem > 0x40000000LL ? 0x40000000UL : (ULONG)rem;
      iosb.Status = 0;
      iosb.Information = 0;
      st = win_nt_fs.write_file(fh, NULL, NULL, NULL, &iosb, data + written,
                                chunk, NULL, NULL);
      if (st == AIWN_STATUS_PENDING) {
        WaitForSingleObject(fh, INFINITE);
        st = iosb.Status;
      }
      if (st < 0 || iosb.Information == 0)
        break;
      written += (int64_t)iosb.Information;
    }
    win_nt_fs.close_handle(fh);
    return written == len;
  }
  int fd = open(name, O_BINARY | O_CREAT | O_WRONLY | O_TRUNC, 0644);
  free(name);
  if (-1 == fd)
    return VFsOpenFailed();
  int64_t written = 0;
  while (written < len) {
    int64_t rem = len - written;
    unsigned int chunk = rem > 0x40000000LL ? 0x40000000U : (unsigned int)rem;
    int r = write(fd, data + written, chunk);
    if (r <= 0)
      break;
    written += r;
  }
  close(fd);
  return written == len;
#else
  if (!name || len < 0 || (len && !data)) {
    free(name);
    return 0;
  }
  int fd = open(name, O_BINARY | O_CREAT | O_WRONLY | O_TRUNC, 0644);
  free(name);
  if (-1 == fd)
    return VFsOpenFailed();
  int64_t written = 0;
  while (written < len) {
    ssize_t r = write(fd, data + written, (size_t)(len - written));
    if (r < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (r == 0)
      break;
    written += r;
  }
  close(fd);
  return written == len;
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
#elif defined(_WIN64)
  if (!name) {
    if (len)
      *len = 0;
    return 0;
  }
  name = __VFsFileNameAbs(name);
  int64_t res = (int64_t)(uintptr_t)win_read_file_raw(name, len, 1);
  free(name);
  return res;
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
  AIWN_FILE_NETWORK_OPEN_INFORMATION info1, info2;
  if (win_nt_fs_init()) {
    uint64_t s64 = win_nt_query_full(fn, &info1)
                       ? (uint64_t)info1.LastWriteTime.QuadPart
                       : 0;
    uint64_t s64_2 = win_nt_query_full(fn2, &info2)
                         ? (uint64_t)info2.LastWriteTime.QuadPart
                         : 0;
    return s64 > s64_2;
  }
  uint64_t s64 = 0, s64_2 = 0;
  FILETIME t;
  HANDLE fh = CreateFileA(fn, GENERIC_READ, FILE_SHARE_READ, NULL,
                          OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL),
         fh2 = CreateFileA(fn2, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
  if (fh != INVALID_HANDLE_VALUE) {
    if (GetFileTime(fh, NULL, NULL, &t))
      s64 = (uint64_t)t.dwLowDateTime | ((uint64_t)t.dwHighDateTime << 32);
    CloseHandle(fh);
  }
  if (fh2 != INVALID_HANDLE_VALUE) {
    if (GetFileTime(fh2, NULL, NULL, &t))
      s64_2 = (uint64_t)t.dwLowDateTime | ((uint64_t)t.dwHighDateTime << 32);
    CloseHandle(fh2);
  }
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
      sprintf(buffer, "%s_BAKCUP.%lld", to, (long long)_try);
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
