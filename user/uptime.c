#include <stdio.h>
#include <kitunix.h>
int main(void)
{
    unsigned s = kx_uptime_ms() / 1000;
    struct kx_meminfo m;
    kx_meminfo(&m);
    printf("up %u:%02u:%02u, %u processes\n", s / 3600, s / 60 % 60, s % 60, m.nprocs);
    return 0;
}
