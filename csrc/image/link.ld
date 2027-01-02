/* The image is a flat file. Go adds the address where it is loaded to the pointers in it,
 * and then makes it read-only. Nothing can be written, see state.h. */
SECTIONS
{
  . = 0;
  .header : { KEEP(*(.qjs.header)) }
  .rodata : {
    . = ALIGN(8);
    qjs_exports = .;
    KEEP(*(.qjs.exports))
    qjs_exports_end = .;
    *(.rodata .rodata.*)
    . = ALIGN(16);
    *(.data.rel.ro .data.rel.ro.*)
  }
  /* The places of the pointers. */
  .relr.dyn : { qjs_relocations = .; *(.relr.dyn) qjs_relocations_end = .; }
  .text : { . = ALIGN(64); *(.text .text.*) }
  /* Nothing needs these. */
  .dynamic : { *(.dynamic) }
  .dynsym : { *(.dynsym) }
  .dynstr : { *(.dynstr) }
  .hash : { *(.hash) }
  .gnu.hash : { *(.gnu.hash) }
  /* These would need memory that can be written, or another kind of relocation. */
  .forbidden : { *(.data .data.* .bss .bss.* .got .got.* .tdata .tbss COMMON) }
  .forbidden_rela : { *(.rela.dyn .rela.plt) }
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.llvm_addrsig) *(.ARM.*) }
}
ASSERT(SIZEOF(.forbidden) == 0, "the image has data that can be written")
ASSERT(SIZEOF(.forbidden_rela) == 0, "the image has relocations that Go does not know")
