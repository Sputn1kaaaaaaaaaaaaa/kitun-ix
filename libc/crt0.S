/* Process entry: stack holds argc, argv, envp (see kernel load_program). */
    .text
    .globl _start
_start:
    xor %ebp, %ebp
    mov (%esp), %eax
    mov 4(%esp), %ebx
    mov 8(%esp), %ecx
    and $-16, %esp
    sub $4, %esp
    push %ecx
    push %ebx
    push %eax
    call __libc_start
1:  jmp 1b
