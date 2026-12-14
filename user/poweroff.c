#include <stdio.h>
#include <string.h>
#include <kitunix.h>
int main(int argc, char **argv)
{
    const char *n = strrchr(argv[0], '/');
    n = n ? n + 1 : argv[0];
    (void)argc;
    int off = !strcmp(n, "poweroff") || !strcmp(n, "halt") || !strcmp(n, "shutdown");
    printf("%s: system going down NOW\n", n);
    fflush(stdout);
    kx_reboot(off ? RB_POWEROFF : RB_REBOOT);
    return 1;
}
