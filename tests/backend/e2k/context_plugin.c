/*
 * Optional host plugin for MCST QEMU linux-user 11. Count the target syscall
 * numbers *before* dispatch, including unsupported ones missing from -strace.
 * Only ordinary syscall IDs are available: this version does not report
 * the entry vector (ordinary write and fast getcontext both number 4).
 * We never alter guest state, syscall arguments or return values.
 */
#include <qemu-plugin.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
static _Atomic uint64_t calls[1024], syswork[256], unknown;

static void syscall_seen(qemu_plugin_id_t id, unsigned cpu, int64_t nr,
                         uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4,
                         uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8) {
  (void)id; (void)cpu; (void)a2; (void)a3; (void)a4; (void)a5;
  (void)a6; (void)a7; (void)a8;
  if ((uint64_t)nr >= 1024) {
    ++unknown;
    return;
  }
  ++calls[nr];
  if (nr == 228) {
    if (a1 < 256)
      ++syswork[a1];
    else
      ++unknown;
  }
}

static void finish(qemu_plugin_id_t id, void *data) {
  (void)id; (void)data;
  uint64_t total = 0;
  for (unsigned i = 0; i < 1024; ++i) {
    uint64_t n = calls[i];
    if (n)
      fprintf(stderr, "air-e2k-audit nr %u %" PRIu64 "\n", i, n);
    total += n;
  }
  for (unsigned i = 0; i < 256; ++i)
    if (syswork[i])
      fprintf(stderr, "air-e2k-audit syswork %u %" PRIu64 "\n", i, syswork[i]);
  fprintf(stderr, "air-e2k-audit end %" PRIu64 " %" PRIu64 "\n", total, unknown);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
    const qemu_info_t *info, int argc, char **argv) {
  (void)argv;
  if (argc || info->system_emulation || strcmp(info->target_name, "e2k"))
    return -1;
  qemu_plugin_register_vcpu_syscall_cb(id, syscall_seen);
  qemu_plugin_register_atexit_cb(id, finish, NULL);
  return 0;
}
