#include <stdio.h>
#include <string.h>
#include <kitunix.h>
int main(int argc, char **argv)
{
    struct kx_utsname u;
    kx_uname(&u);
    int s = 0, n = 0, r = 0, v = 0, m = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-') continue;
        for (char *p = argv[i] + 1; *p; p++) {
            if (*p == 'a') s = n = r = v = m = 1;
            else if (*p == 's') s = 1;
            else if (*p == 'n') n = 1;
            else if (*p == 'r') r = 1;
            else if (*p == 'v') v = 1;
            else if (*p == 'm') m = 1;
        }
    }
    if (!(s | n | r | v | m)) s = 1;
    const char *sep = "";
    if (s) { printf("%s%s", sep, u.sysname); sep = " "; }
    if (n) { printf("%s%s", sep, u.nodename); sep = " "; }
    if (r) { printf("%s%s", sep, u.release); sep = " "; }
    if (v) { printf("%s%s", sep, u.version); sep = " "; }
    if (m) { printf("%s%s", sep, u.machine); }
    printf("\n");
    return 0;
}
