#!/bin/sh
# Build aiwn_low2g as a Haiku x86-64 kernel add-on from a regular Haiku install.
#
# Mirrors the in-tree KernelAddon rule: compile without an explicit PIC option
# (Haiku GCC defaults to PIC for shared objects) and link as a kernel add-on
# against the shipped kernel ELF copy so kernel imports resolve as versioned
# FUNC symbols instead of untyped NOTYPE references.
set -eu

src_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=${1:-"$src_dir/aiwn_low2g"}
cc=${CC:-gcc}
obj="${out}.o"

develop=${HAIKU_DEVELOP_DIR:-/boot/system/develop}
kernel="$develop/lib/_KERNEL_"
glue="$develop/lib/haiku_version_glue.o"
libgcc_kernel=$("$cc" -print-file-name=libgcc-kernel.a)
crtbegin=$("$cc" -print-file-name=crtbeginS.o)
crtend=$("$cc" -print-file-name=crtendS.o)

for input in "$kernel" "$glue" "$libgcc_kernel" "$crtbegin" "$crtend"; do
  if [ ! -f "$input" ]; then
    echo "missing Haiku kernel build input: $input" >&2
    exit 1
  fi
done

"$cc" -O2 -Wall -Wextra -Werror -Wmissing-prototypes \
  -Wpointer-arith -Wsign-compare \
  -D_KERNEL_MODE -DARCH_x86_64 \
  -ffreestanding -finline -fno-semantic-interposition -fno-tree-vectorize \
  -fno-strict-aliasing -fno-delete-null-pointer-checks \
  -mno-red-zone -fno-omit-frame-pointer \
  -I"$develop/headers/os/drivers" \
  -I"$develop/headers/os/kernel" \
  -c "$src_dir/low2g_driver.c" -o "$obj"

"$cc" -fno-strict-aliasing -fno-delete-null-pointer-checks \
  -shared -nostdlib -Xlinker --no-undefined \
  -Xlinker -soname=aiwn_low2g -Xlinker -z -Xlinker max-page-size=0x1000 \
  -o "$out" \
  "$crtbegin" "$glue" "$obj" "$kernel" "$libgcc_kernel" "$crtend"

rm -f "$obj"
chmod 755 "$out"
