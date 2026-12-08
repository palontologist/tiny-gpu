OUTPUT_ARCH(riscv)
ENTRY(_start)
MEMORY {
  ram (rwx) : ORIGIN = 0x80000000, LENGTH = 128K
}
SECTIONS {
  .text : {
    *(.text.init)
    *(.text .text.*)
  } > ram
  .rodata : { *(.rodata .rodata.*) } > ram
  .data : { *(.data .data.*) } > ram
  .bss : {
    __bss_start = .;
    *(.bss .bss.* COMMON)
    __bss_end = .;
  } > ram
  . = ALIGN(16);
  _stack_top = ORIGIN(ram) + LENGTH(ram);
}
