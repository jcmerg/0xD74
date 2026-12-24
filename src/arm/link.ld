/* ARM caller-ID + main-screen code (callerid.c, ui.c): unused padding of the FIRMWARE image
 * (loaded to RAM at boot); debug CAT code follows at 0xC01A0000 */
MEMORY { PAD (rwx) : ORIGIN = 0xC0170000, LENGTH = 0x30000 }
ENTRY(dmr_dsp_handler)
SECTIONS
{
  .text : { *(.text .text.*) } > PAD
  .rodata : { *(.rodata .rodata.*) } > PAD
  .data : { *(.data .data.*) } > PAD
  .bss : { *(.bss .bss.* COMMON) } > PAD
  /DISCARD/ : { *(.comment) *(.ARM.attributes) *(.note*) }
}
