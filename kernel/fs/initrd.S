    .section .rodata
    .globl initrd_start, initrd_end
    .p2align 4
initrd_start:
    .incbin INITRD_PATH
initrd_end:
