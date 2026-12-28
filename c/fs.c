#include "aiwn_arch.h"
#include "aiwn_dsl.h"
#include "aiwn.h"
#if !AIWN_ARCH_WASM
#  include <SDL.h>
#else
#  include <SDL2/SDL.h>
#endif
#include "aiwn_fs.h"
#include "aiwn_mem.h"
#if AIWN_ARCH_E2K
#  include "e2k_runtime.h"
#endif
#if !AIWN_ARCH_WASM && !defined(AIWN_VFS_STANDALONE_TEST)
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

/* ============================================================================
 * 1. Platform headers, async I/O includes & OS shims
 * ============================================================================ */
#if AIWN_USE_IO_URING
#  include "platform/fs_async.inc"
#endif

#if AIWN_ARCH_WASM
#  include <emscripten.h>
EM_ASYNC_JS(void, fs_wasm_ensure_lazy_file, (const char *path), {
  if (typeof Module === "undefined" || !Module.aiwnEnsureLazyFile)
    return;
  const parts = UTF8ToString(Number(path)).split("/").filter(function(s) {
    return s.length > 0 && s !== ".";
  });
  const p = "/" + parts.join("/");
  if (!Module.aiwnLazyFiles || !Module.aiwnLazyFiles.has(p))
    return;
  await Module.aiwnEnsureLazyFile(p);
});
#else
static inline void fs_wasm_ensure_lazy_file(const char *path) { (void)path; }
#endif

#ifndef _WIN64
#  ifndef O_BINARY
#    define O_BINARY 0
#  endif
#  if !AIWN_USE_IO_URING
static inline int fs_is_non_symlink_dir(const char *path) {
  struct stat st;
  return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
}
#  endif
#else
#  include <windows.h>
#  include <direct.h>
#  include <io.h>
#  include <libloaderapi.h>
#  include <processthreadsapi.h>
#  include <synchapi.h>
#  include "platform/fs_async.inc"
#  define open(a...)  _open(a)
#  define close(a...) _close(a)
#  define write(a...) _write(a)
#  define mkdir(a, b) _mkdir(a)
#  define lseek(a...) _lseeki64(a)

static inline int fs_is_non_symlink_dir(const char *path) {
  DWORD attr = GetFileAttributesA(path);
  return attr != INVALID_FILE_ATTRIBUTES &&
         (attr & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
         (attr & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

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

/* ============================================================================
 * 2. Native NT file/directory APIs (Win64, resolved once from ntdll.dll)
 * ============================================================================
 * Bypass Win32 FindFirstFile/CreateFile/GetFileAttributesEx thunking, repeated
 * DOS->NT conversions, and small FindNextFile buffers during -db bootstrap.
 * Private AIWN_* structs avoid version-specific <winternl.h> collisions. */
#  define AIWN_OBJ_CASE_INSENSITIVE         0x00000040UL
#  define AIWN_FILE_DIRECTORY_FILE          0x00000001UL
#  define AIWN_FILE_SEQUENTIAL_ONLY         0x00000004UL
#  define AIWN_FILE_SYNCHRONOUS_IO_NONALERT 0x00000020UL
#  define AIWN_FILE_NON_DIRECTORY_FILE      0x00000040UL
#  define AIWN_FILE_OPEN                    0x00000001UL
#  define AIWN_FILE_OPEN_IF                 0x00000003UL
#  define AIWN_FILE_OVERWRITE_IF            0x00000005UL
#  define AIWN_FILE_LIST_DIRECTORY          0x00000001UL
#  define AIWN_FILE_SHARE_ALL                                                  \
    (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
#  define AIWN_STATUS_PENDING               ((LONG)0x00000103L)
#  define AIWN_STATUS_NO_MORE_FILES         ((LONG)0x80000006L)
#  define AIWN_STATUS_END_OF_FILE           ((LONG)0xC0000011L)
#  define AIWN_FILE_DIRECTORY_INFO_CLASS    1UL
#  define AIWN_FILE_STANDARD_INFO_CLASS     5UL
#  define AIWN_NT_EPOCH_DIFF_100NS          116444736000000000ULL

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
  P(st != 0, st > 0);
  static LONG init_lock = 0;
  while (InterlockedExchange(&init_lock, 1) != 0)
    YieldProcessor();
  st = win_nt_fs.state;
  if (st == 0) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    int ok = 0;
    if (ntdll) {
#  define LOAD_NT(field, type, name)                                           \
    ((win_nt_fs.field = (type)(void *)GetProcAddress(ntdll, (name))) != NULL)
      ok = LOAD_NT(query_attrs, AiwnNtQueryAttributesFileFn, "NtQueryAttributesFile") &
           LOAD_NT(query_full_attrs, AiwnNtQueryFullAttributesFileFn, "NtQueryFullAttributesFile") &
           LOAD_NT(open_file, AiwnNtOpenFileFn, "NtOpenFile") &
           LOAD_NT(create_file, AiwnNtCreateFileFn, "NtCreateFile") &
           LOAD_NT(query_dir, AiwnNtQueryDirectoryFileFn, "NtQueryDirectoryFile") &
           LOAD_NT(query_info, AiwnNtQueryInformationFileFn, "NtQueryInformationFile") &
           LOAD_NT(read_file, AiwnNtReadFileFn, "NtReadFile") &
           LOAD_NT(write_file, AiwnNtWriteFileFn, "NtWriteFile") &
           LOAD_NT(close_handle, AiwnNtCloseFn, "NtClose") &
           LOAD_NT(dos_to_nt, AiwnRtlDosPathToNtPathFn, "RtlDosPathNameToNtPathName_U_WithStatus") &
           LOAD_NT(free_ustr, AiwnRtlFreeUnicodeStringFn, "RtlFreeUnicodeString");
#  undef LOAD_NT
    }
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
  P(!path || !*path || !win_nt_fs_init(), 0);
  WCHAR wstack[512];
  AIWN_AUTO_FREE WCHAR *wheap = NULL;
  WCHAR *wbuf = wstack;
  int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, wstack,
                              (int)ARRAY_LEN(wstack));
  if (n <= 0) {
    int need = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    P(need <= 0, 0);
    wheap = (WCHAR *)malloc((size_t)need * sizeof(WCHAR));
    P(!wheap, 0);
    P(MultiByteToWideChar(CP_UTF8, 0, path, -1, wheap, need) <= 0, 0);
    wbuf = wheap;
  }
  for (WCHAR *p = wbuf; *p; p++) {
    if (*p == L'/')
      *p = L'\\';
  }
  ZERO_OBJ(*nt_name);
  LONG st = win_nt_fs.dos_to_nt(wbuf, nt_name, NULL, NULL);
  P(st < 0 || !nt_name->Buffer, 0);
  *oa = (AIWN_OBJECT_ATTRIBUTES){
      .Length = sizeof(*oa),
      .ObjectName = nt_name,
      .Attributes = AIWN_OBJ_CASE_INSENSITIVE,
  };
  return 1;
}

static int win_nt_query_basic(const char *path,
                              AIWN_FILE_BASIC_INFORMATION *out) {
  AIWN_UNICODE_STRING nt_name;
  AIWN_OBJECT_ATTRIBUTES oa;
  P(!win_nt_init_oa(path, &nt_name, &oa), 0);
  LONG st = win_nt_fs.query_attrs(&oa, out);
  win_nt_fs.free_ustr(&nt_name);
  return st >= 0;
}

static int win_nt_query_full(const char *path,
                             AIWN_FILE_NETWORK_OPEN_INFORMATION *out) {
  AIWN_UNICODE_STRING nt_name;
  AIWN_OBJECT_ATTRIBUTES oa;
  P(!win_nt_init_oa(path, &nt_name, &oa), 0);
  LONG st = win_nt_fs.query_full_attrs(&oa, out);
  win_nt_fs.free_ustr(&nt_name);
  return st >= 0;
}

static int win_nt_open_dir(const char *path, HANDLE *out_h) {
  AIWN_UNICODE_STRING nt_name;
  AIWN_OBJECT_ATTRIBUTES oa;
  P(!win_nt_init_oa(path, &nt_name, &oa), 0);
  AIWN_IO_STATUS_BLOCK iosb = {0};
  LONG st = win_nt_fs.open_file(
      out_h, AIWN_FILE_LIST_DIRECTORY | SYNCHRONIZE, &oa, &iosb,
      AIWN_FILE_SHARE_ALL,
      AIWN_FILE_DIRECTORY_FILE | AIWN_FILE_SYNCHRONOUS_IO_NONALERT);
  win_nt_fs.free_ustr(&nt_name);
  return st >= 0;
}

static int64_t win_nt_filetime_to_unix(LARGE_INTEGER ft) {
  uint64_t t = (uint64_t)ft.QuadPart;
  return t >= AIWN_NT_EPOCH_DIFF_100NS
             ? (int64_t)((t - AIWN_NT_EPOCH_DIFF_100NS) / 10000000ULL)
             : 0;
}

static int64_t win32_filetime_to_unix(FILETIME ft) {
  LARGE_INTEGER li = {.LowPart = ft.dwLowDateTime,
                      .HighPart = (LONG)ft.dwHighDateTime};
  return win_nt_filetime_to_unix(li);
}

static int64_t win32_query_mtime(const char *fn) {
  WIN32_FILE_ATTRIBUTE_DATA fad;
  if (GetFileAttributesExA(fn, GetFileExInfoStandard, &fad))
    return win32_filetime_to_unix(fad.ftLastWriteTime);
  struct stat s;
  P(!stat(fn, &s), s.st_mtime);
  return 0;
}

static int win_nt_is_dot_or_dotdot(const WCHAR *name, int wchars) {
  return (wchars == 1 && name[0] == L'.') ||
         (wchars == 2 && name[0] == L'.' && name[1] == L'.');
}

static int win32_is_dot_or_dotdot(const char *name) {
  return name[0] == '.' &&
         (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'));
}

static inline int64_t win_nt_wait_iosb(HANDLE fh, LONG st,
                                       const AIWN_IO_STATUS_BLOCK *iosb) {
  if (st == AIWN_STATUS_PENDING) {
    WaitForSingleObject(fh, INFINITE);
    st = iosb->Status;
  }
  return st;
}
#endif

/* ============================================================================
 * 3. Mount table & bounded stpcpy-style path builder
 * ============================================================================ */
static char mount_points['z' - 'a' + 1][0x200];
_Thread_local char thrd_pwd[0x200];
_Thread_local char thrd_drv;

/* Bounded stpcpy-style cursor helpers: advance within [p, end), always
 * NUL-terminate when p < end, and return end on overflow so callers can check
 * `p == end` once at the end of a chain with zero printf format-parsing
 * overhead and zero risk of buffer overrun. */
static char *aiwn_stpcpy(char *p, char *end, const char *s) {
  P(!s || p >= end, p);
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

static char *aiwn_stpcpy_ch(char *p, char *end, char ch) {
  P(p >= end, p);
  if (p + 1 >= end) {
    end[-1] = '\0';
    return end;
  }
  *p++ = ch;
  *p = '\0';
  return p;
}

/* Assemble `<mount><pwd>[/<name>]` directly into caller storage so synchronous
 * VFS operations avoid per-call heap allocations and printf parsing. */
static int vfs_build_abs_path(char *buf, size_t cap, const char *name) {
  P(!buf || cap == 0, 0);
  int di = toupper((unsigned char)thrd_drv) - 'A';
  if (di < 0 || di > 'z' - 'a')
    di = 0;
  char *end = buf + cap;
  char *p = aiwn_stpcpy(buf, end, mount_points[di]);
  p = aiwn_stpcpy(p, end, thrd_pwd);
  if (name) {
    p = aiwn_stpcpy_ch(p, end, '/');
    p = aiwn_stpcpy(p, end, name);
  }
  return p != end; // path does not fit; never overflow caller buffer
}

/* ============================================================================
 * 4. Stat / existence / read / write primitives
 * ============================================================================ */
static int __FExists(const char *path) {
#ifdef _WIN64
  P(!path, 0);
  AIWN_FILE_BASIC_INFORMATION info;
  P(win_nt_fs_init(), win_nt_query_basic(path, &info));
  return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#elif AIWN_USE_IO_URING
  AiwnIoInfo info;
  return path && !AiwnIoStat(AT_FDCWD, path, &info);
#else
  return !access(path, F_OK);
#endif
}

static int __FIsDir(const char *path) {
#ifdef _WIN64
  P(!path, 0);
  AIWN_FILE_BASIC_INFORMATION info;
  if (win_nt_fs_init())
    return win_nt_query_basic(path, &info) &&
           (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  DWORD attr = GetFileAttributesA(path);
  return attr != INVALID_FILE_ATTRIBUTES &&
         (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
#elif AIWN_USE_IO_URING
  AiwnIoInfo info;
  return path && !AiwnIoStat(AT_FDCWD, path, &info) && S_ISDIR(info.mode);
#else
  struct stat s;
  P(stat(path, &s), 0);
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
  P(!fn, null_on_fail ? NULL : A_CALLOC(8, 0));
  if (win_nt_fs_init()) {
    AIWN_UNICODE_STRING nt_name;
    AIWN_OBJECT_ATTRIBUTES oa;
    P(!win_nt_init_oa(fn, &nt_name, &oa), null_on_fail ? NULL : A_CALLOC(8, 0));
    AIWN_IO_STATUS_BLOCK iosb = {0};
    HANDLE fh = NULL;
    LONG st = win_nt_fs.open_file(
        &fh, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb, AIWN_FILE_SHARE_ALL,
        AIWN_FILE_SYNCHRONOUS_IO_NONALERT | AIWN_FILE_NON_DIRECTORY_FILE |
            AIWN_FILE_SEQUENTIAL_ONLY);
    win_nt_fs.free_ustr(&nt_name);
    P(st < 0 || !fh, null_on_fail ? NULL : A_CALLOC(8, 0));
    AIWN_FILE_STANDARD_INFORMATION std_info = {0};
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
    int64_t got = win_ioring_read_all(fh, ret, total);
    if (got < 0) {
      got = 0;
      while (got < total) {
        ULONG chunk = (ULONG)AIWN_MIN(total - got, (int64_t)0x40000000LL);
        iosb = (AIWN_IO_STATUS_BLOCK){0};
        st = win_nt_fs.read_file(fh, NULL, NULL, NULL, &iosb, ret + got, chunk,
                                 NULL, NULL);
        st = (LONG)win_nt_wait_iosb(fh, st, &iosb);
        if (st == AIWN_STATUS_END_OF_FILE || st < 0 || iosb.Information == 0)
          break;
        got += (int64_t)iosb.Information;
      }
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
  P(fh == INVALID_HANDLE_VALUE, null_on_fail ? NULL : A_CALLOC(8, 0));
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
    DWORD chunk = (DWORD)AIWN_MIN(total - got, (int64_t)0x40000000LL);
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

/* ============================================================================
 * 5. VFS state, directory enumeration & metadata
 * ============================================================================ */
void VFsThrdInit(void) {
  aiwn_stpcpy(thrd_pwd, thrd_pwd + sizeof thrd_pwd, "/");
  thrd_drv = 'T';
}

void VFsSetDrv(char d) {
  PV(!isalpha((unsigned char)d));
  thrd_drv = toupper((unsigned char)d);
}

int VFsDriveMounted(char d) {
  int idx = toupper((unsigned char)d) - 'A';
  return idx >= 0 && idx < 26 && mount_points[idx][0] != 0;
}

#if !AIWN_USE_IO_URING
static bool VFsCd(char *to, bool make) {
  char path[0x200];
  P(!vfs_build_abs_path(path, sizeof path, to), false);
  P(__FExists(path) && __FIsDir(path), true);
  if (make) {
    mkdir(path, 0700);
    return true;
  }
  return false;
}

static void DelDir(char *p) {
  DIR *d = opendir(p);
  PV(!d);
  struct dirent *d2;
  char od[0x200];
  char *od_end = od + sizeof od;
  char *entry_dst = aiwn_stpcpy_ch(aiwn_stpcpy(od, od_end, p), od_end, '/');
  if (entry_dst == od_end) {
    closedir(d);
    return;
  }
  while ((d2 = readdir(d)) != NULL) {
    if (!strcmp(".", d2->d_name) || !strcmp("..", d2->d_name))
      continue;
    if (aiwn_stpcpy(entry_dst, od_end, d2->d_name) == od_end)
      continue;
    if (fs_is_non_symlink_dir(od))
      DelDir(od);
    else
      remove(od);
  }
  closedir(d);
  rmdir(p);
}
#endif

int VFsFOpen(char *f, bool b) {
  char path[0x200];
  P(!vfs_build_abs_path(path, sizeof path, f), -1);
  fs_wasm_ensure_lazy_file(path);
#if AIWN_USE_IO_URING
  return AiwnIoOpen(path, b ? O_RDWR | O_CREAT : O_RDONLY, b ? 0666 : 0);
#else
  return open(path, O_BINARY | (b ? O_RDWR | O_CREAT : O_RDONLY), 0666);
#endif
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
  P(!leaf || !*leaf || !strcmp(leaf, ".") || !strcmp(leaf, ".."), 0);
  char path[0x200];
  return vfs_build_abs_path(path, sizeof path, p) &&
         !AiwnIoRemoveAt(AT_FDCWD, path);
#else
  char path[0x200];
  P(!vfs_build_abs_path(path, sizeof path, p) || !__FExists(path), 0);
  if (__FIsDir(path))
    DelDir(path);
  else
    remove(path);
  return !__FExists(path);
#endif
}

int64_t VFsUnixTime(char *name) {
  char fn[0x200];
  P(!vfs_build_abs_path(fn, sizeof fn, name), 0);
#if AIWN_USE_IO_URING
  AiwnIoInfo info;
  return !AiwnIoStat(AT_FDCWD, fn, &info) ? info.mtime : 0;
#elif defined(_WIN64)
  AIWN_FILE_NETWORK_OPEN_INFORMATION info;
  if (win_nt_fs_init() && win_nt_query_full(fn, &info))
    return win_nt_filetime_to_unix(info.LastWriteTime);
  return win32_query_mtime(fn);
#else
  struct stat s;
  P(stat(fn, &s), 0);
  return s.st_mtime;
#endif
}

#ifdef _WIN64
/* Batch-enumerate directory entries via NtQueryDirectoryFile using a single
 * 64 KiB buffer per scan instead of per-entry Win32 FindNextFileA round-trips. */
static int64_t win_nt_count_dir_entries(const char *fn) {
  HANDLE dh = NULL;
  P(!win_nt_open_dir(fn, &dh), -1);
  enum { NT_DIR_BUF_SZ = 65536 };
  AIWN_AUTO_FREE char *buf = (char *)malloc(NT_DIR_BUF_SZ);
  if (!buf) {
    win_nt_fs.close_handle(dh);
    return -1;
  }
  int64_t count = 0;
  BOOLEAN first = TRUE;
  const size_t hdr_sz = offsetof(AIWN_FILE_DIRECTORY_INFORMATION, FileName);
  for (;;) {
    AIWN_IO_STATUS_BLOCK iosb = {0};
    LONG st = win_nt_fs.query_dir(dh, NULL, NULL, NULL, &iosb, buf,
                                  NT_DIR_BUF_SZ, AIWN_FILE_DIRECTORY_INFO_CLASS,
                                  FALSE, NULL, first);
    first = FALSE;
    st = (LONG)win_nt_wait_iosb(dh, st, &iosb);
    if (st == AIWN_STATUS_NO_MORE_FILES || st < 0 || iosb.Information == 0)
      break;
    for (size_t off = 0; off + hdr_sz <= iosb.Information;) {
      const AIWN_FILE_DIRECTORY_INFORMATION *e =
          (const AIWN_FILE_DIRECTORY_INFORMATION *)(buf + off);
      if (e->FileNameLength > iosb.Information - off - hdr_sz)
        break;
      int wchars = (int)(e->FileNameLength / sizeof(WCHAR));
      /* Skip "." and ".." so Windows directory size matches POSIX VFsDirSize. */
      if (!win_nt_is_dot_or_dotdot(e->FileName, wchars))
        count++;
      if (!e->NextEntryOffset || e->NextEntryOffset > iosb.Information - off)
        break;
      off += e->NextEntryOffset;
    }
  }
  win_nt_fs.close_handle(dh);
  return count;
}

static int win32_prep_glob(char *dst, size_t cap, const char *fn) {
  char *end = dst + cap;
  char *p = aiwn_stpcpy(dst, end, fn);
  p = aiwn_stpcpy(p, end, "/*");
  P(p == end, 0);
  MakePathSane(dst);
  for (char *delim = strchr(dst, '/'); delim; delim = strchr(delim, '/'))
    *delim = '\\';
  return 1;
}

static int64_t win32_count_dir_entries(const char *fn) {
  char buffer[0x200 + 4];
  P(!win32_prep_glob(buffer, sizeof buffer, fn), 0);
  WIN32_FIND_DATAA data;
  int64_t count = 0;
  HANDLE dh = FindFirstFileA(buffer, &data);
  if (dh != INVALID_HANDLE_VALUE) {
    do {
      if (!win32_is_dot_or_dotdot(data.cFileName))
        count++;
    } while (FindNextFileA(dh, &data));
    FindClose(dh);
  }
  return count;
}

static int64_t win_dir_child_count(const char *dir, const char *name,
                                   int use_nt) {
  char sub[0x400];
  char *send = sub + sizeof sub;
  char *sp = aiwn_stpcpy(sub, send, dir);
  sp = aiwn_stpcpy_ch(sp, send, '/');
  sp = aiwn_stpcpy(sp, send, name);
  P(sp == send, 0);
  if (use_nt) {
    int64_t cnt = win_nt_count_dir_entries(sub);
    return cnt < 0 ? 0 : cnt;
  }
  return win32_count_dir_entries(sub);
}

static int win_dir_push(char ***ret_p, int64_t **mbuf_p, int64_t *cap_p,
                        int64_t *s64_p, size_t stride, const char *name8,
                        int64_t size, int64_t mtime, int64_t is_dir,
                        int with_meta) {
  int64_t s64 = *s64_p;
  if (s64 >= *cap_p) {
    int64_t ncap = (*cap_p) * 2;
    char **nret = A_CALLOC((size_t)(ncap + 2) * stride, NULL);
    P(!nret, 0);
    memcpy(nret, *ret_p, (size_t)s64 * sizeof(char *));
    A_FREE(*ret_p);
    *ret_p = nret;
    if (with_meta) {
      int64_t *nmbuf = (int64_t *)realloc(
          *mbuf_p, (size_t)(ncap + 2) * 3 * sizeof(int64_t));
      P(!nmbuf, 0);
      *mbuf_p = nmbuf;
    }
    *cap_p = ncap;
  }
  (*ret_p)[s64] = A_STRDUP(name8, NULL);
  if (with_meta) {
    (*mbuf_p)[3 * s64 + 0] = size;
    (*mbuf_p)[3 * s64 + 1] = mtime;
    (*mbuf_p)[3 * s64 + 2] = is_dir;
  }
  *s64_p = s64 + 1;
  return 1;
}

static char **win_dir_cleanup_fail(char **ret, int64_t s64, int64_t *m_buf) {
  if (ret) {
    DO(s64, A_FREE(ret[i]));
    A_FREE(ret);
  }
  free(m_buf);
  return A_CALLOC(8, NULL);
}

static char **win_dir_finish(char **ret, int64_t *m_buf, int64_t cap, int64_t s64,
                             size_t stride, const char *fn, int64_t dot_idx,
                             int64_t children, int64_t **meta, int use_nt) {
  if (dot_idx >= 0) {
    if (meta)
      m_buf[3 * dot_idx] = children;
  } else {
    int64_t root_mtime = 0;
    if (meta) {
      if (use_nt) {
        AIWN_FILE_NETWORK_OPEN_INFORMATION nfo;
        if (win_nt_query_full(fn, &nfo))
          root_mtime = win_nt_filetime_to_unix(nfo.LastWriteTime);
      } else {
        root_mtime = win32_query_mtime(fn);
      }
    }
    if (!win_dir_push(&ret, &m_buf, &cap, &s64, stride, ".", children,
                      root_mtime, 1, meta != NULL))
      return win_dir_cleanup_fail(ret, s64, m_buf);
  }
  ret[s64] = NULL;
  if (meta) {
    int64_t *dst_meta = (int64_t *)(ret + s64 + 1);
    memcpy(dst_meta, m_buf, (size_t)s64 * 3 * sizeof(int64_t));
    free(m_buf);
    *meta = dst_meta;
  }
  return ret;
}

int64_t VFsFileInfo(char *name, int64_t meta[3]) {
  P(!name || !meta, 0);
  char fn[0x200];
  P(!vfs_build_abs_path(fn, sizeof fn, name), 0);
  if (win_nt_fs_init()) {
    AIWN_FILE_NETWORK_OPEN_INFORMATION nfo;
    P(!win_nt_query_full(fn, &nfo), 0);
    int64_t is_dir = (nfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    meta[2] = is_dir;
    if (is_dir) {
      int64_t cnt = win_nt_count_dir_entries(fn);
      meta[0] = cnt < 0 ? 0 : cnt;
    } else {
      meta[0] = (int64_t)nfo.EndOfFile.QuadPart;
    }
    meta[1] = win_nt_filetime_to_unix(nfo.LastWriteTime);
    return 1;
  }
  WIN32_FILE_ATTRIBUTE_DATA fad;
  P(!GetFileAttributesExA(fn, GetFileExInfoStandard, &fad), 0);
  int64_t is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  meta[2] = is_dir;
  meta[0] = is_dir
                ? win32_count_dir_entries(fn)
                : (((int64_t)fad.nFileSizeHigh << 32) |
                   (int64_t)fad.nFileSizeLow);
  meta[1] = win32_filetime_to_unix(fad.ftLastWriteTime);
  return 1;
}

int64_t VFsFSize(char *name) {
  int64_t meta[3];
  return VFsFileInfo(name, meta) ? meta[0] : 0;
}

/* Enumerate directory names and, when meta != NULL, pack [size, mtime, is_dir]
 * triples directly after the NULL-terminated pointer array in the same heap
 * block. Reading size/mtime/attrs straight from FILE_DIRECTORY_INFORMATION
 * eliminates 5 per-entry NT path syscalls during VirtFilesFind. */
char **VFsDirInfo(int64_t **meta) {
  if (meta)
    *meta = NULL;
  char fn[0x200], **ret = NULL;
  P(!vfs_build_abs_path(fn, sizeof fn, ""), A_CALLOC(8, NULL));
  const size_t stride = sizeof(char *) + (meta ? 3 * sizeof(int64_t) : 0);
  int64_t cap = 16, s64 = 0;
  int64_t *m_buf =
      meta ? (int64_t *)malloc((size_t)(cap + 2) * 3 * sizeof(int64_t)) : NULL;
  P(meta && !m_buf, A_CALLOC(8, NULL));
  if (win_nt_fs_init()) {
    HANDLE dh = NULL;
    if (!win_nt_open_dir(fn, &dh)) {
      free(m_buf);
      return A_CALLOC(8, NULL);
    }
    enum { NT_DIR_BUF_SZ = 65536 };
    AIWN_AUTO_FREE char *buf = (char *)malloc(NT_DIR_BUF_SZ);
    ret = buf ? A_CALLOC((size_t)(cap + 2) * stride, NULL) : NULL;
    if (!ret) {
      free(m_buf);
      win_nt_fs.close_handle(dh);
      return A_CALLOC(8, NULL);
    }
    BOOLEAN first = TRUE;
    int64_t dot_idx = -1, children = 0;
    const size_t hdr_sz = offsetof(AIWN_FILE_DIRECTORY_INFORMATION, FileName);
    for (;;) {
      AIWN_IO_STATUS_BLOCK iosb = {0};
      LONG st = win_nt_fs.query_dir(
          dh, NULL, NULL, NULL, &iosb, buf, NT_DIR_BUF_SZ,
          AIWN_FILE_DIRECTORY_INFO_CLASS, FALSE, NULL, first);
      first = FALSE;
      st = (LONG)win_nt_wait_iosb(dh, st, &iosb);
      if (st == AIWN_STATUS_NO_MORE_FILES || st < 0 || iosb.Information == 0)
        break;
      for (size_t off = 0; off + hdr_sz <= iosb.Information;) {
        const AIWN_FILE_DIRECTORY_INFORMATION *e =
            (const AIWN_FILE_DIRECTORY_INFORMATION *)(buf + off);
        if (e->FileNameLength > iosb.Information - off - hdr_sz)
          break;
        int wchars = (int)(e->FileNameLength / sizeof(WCHAR));
        if (!win_nt_is_dot_or_dotdot(e->FileName, wchars))
          children++;
        /* CDIR_FILENAME_LEN is 38 (max 37 UTF-8 bytes + NUL). */
        if (AIWN_BETWEEN(wchars, 1, 37)) {
          char name8[160];
          int u8len = WideCharToMultiByte(CP_UTF8, 0, e->FileName, wchars,
                                          name8, (int)(sizeof(name8) - 1), NULL,
                                          NULL);
          if (AIWN_BETWEEN(u8len, 1, 37)) {
            name8[u8len] = '\0';
            int is_dot = (strcmp(name8, ".") == 0);
            if (is_dot)
              dot_idx = s64;
            int64_t is_dir =
                (e->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            int64_t mtime =
                meta ? win_nt_filetime_to_unix(e->LastWriteTime) : 0;
            int64_t size = 0;
            if (meta) {
              if (!is_dir)
                size = (int64_t)e->EndOfFile.QuadPart;
              else if (!is_dot)
                size = win_dir_child_count(fn, name8, 1);
            }
            if (!win_dir_push(&ret, &m_buf, &cap, &s64, stride, name8, size,
                              mtime, is_dir, meta != NULL)) {
              win_nt_fs.close_handle(dh);
              return win_dir_cleanup_fail(ret, s64, m_buf);
            }
          }
        }
        if (!e->NextEntryOffset || e->NextEntryOffset > iosb.Information - off)
          break;
        off += e->NextEntryOffset;
      }
    }
    win_nt_fs.close_handle(dh);
    return win_dir_finish(ret, m_buf, cap, s64, stride, fn, dot_idx, children,
                          meta, 1);
  }
  char buffer[sizeof fn + 4];
  if (!__FExists(fn) || !__FIsDir(fn) ||
      !win32_prep_glob(buffer, sizeof buffer, fn)) {
    free(m_buf);
    return A_CALLOC(8, NULL); // Just an empty array
  }
  ret = A_CALLOC((size_t)(cap + 2) * stride, NULL);
  if (!ret) {
    free(m_buf);
    return A_CALLOC(8, NULL);
  }
  WIN32_FIND_DATAA data;
  int64_t dot_idx = -1, children = 0;
  HANDLE dh = FindFirstFileA(buffer, &data);
  if (dh != INVALID_HANDLE_VALUE) {
    do {
      if (!win32_is_dot_or_dotdot(data.cFileName))
        children++;
      // CDIR_FILENAME_LEN  is 38(includes nul terminator)
      if (strlen(data.cFileName) <= 37) {
        int is_dot = (strcmp(data.cFileName, ".") == 0);
        if (is_dot)
          dot_idx = s64;
        int64_t is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        int64_t mtime =
            meta ? win32_filetime_to_unix(data.ftLastWriteTime) : 0;
        int64_t size = 0;
        if (meta) {
          if (!is_dir)
            size = ((int64_t)data.nFileSizeHigh << 32) |
                   (int64_t)data.nFileSizeLow;
          else if (!is_dot)
            size = win_dir_child_count(fn, data.cFileName, 0);
        }
        if (!win_dir_push(&ret, &m_buf, &cap, &s64, stride, data.cFileName,
                          size, mtime, is_dir, meta != NULL)) {
          FindClose(dh);
          return win_dir_cleanup_fail(ret, s64, m_buf);
        }
      }
    } while (FindNextFileA(dh, &data));
    FindClose(dh);
  }
  return win_dir_finish(ret, m_buf, cap, s64, stride, fn, dot_idx, children,
                        meta, 0);
}

char **VFsDir(void) {
  return VFsDirInfo(NULL);
}

#else

#  if AIWN_ARCH_E2K || AIWN_USE_IO_URING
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
#  else
char **VFsDir(void) {
  const size_t stride = sizeof(char *);
#  endif
  int64_t sz = 0, cap = 16;
  char fn[0x200];
  P(!vfs_build_abs_path(fn, sizeof fn, ""), A_CALLOC(8, 0));
  char *end_fn = fn + strlen(fn);
  while (end_fn > fn && *--end_fn == '/')
    *end_fn = 0;
  DIR *dir = opendir(fn);
  P(!dir, A_CALLOC(8, 0));
  struct dirent *ent;
  char **ret = A_MALLOC((cap + 1) * stride, NULL);
  while ((ent = readdir(dir)) != NULL) {
#  if AIWN_ARCH_E2K || AIWN_USE_IO_URING
    // Include long names in the directory's size, even if the guest cannot
    // represent them in a CDirEntry. No need to reopen "." to recount it.
    if (meta && strcmp(ent->d_name, ".") && strcmp(ent->d_name, ".."))
      ++children;
#  endif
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
#  if AIWN_ARCH_E2K || AIWN_USE_IO_URING
  if (meta) {
    // Metadata belongs to the returned list, not to the current directory
    // or to TLS. Recursive listings never invalidate a parent's snapshot.
    *meta = (int64_t *)(ret + sz + 1);
    VFsCollectInfo(dirfd(dir), ret, sz, *meta, children);
  }
#  endif
  closedir(dir);
  return ret;
}

static int64_t VFsDirSize(const char *path) {
  DIR *d = opendir(path);
  P(!d, 0);
  int64_t count = 0;
  struct dirent *entry;
  while ((entry = readdir(d)))
    if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
      ++count;
  closedir(d);
  return count;
}

#  if AIWN_ARCH_E2K || AIWN_USE_IO_URING
static void VFsCollectInfo(int fd, char **names, int64_t count, int64_t *meta,
                           int64_t children) {
#    if AIWN_USE_IO_URING
  // Keep the large statx array off guest stacks; one bounded allocation per
  // listing, not per file. Allocation failure degrades to scalar lookups.
  AIWN_AUTO_FREE AiwnStatBatch *batch =
      aiwn_ring.status < 0 ? NULL : malloc(sizeof(*batch));
  while (count) {
    unsigned n = (unsigned)AIWN_MIN(count, (int64_t)AIWN_RING_DEPTH);
    AiwnIoInfo info[AIWN_RING_DEPTH];
    AiwnIoStatBatch(batch, fd, names, n, info);
    DO(n, {
      if (!info[i].mode) {
        meta[0] = meta[1] = 0;
        meta[2] = -1; // Gone or inaccessible; never use its size or time.
      } else {
        meta[2] = S_ISDIR(info[i].mode);
        meta[0] = info[i].size;
        meta[1] = info[i].mtime;
        if (meta[2] && !strcmp(names[i], "."))
          meta[0] = children;
        else if (meta[2]) {
          char path[0x200];
          meta[0] = vfs_build_abs_path(path, sizeof path, names[i])
                        ? VFsDirSize(path)
                        : 0;
        }
      }
      meta += 3;
    });
    names += n;
    count -= n;
  }
#    else
  (void)fd;
  (void)children;
  DO(count, {
    if (!VFsFileInfo(names[i], meta)) {
      meta[0] = meta[1] = 0;
      meta[2] = -1;
    }
    meta += 3;
  });
#    endif
}

// VirtFileFind needs all three fields together. A single statx gives them
// one snapshot and avoids reconstructing the path for every guest query.
int64_t VFsFileInfo(char *name, int64_t meta[3]) {
  P(!name || !meta, 0);
  char path[0x200];
  P(!vfs_build_abs_path(path, sizeof path, name), 0);
#    if AIWN_USE_IO_URING
  AiwnIoInfo info;
  int ok = !AiwnIoStat(AT_FDCWD, path, &info);
  if (ok) {
    meta[2] = S_ISDIR(info.mode);
    meta[0] = meta[2] ? VFsDirSize(path) : info.size;
    meta[1] = info.mtime;
  }
#    else
  struct stat s;
  int ok = !stat(path, &s);
  if (ok) {
    meta[2] = S_ISDIR(s.st_mode);
    meta[0] = meta[2] ? VFsDirSize(path) : s.st_size;
    meta[1] = s.st_mtime;
  }
#    endif
  return ok;
}
#  endif

int64_t VFsFSize(char *name) {
#  if AIWN_USE_IO_URING
  int64_t meta[3];
  return VFsFileInfo(name, meta) ? meta[0] : -1;
#  else
  char fn[0x200];
  int64_t size = -1;
  if (vfs_build_abs_path(fn, sizeof fn, name) && __FExists(fn)) {
    fs_wasm_ensure_lazy_file(fn);
    if (__FIsDir(fn))
      size = VFsDirSize(fn);
    else {
      struct stat s;
      if (!stat(fn, &s))
        size = s.st_size;
    }
  }
  return size;
#  endif
}
#endif

/* ============================================================================
 * 6. High-level VFS read/write/mount/boot resolution
 * ============================================================================ */
static int64_t VFsOpenFailed(void) {
  uint64_t code;
  memcpy(&code, "OpenFile", sizeof(code));
#if AIWN_ARCH_E2K
  // The pending guest transfer is applied at the outer import gateway.
  // The path has been released; return straight to the gateway.
  P(AiwnE2kTryThrow(code), 0);
#endif
  throw(code);
  return 0;
}

#if !AIWN_USE_IO_URING
static bool fs_write_fd_all(const char *path, const void *data, size_t len,
                            bool trunc) {
  int fd = open(path, O_BINARY | O_CREAT | O_WRONLY | (trunc ? O_TRUNC : 0),
                0644);
  P(fd < 0, false);
  size_t written = 0;
  const char *p = (const char *)data;
  while (written < len) {
    size_t chunk = AIWN_MIN(len - written, (size_t)0x40000000ULL);
#  ifdef _WIN64
    int r = write(fd, p + written, (unsigned int)chunk);
    if (r <= 0)
      break;
#  else
    ssize_t r = write(fd, p + written, chunk);
    if (r < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (r == 0)
      break;
#  endif
    written += (size_t)r;
  }
  close(fd);
  return written == len;
}
#endif

static bool aiwn_host_write_file_impl(const char *path, const void *data,
                                      size_t len, bool trunc) {
  P(!path || (len && !data), false);
#if AIWN_USE_IO_URING
#  ifdef IORING_FEAT_CQE_SKIP
  ssize_t direct;
  if (len > 0 && len <= (1ull << 30) &&
      AiwnIoDirectEx(path, (void *)data, (unsigned)len, true, trunc, &direct)) {
    return (size_t)direct == len;
  }
#  endif
  int flags = O_CREAT | O_WRONLY | (trunc ? O_TRUNC : 0);
  int fd = AiwnIoOpen(path, flags, 0644);
  P(fd < 0, false);
  if (len == 0) {
    close(fd);
    return true;
  }
  ssize_t written =
      AiwnIoTransfer(fd, (void *)data, len, true, AIWN_IO_FILE_CLOSE);
  return written >= 0 && (size_t)written == len;
#elif defined(_WIN64)
  if (win_nt_fs_init()) {
    AIWN_UNICODE_STRING nt_name;
    AIWN_OBJECT_ATTRIBUTES oa;
    P(!win_nt_init_oa(path, &nt_name, &oa), false);
    AIWN_IO_STATUS_BLOCK iosb = {0};
    HANDLE fh = NULL;
    LARGE_INTEGER alloc_sz = {.QuadPart = (LONGLONG)len};
    ULONG disp = trunc ? AIWN_FILE_OVERWRITE_IF : AIWN_FILE_OPEN_IF;
    LONG st = win_nt_fs.create_file(
        &fh, FILE_WRITE_DATA | SYNCHRONIZE, &oa, &iosb,
        (trunc && len) ? &alloc_sz : NULL, FILE_ATTRIBUTE_NORMAL,
        AIWN_FILE_SHARE_ALL, disp,
        AIWN_FILE_SYNCHRONOUS_IO_NONALERT | AIWN_FILE_NON_DIRECTORY_FILE |
            AIWN_FILE_SEQUENTIAL_ONLY,
        NULL, 0);
    win_nt_fs.free_ustr(&nt_name);
    P(st < 0 || !fh, false);
    size_t written = 0;
    const char *p = (const char *)data;
    if (win_ioring_write_all(fh, p, len)) {
      written = len;
    } else {
      while (written < len) {
        ULONG chunk = (ULONG)AIWN_MIN(len - written, (size_t)0x40000000ULL);
        iosb = (AIWN_IO_STATUS_BLOCK){0};
        st = win_nt_fs.write_file(fh, NULL, NULL, NULL, &iosb,
                                  (void *)(p + written), chunk, NULL, NULL);
        st = (LONG)win_nt_wait_iosb(fh, st, &iosb);
        if (st < 0 || iosb.Information == 0)
          break;
        written += (size_t)iosb.Information;
      }
    }
    win_nt_fs.close_handle(fh);
    return written == len;
  }
  return fs_write_fd_all(path, data, len, trunc);
#else
  return fs_write_fd_all(path, data, len, trunc);
#endif
}

bool AiwnHostWriteFile(const char *path, const void *data, size_t len) {
  return aiwn_host_write_file_impl(path, data, len, true);
}

int64_t VFsFileWrite(char *name, char *data, int64_t len) {
  char path[0x200];
  P(!name || len < 0 || (len && !data) ||
        !vfs_build_abs_path(path, sizeof path, name),
    0);
  return aiwn_host_write_file_impl(path, data, (size_t)len, false)
             ? 1
             : VFsOpenFailed();
}

int64_t VFsIsDir(char *name) {
  char path[0x200];
  P(!vfs_build_abs_path(path, sizeof path, name), 0);
  return __FIsDir(path);
}

#if AIWN_ARCH_E2K || AIWN_USE_IO_URING || defined(_WIN64)
int64_t VFsFileReadSized(char *name, int64_t *len, int64_t hint) {
#  if AIWN_USE_IO_URING
  char path[0x200];
  const char *p =
      (name && vfs_build_abs_path(path, sizeof path, name)) ? path : NULL;
  return (int64_t)AiwnIoReadFile(p, len, true, hint);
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
  char path[0x200];
  if (!name || !vfs_build_abs_path(path, sizeof path, name)) {
    if (len)
      *len = 0;
    return 0;
  }
  return (int64_t)(uintptr_t)win_read_file_raw(path, len, 1);
#else
  char path[0x200];
  if (!name || !vfs_build_abs_path(path, sizeof path, name) ||
      !__FExists(path) || __FIsDir(path)) {
    if (len)
      *len = 0;
    return 0;
  }
  fs_wasm_ensure_lazy_file(path);
  return (int64_t)FileRead(path, len);
#endif
}

int VFsFileExists(char *path) {
  char full[0x200];
  P(!path || !vfs_build_abs_path(full, sizeof full, path), 0);
  return __FExists(full);
}

int VFsMountDrive(char let, char *path) {
  int idx = toupper((unsigned char)let) - 'A';
  P(idx < 0 || idx > 'z' - 'a', 0);
  char *dst = mount_points[idx];
  char *end = dst + sizeof mount_points[idx];
  char *p = aiwn_stpcpy(dst, end, path);
  p = aiwn_stpcpy_ch(p, end, '/');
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
  P(off == -1, -1 != lseek(f, 0, SEEK_END));
  return -1 != lseek(f, off, SEEK_SET);
}

int64_t VFsTrunc(char *fn, int64_t sz) {
  char path[0x200];
  P(!vfs_build_abs_path(path, sizeof path, fn), 0);
  return truncate(path, sz) != -1;
}

void VFsSetPwd(char *pwd) {
  if (!pwd)
    pwd = "/";
  aiwn_stpcpy(thrd_pwd, thrd_pwd + sizeof thrd_pwd, pwd);
}

int64_t VFsDirMk(char *f) {
#if AIWN_USE_IO_URING
  char path[0x200];
  return vfs_build_abs_path(path, sizeof path, f) &&
         (!AiwnIoMkdir(path) || (errno == EEXIST && __FIsDir(path)));
#else
  return VFsCd(f, 1);
#endif
}

/* Pick the boot drive (the directory holding HCRT2.BIN). There is no
 * installed template any more: a fresh drive comes from `aiwnios -b`. */
const char *ResolveBootDir(char *use) {
  P(__FExists("HCRT2.BIN"), ".");
  P(__FExists("T/HCRT2.BIN"), "T");
  P(use && __FExists(use), strdup(use));
  fprintf(AIWNIOS_OSTREAM, "I don't know where the HCRT2.BIN is!!!\n");
  fprintf(AIWNIOS_OSTREAM, "Use \"aiwnios -b\" in the root of the source "
                           "directory to build a boot binary, or pass -t <dir>.\n");
  exit(-1);
}
