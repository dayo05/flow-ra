OUTPUT_FORMAT("elf32-avr")
ENTRY(__vectors)
MEMORY {
  text (rx)  : ORIGIN = 0x0000, LENGTH = 0x7e00
  data (rw!x): ORIGIN = 0x800100, LENGTH = 0x7ff
}
SECTIONS {
  .text : {
    KEEP(*(.vectors))
    *(.text .text.*)
  } > text
  .data : {
    __data_start = .;
    *(.rodata .rodata.*)
    *(.data .data.*)
    __data_end = .;
  } > data AT > text
  __data_load_start = LOADADDR(.data);
  .bss (NOLOAD) : {
    __bss_start = .;
    *(.bss .bss.* COMMON)
    __bss_end = .;
  } > data
  __stack_top = ORIGIN(data) + LENGTH(data);
}
