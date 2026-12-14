ENTRY(_start)
SECTIONS
{
    . = 0x40000000;
    .text : { *(.text .text.*) }
    .rodata : ALIGN(16) { *(.rodata .rodata.*) }
    . = ALIGN(4096);
    .data : { *(.data .data.*) }
    .bss : ALIGN(16) { *(COMMON) *(.bss .bss.*) }
    _end = .;
    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}
