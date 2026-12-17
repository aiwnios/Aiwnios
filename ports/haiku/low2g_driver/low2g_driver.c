/*
 * Aiwnios low-2 GiB area helper driver for Haiku OS (x86-64).
 *
 * Publishes /dev/misc/aiwn_low2g so userspace JIT engines can obtain
 * B_USER_CLONEABLE_AREA backing regions and validated < 2 GiB virtual gap
 * hints when ASLR or address-space fragmentation complicates direct
 * B_EXACT_ADDRESS placement.
 */

#include <Drivers.h>
#include <KernelExport.h>
#include <OS.h>

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define AIWN_LOW2G_DEV_NAME       "misc/aiwn_low2g"
#define AIWN_LOW2G_MAGIC          0x41495732u /* 'AIW2' */
#define AIWN_LOW2G_ABI_VERSION    1u

#define AIWN_LOW2G_IOCTL_ALLOC    0x41495701u
#define AIWN_LOW2G_IOCTL_FREE     0x41495702u
#define AIWN_LOW2G_IOCTL_INFO     0x41495703u

#define AIWN_LOW2G_FLAG_DUAL_WX   0x00000001u
#define AIWN_LOW2G_FLAG_EXEC      0x00000002u
#define AIWN_LOW2G_FLAG_CONTIG    0x00000004u

#define AIWN_LOW2G_LOW_BASE       ((uint64_t)0x00100000ULL)
#define AIWN_LOW2G_LOW_LIMIT      ((uint64_t)0x80000000ULL)
#define AIWN_LOW2G_MAX_ALLOC_SIZE ((size_t)(256u * 1024u * 1024u))
#define AIWN_LOW2G_MAX_TOTAL_SIZE ((size_t)(512u * 1024u * 1024u))
#define AIWN_LOW2G_MAX_HANDLE_AREAS 64u
#define AIWN_LOW2G_MAX_SCAN_AREAS   512u

typedef struct aiwn_low2g_alloc_req {
  uint32_t magic;
  uint32_t flags;
  uint64_t size;
  uint64_t max_addr;
  int32_t backing_area;
  int32_t reserved;
  uint64_t suggested_rx_addr;
  uint64_t actual_size;
} aiwn_low2g_alloc_req_t;

typedef struct aiwn_low2g_free_req {
  uint32_t magic;
  uint32_t reserved;
  int32_t backing_area;
  int32_t status;
} aiwn_low2g_free_req_t;

typedef struct aiwn_low2g_info_req {
  uint32_t magic;
  uint32_t version;
  uint64_t max_alloc_size;
  uint64_t active_bytes;
} aiwn_low2g_info_req_t;

typedef struct low2g_area_slot {
  area_id area;
  size_t size;
} low2g_area_slot_t;

typedef struct low2g_handle {
  team_id owner_team;
  low2g_area_slot_t slots[AIWN_LOW2G_MAX_HANDLE_AREAS];
} low2g_handle_t;

typedef struct low2g_range {
  uint64_t start;
  uint64_t end;
} low2g_range_t;

int32 api_version = B_CUR_DRIVER_API_VERSION;

static const char *sDeviceNames[] = {
  AIWN_LOW2G_DEV_NAME,
  NULL,
};

static sem_id sDriverLock = -1;
static size_t sActiveBytes = 0;

static status_t
low2g_lock(void)
{
  if (sDriverLock < B_OK)
    return B_NO_INIT;
  status_t st;
  do {
    st = acquire_sem(sDriverLock);
  } while (st == B_INTERRUPTED);
  return st;
}

static void
low2g_unlock(void)
{
  if (sDriverLock >= B_OK)
    release_sem(sDriverLock);
}

static int
low2g_range_cmp(const void *pa, const void *pb)
{
  const low2g_range_t *a = (const low2g_range_t *)pa;
  const low2g_range_t *b = (const low2g_range_t *)pb;
  if (a->start < b->start)
    return -1;
  if (a->start > b->start)
    return 1;
  return (a->end > b->end) - (a->end < b->end);
}

/* Scan the calling team's address space for an unmapped virtual window below
   max_addr. Sorting is required because get_next_area_info() yields areas in
   kernel table order rather than ascending virtual address order. */
static uint64_t
low2g_find_user_gap(team_id team, size_t size, uint64_t max_addr)
{
  if (team < 0 || max_addr <= AIWN_LOW2G_LOW_BASE)
    return 0;
  if (max_addr > AIWN_LOW2G_LOW_LIMIT)
    max_addr = AIWN_LOW2G_LOW_LIMIT;

  low2g_range_t *used =
    (low2g_range_t *)malloc(sizeof(low2g_range_t) * AIWN_LOW2G_MAX_SCAN_AREAS);
  if (!used)
    return 0;

  size_t count = 0;
  ssize_t cookie = 0;
  area_info info;
  while (count < AIWN_LOW2G_MAX_SCAN_AREAS &&
         get_next_area_info(team, &cookie, &info) == B_OK) {
    uint64_t s = (uint64_t)(uintptr_t)info.address;
    uint64_t e = s + (uint64_t)info.size;
    if (e <= AIWN_LOW2G_LOW_BASE || s >= max_addr)
      continue;
    if (s < AIWN_LOW2G_LOW_BASE)
      s = AIWN_LOW2G_LOW_BASE;
    if (e > max_addr)
      e = max_addr;
    used[count].start = s;
    used[count].end = e;
    count++;
  }

  if (count > 1)
    qsort(used, count, sizeof(used[0]), low2g_range_cmp);

  uint64_t cursor = AIWN_LOW2G_LOW_BASE;
  uint64_t found = 0;
  for (size_t i = 0; i < count; i++) {
    if (used[i].start > cursor && (used[i].start - cursor) >= size) {
      found = cursor;
      break;
    }
    if (used[i].end > cursor)
      cursor = used[i].end;
  }
  if (!found && cursor < max_addr && (max_addr - cursor) >= size)
    found = cursor;

  free(used);
  return found;
}

static status_t
low2g_handle_alloc(low2g_handle_t *h, void *user_buf, size_t len)
{
  if (len != sizeof(aiwn_low2g_alloc_req_t))
    return B_BAD_VALUE;

  aiwn_low2g_alloc_req_t req;
  if (user_memcpy(&req, user_buf, sizeof(req)) != B_OK)
    return B_BAD_ADDRESS;
  if (req.magic != AIWN_LOW2G_MAGIC || req.size == 0)
    return B_BAD_VALUE;

  size_t aligned =
    ((size_t)req.size + (size_t)B_PAGE_SIZE - 1u) & ~((size_t)B_PAGE_SIZE - 1u);
  if (aligned == 0 || aligned > AIWN_LOW2G_MAX_ALLOC_SIZE)
    return B_BAD_VALUE;

  status_t st = low2g_lock();
  if (st != B_OK)
    return st;

  if (sActiveBytes + aligned > AIWN_LOW2G_MAX_TOTAL_SIZE) {
    low2g_unlock();
    return B_NO_MEMORY;
  }

  ssize_t free_slot = -1;
  for (size_t i = 0; i < AIWN_LOW2G_MAX_HANDLE_AREAS; i++) {
    if (h->slots[i].area < 0) {
      free_slot = (ssize_t)i;
      break;
    }
  }
  if (free_slot < 0) {
    low2g_unlock();
    return B_NO_MEMORY;
  }

  uint32 lock_mode =
    (req.flags & AIWN_LOW2G_FLAG_CONTIG) ? B_CONTIGUOUS : B_NO_LOCK;
  uint32 prot = B_READ_AREA | B_WRITE_AREA | B_KERNEL_READ_AREA |
                B_KERNEL_WRITE_AREA | B_USER_CLONEABLE_AREA;
  if (req.flags & AIWN_LOW2G_FLAG_EXEC)
    prot |= B_EXECUTE_AREA;

  void *kaddr = NULL;
  area_id area = create_area("aiwn_low2g_blk", &kaddr, B_ANY_KERNEL_ADDRESS,
                             aligned, lock_mode, prot);
  if (area < B_OK && (req.flags & AIWN_LOW2G_FLAG_EXEC)) {
    /* Strict W^X kernels may reject simultaneous W+X on backing creation; retry
       as RW-cloneable so userspace can clone an RX alias separately. */
    uint32 rw_prot = B_READ_AREA | B_WRITE_AREA | B_KERNEL_READ_AREA |
                     B_KERNEL_WRITE_AREA | B_USER_CLONEABLE_AREA;
    area = create_area("aiwn_low2g_blk", &kaddr, B_ANY_KERNEL_ADDRESS, aligned,
                       lock_mode, rw_prot);
  }
  if (area < B_OK && lock_mode == B_CONTIGUOUS) {
    area = create_area("aiwn_low2g_blk", &kaddr, B_ANY_KERNEL_ADDRESS, aligned,
                       B_NO_LOCK,
                       B_READ_AREA | B_WRITE_AREA | B_KERNEL_READ_AREA |
                         B_KERNEL_WRITE_AREA | B_USER_CLONEABLE_AREA);
  }
  if (area < B_OK) {
    low2g_unlock();
    return area;
  }

  h->slots[free_slot].area = area;
  h->slots[free_slot].size = aligned;
  sActiveBytes += aligned;
  low2g_unlock();

  thread_info tinfo;
  team_id caller_team = h->owner_team;
  if (get_thread_info(find_thread(NULL), &tinfo) == B_OK)
    caller_team = tinfo.team;

  uint64_t max_addr = req.max_addr ? req.max_addr : AIWN_LOW2G_LOW_LIMIT;
  req.backing_area = (int32_t)area;
  req.suggested_rx_addr = low2g_find_user_gap(caller_team, aligned, max_addr);
  req.actual_size = (uint64_t)aligned;

  if (user_memcpy(user_buf, &req, sizeof(req)) != B_OK) {
    low2g_lock();
    if (h->slots[free_slot].area == area) {
      h->slots[free_slot].area = -1;
      h->slots[free_slot].size = 0;
      sActiveBytes -= aligned;
    }
    low2g_unlock();
    delete_area(area);
    return B_BAD_ADDRESS;
  }
  return B_OK;
}

static status_t
low2g_handle_free(low2g_handle_t *h, void *user_buf, size_t len)
{
  if (len != sizeof(aiwn_low2g_free_req_t))
    return B_BAD_VALUE;

  aiwn_low2g_free_req_t req;
  if (user_memcpy(&req, user_buf, sizeof(req)) != B_OK)
    return B_BAD_ADDRESS;
  if (req.magic != AIWN_LOW2G_MAGIC || req.backing_area < 0)
    return B_BAD_VALUE;

  status_t st = low2g_lock();
  if (st != B_OK)
    return st;

  area_id target = (area_id)req.backing_area;
  status_t result = B_BAD_VALUE;
  for (size_t i = 0; i < AIWN_LOW2G_MAX_HANDLE_AREAS; i++) {
    if (h->slots[i].area == target) {
      size_t sz = h->slots[i].size;
      h->slots[i].area = -1;
      h->slots[i].size = 0;
      if (sActiveBytes >= sz)
        sActiveBytes -= sz;
      else
        sActiveBytes = 0;
      result = delete_area(target);
      break;
    }
  }
  low2g_unlock();

  req.status = (int32_t)result;
  (void)user_memcpy(user_buf, &req, sizeof(req));
  return result;
}

static status_t
low2g_handle_info(void *user_buf, size_t len)
{
  if (len != sizeof(aiwn_low2g_info_req_t))
    return B_BAD_VALUE;

  aiwn_low2g_info_req_t req;
  if (user_memcpy(&req, user_buf, sizeof(req)) != B_OK)
    return B_BAD_ADDRESS;
  if (req.magic != AIWN_LOW2G_MAGIC)
    return B_BAD_VALUE;

  status_t st = low2g_lock();
  if (st != B_OK)
    return st;
  size_t active = sActiveBytes;
  low2g_unlock();

  req.version = AIWN_LOW2G_ABI_VERSION;
  req.max_alloc_size = (uint64_t)AIWN_LOW2G_MAX_ALLOC_SIZE;
  req.active_bytes = (uint64_t)active;
  return user_memcpy(user_buf, &req, sizeof(req));
}

static status_t
low2g_open(const char *name, uint32 flags, void **cookie)
{
  (void)flags;
  if (!name || strcmp(name, AIWN_LOW2G_DEV_NAME) != 0)
    return B_NAME_NOT_FOUND;

  low2g_handle_t *h = (low2g_handle_t *)calloc(1, sizeof(low2g_handle_t));
  if (!h)
    return B_NO_MEMORY;

  thread_info tinfo;
  h->owner_team =
    (get_thread_info(find_thread(NULL), &tinfo) == B_OK) ? tinfo.team : -1;
  for (size_t i = 0; i < AIWN_LOW2G_MAX_HANDLE_AREAS; i++)
    h->slots[i].area = -1;

  *cookie = h;
  return B_OK;
}

static status_t
low2g_close(void *cookie)
{
  (void)cookie;
  return B_OK;
}

/* Reclaim any kernel backing areas still owned by this file descriptor when
   userland exits or crashes without issuing AIWN_LOW2G_IOCTL_FREE. */
static status_t
low2g_free(void *cookie)
{
  low2g_handle_t *h = (low2g_handle_t *)cookie;
  if (!h)
    return B_OK;

  if (low2g_lock() == B_OK) {
    for (size_t i = 0; i < AIWN_LOW2G_MAX_HANDLE_AREAS; i++) {
      if (h->slots[i].area >= 0) {
        size_t sz = h->slots[i].size;
        delete_area(h->slots[i].area);
        h->slots[i].area = -1;
        h->slots[i].size = 0;
        if (sActiveBytes >= sz)
          sActiveBytes -= sz;
        else
          sActiveBytes = 0;
      }
    }
    low2g_unlock();
  }
  free(h);
  return B_OK;
}

static status_t
low2g_control(void *cookie, uint32 op, void *data, size_t len)
{
  low2g_handle_t *h = (low2g_handle_t *)cookie;
  if (!h || !data)
    return B_BAD_VALUE;

  switch (op) {
  case AIWN_LOW2G_IOCTL_ALLOC:
    return low2g_handle_alloc(h, data, len);
  case AIWN_LOW2G_IOCTL_FREE:
    return low2g_handle_free(h, data, len);
  case AIWN_LOW2G_IOCTL_INFO:
    return low2g_handle_info(data, len);
  default:
    return B_DEV_INVALID_IOCTL;
  }
}

static status_t
low2g_read(void *cookie, off_t position, void *data, size_t *numBytes)
{
  (void)cookie;
  (void)position;
  (void)data;
  if (numBytes)
    *numBytes = 0;
  return B_NOT_ALLOWED;
}

static status_t
low2g_write(void *cookie, off_t position, const void *data, size_t *numBytes)
{
  (void)cookie;
  (void)position;
  (void)data;
  if (numBytes)
    *numBytes = 0;
  return B_NOT_ALLOWED;
}

static device_hooks sLow2gHooks = {
  low2g_open,
  low2g_close,
  low2g_free,
  low2g_control,
  low2g_read,
  low2g_write,
  NULL,
  NULL,
  NULL,
  NULL,
};

status_t
init_hardware(void)
{
  return B_OK;
}

status_t
init_driver(void)
{
  sActiveBytes = 0;
  sDriverLock = create_sem(1, "aiwn_low2g_lock");
  if (sDriverLock < B_OK)
    return sDriverLock;
  dprintf("aiwn_low2g: driver initialized (max_alloc=%zu MiB)\n",
          AIWN_LOW2G_MAX_ALLOC_SIZE / (1024u * 1024u));
  return B_OK;
}

void
uninit_driver(void)
{
  if (sDriverLock >= B_OK) {
    delete_sem(sDriverLock);
    sDriverLock = -1;
  }
  dprintf("aiwn_low2g: driver unloaded\n");
}

const char **
publish_devices(void)
{
  return sDeviceNames;
}

device_hooks *
find_device(const char *name)
{
  if (name && strcmp(name, AIWN_LOW2G_DEV_NAME) == 0)
    return &sLow2gHooks;
  return NULL;
}
