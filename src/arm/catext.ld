/* 0xD74 CAT commands (catext.c): unused padding of the FIRMWARE image after the caller-ID + UI code (0xC0170000..) */
MEMORY { PAD (rwx) : ORIGIN = 0xC01A0000, LENGTH = 0x20000 }
SECTIONS
{
  .text : { *(.text .text.*) } > PAD
  .rodata : { *(.rodata .rodata.*) } > PAD
  .data : { *(.data .data.*) } > PAD
  .bss : { *(.bss .bss.* COMMON) } > PAD
  /DISCARD/ : { *(.comment) *(.ARM.attributes) *(.note*) }
}
