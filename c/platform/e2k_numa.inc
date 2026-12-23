/* Included by multic_e2k.inc on Linux. All OS topology and affinity calls
 * are in startup/launch/retirement, never in the guest scheduler or FFI. */
#include <unistd.h>
#include <sys/syscall.h>
#include "e2k_numa_plan.h"
#include "../e2kconfig.h"
#include "../aiwn_env.h"

/* Bind a pinned worker thread's future anonymous mmap / MAlloc / NewVirtualChunk
 * first-touches to its local NUMA node via Linux MPOL_PREFERRED (gracefully
 * falls back to remote nodes if local DRAM is full; zero libnuma dependency). */
static void e2k_numa_bind_mempolicy(int node) {
  if (node < 0 || node >= 64) return;
  static const char *numa_mem_env = AIWN_ENV_UNREAD;
  const char *opt = aiwn_env_once_str(&numa_mem_env, "AIWN_E2K_NUMA_MEM");
  int on = AIWN_E2K_DEFAULT_NUMA_MEM;
  if (opt && *opt)
    on = (!strcmp(opt, "0") || !strcmp(opt, "off")) ? 0 : 1;
  if (!on) return;
#ifdef SYS_set_mempolicy
  unsigned long mask = 1UL << (unsigned)node;
  /* MPOL_PREFERRED == 1 on Linux across all architectures including e2k. */
  (void)syscall(SYS_set_mempolicy, 1, &mask, (unsigned long)(node + 2));
#endif
}

static struct {
  enum AiwnNumaPolicy policy;
  unsigned count;
  size_t size;
  int trace;
  AiwnNumaCpu cpus[GUEST_CPU_LIMIT];
} e2k_numa;

static _Thread_local int e2k_numa_cpu = -1, e2k_numa_node = -1;

static const char *e2k_numa_name(void) {
  switch (e2k_numa.policy) {
  case AIWN_NUMA_COMPACT: return "compact";
  case AIWN_NUMA_SPREAD: return "spread";
  default: return "off";
  }
}

int AiwnE2kCurrentNumaNode(void) { return e2k_numa_node; }
int AiwnE2kCurrentCore(void) { return e2k_numa_node < 0 ? -1 : (int)core_num; }

static cpu_set_t *e2k_numa_snapshot(size_t *size) {
  for (int n = CPU_SETSIZE; n <= 65536; n *= 2) {
    cpu_set_t *mask = CPU_ALLOC(n);
    if (!mask) return NULL;
    *size = CPU_ALLOC_SIZE(n);
    CPU_ZERO_S(*size, mask);
    if (!sched_getaffinity(0, *size, mask)) return mask;
    int err = errno;
    CPU_FREE(mask);
    if (err != EINVAL) break;
  }
  return NULL;
}

static cpu_set_t *e2k_numa_mask(void) {
  if (!e2k_numa.size) return NULL;
  return CPU_ALLOC((int)(e2k_numa.size * CHAR_BIT));
}

static int e2k_numa_allowed(cpu_set_t *out) {
  CPU_ZERO_S(e2k_numa.size, out);
  return sched_getaffinity(0, e2k_numa.size, out) == 0;
}

static int e2k_numa_exact(const cpu_set_t *mask, int cpu) {
  return cpu >= 0 && CPU_ISSET_S(cpu, e2k_numa.size, mask) &&
         CPU_COUNT_S(e2k_numa.size, mask) == 1;
}

static void e2k_numa_prepare(void) {
  const char *option = getenv("AIWN_E2K_NUMA");
  const char *trace = getenv("AIWN_E2K_NUMA_TRACE");
  e2k_numa.trace = trace && !strcmp(trace, "1");
  e2k_numa.policy = aiwn_numa_policy(option);
#if AIWN_E2K_DEFAULT_NUMA_TRACE
  if (!trace) e2k_numa.trace=1;
#endif
#if AIWN_E2K_DEFAULT_NUMA
  if (!option) e2k_numa.policy=(enum AiwnNumaPolicy)AIWN_E2K_DEFAULT_NUMA;
#endif
  if (!e2k_numa.policy) return;
  cpu_set_t *initial = e2k_numa_snapshot(&e2k_numa.size);
  if (initial) {
    e2k_numa.count = (unsigned)aiwn_numa_scan("/sys/devices/system/node",
        e2k_numa.policy, initial, e2k_numa.size, e2k_numa.cpus, GUEST_CPU_LIMIT);
    CPU_FREE(initial);
  }
  if (e2k_numa.trace)
    fprintf(stderr, "Aiwnios: e2k NUMA policy=%s workers=%u status=%s\n",
            e2k_numa_name(), e2k_numa.count, e2k_numa.count ? "planned" : "no-topology");
}

static const AiwnNumaCpu *e2k_numa_place(int64_t core) {
  if (core < 0 || (uint64_t)core >= e2k_numa.count) return NULL;
  return &e2k_numa.cpus[core];
}

/* Our own singleton must not prevent starting a worker on another
 * originally allowed CPU. Otherwise respect the launcher's *current*
 * mask (including an operator's later taskset change). Linux still
 * validates the requested child affinity against its current cpuset. */
static cpu_set_t *e2k_numa_request(const AiwnNumaCpu *place) {
  if (!place) return NULL;
  cpu_set_t *mask = e2k_numa_mask();
  if (!mask) return NULL;
  if (e2k_numa_allowed(mask) &&
      (CPU_ISSET_S(place->cpu, e2k_numa.size, mask) ||
       e2k_numa_exact(mask, e2k_numa_cpu)))
    return mask;
  CPU_FREE(mask);
  return NULL;
}

static void e2k_numa_enter(int64_t core, int requested) {
  e2k_numa_cpu = e2k_numa_node = -1;
  const AiwnNumaCpu *place = requested ? e2k_numa_place(core) : NULL;
  if (place) {
    cpu_set_t *mask = e2k_numa_mask();
    if (mask && e2k_numa_allowed(mask) && e2k_numa_exact(mask, place->cpu)) {
      e2k_numa_cpu = place->cpu;
      e2k_numa_node = place->node;
      e2k_numa_bind_mempolicy(e2k_numa_node);
    }
    CPU_FREE(mask);
  }
  if (e2k_numa.trace)
    fprintf(stderr, "Aiwnios: e2k NUMA policy=%s guest=%lld cpu=%d node=%d status=%s\n",
        e2k_numa_name(), (long long)core, e2k_numa_cpu, e2k_numa_node,
        e2k_numa_node >= 0 ? "pinned" : "inherited");
}

static int e2k_numa_create(pthread_t *thread, void *(*start)(void *), CorePair *p) {
  const AiwnNumaCpu *place = e2k_numa_place(p->num);
  cpu_set_t *mask = e2k_numa_request(place);
  if (mask) {
    CPU_ZERO_S(e2k_numa.size, mask);
    CPU_SET_S(place->cpu, e2k_numa.size, mask);
    pthread_attr_t attr;
    int err = pthread_attr_init(&attr);
    if (!err) {
      err = pthread_attr_setaffinity_np(&attr, e2k_numa.size, mask);
      if (!err) {
        p->numa_bound = 1;
        err = pthread_create(thread, &attr, start, p);
      }
      pthread_attr_destroy(&attr);
    }
    CPU_FREE(mask);
    if (!err) return 0;
    /* A rejected affinity attribute before start has no guest side
     * effects. Use the original inherited-affinity path, but do not
     * hide a normal pthread_create failure unrelated to affinity. */
    if (p->numa_bound && err != EINVAL && err != EPERM && err != ENOSYS)
      return err;
    p->numa_bound = 0;
    if (e2k_numa.trace)
      fprintf(stderr, "Aiwnios: e2k NUMA guest=%lld affinity fallback (%s)\n",
              (long long)p->num, strerror(err));
  }
  return pthread_create(thread, NULL, start, p);
}

/* Command-line core zero runs synchronously on the initial thread.
 * Install its affinity before our bootstrap; leave GUI's caller alone. */
static cpu_set_t *e2k_numa_bind_here(CorePair *p) {
  const AiwnNumaCpu *place = e2k_numa_place(p->num);
  cpu_set_t *saved = e2k_numa_request(place);
  if (!saved) return NULL;
  cpu_set_t *mask = e2k_numa_mask();
  int err = ENOMEM;
  if (mask) {
    CPU_ZERO_S(e2k_numa.size, mask);
    CPU_SET_S(place->cpu, e2k_numa.size, mask);
    err = pthread_setaffinity_np(pthread_self(), e2k_numa.size, mask);
    CPU_FREE(mask);
  }
  if (!err) {
    p->numa_bound = 1;
    return saved;
  }
  CPU_FREE(saved);
  if (e2k_numa.trace)
    fprintf(stderr, "Aiwnios: e2k NUMA guest=%lld affinity fallback (%s)\n",
            (long long)p->num, strerror(err));
  return NULL;
}

static void e2k_numa_restore_here(cpu_set_t *saved) {
  if (saved) {
    cpu_set_t *now = e2k_numa_mask();
    // Do not undo an operator's replacement of our affinity while boot ran.
    if (now && e2k_numa_allowed(now) && e2k_numa_exact(now, e2k_numa_cpu)) {
      int err = pthread_setaffinity_np(pthread_self(), e2k_numa.size, saved);
      if (err && e2k_numa.trace)
        fprintf(stderr, "Aiwnios: e2k NUMA cannot restore affinity (%s)\n", strerror(err));
    }
    CPU_FREE(now);
    CPU_FREE(saved);
  }
  e2k_numa_cpu = e2k_numa_node = -1;
}
