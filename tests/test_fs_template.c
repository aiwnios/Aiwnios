/*
 * tests/test_fs_template.c — Regression tests for CopyDir / CreateTemplateBootDrv:
 *   1. Deep host paths (>1500 bytes, exceeding legacy 1024-byte caps) copy cleanly.
 *   2. Multi-chunk files (>64 KiB) copy byte-for-byte intact.
 *   3. Scratch buffer allocation failure propagates error and preserves existing drive.
 *   4. File copy failure propagates error, cleans up staging dir, and preserves existing drive.
 *   5. Missing/non-dir template and trailing slashes behave safely.
 */

#ifdef NDEBUG
#  undef NDEBUG
#endif

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define AIWN_VFS_STANDALONE_TEST 1
#define AIWN_FS_TEST_HOOKS       1
#define AIWN_USE_IO_URING        0

#include "../c/fs.c"

void *__AIWNIOS_MAlloc(int64_t n, void *task) {
  (void)task;
  return malloc((size_t)n);
}
void *__AIWNIOS_CAlloc(int64_t n, void *task) {
  (void)task;
  return calloc(1, (size_t)n);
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

static int g_fail_alloc = 0;
static int test_fail_alloc_cb(void) {
  return g_fail_alloc;
}

static void write_bytes(const char *path, const uint8_t *data, size_t len) {
  FILE *f = fopen(path, "wb");
  assert(f != NULL);
  if (len > 0)
    assert(fwrite(data, 1, len, f) == len);
  assert(fclose(f) == 0);
}

static void verify_bytes(const char *path, const uint8_t *expected,
                         size_t len) {
  FILE *f = fopen(path, "rb");
  assert(f != NULL);
  uint8_t *buf = (uint8_t *)malloc(len + 1u);
  assert(buf != NULL);
  size_t got = fread(buf, 1, len + 1u, f);
  assert(!ferror(f));
  assert(got == len);
  if (len > 0)
    assert(memcmp(buf, expected, len) == 0);
  free(buf);
  assert(fclose(f) == 0);
}

static int has_entry_with_prefix(const char *dir, const char *prefix) {
  DIR *d = opendir(dir);
  assert(d != NULL);
  size_t plen = strlen(prefix);
  int found = 0;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strncmp(ent->d_name, prefix, plen) == 0) {
      found = 1;
      break;
    }
  }
  closedir(d);
  return found;
}

static char *make_deep_dir(const char *base, int levels, const char *seg) {
  char *cur = strdup(base);
  assert(cur != NULL);
  for (int i = 0; i < levels; i++) {
    char *next = fs_join_path(cur, '/', seg);
    assert(next != NULL);
    assert(mkdir(next, 0700) == 0 || errno == EEXIST);
    free(cur);
    cur = next;
  }
  return cur;
}

int main(void) {
  aiwn_fs_test_fail_copy_alloc = test_fail_alloc_cb;

  char root_tmpl[] = "/tmp/aiwn-fs-tmpl-test-XXXXXX";
  char *root = mkdtemp(root_tmpl);
  assert(root != NULL);

  /* Build a long segment (64 chars) x 24 levels => >1536 bytes path. */
  const char seg[] =
      "deep_segment_0123456789_abcdefghijklmnopqrstuvwxyz_0123456789_ab";
  char *src_root = fs_join_path(root, '/', "src_template");
  assert(src_root != NULL);
  assert(mkdir(src_root, 0700) == 0);

  char *src_deep = make_deep_dir(src_root, 24, seg);
  assert(strlen(src_deep) > 1500);

  /* Small file + large >64 KiB file at the deepest leaf. */
  char *src_small = fs_join_path(src_deep, '/', "leaf.txt");
  char *src_big = fs_join_path(src_deep, '/', "big.bin");
  assert(src_small && src_big);
  const uint8_t small_data[] = "hello-deep-template";
  write_bytes(src_small, small_data, sizeof(small_data) - 1u);

  const size_t big_len = 70000u;
  uint8_t *big_data = (uint8_t *)malloc(big_len);
  assert(big_data != NULL);
  for (size_t i = 0; i < big_len; i++)
    big_data[i] = (uint8_t)((i * 131u + 17u) & 0xffu);
  write_bytes(src_big, big_data, big_len);

  /* Also make dst parent deep (>1200 bytes) to stress CreateTemplateBootDrv. */
  char *dst_parent = make_deep_dir(root, 18, seg);
  assert(strlen(dst_parent) > 1100);
  char *dst_root = fs_join_path(dst_parent, '/', "boot_drv");
  assert(dst_root != NULL);

  /* 1. Fresh deep copy succeeds. */
  assert(CreateTemplateBootDrv(dst_root, src_root) == 1);
  assert(!has_entry_with_prefix(dst_parent, "boot_drv_STAGING."));
  assert(!has_entry_with_prefix(dst_parent, "boot_drv_BAKCUP."));

  char *dst_deep = make_deep_dir(dst_root, 24, seg);
  char *dst_small = fs_join_path(dst_deep, '/', "leaf.txt");
  char *dst_big = fs_join_path(dst_deep, '/', "big.bin");
  assert(dst_small && dst_big);
  verify_bytes(dst_small, small_data, sizeof(small_data) - 1u);
  verify_bytes(dst_big, big_data, big_len);
  free(dst_deep);
  free(dst_small);
  free(dst_big);

  /* 2. Simulated scratch alloc failure preserves existing drive intact. */
  char *sentinel_path = fs_join_path(dst_root, '/', "keep_me.txt");
  assert(sentinel_path != NULL);
  const uint8_t keep_data[] = "preexisting-user-drive-state";
  write_bytes(sentinel_path, keep_data, sizeof(keep_data) - 1u);

  g_fail_alloc = 1;
  assert(CopyDir(dst_root, src_root) == -1);
  assert(CreateTemplateBootDrv(dst_root, src_root) == 0);
  g_fail_alloc = 0;

  verify_bytes(sentinel_path, keep_data, sizeof(keep_data) - 1u);
  assert(!has_entry_with_prefix(dst_parent, "boot_drv_STAGING."));
  assert(!has_entry_with_prefix(dst_parent, "boot_drv_BAKCUP."));

  /* 3. Simulated copy failure (dangling symlink in template) preserves drive. */
  char *bad_link = fs_join_path(src_deep, '/', "broken_link");
  assert(bad_link != NULL);
  assert(symlink("/nonexistent_aiwn_target_12345", bad_link) == 0);

  assert(CreateTemplateBootDrv(dst_root, src_root) == 0);
  verify_bytes(sentinel_path, keep_data, sizeof(keep_data) - 1u);
  assert(!has_entry_with_prefix(dst_parent, "boot_drv_STAGING."));
  assert(!has_entry_with_prefix(dst_parent, "boot_drv_BAKCUP."));
  assert(unlink(bad_link) == 0);
  free(bad_link);

  /* 4. Missing template or file-as-template preserves drive and returns 0. */
  char *missing_tpl = fs_join_path(root, '/', "no_such_tpl");
  assert(missing_tpl != NULL);
  assert(CreateTemplateBootDrv(dst_root, missing_tpl) == 0);
  verify_bytes(sentinel_path, keep_data, sizeof(keep_data) - 1u);
  free(missing_tpl);

  assert(CreateTemplateBootDrv(dst_root, src_small) == 0);
  verify_bytes(sentinel_path, keep_data, sizeof(keep_data) - 1u);

  /* 5. Replacement with trailing slash succeeds and backs up old drive. */
  char *dst_slash = fs_join_path(dst_root, '/', "");
  assert(dst_slash != NULL);
  assert(CreateTemplateBootDrv(dst_slash, src_root) == 1);
  assert(!has_entry_with_prefix(dst_parent, "boot_drv_STAGING."));
  assert(has_entry_with_prefix(dst_parent, "boot_drv_BAKCUP."));
  assert(!__FExists(sentinel_path));

  char *backup_dir = fs_format_suffix_u64(dst_root, "_BAKCUP.", 0);
  char *backup_sentinel = fs_join_path(backup_dir, '/', "keep_me.txt");
  assert(backup_dir && backup_sentinel);
  verify_bytes(backup_sentinel, keep_data, sizeof(keep_data) - 1u);

  assert(RemoveDirHost(root) == 0);

  free(backup_sentinel);
  free(backup_dir);
  free(dst_slash);
  free(sentinel_path);
  free(dst_root);
  free(dst_parent);
  free(big_data);
  free(src_big);
  free(src_small);
  free(src_deep);
  free(src_root);
  printf("test_fs_template: ALL PASSED\n");
  return 0;
}
