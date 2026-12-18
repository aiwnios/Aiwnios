#ifndef AIWN_E2K_NUMA_PLAN_H
#define AIWN_E2K_NUMA_PLAN_H

/* Linux startup-only topology parsing. No dependency on libnuma or on
 * a model, socket count, dense CPU IDs, or dense NUMA node IDs. */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum AiwnNumaPolicy { AIWN_NUMA_OFF, AIWN_NUMA_COMPACT, AIWN_NUMA_SPREAD };
typedef struct {
  int cpu, node;
  unsigned rank;
} AiwnNumaCpu;

static inline enum AiwnNumaPolicy aiwn_numa_policy(const char *arg) {
  if (arg && !strcmp(arg, "compact")) return AIWN_NUMA_COMPACT;
  if (arg && !strcmp(arg, "spread")) return AIWN_NUMA_SPREAD;
  return AIWN_NUMA_OFF;
}

static inline int aiwn_numa_number(const char **at, int *out) {
  const char *s = *at;
  if (!isdigit((unsigned char)*s)) return 0;
  unsigned n = 0;
  do {
    unsigned d = (unsigned)(*s++ - '0');
    if (n > (INT_MAX - d) / 10u) return 0;
    n = 10u * n + d;
  } while (isdigit((unsigned char)*s));
  *at = s;
  *out = (int)n;
  return 1;
}

/* Linux's sysfs cpulist is either empty (memory-only node) or a list of
 * CPU IDs/inclusive ranges. Reject incomplete or duplicate membership in
 * the effective set rather than guessing a node from the CPU number. */
static inline int aiwn_numa_cpulist(const char *s, int node,
                                   const cpu_set_t *allowed, size_t size,
                                   int *cpu_node, size_t nbits) {
  if (*s != '\n' && *s) {
    for (;;) {
      int first, last;
      if (!aiwn_numa_number(&s, &first)) return 0;
      last = first;
      if (*s == '-') {
        ++s;
        if (!aiwn_numa_number(&s, &last) || last < first) return 0;
      }
      for (size_t cpu = (size_t)first; cpu < nbits && cpu <= (size_t)last; ++cpu) {
        if (!CPU_ISSET_S(cpu, size, allowed)) continue;
        if (cpu_node[cpu] >= 0) return 0;
        cpu_node[cpu] = node;
      }
      if (*s != ',') break;
      ++s;
    }
  }
  if (*s == '\n') ++s;
  return !*s;
}

#include "../aiwn_sort.h"

#define AIWN_NUMA_NODE_CPU_LESS(a, b)                                          \
  ((a).node != (b).node ? ((a).node < (b).node) : ((a).cpu < (b).cpu))
AIWN_DEFINE_SORT(aiwn_numa_sort_node_cpu, AiwnNumaCpu, AIWN_NUMA_NODE_CPU_LESS)

#define AIWN_NUMA_SPREAD_LESS(a, b)                                            \
  ((a).rank != (b).rank ? ((a).rank < (b).rank)                                \
                        : AIWN_NUMA_NODE_CPU_LESS(a, b))
AIWN_DEFINE_SORT(aiwn_numa_sort_spread, AiwnNumaCpu, AIWN_NUMA_SPREAD_LESS)

static inline int aiwn_numa_order(enum AiwnNumaPolicy policy,
                                 const cpu_set_t *allowed, size_t size,
                                 const int *cpu_node, size_t nbits,
                                 AiwnNumaCpu *out, unsigned cap) {
  int count = CPU_COUNT_S(size, allowed);
  if (!cap || count <= 0 ||
      (policy != AIWN_NUMA_COMPACT && policy != AIWN_NUMA_SPREAD))
    return 0;
  AiwnNumaCpu *cpus = malloc((size_t)count * sizeof(*cpus));
  if (!cpus) return 0;
  unsigned n = 0;
  for (size_t cpu = 0; cpu < nbits; ++cpu) {
    if (!CPU_ISSET_S(cpu, size, allowed)) continue;
    if (cpu_node[cpu] < 0 || n >= (unsigned)count) {
      free(cpus);
      return 0;
    }
    cpus[n++] = (AiwnNumaCpu){.cpu = (int)cpu, .node = cpu_node[cpu]};
  }
  if (n != (unsigned)count) {
    free(cpus);
    return 0;
  }
  aiwn_numa_sort_node_cpu(cpus, n);
  if (policy == AIWN_NUMA_SPREAD) {
    for (unsigned j = 1; j < n; ++j)
      if (cpus[j].node == cpus[j - 1].node)
        cpus[j].rank = cpus[j - 1].rank + 1;
    aiwn_numa_sort_spread(cpus, n);
  }
  if (n > cap) n = cap;
  memcpy(out, cpus, n * sizeof(*out));
  free(cpus);
  return (int)n;
}

static inline int aiwn_numa_scan(const char *root, enum AiwnNumaPolicy policy,
                                const cpu_set_t *allowed, size_t size,
                                AiwnNumaCpu *out, unsigned cap) {
  size_t nbits = size * CHAR_BIT;
  if (!nbits || nbits > 65536) return 0; /* Bound scratch and Linux mask growth. */
  int *cpu_node = malloc(nbits * sizeof(*cpu_node));
  if (!cpu_node) return 0;
  for (size_t j = 0; j < nbits; ++j) cpu_node[j] = -1;
  DIR *d = opendir(root);
  int ok = 0;
  if (d) {
    char *line = NULL;
    size_t line_cap = 0;
    for (;;) {
      errno = 0;
      struct dirent *entry = readdir(d);
      if (!entry) {
        ok = !errno;
        break;
      }
      if (strncmp(entry->d_name, "node", 4)) continue;
      const char *suffix = entry->d_name + 4;
      int node;
      if (!aiwn_numa_number(&suffix, &node) || *suffix) continue;
      char path[PATH_MAX];
      int len = snprintf(path, sizeof path, "%s/%s/cpulist", root, entry->d_name);
      if (len < 0 || (size_t)len >= sizeof path) break;
      FILE *f = fopen(path, "r");
      if (!f) break;
      ssize_t n = getline(&line, &line_cap, f);
      int complete = n >= 0 && !memchr(line, '\0', (size_t)n) && fgetc(f) == EOF &&
                     !ferror(f);
      fclose(f);
      if (!complete || !aiwn_numa_cpulist(line, node, allowed, size, cpu_node, nbits))
        break;
    }
    free(line);
    closedir(d);
  }
  int n = ok ? aiwn_numa_order(policy, allowed, size, cpu_node, nbits, out, cap) : 0;
  free(cpu_node);
  return n;
}
#endif
