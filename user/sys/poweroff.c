#include <stdio.h>
#include <string.h>
#include <kitunix.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    const char *n = strrchr(argv[0], '/');
    n = n ? n + 1 : argv[0];
    (void)argc;
    int off = !strcmp(n, "poweroff") || !strcmp(n, "halt") || !strcmp(n, "shutdown");
    if (geteuid() != 0) { fprintf(stderr, "%s: must be root\n", n); return 1; }
    printf("%s: system going down NOW\n", n);
    fflush(stdout);
    kx_reboot(off ? RB_POWEROFF : RB_REBOOT);
    perror(n);
    return 1;
}
