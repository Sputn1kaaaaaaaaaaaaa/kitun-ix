ENTRY(_start)

SECTIONS
{
    . = 0x100000;

    .text : {
        *(.boot)
        *(.text .text.*)
    }
    .rodata : ALIGN(16) {
        *(.rodata .rodata.*)
    }
    .data : ALIGN(16) {
        *(.data .data.*)
    }
    .bss : ALIGN(16) {
        __bss_start = .;
        *(COMMON)
        *(.bss .bss.*)
        . = ALIGN(16);
        __bss_end = .;
    }
    __kernel_end = .;

    /DISCARD/ : {
        *(.note*) *(.comment) *(.eh_frame*)
    }
}
