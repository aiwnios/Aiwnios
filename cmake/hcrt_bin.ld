/* Linker script laying out an Aiwnios HCRT2.BIN (CBinFile) image directly
 * from LLVM LTO bitcode / native objects and the IET_* patch table.
 *
 * Architecture-independent across x86-64, AArch64, RISC-V 64, and s390x:
 * the first 16 bytes of the CBinFile header (jmp, align_bits, reserved, abi,
 * org) come verbatim from the base image (.hcrt.hdr.prefix), followed by
 * linker-computed patch_table_offset and file_size.
 */

SECTIONS {
  .hcrt.hdr 0x0 : {
    KEEP(*(.hcrt.hdr.prefix))
    QUAD(__hcrt_patch_start);         /* patch_table_offset */
    QUAD(__hcrt_file_end);            /* file_size */
  }

  .hcrt.base 0x20 : {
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
    . = ALIGN(16);
  }

  .data : ALIGN(16) {
    __hcrt_lto_data_start = .;
    *(.data .data.*)
    *(.bss .bss.* COMMON)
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
