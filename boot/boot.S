/*
 * Kitun-ix El Torito "no emulation" boot loader.
 *
 * The BIOS loads the first 2048 bytes of BOOT.IMG to 0000:7C00. BOOT.IMG is
 * this loader (padded to 2048 bytes) followed by the flat kernel image.
 * genisoimage -boot-info-table patches bi_file / bi_length below, so we know
 * where on the CD we live and how much to read.
 *
 * Steps: enable A20, collect the E820 memory map into a Multiboot-style info
 * block at 0x9000, read the kernel off the CD with INT 13h extensions in
 * 32 KiB chunks, copy each chunk to 1 MiB+ using unreal mode, then switch to
 * 32-bit protected mode and jump to the kernel with EAX=0x2BADB002, EBX=info.
 */
    .code16
    .section .text
    .globl _start
_start:
    jmp real_start

    .org 8
bi_pvd:     .long 0
bi_file:    .long 0
bi_length:  .long 0
bi_csum:    .long 0
            .fill 40, 1, 0

real_start:
    cli
    ljmp $0, $norm
norm:
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $0x7c00, %sp
    mov %dl, boot_drive
    cld
    sti

    mov $msg_boot, %si
    call print

    /* Enable A20 (fast gate + BIOS). */
    in $0x92, %al
    or $2, %al
    and $0xfe, %al
    out %al, $0x92
    mov $0x2401, %ax
    int $0x15

    /* Zero the info block (0x9000..0x90ff). */
    mov $0x9000, %di
    mov $128, %cx
    xor %ax, %ax
    rep stosw

    /* E820 memory map -> 0x9100, multiboot mmap format (size,base,len,type). */
    mov $0x9100, %di
    xor %ebx, %ebx
    xor %bp, %bp
e820_loop:
    movl $20, (%di)
    add $4, %di
    movl $1, 20(%di)
    mov $0xE820, %eax
    mov $24, %ecx
    mov $0x534D4150, %edx
    int $0x15
    jc e820_done
    cmp $0x534D4150, %eax
    jne e820_done
    add $20, %di
    inc %bp
    test %ebx, %ebx
    jz e820_done
    cmp $40, %bp
    jae e820_done
    jmp e820_loop
e820_done:
    movzwl %bp, %eax
    imul $24, %eax, %eax
    mov %eax, 0x902C          /* mmap_length */
    movl $0x9100, 0x9030      /* mmap_addr */
    test %bp, %bp
    jz 1f
    orl $0x40, 0x9000
1:
    /* E801 for mem_lower / mem_upper. */
    xor %cx, %cx
    xor %dx, %dx
    mov $0xE801, %ax
    int $0x15
    jc no_e801
    jcxz 2f
    mov %cx, %ax
    mov %dx, %bx
2:  movzwl %ax, %eax
    movzwl %bx, %ebx
    shl $6, %ebx
    add %ebx, %eax
    mov %eax, 0x9008
    movl $640, 0x9004
    orl $1, 0x9000
no_e801:

    /* Kernel = everything in BOOT.IMG after the first 2048 bytes. */
    mov bi_length, %eax
    sub $2048, %eax
    add $2047, %eax
    shr $11, %eax
    mov %eax, sectors_left
    mov bi_file, %eax
    inc %eax
    mov %eax, cur_lba
    movl $0x100000, dest

load_loop:
    mov sectors_left, %eax
    test %eax, %eax
    jz load_done
    cmp $16, %eax
    jbe 1f
    mov $16, %eax
1:  mov %eax, chunk
    mov %ax, dap_count
    movw $0, dap_off
    movw $0x1000, dap_seg
    mov cur_lba, %ebx
    mov %ebx, dap_lba
    movl $0, dap_lba+4
    mov $dap, %si
    mov $0x42, %ah
    mov boot_drive, %dl
    int $0x13
    jc disk_err

    call unreal
    mov chunk, %ecx
    shl $9, %ecx                /* dwords = sectors * 2048 / 4 */
    mov $0x10000, %esi
    mov dest, %edi
2:  mov %fs:(%esi), %eax
    mov %eax, %fs:(%edi)
    add $4, %esi
    add $4, %edi
    dec %ecx
    jnz 2b
    mov %edi, dest

    mov chunk, %eax
    add %eax, cur_lba
    sub %eax, sectors_left
    mov $'.', %al
    call putc
    jmp load_loop

load_done:
    mov $msg_ok, %si
    call print

    cli
    lgdt gdt_desc
    mov %cr0, %eax
    or $1, %al
    mov %eax, %cr0
    ljmp $0x08, $pm32

disk_err:
    mov $msg_err, %si
    call print
halt16:
    hlt
    jmp halt16

/* Load FS with a flat 4 GiB descriptor, then drop back to real mode. */
unreal:
    cli
    lgdt gdt_desc
    mov %cr0, %eax
    or $1, %al
    mov %eax, %cr0
    jmp 1f
1:  mov $0x10, %bx
    mov %bx, %fs
    and $0xfe, %al
    mov %eax, %cr0
    jmp 2f
2:  xor %bx, %bx
    mov %bx, %fs
    sti
    ret

print:
    lodsb
    test %al, %al
    jz 1f
    call putc
    jmp print
1:  ret

putc:
    pusha
    mov $0x0e, %ah
    mov $7, %bx
    int $0x10
    popa
    ret

    .code32
pm32:
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov $0x90000, %esp
    mov $0x2BADB002, %eax
    mov $0x9000, %ebx
    mov $0x100000, %ecx
    jmp *%ecx

    .p2align 3
gdt:
    .quad 0
    .quad 0x00CF9A000000FFFF    /* 0x08 code */
    .quad 0x00CF92000000FFFF    /* 0x10 data */
gdt_end:
gdt_desc:
    .word gdt_end - gdt - 1
    .long gdt

    .p2align 2
dap:
    .byte 16, 0
dap_count: .word 0
dap_off:   .word 0
dap_seg:   .word 0
dap_lba:   .long 0, 0

boot_drive:   .byte 0
    .p2align 2
sectors_left: .long 0
cur_lba:      .long 0
dest:         .long 0
chunk:        .long 0

msg_boot: .asciz "Kitun-ix boot: loading kernel"
msg_ok:   .asciz " ok\r\n"
msg_err:  .asciz "\r\nDisk read error!\r\n"
