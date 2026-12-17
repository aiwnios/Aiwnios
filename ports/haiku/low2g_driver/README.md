# Aiwnios `aiwn_low2g` Haiku Kernel Driver

Optional Haiku x86-64 kernel module publishing `/dev/misc/aiwn_low2g` for Aiwnios.

## Why It Exists

Aiwnios x86-64 JIT code uses 32-bit signed displacements (`rel32` / low-2 GiB
addresses `< 0x80000000`). On standard Haiku configurations, `c/platform/mem_haiku.inc`
places RX code aliases below 2 GiB directly from userspace using `get_next_area_info()`
gap scanning and `create_area()` / `clone_area()`.

If ASLR, heavy virtual-address fragmentation, or hardened area placement rules prevent
userspace `B_EXACT_ADDRESS` allocation below 2 GiB, `mem_haiku.inc` automatically opens
`/dev/misc/aiwn_low2g` and requests a `B_USER_CLONEABLE_AREA` backing region plus a
kernel-verified `< 2 GiB` virtual gap hint.

## Security & Resource Guarantees

- Copies all ioctl payloads through `user_memcpy()` (never dereferences user pointers).
- Tracks every allocated `area_id` per open file descriptor and enforces per-request
  (256 MiB) and driver-wide (512 MiB) caps.
- Automatically deletes all unfreed backing areas in `free()` if the client exits or
  crashes without calling `AIWN_LOW2G_IOCTL_FREE`.

## Building Standalone on Haiku x86-64

```sh
gcc -O2 -Wall -Wextra -Werror -D_KERNEL_MODE -fno-pic -mcmodel=kernel \
  -I/boot/system/develop/headers/os/drivers \
  -I/boot/system/develop/headers/os/kernel \
  -shared -nostdlib -o aiwn_low2g low2g_driver.c
```

Or copy this directory into a Haiku source tree under
`src/add-ons/kernel/drivers/misc/aiwn_low2g/` and build with `jam -q aiwn_low2g`.

## Installing on Haiku

```sh
mkdir -p /boot/home/config/non-packaged/add-ons/kernel/drivers/bin
mkdir -p /boot/home/config/non-packaged/add-ons/kernel/drivers/dev/misc
cp aiwn_low2g /boot/home/config/non-packaged/add-ons/kernel/drivers/bin/
ln -sf ../../bin/aiwn_low2g \
  /boot/home/config/non-packaged/add-ons/kernel/drivers/dev/misc/aiwn_low2g
rescan misc
ls -l /dev/misc/aiwn_low2g
```
