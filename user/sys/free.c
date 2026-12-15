#include <stdio.h>
#include <kitunix.h>
int main(void)
{
    struct kx_meminfo m;
    kx_meminfo(&m);
    printf("             total       used       free\n");
    printf("Mem:    %10u %10u %10u  (KiB)\n", m.total_kb, m.total_kb - m.free_kb, m.free_kb);
    printf("KHeap:  %10u %10u %10u  (KiB)\n", m.heap_total_kb, m.heap_used_kb, m.heap_total_kb - m.heap_used_kb);
    printf("Processes: %u\n", m.nprocs);
    return 0;
}
