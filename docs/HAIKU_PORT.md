# Aiwnios Haiku OS x86-64 Port

Aiwnios targets Haiku x86-64 using **CMake** (Haiku has no Bazel port) and native BeOS/Haiku `<OS.h>` kernel primitives for virtual memory, W^X code mapping, semaphores, thread priorities, and monotonic timing.

## Architecture & Design Decisions

### 1. Low-2 GiB JIT Memory & W^X Area Model (`c/platform/mem_haiku.inc`)

Aiwnios's x86-64 JIT and AOT code emission relies on 32-bit signed displacements (`rel32`) and compact symbol addressing in the lower 2 GiB (`< 0x80000000`). Haiku does not provide Linux's `MAP_32BIT` `mmap()` flag, so `c/platform/mem_haiku.inc` uses native `<OS.h>` area APIs directly:

1. **Gap discovery (`get_next_area_info`)**: Haiku does not guarantee `get_next_area_info(B_CURRENT_TEAM, ...)` returns areas sorted by virtual address. `mem_haiku.inc` collects all team areas overlapping `[0x100000, 0x80000000)`, sorts them by start address, and finds contiguous page-aligned gaps.
2. **Strict W^X twin RW/RX alias (`clone_area`)**:
   - Creates a writable backing area anywhere in 64-bit space (`create_area(..., B_ANY_ADDRESS, len, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA)`).
   - Clones an executable alias inside a discovered `< 2 GiB` gap (`clone_area(..., B_EXACT_ADDRESS, B_READ_AREA | B_EXECUTE_AREA, rw_area)`), with bounded `B_BASE_ADDRESS` fallback that rejects any placement `>= 0x80000000`.
   - If a Haiku kernel policy requires the source area to carry execute permission at `clone_area()` time, `mem_haiku.inc` creates the low-2 GiB area, clones the RW alias, and immediately drops write permission on the RX area via `set_area_protection(rx_area, B_READ_AREA | B_EXECUTE_AREA)`.
3. **Single-area `set_area_protection` fallback**: If twin cloning fails, a single `< 2 GiB` area is tracked and toggled between `B_READ_AREA | B_WRITE_AREA` and `B_READ_AREA | B_EXECUTE_AREA` inside `SetWriteNP()`. When twin aliases are used, `SetWriteNP()` is an `O(1)` atomic no-op.
4. **Pointer validity (`IsValidPtr`)**: Uses `area_for()` directly instead of `msync()` probing.

### 2. Optional `low2g_driver` Kernel Module (`ports/haiku/low2g_driver/`)

When heavy ASLR or VM fragmentation prevents userspace `B_EXACT_ADDRESS` placement below 2 GiB, `mem_haiku.inc` lazily opens `/dev/misc/aiwn_low2g` (`O_RDWR | O_CLOEXEC`) and issues `AIWN_LOW2G_IOCTL_ALLOC`. The driver:

- Implements standard Haiku `init_hardware`, `init_driver`, `uninit_driver`, `publish_devices`, `find_device`, and `device_hooks` (`open`, `close`, `free`, `control`, `read`, `write`).
- Allocates `B_CLONEABLE_AREA` kernel backing areas (with `user_memcpy` validation and per-handle/global size caps), scans the calling team's `< 2 GiB` address space for a free slot, and returns the cloneable `area_id` + suggested RX address.
- Automatically deletes any unfreed areas on `free()` if the client process exits or crashes.

See [ports/haiku/low2g_driver/README.md](../ports/haiku/low2g_driver/README.md) for standalone `build.sh` build and installation instructions. The build links against Haiku's shipped `_KERNEL_` kernel ELF copy so kernel imports bind to versioned `FUNC` symbols, matching what an in-tree `KernelAddon` build gets from link-time `kernel.so`. Haiku CI builds and installs this driver in the VM prepare step so the fallback is available when ASLR blocks userspace low-2 GiB placement.

### 3. Multicore Synchronization, Priorities & Timing (`c/platform/multic_haiku.inc`)

- **Zero-lost-wakeup `MPSleepHP` / `MPAwake`**: Uses a per-core `<OS.h>` semaphore (`create_sem(0, ...)`), `acquire_sem_etc(..., B_RELATIVE_TIMEOUT, ...)`, and `release_sem_etc(..., 1, B_DO_NOT_RESCHEDULE)` paired with a 3-state atomic counter (`IDLE = 0`, `SLEEPING = 1`, `WOKEN = 2`).
  - `MPAwake()` releases the semaphore **only** when winning `SLEEPING -> WOKEN`, preventing unbounded semaphore count growth.
  - `MPSleepHP()` consumes `WOKEN -> IDLE` before blocking, and on timeout drains any concurrent `SLEEPING -> WOKEN` token via `acquire_sem()` so token conservation is strictly 1-to-1.
- **Thread priorities & naming**: Worker threads spawned by `SpawnCore()` apply `rename_thread()` and `set_thread_priority(find_thread(NULL), B_URGENT_DISPLAY_PRIORITY)` for responsive HolyC audio/graphics scheduling without starving system servers.
- **Monotonic timing**: `GetTicksHP()` uses `<OS.h>` `system_time()` (microsecond resolution) anchored to an atomic first-call origin.
- **CPU topology**: `mp_cnt()` queries `get_system_info(&info)` (`info.cpu_count`) bounded by `BoundGuestCpuCount()`.
- **Signal contexts**: `InteruptRt` and `ProfRt` read `uc_mcontext.rip` and `uc_mcontext.rbp` from Haiku x86-64 `mcontext_t`.

## Building on Haiku x86-64 (CMake)

Install dependencies on Haiku:

```sh
pkgman install cmd:cmake cmd:ninja cmd:gcc libsdl2_devel
```

Configure and build out-of-tree (Haiku folds pthreads, `dlopen`, and POSIX clocks into `libroot` and networking into `libnetwork`, so CMake links `root be network` and skips `-lpthread` / `-lrt`):

```sh
cmake -S . -B build-haiku -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DAIWN_LTO=OFF
cmake --build build-haiku -j"$(nproc)"
```

Notes:
- Use `-DAIWN_LTO=OFF` if the installed Haiku binutils/GCC plugin lacks LTO support, or leave default if GCC LTO passes CMake's IPO check.
- Haiku is CMake-only; Bazel is not supported on Haiku.

## Runtime Integration Notes (`c/mem.c` / `c/multic.c`)

When wiring Haiku into the shared runtime files:
- `c/mem.c`: include `platform/mem_haiku.inc` under `#elif AIWN_OS_HAIKU` in the non-Win32 platform block (instead of `mem_posix.inc`, since `mem_haiku.inc` provides `SetWriteNP`, `IsValidPtr`, `GetAvailRegion32`, `AiwnMapCodePair`, and `AiwnUnmapCodePair`), and route `MemPagTaskAlloc` / `MemPagTaskFree` / `HeapCtrlDel` code-heap blocks through `AiwnHaikuMapCodePair` / `AiwnHaikuUnmapCodePair` (or `AiwnHaikuAllocDataArea` / `AiwnHaikuFreeArea`).
- `c/multic.c`: include `platform/multic_haiku.inc` under `#if AIWN_OS_HAIKU` before the `multic_posix.inc` fallback, and guard Haiku x86-64 `%gs` setup in `__setgs` / `__bootstrap_tls`.
