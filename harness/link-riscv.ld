ENTRY(bench_start)
MEMORY { SRAM (rwx) : ORIGIN = 0x40810000, LENGTH = 0x20000 }
SECTIONS {
  .start : { KEEP(*(.text.start)) } > SRAM
  .text : { *(.text .text.*) *(.rodata .rodata.*) *(.srodata .srodata.*) } > SRAM
  .data : { *(.data .data.*) *(.sdata .sdata.*) } > SRAM
  .bss (NOLOAD) : { __bss_start = .; *(.bss .bss.* .sbss .sbss.* COMMON) __bss_end = .; } > SRAM
  .report (NOLOAD) : { KEEP(*(.report)) } > SRAM
  _end = .;
  bench_stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
  ASSERT(. <= bench_stack_top - 8192, "data overlaps stack")
}
