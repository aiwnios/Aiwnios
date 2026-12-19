/* Standalone Win64 smoke: compile using -Ic and pass an isolated Windows
 * directory containing alpha.txt (three bytes) and beta.txt, plus either
 * "native" or "fallback". This does not inject API failures. */
#define AIWN_VFS_STANDALONE_TEST 1
#include "fs.c"

void *__AIWNIOS_CAlloc(int64_t n, void *owner) {
  (void)owner;
  return calloc(1, (size_t)n);
}
void __AIWNIOS_Free(void *ptr) { free(ptr); }
void *__AIWNIOS_MAlloc(int64_t n, void *owner) {
  (void)owner;
  return malloc((size_t)n);
}
char *__AIWNIOS_StrDup(const char *s, void *owner) {
  (void)owner;
  return strdup(s);
}

void AIWNIOS_throw(uint64_t code) { (void)code; abort(); }
int main(int argc, char **argv) {
  if (argc != 3 || (strcmp(argv[2], "fallback") && strcmp(argv[2], "native")) ||
      !VFsMountDrive('T', argv[1]))
    return 1;
  VFsThrdInit();
  if (strcmp(argv[2], "fallback") == 0)
    win_nt_fs.state = -1; /* Select an available implementation in this test. */
  else if (!win_nt_fs_init())
    return 2;
  char **items = VFsDir();
  unsigned dot = 0, first = 0, second = 0;
  for (char **it = items; *it; ++it) {
    dot += strcmp(*it, ".") == 0;
    first += strcmp(*it, "alpha.txt") == 0;
    second += strcmp(*it, "beta.txt") == 0;
    free(*it);
  }
  free(items);
  if (dot != 1 || first != 1 || second != 1 || VFsFSize("alpha.txt") != 3)
    return 3;
  printf("%s: ordinary directory listing and file size passed\n", argv[2]);
  return 0;
}
