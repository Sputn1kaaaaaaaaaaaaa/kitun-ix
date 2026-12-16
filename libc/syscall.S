/* int __kx_syscall(int n, int a, int b, int c): trap into the kernel.
 * Arguments go in eax, ebx, ecx, edx; the result comes back in eax. */
    .text
    .globl __kx_syscall
__kx_syscall:
    push %ebx
    mov 8(%esp), %eax
    mov 12(%esp), %ebx
    mov 16(%esp), %ecx
    mov 20(%esp), %edx
    int $0x80
    pop %ebx
    ret
