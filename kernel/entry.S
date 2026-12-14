/* Kernel entry. Works both from the Kitun-ix CD loader (flat image at
 * 0x100000, jumped to at its first byte) and from any Multiboot loader. */
    .section .boot, "ax"
    .globl _start
_start:
    jmp real_start

    .p2align 2
mb_header:
    .long 0x1BADB002
    .long 0x00000003
    .long -(0x1BADB002 + 0x00000003)

real_start:
    cli
    mov %eax, %esi              /* multiboot magic */
    mov %ebx, %edx              /* multiboot info */
    /* zero .bss (the flat image from the CD loader doesn't include it) */
    mov $__bss_start, %edi
    mov $__bss_end, %ecx
    sub %edi, %ecx
    xor %eax, %eax
    cld
    rep stosb
    mov $boot_stack_top, %esp
    xor %ebp, %ebp
    push %edx
    push %esi
    call kmain
1:  cli
    hlt
    jmp 1b

    .section .bss
    .p2align 4
    .globl boot_stack_bottom
boot_stack_bottom:
    .skip 16384
    .globl boot_stack_top
boot_stack_top:
