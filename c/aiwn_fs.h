#pragma once
#include "aiwn_arch.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* io_uring is enabled by default on all native Linux targets; runtime falls
 * back transparently to POSIX syscalls if the host kernel disables it. */
#ifndef AIWN_USE_IO_URING
#  if AIWN_OS_LINUX
#    define AIWN_USE_IO_URING 1
#  else
#    define AIWN_USE_IO_URING 0
#  endif
#endif

#ifndef AIWN_USE_RING_SOCKETS
#  define AIWN_USE_RING_SOCKETS 0
#endif

#if AIWN_USE_IO_URING
struct io_uring_sqe;
bool AiwnRingRun(const struct io_uring_sqe *ops, unsigned count, int *results);
bool AiwnRingOne(const struct io_uring_sqe *op, int *result);
#endif

#if AIWN_ARCH_E2K || AIWN_USE_IO_URING || defined(_WIN64)
// File size (directory entry count for directories), Unix mtime, is_dir.
int64_t VFsFileInfo(char *name, int64_t meta[3]);
// One metadata triple per returned name; it lives until the list is freed.
// A negative is_dir marks an entry that disappeared during enumeration.
char **VFsDirInfo(int64_t **meta);
// hint is the last observed size, never a trusted read bound.
int64_t VFsFileReadSized(char *name, int64_t *len, int64_t hint);
#endif

char *FileRead(char *fn, int64_t *sz);
void VFsThrdInit(void);
void VFsSetDrv(char d);
int64_t VFsDel(char *p);
int64_t VFsUnixTime(char *name);
int64_t VFsFSize(char *name);
int64_t VFsFileWrite(char *name, char *data, int64_t len);
bool AiwnHostWriteFile(const char *path, const void *data, size_t len);
int64_t VFsFileRead(char *name, int64_t *len);
int VFsFileExists(char *path);
int VFsMountDrive(char let, char *path);
int VFsFOpen(char *path, bool b);
void VFsFClose(int fd);
int64_t VFsTrunc(char *fn, int64_t sz);
int64_t VFsFBlkRead(void *d, int64_t sz, int fd);
int64_t VFsFBlkWrite(void *d, int64_t sz, int fd);
int64_t VFsFSeek(int64_t off, int fd);
void VFsSetPwd(char *pwd);
int64_t VFsDirMk(char *f);
char **VFsDir(void);
int64_t VFsIsDir(char *name);

#if defined(_WIN32) || defined(WIN32)
#  define AIWNIOS_OSTREAM      stdout
#  define AIWNIOS_TEMPLATE_DIR "TODO"
#else
#  define AIWNIOS_OSTREAM      stderr
#  define AIWNIOS_TEMPLATE_DIR AIWNIOS_INSTALL_DIR "/share/aiwnios"
#endif
const char *ResolveBootDir(char *use, int make_new_dir, const char *t);
