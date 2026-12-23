/* Linker script laying out an Aiwnios HCRT2.BIN (CBinFile) image directly
 * from LLVM LTO bitcode / native objects and the IET_* patch table.
 *
 * Architecture-independent across x86-64, AArch64, RISC-V 64, and s390x:
 * the first 16 bytes of the CBinFile header (jmp, align_bits, reserved, abi,
 * org) come verbatim from the base image (.hcrt.hdr.prefix), followed by
 * linker-computed patch_table_offset and file_size.
 */

SECTIONS {
  /* Place .hcrt.hdr at 0xFE0..0xFFF and __hcrt_data_base (.hcrt.base) at 0x1000
   * so that:
   *   1. --oformat=binary starts at 0xFE0 -> file offset 0x00 is .hcrt.hdr (32B)
   *      and file offset 0x20 is __hcrt_data_base (bfh->data[0]).
   *   2. __hcrt_data_base is 4 KiB page-aligned (VMA & 0xFFF == 0), matching
   *      c/loader.c's 4 KiB alignment of bfh->data so AArch64 ADRP and RISC-V
   *      AUIPC page-relative relocations resolve to the exact byte. */
  .hcrt.hdr 0xFE0 : {
    KEEP(*(.hcrt.hdr.prefix))
    QUAD(__hcrt_patch_start - 0xFE0); /* patch_table_offset (file offset) */
    QUAD(__hcrt_file_end - 0xFE0);    /* file_size */
  }

  .hcrt.base 0x1000 : {
    __hcrt_data_base = .;
    KEEP(*(.hcrt.base))
    . = ALIGN(16);
  }

  .text : ALIGN(16) {
    __hcrt_lto_text_start = .;
    *(.text .text.*)
    . = ALIGN(16);
    __hcrt_lto_text_end = .;
  }

  .rodata : ALIGN(16) {
    *(.rodata .rodata.*)
    *(.data.rel.ro .data.rel.ro.*)
    *(.openbsd.randomdata .openbsd.randomdata.*)
    . = ALIGN(16);
  }

  .data : ALIGN(16) {
    __hcrt_lto_data_start = .;
    *(.data .data.* .sdata .sdata.*)
    *(.bss .bss.* .sbss .sbss.* COMMON)
    . = ALIGN(16);
    __hcrt_lto_data_end = .;
  }

  __hcrt_patch_start = .;

  .hcrt.patch : {
    KEEP(*(.hcrt.patch))
  }

  __hcrt_file_end = .;

  /DISCARD/ : {
    *(.interp)
    *(.comment)
    *(.note .note.*)
    *(.eh_frame .eh_frame.* .eh_frame_hdr)
    *(.gnu.hash .hash .dynsym .dynstr .dynamic .rela.* .rel.*)
  }
}
