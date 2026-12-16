#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

enum { GUEST_CPU_LIMIT = 64 };
typedef struct {
  int64_t num;
  int numa_bound;
} CorePair;
static _Thread_local size_t core_num;

static int test_pthread_create(pthread_t *, const pthread_attr_t *,
                               void *(*)(void *), void *);
#define pthread_create test_pthread_create
#include "c/platform/e2k_numa.inc"
#undef pthread_create

#define CHECK(expr) do { if (!(expr)) { \
  fprintf(stderr,"%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

// Only the affinity-bearing attempt fails. The real fallback worker must
// have inherited the launcher's effective mask, not just emitted that label.
static int create_errno, requested_creates, inherited_creates;
static const cpu_set_t *inherited_mask;

static int test_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                               void *(*start)(void *), void *data) {
  if (attr) {
    ++requested_creates;
    if (create_errno) return create_errno;
  } else {
    ++inherited_creates;
  }
  return pthread_create(thread, attr, start, data);
}

static void check_policies(void) {
  const size_t size = CPU_ALLOC_SIZE(2048), bits = size * CHAR_BIT;
  cpu_set_t *allowed = CPU_ALLOC(2048);
  int *nodes = malloc(bits * sizeof(*nodes));
  CHECK(allowed && nodes);
  CPU_ZERO_S(size, allowed);
  const int chosen[] = {0,2,7,9,10,14,30,31,1040};
  for (size_t j = 0; j < sizeof chosen / sizeof *chosen; ++j)
    CPU_SET_S(chosen[j], size, allowed);
  for (size_t j = 0; j < bits; ++j) nodes[j] = -1;
  CHECK(aiwn_numa_cpulist("0,6-8\n",0,allowed,size,nodes,bits));
  CHECK(aiwn_numa_cpulist("2-4,9-10\n",2,allowed,size,nodes,bits));
  CHECK(aiwn_numa_cpulist("14,30-33\n",9,allowed,size,nodes,bits));
  CHECK(aiwn_numa_cpulist("1038-1042\n",155,allowed,size,nodes,bits));
  CHECK(aiwn_numa_cpulist("\n",4,allowed,size,nodes,bits));
  CHECK(!aiwn_numa_cpulist("7\n",22,allowed,size,nodes,bits)); // Duplicate owner.
  CHECK(!aiwn_numa_cpulist("51-50\n",22,allowed,size,nodes,bits));
  CHECK(!aiwn_numa_cpulist("2147483648\n",22,allowed,size,nodes,bits));
  CHECK(!aiwn_numa_cpulist("44,\n",22,allowed,size,nodes,bits));
  CHECK(!aiwn_numa_cpulist("50-52x\n",22,allowed,size,nodes,bits));
  CHECK(nodes[3] < 0 && nodes[1040] == 155);
  AiwnNumaCpu plan[16];
  const int compact[] = {0,7,2,9,10,14,30,31,1040};
  const int spread[] = {0,2,14,1040,7,9,30,10,31};
  CHECK(aiwn_numa_order(AIWN_NUMA_COMPACT,allowed,size,nodes,bits,plan,16)==9);
  for (int j = 0; j < 9; ++j) CHECK(plan[j].cpu == compact[j]);
  CHECK(aiwn_numa_order(AIWN_NUMA_SPREAD,allowed,size,nodes,bits,plan,16)==9);
  for (int j = 0; j < 9; ++j) CHECK(plan[j].cpu == spread[j]);
  CHECK(aiwn_numa_order(AIWN_NUMA_SPREAD,allowed,size,nodes,bits,plan,3)==3);
  for (int j = 0; j < 3; ++j) CHECK(plan[j].cpu == spread[j]);
  CHECK(aiwn_numa_order(AIWN_NUMA_OFF,allowed,size,nodes,bits,plan,16)==0);
  CPU_SET_S(31, size, allowed);
  nodes[31] = -1;
  CHECK(aiwn_numa_order(AIWN_NUMA_SPREAD,allowed,size,nodes,bits,plan,16)==0);
  CPU_FREE(allowed);
  free(nodes);
}

static void *worker(void *data) {
  CorePair *p = data;
  core_num = p->num;
  e2k_numa_enter(p->num, p->numa_bound);
  const AiwnNumaCpu *want = e2k_numa_place(p->num);
  if (p->numa_bound) {
    CHECK(AiwnE2kCurrentCore() == p->num);
    CHECK(AiwnE2kCurrentNumaNode() == want->node);
    CHECK(sched_getcpu() == want->cpu);
  } else {
    CHECK(AiwnE2kCurrentNumaNode() == -1);
    CHECK(AiwnE2kCurrentCore() == -1);
    if (inherited_mask) {
      cpu_set_t *got = e2k_numa_mask();
      CHECK(got && e2k_numa_allowed(got));
      CHECK(CPU_EQUAL_S(e2k_numa.size, got, inherited_mask));
      CPU_FREE(got);
    }
  }
  return NULL;
}

static void check_rejected_place(int64_t core) {
  cpu_set_t *mask = e2k_numa_mask();
  CHECK(mask && e2k_numa_allowed(mask));
  inherited_mask = mask;
  const int errors[] = {EINVAL, EPERM, ENOSYS, EAGAIN};
  for (size_t j = 0; j < sizeof errors / sizeof *errors; ++j) {
    pthread_t t;
    CorePair p = {.num = core};
    create_errno = errors[j];
    requested_creates = inherited_creates = 0;
    int err = e2k_numa_create(&t, worker, &p);
    CHECK(requested_creates == 1);
    if (errors[j] == EAGAIN) {
      // A regular pthread resource failure must not spawn a second worker.
      CHECK(err == EAGAIN && inherited_creates == 0);
    } else {
      CHECK(!err && inherited_creates == 1 && !p.numa_bound);
      CHECK(!pthread_join(t,NULL));
    }
  }
  create_errno = 0;
  inherited_mask = NULL;
  CPU_FREE(mask);
  puts("PASS E2K NUMA rejected placement inherits exact mask; EAGAIN not retried");
}

static void check_launch(void) {
  unsetenv("AIWN_E2K_NUMA");
  unsetenv("AIWN_E2K_NUMA_TRACE");
  e2k_numa_prepare();
  CHECK(e2k_numa.count == 0 && AiwnE2kCurrentNumaNode() == -1);
  CorePair p = {.num = 0};
  pthread_t t;
  CHECK(!e2k_numa_create(&t, worker, &p) && !pthread_join(t,NULL) && !p.numa_bound);

  CHECK(!setenv("AIWN_E2K_NUMA","spread",1));
  e2k_numa_prepare();
  if (!e2k_numa.count) {
    puts("PASS E2K NUMA inherited fallback (no usable sysfs topology)");
    return;
  }
  cpu_set_t *incoming = e2k_numa_bind_here(&p);
  CHECK(incoming && p.numa_bound);
  e2k_numa_enter(p.num, p.numa_bound);
  CHECK(AiwnE2kCurrentCore() == 0);
  CHECK(AiwnE2kCurrentNumaNode() == e2k_numa.cpus[0].node);
  CHECK(sched_getcpu() == e2k_numa.cpus[0].cpu);
  // Model cpuset rejection after plan/readback with a deterministic
  // pthread_create result. No cgroup writes or changes to the host policy.
  check_rejected_place(e2k_numa.count > 1 ? 1 : 0);
  if (e2k_numa.count > 1) {
    CorePair peer = {.num = 1};
    CHECK(e2k_numa.cpus[0].cpu != e2k_numa.cpus[1].cpu);
    CHECK(!e2k_numa_create(&t,worker,&peer) && !pthread_join(t,NULL));
    CHECK(peer.numa_bound); // The child did not inherit core zero's singleton.
    cpu_set_t *over = e2k_numa_mask();
    CHECK(over);
    CPU_ZERO_S(e2k_numa.size, over);
    CPU_SET_S(e2k_numa.cpus[1].cpu, e2k_numa.size, over);
    CHECK(!pthread_setaffinity_np(pthread_self(), e2k_numa.size, over));
    CorePair blocked = {.num = 0};
    CHECK(!e2k_numa_create(&t,worker,&blocked) && !pthread_join(t,NULL));
    CHECK(!blocked.numa_bound); // Respect the launcher's new operator mask.
    e2k_numa_restore_here(incoming);
    CHECK(e2k_numa_allowed(over) && e2k_numa_exact(over,e2k_numa.cpus[1].cpu));
    CPU_FREE(over);
  } else {
    e2k_numa_restore_here(incoming);
  }
  CHECK(AiwnE2kCurrentNumaNode() == -1);
  printf("PASS E2K NUMA real Linux affinity (%u eligible), pre-start binding and override\n",
         e2k_numa.count);
}

int main(void) {
  check_policies();
  puts("PASS E2K NUMA sparse masks, caps, stable compact/spread and bad sysfs inputs");
  check_launch();
  return 0;
}
