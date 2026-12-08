OUTPUT_ARCH(riscv)
ENTRY(_start)

MEMORY {
  ram (rwx) : ORIGIN = 0x80000000, LENGTH = 64K
}

SECTIONS {
  . = ORIGIN(ram);
  .text : {
    *(.text.init)
    *(.text .text.*)
  } > ram
  .rodata : { *(.rodata .rodata.*) } > ram
  .data : { *(.data .data.* .sdata .sdata.*) } > ram
  .bss : {
    *(.bss .bss.* .sbss .sbss.* COMMON)
  } > ram
  .tohost : { *(.tohost) } > ram
  _end = .;
}
