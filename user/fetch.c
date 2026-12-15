/* fetch - system information with a logo */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <kitunix.h>
#include <pwd.h>

static void cpu_model(char *out, int n)
{
    strcpy(out, "unknown");
    int fd = open("/proc/cpuinfo", O_RDONLY);
    if (fd < 0) return;
    char buf[512];
    int len = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (len <= 0) return;
    buf[len] = 0;
    char *p = strstr(buf, "model name : ");
    if (!p) return;
    p += 13;
    int i = 0;
    while (p[i] && p[i] != '\n' && i < n - 1) { out[i] = p[i]; i++; }
    out[i] = 0;
}

int main(void)
{
    struct kx_utsname u;
    struct kx_meminfo m;
    kx_uname(&u);
    kx_meminfo(&m);
    unsigned s = kx_uptime_ms() / 1000;
    char cpu[64];
    cpu_model(cpu, sizeof cpu);
    int nbin = 0;
    static const char *logo[] = {
        "\033[1;36m    /\\_/\\     ",
        "\033[1;36m   ( o.o )    ",
        "\033[1;36m    > ^ <     ",
        "\033[1;36m   /     \\    ",
        "\033[1;36m  (_______)   ",
        "\033[1;36m              ",
        "\033[1;36m              ",
        "\033[1;36m              ",
    };
    char info[8][96];
    struct passwd *pw = getpwuid(geteuid());
    snprintf(info[0], 96, "\033[1;32m%s\033[0m@\033[1;32m%s\033[0m", pw ? pw->pw_name : "?", u.nodename);
    snprintf(info[1], 96, "-------------");
    snprintf(info[2], 96, "\033[1;33mOS:\033[0m      %s %s %s", u.sysname, u.release, u.machine);
    snprintf(info[3], 96, "\033[1;33mKernel:\033[0m  %s", u.version);
    snprintf(info[4], 96, "\033[1;33mUptime:\033[0m  %uh %um %us", s / 3600, s / 60 % 60, s % 60);
    snprintf(info[5], 96, "\033[1;33mShell:\033[0m   /bin/sh");
    snprintf(info[6], 96, "\033[1;33mCPU:\033[0m     %s", cpu);
    snprintf(info[7], 96, "\033[1;33mMemory:\033[0m  %u KiB used / %u MiB, %u procs",
             m.total_kb - m.free_kb, m.total_kb / 1024, m.nprocs);
    (void)nbin;
    for (int i = 0; i < 8; i++) printf("%s\033[0m %s\n", logo[i], info[i]);
    printf("\n");
    for (int i = 0; i < 8; i++) printf("\033[4%dm   ", i);
    printf("\033[0m\n");
    return 0;
}
