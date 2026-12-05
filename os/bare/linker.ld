ENTRY(_start)
SECTIONS
{
  . = 1M;
  .multiboot : { KEEP(*(.multiboot)) }
  .text : ALIGN(4096) { *(.text .text.*) }
  .rodata : ALIGN(4096) { *(.rodata .rodata.*) }
  .data : ALIGN(4096) { *(.data .data.*) }
  .bss : ALIGN(4096) { *(.bootdata) *(COMMON) *(.bss .bss.*) }
  . = ALIGN(4096);
  _end = .;
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
