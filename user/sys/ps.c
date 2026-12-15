#include <stdio.h>
#include <kitunix.h>
#include <pwd.h>
int main(void)
{
    struct kx_procinfo pi;
    int idx = 0;
    printf("USER       PID  PPID  PGID S   MEM(K)    TIME CMD\n");
    while ((idx = kx_procinfo(idx, &pi)) > 0) {
        unsigned secs = pi.ticks / 100;
        struct passwd *pw = getpwuid(pi.uid);
        char user[16];
        if (pw) snprintf(user, sizeof user, "%s", pw->pw_name); else snprintf(user, sizeof user, "%d", pi.uid);
        printf("%-8s %5d %5d %5d %c %8u %4u:%02u %s\n", user, pi.pid, pi.ppid, pi.pgid, pi.state, pi.mem_kb,
               secs / 60, secs % 60, pi.name);
    }
    return 0;
}
