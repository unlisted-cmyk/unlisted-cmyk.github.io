/* linker script for the OS build: like linker.ld, plus the interpreter's own data/bss in separate sections (snapshotted and restored for every program) and the initfs */
ENTRY(_start)
SECTIONS
{
  . = 1M;
  .multiboot : { KEEP(*(.multiboot)) }
  .text : ALIGN(4096) { *(.text .text.*) }
  .rodata : ALIGN(4096) { *(.rodata .rodata.*) }
  .initfs : ALIGN(4096) { _initfs_start = .; KEEP(*(.initfs)) _initfs_end = .; }
  .data : ALIGN(4096) { *(.data .data.*) . = ALIGN(16); __ld_start = .; *(.logl_data) . = ALIGN(16); __ld_end = .; }
  .bss : ALIGN(4096) { *(.bootdata) *(COMMON) *(.bss .bss.*) . = ALIGN(16); __lb_start = .; *(.logl_bss) . = ALIGN(16); __lb_end = .; }
  . = ALIGN(4096);
  _end = .;
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
